import { spawn } from 'node:child_process';
import { randomBytes, timingSafeEqual } from 'node:crypto';
import {
  createReadStream,
  existsSync,
  mkdirSync,
  readFileSync,
  realpathSync,
  renameSync,
  rmSync,
  statSync,
  watchFile,
  unwatchFile,
  writeFileSync,
} from 'node:fs';
import { createServer } from 'node:http';
import { dirname, extname, join, resolve } from 'node:path';
import { pipeline } from 'node:stream/promises';
import { fileURLToPath } from 'node:url';

import { AgentApiBridge } from './agentapi-bridge.mjs';
import { CapsuleRegistry } from './capsule-registry.mjs';
import { MicroCardRegistry } from './card-registry.mjs';
import { ConversationTracker } from './conversation-tracker.mjs';
import {
  CONV_ID_RE,
  compileSafeRegex,
  detectImageTypeFromBuffer,
  getRuntimeFilePath,
  readJsonSafe,
  resolveAppDataDir,
  resolveRuntimeDir,
  writeJsonAtomic,
} from './runtime-paths.mjs';
import { SettingsStore } from './settings-store.mjs';
import {
  TranscriptTailer,
  extractBackgroundTaskLifecycle,
  inspectPendingBackgroundTasksInFile,
  parseStepsArg,
  unquoteArg,
} from './transcript-tailer.mjs';

const __filename = fileURLToPath(import.meta.url);
const __dirname = dirname(__filename);
const PLUGIN_ROOT = resolve(__dirname, '..', '..');
const UI_ROOT = join(PLUGIN_ROOT, 'ui');
const DEFAULT_NATIVE_EXE = join(PLUGIN_ROOT, 'native', 'win32', 'bin', 'agy-island.exe');

const STATIC_MIME = new Map([
  ['.html', 'text/html; charset=utf-8'],
  ['.css', 'text/css; charset=utf-8'],
  ['.js', 'application/javascript; charset=utf-8'],
  ['.svg', 'image/svg+xml'],
  ['.json', 'application/json; charset=utf-8'],
]);

const ATTACHMENT_IMAGE_MIME = new Map([
  ['.png', 'image/png'],
  ['.jpg', 'image/jpeg'],
  ['.jpeg', 'image/jpeg'],
  ['.webp', 'image/webp'],
  ['.gif', 'image/gif'],
]);
const WALLPAPER_EXTS = ['.png', '.jpg', '.webp', '.gif'];
const MAX_WALLPAPER_BYTES = 8 * 1024 * 1024;

const ALLOWED_NATIVE_COMMANDS = new Set(['focus_host', 'open_panel', 'open_slot', 'collapse']);

function findExistingWallpaperFile(rtDir) {
  for (const ext of WALLPAPER_EXTS) {
    const p = join(rtDir, `wallpaper${ext}`);
    if (existsSync(p)) {
      return { path: p, ext, mime: ATTACHMENT_IMAGE_MIME.get(ext) || 'image/png' };
    }
  }
  return null;
}

function removeExistingWallpapers(rtDir, exceptPath = '') {
  const skip = exceptPath ? resolve(exceptPath).toLowerCase() : '';
  for (const ext of WALLPAPER_EXTS) {
    const p = join(rtDir, `wallpaper${ext}`);
    if (skip && resolve(p).toLowerCase() === skip) continue;
    try {
      rmSync(p, { force: true });
    } catch {}
  }
}
const SAFE_ATTACHMENT_BUCKETS = new Set(['island_attachments', '.user_uploaded']);
const SAFE_ATTACHMENT_NAME_RE = /^[A-Za-z0-9._-]+\.(?:png|jpe?g|webp|gif)$/i;

function isPathInside(targetPath, rootDir) {
  const rel = resolve(targetPath).toLowerCase();
  const root = resolve(rootDir).toLowerCase();
  return rel === root || rel.startsWith(root.endsWith('\\') || root.endsWith('/') ? root : `${root}\\`) || rel.startsWith(`${root}/`);
}

const MAX_BODY_BYTES = 16 * 1024 * 1024;

function constantTimeEquals(a, b) {
  if (typeof a !== 'string' || typeof b !== 'string') return false;
  const bufA = Buffer.from(a);
  const bufB = Buffer.from(b);
  if (bufA.length !== bufB.length) return false;
  return timingSafeEqual(bufA, bufB);
}

function sendJson(res, status, payload) {
  res.writeHead(status, {
    'Content-Type': 'application/json; charset=utf-8',
    'Cache-Control': 'no-store',
  });
  res.end(JSON.stringify(payload));
}

function readJsonBody(req) {
  return new Promise((resolveBody, rejectBody) => {
    const chunks = [];
    let total = 0;
    req.on('data', (chunk) => {
      total += chunk.length;
      if (total > MAX_BODY_BYTES) {
        const err = new Error('请求体过大');
        err.status = 413;
        rejectBody(err);
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on('end', () => {
      const raw = Buffer.concat(chunks).toString('utf8').trim();
      if (!raw) {
        resolveBody({});
        return;
      }
      try {
        resolveBody(JSON.parse(raw));
      } catch {
        const err = new Error('无效 JSON 请求体');
        err.status = 400;
        rejectBody(err);
      }
    });
    req.on('error', rejectBody);
  });
}

function getStatusLabel(phase) {
  switch (phase) {
    case 'thinking':
      return '思考中';
    case 'running_tool':
      return '执行中';
    case 'waiting_approval':
      return '待确认';
    case 'replied':
      return '已回复';
    case 'idle':
    default:
      return '空闲';
  }
}

export function createIslandServer({
  runtimeDir = resolveRuntimeDir(),
  appDataDir = resolveAppDataDir(),
  uiDir = UI_ROOT,
  port = Number(process.env.AGY_ISLAND_PORT || 0),
  token = randomBytes(32).toString('hex'),
  tracker = null,
  bridge = null,
  tailer = null,
  settingsStore = null,
  cardRegistry = null,
  enablePolling = true,
  stopConfirmDelayMs = enablePolling ? 650 : 0,
  spawnNative = false,
  nativeExePath = DEFAULT_NATIVE_EXE,
} = {}) {
  const settings = settingsStore || new SettingsStore({ runtimeDir });
  const convTracker =
    tracker ||
    new ConversationTracker({
      getStartupSessionMode: () => settings.get().startupSessionMode,
    });
  const msgTailer = tailer || new TranscriptTailer({ appDataDir });
  const msgBridge = bridge || new AgentApiBridge({ tracker: convTracker, appDataDir });
  const cards = cardRegistry || new MicroCardRegistry();
  const capsuleRegistry = new CapsuleRegistry({ runtimeDir });
  if (typeof convTracker.setAutoFollowExcluder === 'function') {
    convTracker.setAutoFollowExcluder((convId) => capsuleRegistry.hasSatelliteForConversation(convId));
  }

  const GLOBAL_CONV_KEY = '__global__';
  const convStates = new Map();
  const satelliteTailers = new Map(); // convId -> TranscriptTailer for satellite slots
  const approvalRegexCache = new Map();
  const staticFileCache = new Map(); // path -> { mtimeMs, size, etag, buf, mime }
  let sseClients = new Set();
  let broadcastQueued = false;
  let lastStateJson = '';
  let boundPort = 0;
  let nativeChild = null;
  let nativeRestartCount = 0;
  let nativeRestartTimer = null;
  let nativeQuitRequested = false;
  let closing = false;
  let closePromise = null;

  const runtimeFile = getRuntimeFilePath(runtimeDir);

  function getOrCreateConvState(convId) {
    const key = convId || GLOBAL_CONV_KEY;
    let st = convStates.get(key);
    if (!st) {
      st = {
        phase: 'idle',
        toolName: '',
        liveFocus: '',
        liveSteps: [],
        repliedTimer: null,
        stopConfirmTimer: null,
        pendingBgTasks: new Map(),
        transcriptPath: '',
        updatedAt: Date.now(),
      };
      convStates.set(key, st);
      // Bound map growth across long-lived sessions by pruning oldest idle entries.
      if (convStates.size > 48) {
        const activeId = convTracker.activeConversationId || '';
        for (const [k, v] of convStates.entries()) {
          if (convStates.size <= 32) break;
          if (k === key || k === activeId || k === GLOBAL_CONV_KEY) continue;
          if (v.phase === 'idle' && !v.repliedTimer) {
            convStates.delete(k);
          }
        }
      }
    }
    st.updatedAt = Date.now();
    return st;
  }

  function getActiveConvState() {
    const activeId = convTracker.activeConversationId || '';
    if (activeId && convStates.has(activeId)) {
      return convStates.get(activeId);
    }
    if (!activeId && convStates.has(GLOBAL_CONV_KEY)) {
      return convStates.get(GLOBAL_CONV_KEY);
    }
    return {
      phase: 'idle',
      toolName: '',
      liveFocus: '',
      liveSteps: [],
      repliedTimer: null,
    };
  }

  function computeEffectivePhase(activeState, trackerSnap) {
    const topCard = cards.getTopCard();
    const cardTargetsPrimary =
      topCard && (!topCard.conversationId || topCard.conversationId === trackerSnap.activeConversationId);
    if (cardTargetsPrimary && (topCard.type === 'tool_approval' || topCard.type === 'host_attention')) {
      return 'waiting_approval';
    }
    const activeConv = trackerSnap.activeConversation;
    if (activeState.phase === 'idle' && activeConv?.runState === 'RUN_STATE_RUNNING') {
      return 'thinking';
    }
    return activeState.phase;
  }

  function computeEffectiveBackgroundRunning(trackerSnap) {
    const activeId = trackerSnap.activeConversationId || '';
    const byId = new Map();
    for (const item of trackerSnap.backgroundRunning || []) {
      if (item?.id && item.id !== activeId) {
        byId.set(item.id, item);
      }
    }
    const sessionById = new Map((trackerSnap.sessions || []).map((s) => [s.id, s]));
    const now = Date.now();
    for (const [convId, st] of convStates.entries()) {
      if (!convId || convId === GLOBAL_CONV_KEY || convId === activeId) continue;
      if (typeof convTracker.isKnownSubagent === 'function' && convTracker.isKnownSubagent(convId)) continue;
      if (st.phase !== 'thinking' && st.phase !== 'running_tool') continue;
      // Ignore stale non-background-task states older than 10 minutes.
      if (now - st.updatedAt > 10 * 60 * 1000) continue;
      if (st.toolName === 'background_task') {
        const bgIds = inspectPendingBackgroundTasksInFile(resolveTranscriptPathForConv(convId, st));
        if (bgIds.length === 0 && (!st.pendingBgTasks || st.pendingBgTasks.size === 0)) {
          continue;
        }
      }
      if (!byId.has(convId)) {
        const sess = sessionById.get(convId);
        byId.set(convId, {
          id: convId,
          title: sess?.title || convId.slice(0, 8),
          projectId: sess?.projectId || '',
          projectName: sess?.projectName || '',
          runState: 'RUN_STATE_RUNNING',
        });
      }
    }
    return Array.from(byId.values());
  }

  function computeCapsuleText(phase, activeState, trackerSnap, effectiveBackgroundRunning) {
    let fallbackTitle = trackerSnap.activeConversation?.title || '';
    if (!fallbackTitle) {
      const draftProj = trackerSnap.draftProjectId
        ? (trackerSnap.projects || []).find((p) => p.id === trackerSnap.draftProjectId)
        : null;
      fallbackTitle = draftProj ? `Agy Island · ${draftProj.name}` : 'Agy Island';
    }
    const bgCount = Array.isArray(effectiveBackgroundRunning) ? effectiveBackgroundRunning.length : 0;
    const prefix = bgCount > 0 ? `[+${bgCount}] ` : '';
    if (phase === 'thinking' || phase === 'running_tool') {
      if (Array.isArray(activeState.liveSteps) && activeState.liveSteps.length > 0) {
        const active = activeState.liveSteps.find((s) => s.status === 'in_progress');
        if (active) {
          const doneCount = activeState.liveSteps.filter((s) => s.status === 'done').length;
          return `${prefix}(${Math.min(doneCount + 1, activeState.liveSteps.length)}/${activeState.liveSteps.length}) ${active.title}`;
        }
      }
      if (activeState.liveFocus) return `${prefix}${activeState.liveFocus}`;
      const msgs = msgTailer.getMessages();
      let lastUserIdx = -1;
      for (let i = msgs.length - 1; i >= 0; i--) {
        if (msgs[i]?.role === 'user') {
          lastUserIdx = i;
          break;
        }
      }
      for (let i = msgs.length - 1; i > lastUserIdx; i--) {
        if (msgs[i]?.role === 'thought' && msgs[i].summary) {
          return `${prefix}${msgs[i].summary}`;
        }
      }
    }
    return `${prefix}${fallbackTitle}`;
  }

  function ensureTailerForConv(convId) {
    const cleanId = String(convId || '').trim();
    if (!cleanId) return null;
    if (cleanId === msgTailer.conversationId) return msgTailer;
    let t = satelliteTailers.get(cleanId);
    if (!t) {
      t = new TranscriptTailer({ appDataDir });
      const hint = convStates.get(cleanId)?.transcriptPath;
      if (hint) t.setPathHint(cleanId, hint);
      t.on('reset', (payload) => {
        broadcastSse('messages_reset', payload);
      });
      t.on('messages', (payload) => {
        broadcastSse('messages', payload);
      });
      t.setConversation(cleanId);
      satelliteTailers.set(cleanId, t);
    }
    return t;
  }

  function syncSatelliteTailers() {
    const tracked = capsuleRegistry.listTrackedConversationIds();
    const primaryConvId = convTracker.activeConversationId || '';
    for (const convId of tracked) {
      if (convId && convId !== primaryConvId) {
        ensureTailerForConv(convId);
      }
    }
    for (const [convId, t] of Array.from(satelliteTailers.entries())) {
      if (!tracked.has(convId) || convId === primaryConvId) {
        t.close();
        satelliteTailers.delete(convId);
      }
    }
  }

  function resolveSlotConversationId(slotId) {
    const sid = String(slotId || 'primary').trim() || 'primary';
    if (sid === 'primary') {
      return convTracker.activeConversationId || '';
    }
    const slot = capsuleRegistry.getSlot(sid);
    if (!slot || slot.isDraft) return '';
    return slot.conversationId || '';
  }

  function getMessagesForConv(convId) {
    const cleanId = String(convId || '').trim();
    if (!cleanId) return [];
    const t = ensureTailerForConv(cleanId);
    if (!t) return [];
    t.pollOnce();
    return t.getMessages();
  }

  function getMessagesForSlot(slotId) {
    return getMessagesForConv(resolveSlotConversationId(slotId));
  }

  function pollTailerForConv(convId) {
    const cleanId = String(convId || '').trim();
    if (!cleanId) return;
    if (cleanId === msgTailer.conversationId) {
      msgTailer.pollOnce();
    } else if (satelliteTailers.has(cleanId)) {
      satelliteTailers.get(cleanId).pollOnce();
    }
  }

  function buildStateSnapshot() {
    const trackerSnap = convTracker.getSnapshot();
    const activeState = getActiveConvState();
    const phase = computeEffectivePhase(activeState, trackerSnap);
    const effectiveBackgroundRunning = computeEffectiveBackgroundRunning(trackerSnap);
    const curSettings = settings.get();
    const steps = Array.isArray(activeState.liveSteps) ? activeState.liveSteps : [];
    const stepTotal = steps.length;
    const stepDone = stepTotal > 0 ? steps.filter((s) => s.status === 'done').length : 0;
    const primaryCapsuleText = computeCapsuleText(phase, activeState, trackerSnap, effectiveBackgroundRunning);
    const allCards = cards.list();
    // Keep Primary Capsule's topCard strictly isolated from conversations that already have their
    // own independent satellite capsule (so a satellite's completion never turns Primary green or hijacks it).
    const primaryTopCard =
      allCards.find((c) => !c?.conversationId || !capsuleRegistry.hasSatelliteForConversation(c.conversationId)) ||
      null;
    const primaryCapsule = {
      isDraft: Boolean(trackerSnap.isNewDraft),
      draftProjectId: trackerSnap.draftProjectId || '',
      followLatest: Boolean(trackerSnap.followLatest),
      conversationId: trackerSnap.activeConversationId || '',
      phase,
      phaseLabel: trackerSnap.isNewDraft && phase === 'idle' ? '空闲' : getStatusLabel(phase),
      toolName: activeState.toolName || '',
      liveFocus: activeState.liveFocus || '',
      liveSteps: steps,
      title: trackerSnap.activeConversation?.title || (trackerSnap.isNewDraft ? '新对话' : 'Agy Island'),
      capsuleText: primaryCapsuleText,
      stepDone,
      stepTotal,
      topCard: primaryTopCard,
    };
    capsuleRegistry.sync({
      activeConversationId: primaryCapsule.conversationId,
      backgroundRunning: effectiveBackgroundRunning,
      convStates,
      sessions: trackerSnap.sessions,
      settings: curSettings,
      silent: true,
    });
    const capsules = capsuleRegistry.buildCapsulesSnapshot({
      primaryCapsule,
      convStates,
      sessions: trackerSnap.sessions,
      projects: trackerSnap.projects,
      cards: allCards,
      settings: curSettings,
      getStatusLabel,
    });
    return {
      phase,
      phaseLabel: getStatusLabel(phase),
      toolName: activeState.toolName,
      liveFocus: activeState.liveFocus,
      liveSteps: steps,
      stepDone,
      stepTotal,
      capsuleText: primaryCapsuleText,
      capsules,
      activeConversationId: trackerSnap.activeConversationId,
      activeConversation: trackerSnap.activeConversation,
      followLatest: trackerSnap.followLatest,
      isNewDraft: Boolean(trackerSnap.isNewDraft),
      draftProjectId: trackerSnap.draftProjectId || '',
      projects: Array.isArray(trackerSnap.projects) ? trackerSnap.projects : [],
      sessions: trackerSnap.sessions,
      backgroundRunning: effectiveBackgroundRunning,
      cards: allCards,
      topCard: primaryTopCard,
      settings: curSettings,
    };
  }

  function broadcastSse(event, data) {
    if (sseClients.size === 0) return;
    const line = `event: ${event}\ndata: ${JSON.stringify(data)}\n\n`;
    for (const res of sseClients) {
      try {
        res.write(line);
      } catch {
        sseClients.delete(res);
      }
    }
  }

  function scheduleBroadcastState() {
    if (closing || sseClients.size === 0 || broadcastQueued) return;
    broadcastQueued = true;
    queueMicrotask(() => {
      broadcastQueued = false;
      if (closing || sseClients.size === 0) return;
      const json = JSON.stringify(buildStateSnapshot());
      if (json === lastStateJson) return;
      lastStateJson = json;
      const line = `event: state\ndata: ${json}\n\n`;
      for (const res of sseClients) {
        try {
          res.write(line);
        } catch {
          sseClients.delete(res);
        }
      }
    });
  }

  function broadcastState() {
    scheduleBroadcastState();
  }

  function setPhase(nextPhase, { toolName = '', convId = '' } = {}) {
    const targetKey = convId || convTracker.activeConversationId || GLOBAL_CONV_KEY;
    const st = getOrCreateConvState(targetKey);
    if (st.repliedTimer) {
      clearTimeout(st.repliedTimer);
      st.repliedTimer = null;
    }
    st.phase = nextPhase;
    st.toolName = toolName;
    if (nextPhase === 'replied') {
      st.repliedTimer = setTimeout(() => {
        if (st.phase === 'replied') {
          st.phase = 'idle';
          st.toolName = '';
          st.repliedTimer = null;
          broadcastState();
        }
      }, 8000);
      st.repliedTimer.unref?.();
    }
    broadcastState();
  }

  function syncTailerToActive() {
    const snap = convTracker.getSnapshot();
    const desiredId = snap.activeConversationId || '';
    if (desiredId !== msgTailer.conversationId) {
      msgTailer.setConversation(desiredId);
    }
    // Self-heal stale thinking/tool states once host confirms the conversation is idle.
    const activeId = snap.activeConversationId || '';
    const activeConv = snap.activeConversation;
    if (activeId && activeConv && activeConv.runState === 'RUN_STATE_IDLE') {
      const st = convStates.get(activeId);
      if (
        st &&
        (st.phase === 'thinking' || st.phase === 'running_tool') &&
        !st.stopConfirmTimer &&
        Date.now() - st.updatedAt > 4000
      ) {
        msgTailer.pollOnce();
        if (!hasPendingBgTasksForConv(activeId, st, true)) {
          st.phase = 'idle';
          st.toolName = '';
          st.liveFocus = '';
          st.liveSteps = [];
        }
      }
    }
    syncSatelliteTailers();
    broadcastState();
  }

  convTracker.onChange(() => {
    syncTailerToActive();
  });

  msgTailer.on('reset', (payload) => {
    broadcastSse('messages_reset', payload);
  });

  msgTailer.on('messages', (payload) => {
    broadcastSse('messages', payload);
  });

  cards.on('upsert', () => {
    scheduleBroadcastState();
  });

  cards.on('remove', () => {
    scheduleBroadcastState();
  });

  settings.onChange(() => {
    scheduleBroadcastState();
  });

  capsuleRegistry.on('change', () => {
    syncSatelliteTailers();
    scheduleBroadcastState();
  });

  function isValidHostHeader(req) {
    const host = String(req.headers.host || '').toLowerCase();
    return host === `127.0.0.1:${boundPort}` || host === `localhost:${boundPort}`;
  }

  function isValidOrigin(req) {
    const origin = req.headers.origin;
    if (!origin) return true;
    const lower = String(origin).toLowerCase();
    return lower === `http://127.0.0.1:${boundPort}` || lower === `http://localhost:${boundPort}`;
  }

  function extractAuthToken(req) {
    const auth = req.headers.authorization;
    if (typeof auth === 'string' && auth.startsWith('Bearer ')) {
      return auth.slice(7).trim();
    }
    const headerToken = req.headers['x-island-token'];
    if (typeof headerToken === 'string' && headerToken.trim()) {
      return headerToken.trim();
    }
    return '';
  }

  function checkAuthorized(req, res) {
    if (!isValidHostHeader(req)) {
      sendJson(res, 403, { ok: false, error: '非法 Host 请求头' });
      return false;
    }
    if (!isValidOrigin(req)) {
      sendJson(res, 403, { ok: false, error: '拒绝跨源访问' });
      return false;
    }
    const provided = extractAuthToken(req);
    if (!constantTimeEquals(provided, token)) {
      sendJson(res, 401, { ok: false, error: '未授权访问' });
      return false;
    }
    return true;
  }

  function clearStopConfirmTimer(convState) {
    if (convState?.stopConfirmTimer) {
      clearTimeout(convState.stopConfirmTimer);
      convState.stopConfirmTimer = null;
    }
  }

  function resolveTranscriptPathForConv(convId, convState) {
    if (convState?.transcriptPath) return convState.transcriptPath;
    if (convId && CONV_ID_RE.test(convId)) {
      return join(appDataDir, 'brain', convId, '.system_generated', 'logs', 'transcript.jsonl');
    }
    return '';
  }

  function hasPendingBgTasksForConv(convId, convState, isActiveConv) {
    const now = Date.now();
    if (convState?.pendingBgTasks) {
      for (const [id, ts] of convState.pendingBgTasks.entries()) {
        if (now - ts > 10 * 60 * 1000 || (isActiveConv && msgTailer.isBackgroundTaskFinished(id))) {
          convState.pendingBgTasks.delete(id);
        }
      }
    }
    if (isActiveConv) {
      if (msgTailer.hasPendingBackgroundTasks()) return true;
      return Boolean(convState?.pendingBgTasks && convState.pendingBgTasks.size > 0);
    }
    // For background (non-active) conversations, inspect the tail of their own transcript.jsonl
    // so async background commands running in parallel conversations stay tracked accurately.
    const tPath = resolveTranscriptPathForConv(convId, convState);
    if (tPath) {
      const filePending = inspectPendingBackgroundTasksInFile(tPath);
      if (filePending.length > 0) {
        for (const id of filePending) {
          convState.pendingBgTasks.set(id, now);
        }
        return true;
      }
      if (existsSync(tPath)) {
        // Transcript file exists and confirms no pending background tasks remain.
        convState.pendingBgTasks?.clear();
        return false;
      }
    }
    return Boolean(convState?.pendingBgTasks && convState.pendingBgTasks.size > 0);
  }

  async function finalizeStopTurn(convId, targetConvKey, convState, isActiveConv) {
    if (closing) return;
    if (isActiveConv) msgTailer.pollOnce();

    if (hasPendingBgTasksForConv(convId, convState, isActiveConv)) {
      if (!convState.liveFocus) {
        convState.liveFocus = '等待后台任务完成…';
      }
      setPhase('running_tool', { toolName: 'background_task', convId: targetConvKey });
      return;
    }

    const snap = convTracker.getSnapshot();
    const targetSession =
      snap.sessions?.find((s) => s.id === convId) ||
      (isActiveConv ? snap.activeConversation : null);

    convState.liveFocus = '';
    convState.liveSteps = [];
    setPhase('replied', { convId: targetConvKey });

    const stopSettings = settings.get();
    if (stopSettings.notifyOnTurnComplete) {
      const title = targetSession?.title || '回复完成';
      const msgs = isActiveConv
        ? msgTailer.getMessages()
        : (convId && satelliteTailers.has(convId) ? satelliteTailers.get(convId).getMessages() : []);
      const lastAssistant = [...msgs].reverse().find((m) => m.role === 'assistant' && m.text);
      cards.showTurnCompleteCard({
        conversationId: convId || snap.activeConversationId,
        title,
        preview: lastAssistant?.text || (isActiveConv ? '本轮回复已完成' : '后台对话回复完成'),
      });
    }
  }

  function extractAskQuestionPreview(payload) {
    const rawQuestions = payload?.toolCall?.args?.questions;
    if (Array.isArray(rawQuestions) && rawQuestions[0]?.question) {
      return String(rawQuestions[0].question).trim();
    }
    if (typeof rawQuestions === 'string') {
      try {
        const parsedQ = JSON.parse(unquoteArg(rawQuestions));
        if (Array.isArray(parsedQ) && parsedQ[0]?.question) {
          return String(parsedQ[0].question).trim();
        }
      } catch {}
    }
    return '';
  }

  function cleanupConvStateEntry(convId) {
    const existing = convStates.get(convId);
    if (!existing) return;
    if (existing.repliedTimer) {
      clearTimeout(existing.repliedTimer);
      existing.repliedTimer = null;
    }
    clearStopConfirmTimer(existing);
    convStates.delete(convId);
  }

  async function handleHookEvent(payload) {
    const eventName = String(payload?.hookEventName || '');
    const convId = String(payload?.conversationId || '');
    const transcriptPath = String(payload?.transcriptPath || '');

    if (convId && typeof convTracker.inspectConversationEligibility === 'function') {
      const meta = await convTracker.inspectConversationEligibility(convId);
      if (meta?.isSubagent) {
        cleanupConvStateEntry(convId);
        const existingSat = capsuleRegistry.findSlotByConversation(convId);
        if (existingSat && existingSat.kind === 'auto') {
          capsuleRegistry.closeSlot(existingSat.slotId);
        }

        const rootParentId = meta.rootConversationId || meta.parentConversationId || '';
        if (
          rootParentId &&
          (eventName === 'PreInvocation' || eventName === 'PreToolUse' || eventName === 'PostToolUse')
        ) {
          const parentSt = convStates.get(rootParentId);
          if (parentSt && (parentSt.phase === 'thinking' || parentSt.phase === 'running_tool')) {
            parentSt.updatedAt = Date.now();
          }
        }

        const toolName = String(payload?.toolCall?.name || '');
        if (eventName === 'PreToolUse' && toolName === 'ask_question') {
          const questionPreview = extractAskQuestionPreview(payload);
          cards.showHostAttentionCard({
            conversationId: rootParentId || convTracker.activeConversationId || '',
            title: 'AI 正在提问',
            summary: questionPreview
              ? `主窗口等待回答：${questionPreview.replace(/\s+/g, ' ').slice(0, 96)}`
              : 'Antigravity 正在主窗口等待你的回答',
            actionLabel: '前往主窗口',
          });
        } else if (eventName === 'PostToolUse' && toolName === 'ask_question') {
          cards.dismissByTypeAndConversation(
            'host_attention',
            rootParentId || convTracker.activeConversationId || ''
          );
        }
        return { ok: true, ignoredSubagent: true };
      }
      if (meta?.archived) {
        cleanupConvStateEntry(convId);
        return { ok: true, ignoredArchived: true };
      }
    }

    if (convId && transcriptPath) {
      msgTailer.setPathHint(convId, transcriptPath);
      if (satelliteTailers.has(convId)) {
        satelliteTailers.get(convId).setPathHint(convId, transcriptPath);
      }
    }
    // Only SessionStart/PreInvocation (or initial empty slot) should shift auto-follow focus;
    // background PostToolUse/Stop must not hijack the currently viewed conversation.
    if (
      convId &&
      (!convTracker.activeConversationId || eventName === 'SessionStart' || eventName === 'PreInvocation')
    ) {
      const activeSt = getActiveConvState();
      const currentIsRunning = activeSt.phase === 'thinking' || activeSt.phase === 'running_tool';
      await convTracker.observeHookConversation(convId, { eventName, currentIsRunning });
    }

    const isActiveConv = !convId || !convTracker.activeConversationId || convId === convTracker.activeConversationId;
    const targetConvKey = convId || convTracker.activeConversationId || GLOBAL_CONV_KEY;
    const convState = getOrCreateConvState(targetConvKey);
    if (transcriptPath) convState.transcriptPath = transcriptPath;

    if (eventName === 'SessionStart') {
      clearStopConfirmTimer(convState);
      convState.pendingBgTasks?.clear();
      convState.liveFocus = '';
      convState.liveSteps = [];
      setPhase('idle', { convId: targetConvKey });
    } else if (eventName === 'PreInvocation') {
      clearStopConfirmTimer(convState);
      pollTailerForConv(convId || convTracker.activeConversationId);
      hasPendingBgTasksForConv(convId, convState, isActiveConv);
      setPhase('thinking', { convId: targetConvKey });
    } else if (eventName === 'PreToolUse') {
      clearStopConfirmTimer(convState);
      const toolName = String(payload?.toolCall?.name || 'tool');

      if (toolName === 'update_focus') {
        const nextFocus = unquoteArg(payload?.toolCall?.args?.focus || '').slice(0, 160);
        if (nextFocus) convState.liveFocus = nextFocus;
      } else if (toolName === 'update_steps') {
        const nextSteps = parseStepsArg(payload?.toolCall?.args?.steps);
        if (nextSteps.length > 0) convState.liveSteps = nextSteps;
      }

      pollTailerForConv(convId || convTracker.activeConversationId);
      setPhase('running_tool', { toolName, convId: targetConvKey });

      // Always surface explicit AI questions independently of command-gate approvalMode.
      if (toolName === 'ask_question') {
        const questionPreview = extractAskQuestionPreview(payload);
        cards.showHostAttentionCard({
          conversationId: convId,
          title: 'AI 正在提问',
          summary: questionPreview
            ? `主窗口等待回答：${questionPreview.replace(/\s+/g, ' ').slice(0, 96)}`
            : 'Antigravity 正在主窗口等待你的回答',
          actionLabel: '前往主窗口',
        });
      }
    } else if (eventName === 'PostToolUse') {
      clearStopConfirmTimer(convState);
      cards.dismissByTypeAndConversation('host_attention', convId);
      const lifecycle = extractBackgroundTaskLifecycle(
        {
          content: typeof payload?.toolResult === 'string' ? payload.toolResult : '',
          output: typeof payload?.output === 'string' ? payload.output : '',
          result: typeof payload?.result === 'string' ? payload.result : '',
          toolResult: payload?.toolResult && typeof payload.toolResult === 'object' ? payload.toolResult : null,
        },
        { fromHook: true }
      );
      const now = Date.now();
      for (const id of lifecycle.started) {
        convState.pendingBgTasks.set(id, now);
      }
      for (const id of lifecycle.finished) {
        convState.pendingBgTasks.delete(id);
      }
      setPhase('thinking', { convId: targetConvKey });
      pollTailerForConv(convId || convTracker.activeConversationId);
    } else if (eventName === 'Stop') {
      cards.dismissByTypeAndConversation('host_attention', convId);
      clearStopConfirmTimer(convState);

      if (stopConfirmDelayMs <= 0) {
        await finalizeStopTurn(convId, targetConvKey, convState, isActiveConv);
      } else {
        // Immediate check: if background task is already known to be running, keep running_tool without waiting.
        pollTailerForConv(convId || convTracker.activeConversationId);
        if (hasPendingBgTasksForConv(convId, convState, isActiveConv)) {
          if (!convState.liveFocus) convState.liveFocus = '等待后台任务完成…';
          setPhase('running_tool', { toolName: 'background_task', convId: targetConvKey });
        } else {
          convState.stopConfirmTimer = setTimeout(() => {
            convState.stopConfirmTimer = null;
            finalizeStopTurn(convId, targetConvKey, convState, isActiveConv).catch(() => {});
          }, stopConfirmDelayMs);
          convState.stopConfirmTimer.unref?.();
        }
      }
    }
    return { ok: true };
  }

  async function handlePreToolGate(payload) {
    const curSettings = settings.get();
    if (curSettings.approvalMode !== 'custom_rules') {
      return { decision: 'passthrough' };
    }
    const toolName = String(payload?.toolCall?.name || '');
    const cmd = String(payload?.toolCall?.args?.CommandLine || '');
    if (toolName !== 'run_command' || !cmd) {
      return { decision: 'passthrough' };
    }

    const matched = curSettings.approvalRules.some((pattern) => {
      const re = compileSafeRegex(pattern, approvalRegexCache);
      return re ? re.test(cmd) : false;
    });
    if (!matched) {
      return { decision: 'passthrough' };
    }

    const rawConvId = String(payload?.conversationId || '').trim();
    let convId = rawConvId || convTracker.activeConversationId || '';
    if (rawConvId && typeof convTracker.inspectConversationEligibility === 'function') {
      const meta = await convTracker.inspectConversationEligibility(rawConvId);
      if (meta?.isSubagent) {
        convId = meta.rootConversationId || meta.parentConversationId || convTracker.activeConversationId || '';
      }
    }
    return cards.createApprovalRequest({
      conversationId: convId,
      command: cmd,
      toolName,
      timeoutMs: 110000,
    });
  }

  const httpServer = createServer(async (req, res) => {
    const url = new URL(req.url || '/', `http://127.0.0.1:${boundPort || 80}`);
    const pathname = url.pathname;

    try {
      if (req.method === 'GET' && pathname === '/api/health') {
        if (!isValidHostHeader(req)) {
          sendJson(res, 403, { ok: false, error: '非法 Host 请求头' });
          return;
        }
        sendJson(res, 200, {
          ok: true,
          port: boundPort,
          pid: process.pid,
          nativePid: nativeChild?.pid || null,
          activeConversationId: convTracker.activeConversationId || '',
        });
        return;
      }

      if (
        req.method === 'GET' &&
        (pathname === '/' ||
          pathname === '/styles.css' ||
          pathname === '/app.js' ||
          pathname === '/markdown.js' ||
          pathname === '/slash-commands.js' ||
          pathname === '/shortcuts.js')
      ) {
        if (!isValidHostHeader(req)) {
          res.writeHead(403);
          res.end('Forbidden');
          return;
        }
        const rel = pathname === '/' ? 'index.html' : pathname.slice(1);
        const target = resolve(uiDir, rel);
        if (!target.startsWith(resolve(uiDir)) || !existsSync(target)) {
          res.writeHead(404);
          res.end('Not found');
          return;
        }
        const st = statSync(target);
        let cached = staticFileCache.get(target);
        if (!cached || cached.mtimeMs !== st.mtimeMs || cached.size !== st.size) {
          const buf = readFileSync(target);
          const mime = STATIC_MIME.get(extname(target).toLowerCase()) || 'application/octet-stream';
          const etag = `"${st.size.toString(16)}-${Math.floor(st.mtimeMs).toString(16)}"`;
          cached = { mtimeMs: st.mtimeMs, size: st.size, etag, buf, mime };
          staticFileCache.set(target, cached);
        }
        const commonHeaders = {
          'Content-Type': cached.mime,
          ETag: cached.etag,
          'Cache-Control': 'no-cache',
          'X-Content-Type-Options': 'nosniff',
          'Content-Security-Policy': "default-src 'self'; img-src 'self' blob: data:; style-src 'self' 'unsafe-inline'; script-src 'self'; connect-src 'self';",
        };
        if (req.headers['if-none-match'] === cached.etag) {
          res.writeHead(304, commonHeaders);
          res.end();
          return;
        }
        res.writeHead(200, {
          ...commonHeaders,
          'Content-Length': cached.buf.length,
        });
        res.end(cached.buf);
        return;
      }

      if (!checkAuthorized(req, res, url)) return;

      const attMatch = pathname.match(/^\/api\/attachments\/([^/]+)\/([^/]+)\/([^/]+)$/);
      if (req.method === 'GET' && attMatch) {
        let convId = '';
        let bucket = '';
        let fileName = '';
        try {
          convId = decodeURIComponent(attMatch[1]);
          bucket = decodeURIComponent(attMatch[2]);
          fileName = decodeURIComponent(attMatch[3]);
        } catch {
          sendJson(res, 400, { ok: false, error: '非法附件路径编码' });
          return;
        }

        if (
          !CONV_ID_RE.test(convId) ||
          !SAFE_ATTACHMENT_BUCKETS.has(bucket) ||
          !SAFE_ATTACHMENT_NAME_RE.test(fileName) ||
          fileName.includes('..')
        ) {
          sendJson(res, 400, { ok: false, error: '非法附件请求参数' });
          return;
        }

        const bucketDir = resolve(appDataDir, 'brain', convId, bucket);
        if (!existsSync(bucketDir)) {
          sendJson(res, 404, { ok: false, error: '附件目录不存在' });
          return;
        }

        const realBucket = realpathSync(bucketDir);
        const target = resolve(realBucket, fileName);
        if (!existsSync(target)) {
          sendJson(res, 404, { ok: false, error: '附件文件不存在' });
          return;
        }

        const realTarget = realpathSync(target);
        const fileStat = statSync(realTarget);
        if (!isPathInside(realTarget, realBucket) || !fileStat.isFile()) {
          sendJson(res, 403, { ok: false, error: 'Forbidden' });
          return;
        }

        const mime = ATTACHMENT_IMAGE_MIME.get(extname(fileName).toLowerCase()) || 'application/octet-stream';
        res.writeHead(200, {
          'Content-Type': mime,
          'Content-Length': fileStat.size,
          'Cache-Control': 'private, max-age=3600',
          'X-Content-Type-Options': 'nosniff',
        });
        try {
          await pipeline(createReadStream(realTarget), res);
        } catch {
          // Client aborted connection mid-stream.
        }
        return;
      }

      if (req.method === 'GET' && pathname === '/events') {
        const reqSlotId = String(url.searchParams.get('slot') || 'primary').trim() || 'primary';
        res.writeHead(200, {
          'Content-Type': 'text/event-stream; charset=utf-8',
          'Cache-Control': 'no-store',
          Connection: 'keep-alive',
        });
        res.write(': connected\n\n');
        sseClients.add(res);
        const initStateJson = JSON.stringify(buildStateSnapshot());
        lastStateJson = initStateJson;
        res.write(`event: state\ndata: ${initStateJson}\n\n`);
        const slotConvId = resolveSlotConversationId(reqSlotId);
        res.write(
          `event: messages_reset\ndata: ${JSON.stringify({
            conversationId: slotConvId,
            messages: getMessagesForConv(slotConvId),
          })}\n\n`
        );

        const keepAlive = setInterval(() => {
          try {
            res.write(': ping\n\n');
          } catch {
            clearInterval(keepAlive);
            sseClients.delete(res);
          }
        }, 20000);
        keepAlive.unref?.();

        req.on('close', () => {
          clearInterval(keepAlive);
          sseClients.delete(res);
        });
        return;
      }

      if (req.method === 'GET' && pathname === '/api/state') {
        const reqSlotId = String(url.searchParams.get('slot') || 'primary').trim() || 'primary';
        sendJson(res, 200, {
          ok: true,
          ...buildStateSnapshot(),
          messages: getMessagesForSlot(reqSlotId),
        });
        return;
      }

      if (req.method === 'GET' && pathname === '/api/settings') {
        sendJson(res, 200, { ok: true, settings: settings.get() });
        return;
      }

      if (req.method === 'PATCH' && pathname === '/api/settings') {
        const body = await readJsonBody(req);
        const updated = settings.update(body);
        sendJson(res, 200, { ok: true, settings: updated });
        return;
      }

      if (req.method === 'GET' && pathname === '/api/wallpaper') {
        const found = findExistingWallpaperFile(runtimeDir);
        if (!found) {
          sendJson(res, 404, { ok: false, error: '尚未设置自定义壁纸' });
          return;
        }
        const wpStat = statSync(found.path);
        res.writeHead(200, {
          'Content-Type': found.mime,
          'Content-Length': wpStat.size,
          'Cache-Control': 'no-store',
          'X-Content-Type-Options': 'nosniff',
        });
        try {
          await pipeline(createReadStream(found.path), res);
        } catch {
          // Client aborted connection mid-stream.
        }
        return;
      }

      if (req.method === 'POST' && pathname === '/api/wallpaper') {
        const body = await readJsonBody(req);
        const rawB64 = String(body?.dataBase64 || '').trim();
        if (!rawB64) {
          sendJson(res, 400, { ok: false, error: '缺少壁纸图片数据' });
          return;
        }
        const cleaned = rawB64.replace(/^data:image\/[a-z0-9.+-]+;base64,/i, '');
        const buf = Buffer.from(cleaned, 'base64');
        if (!buf.length || buf.length > MAX_WALLPAPER_BYTES) {
          sendJson(res, 400, { ok: false, error: '壁纸文件过大（最大支持 8 MB）或内容为空' });
          return;
        }
        const detected = detectImageTypeFromBuffer(buf);
        if (!detected) {
          sendJson(res, 400, { ok: false, error: '仅支持 PNG / JPG / WebP / GIF 格式图片' });
          return;
        }
        mkdirSync(runtimeDir, { recursive: true });
        const targetPath = join(runtimeDir, `wallpaper${detected.ext}`);
        const tmpPath = `${targetPath}.tmp.${process.pid}.${Date.now()}`;
        try {
          writeFileSync(tmpPath, buf);
          renameSync(tmpPath, targetPath);
        } catch (err) {
          try { rmSync(tmpPath, { force: true }); } catch {}
          throw err;
        }
        removeExistingWallpapers(runtimeDir, targetPath);
        const nextVer = (settings.get().wallpaperVersion || 0) + 1;
        const updated = settings.update({
          wallpaperEnabled: true,
          wallpaperVersion: nextVer,
        });
        sendJson(res, 200, { ok: true, mimeType: detected.mime, size: buf.length, settings: updated });
        return;
      }

      if (req.method === 'DELETE' && pathname === '/api/wallpaper') {
        removeExistingWallpapers(runtimeDir);
        const nextVer = (settings.get().wallpaperVersion || 0) + 1;
        const updated = settings.update({
          wallpaperEnabled: false,
          wallpaperVersion: nextVer,
        });
        sendJson(res, 200, { ok: true, settings: updated });
        return;
      }

      if (req.method === 'POST' && pathname === '/api/messages') {
        const body = await readJsonBody(req);
        const slotId = String(body?.slotId || 'primary').trim() || 'primary';
        const isSatellite = slotId !== 'primary';
        const slotObj = isSatellite ? capsuleRegistry.getSlot(slotId) : null;
        if (isSatellite && !slotObj) {
          sendJson(res, 404, { ok: false, error: '目标子岛不存在或已关闭' });
          return;
        }
        let targetConvId = String(
          body?.conversationId ||
          (isSatellite ? (slotObj?.isDraft ? '' : slotObj?.conversationId || '') : convTracker.activeConversationId) ||
          ''
        ).trim();
        let createdConv = null;
        if (!targetConvId) {
          const rawProjectId =
            typeof body?.projectId === 'string'
              ? body.projectId.trim()
              : isSatellite
                ? slotObj?.draftProjectId || ''
                : convTracker.draftProjectId || '';
          const cleanProjectId = rawProjectId === 'outside-of-project' ? '' : rawProjectId;
          createdConv = await convTracker.createConversation({
            title: String(body?.title || '').trim(),
            model: body?.model || 'flash',
            tags: ['agy-island'],
            projectId: cleanProjectId,
            prompt: [],
            keepActive: isSatellite,
          });
          targetConvId = String(createdConv?.id || '').trim();
          if (isSatellite && targetConvId) {
            capsuleRegistry.bindSlotConversation(slotId, targetConvId);
          }
          syncTailerToActive();
        }
        const result = await msgBridge.sendComposerPayload({
          ...body,
          conversationId: targetConvId,
        });
        pollTailerForConv(result?.conversationId || targetConvId);
        setPhase('thinking', { convId: result?.conversationId || targetConvId });
        sendJson(res, 200, {
          ...result,
          slotId,
          createdConversation: createdConv,
        });
        return;
      }

      if (req.method === 'POST' && pathname === '/api/sessions/select') {
        const body = await readJsonBody(req);
        const slotId = String(body?.slotId || 'primary').trim() || 'primary';
        if (slotId !== 'primary') {
          const slot = capsuleRegistry.getSlot(slotId);
          if (!slot) {
            sendJson(res, 404, { ok: false, error: '目标子岛不存在' });
            return;
          }
          if (body?.setDraftProject) {
            capsuleRegistry.updateDraftProject(slotId, body.projectId || '');
          } else if (body?.newDraft) {
            capsuleRegistry.resetSlotToDraft(slotId, typeof body.projectId === 'string' ? body.projectId : '');
          } else if (body?.conversationId && CONV_ID_RE.test(String(body.conversationId))) {
            capsuleRegistry.bindSlotConversation(slotId, String(body.conversationId));
          }
          syncSatelliteTailers();
          const updatedSlot = capsuleRegistry.getSlot(slotId);
          const nextConvId = updatedSlot && !updatedSlot.isDraft ? updatedSlot.conversationId : '';
          broadcastState();
          sendJson(res, 200, {
            ok: true,
            slotId,
            activeConversationId: nextConvId,
            isNewDraft: Boolean(updatedSlot?.isDraft),
            draftProjectId: updatedSlot?.draftProjectId || '',
            messages: getMessagesForConv(nextConvId),
          });
          return;
        }

        let snap;
        if (body?.setDraftProject) {
          snap = convTracker.setDraftProject(body.projectId || '');
        } else {
          snap = await convTracker.selectConversation(body.conversationId, {
            followLatest: Boolean(body.followLatest),
            newDraft: Boolean(body.newDraft),
            projectId: typeof body.projectId === 'string' ? body.projectId : undefined,
          });
        }
        syncTailerToActive();
        sendJson(res, 200, {
          ok: true,
          slotId: 'primary',
          ...snap,
          messages: msgTailer.getMessages(),
        });
        return;
      }

      if (req.method === 'POST' && pathname === '/api/sessions/new') {
        const body = await readJsonBody(req);
        const promptText = String(body.text || '').trim();
        const rawProjectId = Object.hasOwn(body, 'projectId')
          ? String(body.projectId || '').trim()
          : convTracker.draftProjectId || convTracker.getSnapshot().activeConversation?.projectId || '';
        const cleanProjectId = rawProjectId === 'outside-of-project' ? '' : rawProjectId;
        const created = await convTracker.createConversation({
          title: String(body.title || '').trim(),
          model: body.model || 'flash',
          tags: ['agy-island'],
          projectId: cleanProjectId,
          prompt: promptText ? [{ text: promptText }] : [],
        });
        syncTailerToActive();
        sendJson(res, 200, {
          ok: true,
          conversation: created,
          ...convTracker.getSnapshot(),
        });
        return;
      }

      if (req.method === 'POST' && pathname === '/api/capsules/new-draft') {
        const body = await readJsonBody(req);
        if (!settings.get().multiCapsuleEnabled) {
          settings.update({ multiCapsuleEnabled: true });
        }
        const projectId = typeof body?.projectId === 'string' ? body.projectId.trim() : '';
        const result = capsuleRegistry.createDraftCapsule({ projectId });
        if (!result.ok) {
          sendJson(res, 400, result);
          return;
        }
        broadcastState();
        if (body?.openPanel !== false) {
          broadcastSse('native_command', { command: 'open_slot', slotId: result.slot.slotId });
        }
        sendJson(res, 200, {
          ok: true,
          slotId: result.slot.slotId,
          activeConversationId: '',
          messages: [],
        });
        return;
      }

      if (req.method === 'POST' && pathname === '/api/capsules/pin') {
        const body = await readJsonBody(req);
        if (!settings.get().multiCapsuleEnabled) {
          settings.update({ multiCapsuleEnabled: true });
        }
        let result;
        if (body?.slotId) {
          result = capsuleRegistry.pinSlot(String(body.slotId));
          if (!result.ok) {
            sendJson(res, 404, result);
            return;
          }
        } else {
          const targetId = String(body?.conversationId || convTracker.activeConversationId || '').trim();
          result = capsuleRegistry.pinConversation(targetId);
        }
        sendJson(res, 200, { ok: true, slotId: result.slot.slotId, upgraded: Boolean(result.upgraded) });
        return;
      }

      if (req.method === 'POST' && pathname === '/api/capsules/unpin') {
        const body = await readJsonBody(req);
        const result = capsuleRegistry.unpinSlot(String(body?.slotId || ''), { settings: settings.get() });
        if (!result.ok) {
          sendJson(res, 404, result);
          return;
        }
        sendJson(res, 200, { ok: true });
        return;
      }

      if (req.method === 'POST' && pathname === '/api/capsules/activate') {
        const body = await readJsonBody(req);
        const slotId = String(body?.slotId || 'primary');
        if (slotId !== 'primary') {
          const snapBefore = convTracker.getSnapshot();
          capsuleRegistry.markSlotActivated(slotId, { convStates, sessions: snapBefore.sessions });
        }
        syncSatelliteTailers();
        broadcastState();
        sendJson(res, 200, {
          ok: true,
          slotId,
          activeConversationId: resolveSlotConversationId(slotId),
        });
        return;
      }

      if (req.method === 'POST' && pathname === '/api/capsules/panel-collapsed') {
        const body = await readJsonBody(req);
        const slotId = typeof body?.slotId === 'string' ? body.slotId.trim() : '';
        const slotIds = Array.isArray(body?.slotIds)
          ? body.slotIds.map((x) => String(x || '').trim()).filter(Boolean)
          : null;
        capsuleRegistry.onPanelCollapsed({ settings: settings.get(), slotId, slotIds });
        sendJson(res, 200, { ok: true });
        return;
      }

      const capsuleDockMatch = pathname.match(/^\/api\/capsules\/([^/]+)\/dock$/);
      if (req.method === 'PATCH' && capsuleDockMatch) {
        let slotId = '';
        try {
          slotId = decodeURIComponent(capsuleDockMatch[1]);
        } catch {
          sendJson(res, 400, { ok: false, error: '非法槽位参数编码' });
          return;
        }
        const body = await readJsonBody(req);
        const result = capsuleRegistry.updateSlotDock(slotId, body || {});
        if (!result.ok) {
          sendJson(res, 404, result);
          return;
        }
        sendJson(res, 200, { ok: true });
        return;
      }

      const capsuleDeleteMatch = pathname.match(/^\/api\/capsules\/([^/]+)$/);
      if (req.method === 'DELETE' && capsuleDeleteMatch) {
        let slotId = '';
        try {
          slotId = decodeURIComponent(capsuleDeleteMatch[1]);
        } catch {
          sendJson(res, 400, { ok: false, error: '非法槽位参数编码' });
          return;
        }
        const result = capsuleRegistry.closeSlot(slotId);
        if (!result.ok) {
          sendJson(res, 400, result);
          return;
        }
        syncSatelliteTailers();
        sendJson(res, 200, result);
        return;
      }

      const cardActionMatch = pathname.match(/^\/api\/cards\/([^/]+)\/action$/);
      if (req.method === 'POST' && cardActionMatch) {
        let cardId = '';
        try {
          cardId = decodeURIComponent(cardActionMatch[1]);
        } catch {
          sendJson(res, 400, { ok: false, error: '非法卡片参数编码' });
          return;
        }
        const body = await readJsonBody(req);
        const actionId = String(body.actionId || '');
        const outcome = cards.resolveCardAction(cardId, actionId);
        if (!outcome.ok) {
          sendJson(res, 404, outcome);
          return;
        }
        if (actionId === 'focus_host') {
          broadcastSse('native_command', { command: 'focus_host' });
        } else if (actionId === 'open_panel') {
          const cardConvId = outcome.card?.conversationId || '';
          const owningSat = cardConvId ? capsuleRegistry.findSlotByConversation(cardConvId) : null;
          if (owningSat) {
            broadcastSse('native_command', { command: 'open_slot', slotId: owningSat.slotId });
          } else {
            if (cardConvId) {
              await convTracker.selectConversation(cardConvId).catch(() => {});
            }
            broadcastSse('native_command', { command: 'open_panel' });
          }
        }
        sendJson(res, 200, { ok: true, actionId });
        return;
      }

      if (req.method === 'POST' && pathname === '/api/native/quit') {
        nativeQuitRequested = true;
        if (nativeRestartTimer) {
          clearTimeout(nativeRestartTimer);
          nativeRestartTimer = null;
        }
        sendJson(res, 200, { ok: true });
        return;
      }

      if (req.method === 'POST' && pathname === '/api/native/action') {
        const body = await readJsonBody(req);
        const command = String(body.command || '');
        if (!ALLOWED_NATIVE_COMMANDS.has(command)) {
          sendJson(res, 400, { ok: false, error: '不支持的原生指令' });
          return;
        }
        const safePayload = { command };
        if (command === 'open_slot' && typeof body.slotId === 'string') {
          safePayload.slotId = body.slotId.trim() || 'primary';
        }
        broadcastSse('native_command', safePayload);
        sendJson(res, 200, { ok: true });
        return;
      }

      if (req.method === 'POST' && pathname === '/api/hooks/event') {
        const body = await readJsonBody(req);
        const result = await handleHookEvent(body);
        sendJson(res, 200, result);
        return;
      }

      if (req.method === 'POST' && pathname === '/api/hooks/pre-tool-gate') {
        const body = await readJsonBody(req);
        const result = await handlePreToolGate(body);
        sendJson(res, 200, result);
        return;
      }

      sendJson(res, 404, { ok: false, error: '接口不存在' });
    } catch (err) {
      sendJson(res, err?.status || 500, {
        ok: false,
        error: err?.message || '服务内部错误',
      });
    }
  });

  function writeRuntimeFile() {
    writeJsonAtomic(runtimeFile, {
      pid: process.pid,
      nativePid: nativeChild?.pid || null,
      port: boundPort,
      token,
      updatedAt: new Date().toISOString(),
    });
  }

  function clearRuntimeFileIfOwned() {
    const existing = readJsonSafe(runtimeFile, null);
    if (existing && existing.pid === process.pid) {
      try {
        rmSync(runtimeFile, { force: true });
      } catch {}
    }
  }

  function launchNativeShell() {
    if (closing || !spawnNative || process.env.AGY_ISLAND_NO_NATIVE === '1') return;
    if (process.platform !== 'win32' || !existsSync(nativeExePath)) return;

    const child = spawn(nativeExePath, [], {
      cwd: dirname(nativeExePath),
      windowsHide: false,
      stdio: 'ignore',
      env: {
        ...process.env,
        AGY_ISLAND_PORT: String(boundPort),
        AGY_ISLAND_TOKEN: token,
        AGY_ISLAND_PARENT_PID: String(process.pid),
        AGY_ISLAND_RUNTIME_DIR: runtimeDir,
      },
    });
    nativeChild = child;
    writeRuntimeFile();

    child.on('exit', () => {
      if (nativeChild === child) nativeChild = null;
      writeRuntimeFile();
      if (!closing && !nativeQuitRequested && nativeRestartCount < 5) {
        nativeRestartCount += 1;
        nativeRestartTimer = setTimeout(launchNativeShell, Math.min(5000, nativeRestartCount * 1000));
        nativeRestartTimer.unref?.();
      }
    });
    child.on('error', () => {
      if (nativeChild === child) nativeChild = null;
    });
  }

  return {
    get port() {
      return boundPort;
    },
    get token() {
      return token;
    },
    get previewUrl() {
      return `http://127.0.0.1:${boundPort}/?previewToken=${encodeURIComponent(token)}`;
    },
    async start() {
      await new Promise((resolveStart, rejectStart) => {
        httpServer.once('error', rejectStart);
        httpServer.listen(port, '127.0.0.1', () => {
          httpServer.off('error', rejectStart);
          boundPort = httpServer.address().port;
          resolveStart();
        });
      });

      writeRuntimeFile();
      if (convTracker.isConfigured) {
        await convTracker.refresh().catch(() => {});
        const pinnedIds = capsuleRegistry.listPinnedConversationIds();
        if (pinnedIds.length > 0) {
          const snapIds = new Set((convTracker.getSnapshot().sessions || []).map((s) => s.id));
          const invalidIds = new Set();
          for (const cid of pinnedIds) {
            if (snapIds.has(cid)) continue;
            try {
              const conv = await convTracker.getConversation(cid);
              if (!ConversationTracker.isEligibleTopLevel(conv)) {
                invalidIds.add(cid);
              }
            } catch {
              invalidIds.add(cid);
            }
          }
          if (invalidIds.size > 0) {
            capsuleRegistry.pruneMissingPinned(invalidIds);
          }
        }
        if (enablePolling) convTracker.startPolling(3000);
      }
      syncTailerToActive();
      launchNativeShell();
      return { port: boundPort, token };
    },
    close() {
      if (closePromise) return closePromise;
      closing = true;
      closePromise = (async () => {
        if (nativeRestartTimer) {
          clearTimeout(nativeRestartTimer);
          nativeRestartTimer = null;
        }
        for (const st of convStates.values()) {
          if (st.repliedTimer) {
            clearTimeout(st.repliedTimer);
            st.repliedTimer = null;
          }
          if (st.stopConfirmTimer) {
            clearTimeout(st.stopConfirmTimer);
            st.stopConfirmTimer = null;
          }
        }
        convStates.clear();
        convTracker.stopPolling();
        msgTailer.close();
        for (const t of satelliteTailers.values()) {
          t.close();
        }
        satelliteTailers.clear();
        cards.close();
        capsuleRegistry.close();
        for (const res of sseClients) {
          try {
            res.end();
          } catch {}
        }
        sseClients.clear();

        if (nativeChild && !nativeChild.killed) {
          try {
            nativeChild.kill();
          } catch {}
        }
        clearRuntimeFileIfOwned();
        httpServer.closeAllConnections?.();
        await new Promise((resolveClose) => httpServer.close(() => resolveClose()));
      })();
      return closePromise;
    },
  };
}

const isMain = process.argv[1] && resolve(process.argv[1]).toLowerCase() === __filename.toLowerCase();
if (isMain) {
  const srv = createIslandServer({
    spawnNative: process.env.AGY_ISLAND_NO_NATIVE !== '1',
    enablePolling: true,
  });

  const shutdown = async () => {
    await srv.close();
    process.exit(0);
  };
  process.on('SIGINT', shutdown);
  process.on('SIGTERM', shutdown);

  const info = await srv.start();
  console.log(`[agy-island] listening on http://127.0.0.1:${info.port}`);
  if (process.argv.includes('--print-preview-url')) {
    console.log(`[agy-island] preview: ${srv.previewUrl}`);
  }

  // Watch core server/tailer modules so in-place deploy triggers clean host restart automatically.
  const watchTargets = [
    __filename,
    join(__dirname, 'runtime-paths.mjs'),
    join(__dirname, 'capsule-registry.mjs'),
    join(__dirname, 'transcript-tailer.mjs'),
    join(__dirname, 'conversation-tracker.mjs'),
    join(__dirname, 'agentapi-bridge.mjs'),
    join(__dirname, 'settings-store.mjs'),
    join(__dirname, 'card-registry.mjs'),
  ];
  let reloadTimer = null;
  for (const target of watchTargets) {
    if (existsSync(target)) {
      watchFile(target, { interval: 1500 }, () => {
        if (reloadTimer) clearTimeout(reloadTimer);
        // Debounce burst file overwrites during in-place deployment before exiting.
        reloadTimer = setTimeout(async () => {
          for (const t of watchTargets) {
            try { unwatchFile(t); } catch {}
          }
          await srv.close();
          process.exit(0);
        }, 600);
        reloadTimer.unref?.();
      });
    }
  }
}
