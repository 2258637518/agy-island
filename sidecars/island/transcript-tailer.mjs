import { EventEmitter } from 'node:events';
import { closeSync, existsSync, openSync, readFileSync, readSync, statSync, watch } from 'node:fs';
import { dirname, join } from 'node:path';
import { CONV_ID_RE, resolveAppDataDir } from './runtime-paths.mjs';

export function unquoteArg(val) {
  if (typeof val !== 'string') return val == null ? '' : String(val);
  const s = val.trim();
  if (s.length >= 2 && s.startsWith('"') && s.endsWith('"')) {
    try {
      return String(JSON.parse(s));
    } catch {
      return s.slice(1, -1);
    }
  }
  return s;
}

const ISLAND_ATTACHMENT_BLOCK_RE = /(?:^|\n)用户粘贴了本地图片附件，请使用 read_file 查看以下图片后回答：\n((?:-\s+[^\n]+(?:\n|$))+)/g;
const HOST_UPLOADED_BLOCK_RE = /The user has uploaded \d+ image\(s\):\s*\n((?:-\s+[^\n]+(?:\n|$))+)/gi;
const SAFE_ATTACHMENT_PATH_RE = /(?:^|\/)brain\/([a-zA-Z0-9-]{8,128})\/(island_attachments|\.user_uploaded)\/([A-Za-z0-9._-]+\.(?:png|jpe?g|webp|gif))$/i;

function parseSafeImageAttachment(rawPath) {
  if (typeof rawPath !== 'string') return null;
  const cleaned = rawPath.trim().replace(/^["'`]+|["'`]+$/g, '').replace(/\\/g, '/');
  const match = cleaned.match(SAFE_ATTACHMENT_PATH_RE);
  if (!match) return null;
  const [, convId, bucket, fileName] = match;
  if (!CONV_ID_RE.test(convId) || fileName.includes('..')) return null;
  return {
    kind: 'image',
    name: fileName,
    url: `/api/attachments/${encodeURIComponent(convId)}/${encodeURIComponent(bucket)}/${encodeURIComponent(fileName)}`,
    dedupeKey: `${convId}/${bucket}/${fileName}`.toLowerCase(),
  };
}

/**
 * Strip internal system wrappers so user bubbles match what the user actually typed.
 */
export function cleanUserInputContent(rawContent) {
  if (typeof rawContent !== 'string') return '';
  const reqMatch = rawContent.match(/<USER_REQUEST>\s*([\s\S]*?)\s*<\/USER_REQUEST>/i);
  if (reqMatch) {
    return reqMatch[1].trim();
  }
  return rawContent
    .replace(/<ADDITIONAL_METADATA>[\s\S]*?<\/ADDITIONAL_METADATA>/gi, '')
    .replace(/<USER_SETTINGS_CHANGE>[\s\S]*?<\/USER_SETTINGS_CHANGE>/gi, '')
    .trim();
}

export function extractUserMessageAndAttachments(rawContent, media = []) {
  const seen = new Set();
  const collected = [];

  const pushAttachment = (att) => {
    if (!att || seen.has(att.dedupeKey)) return;
    seen.add(att.dedupeKey);
    collected.push({ kind: att.kind, name: att.name, url: att.url });
  };

  let text = cleanUserInputContent(rawContent).replace(/\r\n/g, '\n');
  text = text.replace(ISLAND_ATTACHMENT_BLOCK_RE, (fullMatch, listBlock) => {
    const rawLines = listBlock.split('\n').filter((l) => l.trim().length > 0);
    const unmatched = [];
    for (const line of rawLines) {
      const m = line.match(/^-\s+(.+)$/);
      const att = m ? parseSafeImageAttachment(m[1]) : null;
      if (att) {
        pushAttachment(att);
      } else {
        unmatched.push(line);
      }
    }
    if (unmatched.length === 0) {
      return '\n';
    }
    const prefix = fullMatch.startsWith('\n') ? '\n' : '';
    return `${prefix}用户粘贴了本地图片附件，请使用 read_file 查看以下图片后回答：\n${unmatched.join('\n')}\n`;
  });

  text = text.replace(/\n{3,}/g, '\n\n').trim();

  if (Array.isArray(media)) {
    for (const item of media) {
      if (!item || typeof item !== 'object') continue;
      const mime = item.mime_type ? String(item.mime_type).toLowerCase() : '';
      if (mime && !mime.startsWith('image/')) continue;
      const att = parseSafeImageAttachment(item.uri || '');
      if (att) pushAttachment(att);
    }
  }

  if (typeof rawContent === 'string' && rawContent) {
    const normalizedRaw = rawContent.replace(/\r\n/g, '\n');
    let hostMatch;
    HOST_UPLOADED_BLOCK_RE.lastIndex = 0;
    while ((hostMatch = HOST_UPLOADED_BLOCK_RE.exec(normalizedRaw)) !== null) {
      const rawLines = hostMatch[1].split('\n').filter((l) => l.trim().length > 0);
      for (const line of rawLines) {
        const m = line.match(/^-\s+(.+)$/);
        const att = m ? parseSafeImageAttachment(m[1]) : null;
        if (att) pushAttachment(att);
      }
    }
  }

  return { text, attachments: collected };
}

const VALID_STEP_STATUSES = new Set(['pending', 'in_progress', 'done', 'skipped', 'failed']);

function extractThinkingSummary(thinkingText) {
  if (typeof thinkingText !== 'string') return '';
  const flat = thinkingText.replace(/`/g, '').replace(/\s+/g, ' ').trim();
  if (!flat) return '';
  const sentenceMatch = flat.match(/^(.{6,100}?(?:[。！？]|[.!?](?=\s|$)))/);
  if (sentenceMatch) return sentenceMatch[1].trim();
  if (flat.length <= 100) return flat;
  return `${flat.slice(0, 99).trimEnd()}…`;
}

export function parseStepsArg(rawSteps) {
  let list = rawSteps;
  if (typeof rawSteps === 'string') {
    const trimmed = rawSteps.trim();
    if (!trimmed) return [];
    try {
      list = JSON.parse(trimmed);
    } catch {
      const unquoted = unquoteArg(trimmed);
      try {
        list = JSON.parse(unquoted);
      } catch {
        return [];
      }
    }
  }
  if (!Array.isArray(list)) return [];
  const out = [];
  for (const item of list) {
    if (!item || typeof item !== 'object') continue;
    const title = String(item.title || '').trim();
    if (!title) continue;
    const rawStatus = String(item.status || 'pending').trim().toLowerCase();
    const status = VALID_STEP_STATUSES.has(rawStatus) ? rawStatus : 'pending';
    out.push({ title: title.slice(0, 120), status });
  }
  return out;
}

function extractHighLevelProgress(toolCalls) {
  let focus = '';
  let steps = [];
  if (!Array.isArray(toolCalls)) return { focus, steps };
  for (const tc of toolCalls) {
    const name = String(tc?.name || '');
    const args = tc?.args && typeof tc.args === 'object' ? tc.args : {};
    if (name === 'update_focus') {
      const val = unquoteArg(args.focus || '');
      if (val) focus = val.slice(0, 160);
    } else if (name === 'update_steps') {
      const parsed = parseStepsArg(args.steps);
      if (parsed.length > 0) steps = parsed;
    }
  }
  return { focus, steps };
}

function deriveThoughtSummary({ focus, thinking, steps }) {
  if (focus) return focus;
  if (Array.isArray(steps) && steps.length > 0) {
    const active = steps.find((s) => s.status === 'in_progress');
    if (active) return active.title;
  }
  const tSummary = extractThinkingSummary(thinking);
  if (tSummary) return tSummary;
  if (Array.isArray(steps) && steps.length > 0) {
    const allDone = steps.every((s) => s.status === 'done');
    if (allDone) return `已完成全部 ${steps.length} 个步骤`;
    return steps[0].title;
  }
  return '思考中';
}

const STEP_INDEX_RE = /"step_index"\s*:\s*(-?\d+)/;

/**
 * Incremental byte-offset index for transcript_full.jsonl so truncated step lookups
 * read only the exact target line instead of slurping the whole file synchronously.
 */
class FullTranscriptIndex {
  #filePath = '';
  #byteOffset = 0;
  #carryBuffer = Buffer.alloc(0);
  #carryStartOffset = 0;
  #offsetsByStep = new Map();

  reset(filePath = '') {
    this.#filePath = filePath;
    this.#byteOffset = 0;
    this.#carryBuffer = Buffer.alloc(0);
    this.#carryStartOffset = 0;
    this.#offsetsByStep.clear();
  }

  #syncIndex() {
    if (!this.#filePath || !existsSync(this.#filePath)) return;
    let st;
    try {
      st = statSync(this.#filePath);
    } catch {
      return;
    }

    if (st.size < this.#byteOffset) {
      this.#byteOffset = 0;
      this.#carryBuffer = Buffer.alloc(0);
      this.#carryStartOffset = 0;
      this.#offsetsByStep.clear();
    }
    if (st.size === this.#byteOffset) return;

    const bytesToRead = st.size - this.#byteOffset;
    const CHUNK_SIZE = 256 * 1024;
    const fd = openSync(this.#filePath, 'r');
    const readChunks = [];
    let totalRead = 0;
    try {
      while (totalRead < bytesToRead) {
        const toRead = Math.min(CHUNK_SIZE, bytesToRead - totalRead);
        const buf = Buffer.allocUnsafe(toRead);
        const n = readSync(fd, buf, 0, toRead, this.#byteOffset + totalRead);
        if (n <= 0) break;
        readChunks.push(n === toRead ? buf : buf.subarray(0, n));
        totalRead += n;
      }
    } finally {
      closeSync(fd);
    }
    if (totalRead <= 0) return;
    const chunk = readChunks.length === 1 ? readChunks[0] : Buffer.concat(readChunks, totalRead);

    const baseOffset = this.#carryBuffer.length ? this.#carryStartOffset : this.#byteOffset;
    const combined = this.#carryBuffer.length
      ? Buffer.concat([this.#carryBuffer, chunk])
      : chunk;
    this.#byteOffset += totalRead;

    let cursor = 0;
    while (cursor < combined.length) {
      const nlIdx = combined.indexOf(0x0a, cursor);
      if (nlIdx === -1) break;
      const lineLen = nlIdx - cursor;
      if (lineLen > 0) {
        const lineOffset = baseOffset + cursor;
        // Fast probe first 512 bytes for step_index to avoid decoding huge multi-MB lines unnecessarily.
        const probeLen = Math.min(lineLen, 512);
        const headStr = combined.subarray(cursor, cursor + probeLen).toString('utf8');
        let stepIdx = null;
        const m = headStr.match(STEP_INDEX_RE);
        if (m) {
          stepIdx = Number(m[1]);
        } else {
          try {
            const obj = JSON.parse(combined.subarray(cursor, cursor + lineLen).toString('utf8'));
            if (Number.isFinite(obj?.step_index)) stepIdx = obj.step_index;
          } catch {
            // Ignore malformed line.
          }
        }
        if (Number.isFinite(stepIdx)) {
          this.#offsetsByStep.set(stepIdx, { offset: lineOffset, length: lineLen });
        }
      }
      cursor = nlIdx + 1;
    }

    if (cursor < combined.length) {
      this.#carryBuffer = Buffer.from(combined.subarray(cursor));
      this.#carryStartOffset = baseOffset + cursor;
    } else {
      this.#carryBuffer = Buffer.alloc(0);
      this.#carryStartOffset = this.#byteOffset;
    }
  }

  lookup(targetStepIndex) {
    if (!this.#filePath || !Number.isFinite(targetStepIndex)) return '';
    this.#syncIndex();
    const loc = this.#offsetsByStep.get(targetStepIndex);
    if (!loc || loc.length <= 0) return '';

    try {
      const buf = Buffer.allocUnsafe(loc.length);
      const fd = openSync(this.#filePath, 'r');
      let totalRead = 0;
      try {
        while (totalRead < loc.length) {
          const n = readSync(fd, buf, totalRead, loc.length - totalRead, loc.offset + totalRead);
          if (n <= 0) break;
          totalRead += n;
        }
      } finally {
        closeSync(fd);
      }
      if (totalRead <= 0) return '';
      const obj = JSON.parse(buf.subarray(0, totalRead).toString('utf8').trim());
      return typeof obj?.content === 'string' ? obj.content : '';
    } catch {
      return '';
    }
  }
}

function lookupFullStepContent(fullPath, targetStepIndex) {
  if (!fullPath || !existsSync(fullPath)) return '';
  try {
    const raw = readFileSync(fullPath, 'utf8');
    const lines = raw.split(/\r?\n/);
    for (let i = lines.length - 1; i >= 0; i--) {
      const line = lines[i].trim();
      if (!line) continue;
      try {
        const obj = JSON.parse(line);
        if (obj?.step_index === targetStepIndex && typeof obj.content === 'string') {
          return obj.content;
        }
      } catch {
        // Ignore malformed line.
      }
    }
  } catch {
    return '';
  }
  return '';
}

export function normalizeTranscriptEntry(entry, { fullPath = '', fullLookup = null } = {}) {
  if (!entry || typeof entry !== 'object') return null;
  const stepIndex = Number.isFinite(entry.step_index) ? entry.step_index : -1;
  const type = String(entry.type || '');
  const source = String(entry.source || '');
  const status = String(entry.status || '');
  const createdAt = entry.created_at || '';

  if (type === 'USER_INPUT') {
    if (source && source !== 'USER_EXPLICIT') return null;
    const { text, attachments } = extractUserMessageAndAttachments(entry.content || '', entry.media);
    if (!text && attachments.length === 0) return null;
    return {
      id: `step-${stepIndex}`,
      stepIndex,
      role: 'user',
      text,
      attachments,
      status,
      createdAt,
      model: '',
      toolCalls: [],
    };
  }

  if (type === 'PLANNER_RESPONSE') {
    let text = typeof entry.content === 'string' ? entry.content : '';
    const truncated = Array.isArray(entry.truncated_fields) ? entry.truncated_fields : [];
    if (truncated.includes('content')) {
      const fullContent =
        typeof fullLookup === 'function'
          ? fullLookup(stepIndex)
          : fullPath
            ? lookupFullStepContent(fullPath, stepIndex)
            : '';
      if (fullContent) text = fullContent;
    }

    const thinking = typeof entry.thinking === 'string' ? entry.thinking.trim().slice(0, 1200) : '';
    const { focus, steps } = extractHighLevelProgress(entry.tool_calls);

    if (text.trim()) {
      return {
        id: `step-${stepIndex}`,
        stepIndex,
        role: 'assistant',
        text,
        thinking,
        thinkingSummary: thinking ? extractThinkingSummary(thinking) : '',
        focus,
        steps,
        attachments: [],
        status,
        createdAt,
        model: entry.model || '',
        toolCalls: [],
      };
    }

    // Surface high-level thinking path / stage focus / step checklist while suppressing raw tool chatter.
    if (thinking || focus || steps.length > 0) {
      return {
        id: `step-${stepIndex}`,
        stepIndex,
        role: 'thought',
        text: thinking,
        thinking,
        summary: deriveThoughtSummary({ focus, thinking, steps }),
        focus,
        steps,
        attachments: [],
        status,
        createdAt,
        model: entry.model || '',
        toolCalls: [],
      };
    }

    if (status === 'ERROR' && entry.error) {
      return {
        id: `step-${stepIndex}`,
        stepIndex,
        role: 'error',
        text: String(entry.error).slice(0, 500),
        attachments: [],
        status: 'ERROR',
        createdAt,
        model: entry.model || '',
        toolCalls: [],
      };
    }

    return null;
  }

  // Only surface true conversation-level errors; suppress recoverable intermediate tool-call
  // retry errors (e.g. type === 'GENERIC' / MCP / file-edit retries handled silently by the agent).
  if (type === 'ERROR_MESSAGE') {
    const errText = String(entry.error || entry.content || '执行发生错误').slice(0, 500);
    return {
      id: `step-${stepIndex}`,
      stepIndex,
      role: 'error',
      text: errText,
      attachments: [],
      status: 'ERROR',
      createdAt,
      model: '',
      toolCalls: [],
    };
  }

  return null;
}

const BG_TASK_STARTED_RE = /^Tool is running as a background task with task id:\s*([A-Za-z0-9-]{6,64}\/task-\d+)\b/gim;
const BG_SUBAGENT_STARTED_RE = /^(?:Subagent|Launched subagent)[^\n]*?(?:conversationId|conversation_id)["':=\s]+([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})\b/gim;
const BG_TASK_FINISHED_RE = /Task id\s*"([A-Za-z0-9-]{6,64}\/task-\d+)"\s*finished/gi;
const BG_MSG_SENDER_RE = /\bsender=([A-Za-z0-9-]{6,64}\/task-\d+|[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})\b/gi;
const BG_TASK_TTL_MS = 10 * 60 * 1000;

/**
 * Inspect a raw transcript.jsonl entry (or PostToolUse hook payload) for real async background task
 * lifecycle markers. Strictly ignores PLANNER_RESPONSE prose and completed (status=DONE) tool outputs
 * so code snippets or explanations mentioning task markers never trigger false positives.
 */
export function extractBackgroundTaskLifecycle(entry, { fromHook = false } = {}) {
  const started = [];
  const finished = [];
  let resetPending = false;
  if (!entry || typeof entry !== 'object') {
    return { started, finished, resetPending };
  }

  const rawContent = typeof entry.content === 'string' ? entry.content : '';
  const type = String(entry.type || '');
  const status = String(entry.status || '').toUpperCase();
  const source = String(entry.source || '').toUpperCase();

  if (type === 'USER_INPUT' && rawContent && !rawContent.includes('<SYSTEM_MESSAGE>')) {
    return { started, finished, resetPending: true };
  }

  // Never scan model replies or thinking prose for host background-task markers.
  if (!fromHook && (type === 'PLANNER_RESPONSE' || type === 'ERROR_MESSAGE' || type === 'USER_INPUT')) {
    return { started, finished, resetPending };
  }

  const allowStartScan = fromHook || (type === 'GENERIC' && status === 'RUNNING');
  const allowFinishScan = fromHook || type === 'SYSTEM_MESSAGE' || source === 'SYSTEM';
  if (!allowStartScan && !allowFinishScan) {
    return { started, finished, resetPending };
  }

  const blobs = [];
  if (rawContent) blobs.push(rawContent);
  if (typeof entry.output === 'string' && entry.output) blobs.push(entry.output);
  if (typeof entry.result === 'string' && entry.result) blobs.push(entry.result);
  if (typeof entry.toolResult === 'string' && entry.toolResult) blobs.push(entry.toolResult);
  if (entry.toolResult && typeof entry.toolResult === 'object') {
    try { blobs.push(JSON.stringify(entry.toolResult)); } catch {}
  }

  for (const text of blobs) {
    let m;
    if (allowStartScan) {
      BG_TASK_STARTED_RE.lastIndex = 0;
      while ((m = BG_TASK_STARTED_RE.exec(text)) !== null) {
        if (m[1]) started.push(m[1]);
      }
      BG_SUBAGENT_STARTED_RE.lastIndex = 0;
      while ((m = BG_SUBAGENT_STARTED_RE.exec(text)) !== null) {
        if (m[1]) started.push(m[1]);
      }
    }
    if (allowFinishScan) {
      BG_TASK_FINISHED_RE.lastIndex = 0;
      while ((m = BG_TASK_FINISHED_RE.exec(text)) !== null) {
        if (m[1]) finished.push(m[1]);
      }
      if (text.includes('<SYSTEM_MESSAGE>') || text.includes('[Message]')) {
        BG_MSG_SENDER_RE.lastIndex = 0;
        while ((m = BG_MSG_SENDER_RE.exec(text)) !== null) {
          if (m[1]) finished.push(m[1]);
        }
      }
    }
  }

  return { started, finished, resetPending };
}

const BG_INSPECT_CACHE = new Map();

/**
 * Lightweight tail-scan (<32KB) for any conversation's transcript.jsonl to detect active
 * RUNNING background tasks even when that conversation is not currently attached to TranscriptTailer.
 */
export function inspectPendingBackgroundTasksInFile(transcriptPath, maxTailBytes = 32768) {
  if (!transcriptPath || !existsSync(transcriptPath)) return [];
  let st;
  try {
    st = statSync(transcriptPath);
  } catch {
    return [];
  }
  if (!st || st.size <= 0) return [];
  const cached = BG_INSPECT_CACHE.get(transcriptPath);
  if (cached && cached.size === st.size && cached.mtimeMs === st.mtimeMs && cached.maxTailBytes === maxTailBytes) {
    return cached.pending;
  }

  const readSize = Math.min(st.size, maxTailBytes);
  const startOffset = st.size - readSize;
  const buf = Buffer.allocUnsafe(readSize);
  let fd;
  let totalRead = 0;
  try {
    fd = openSync(transcriptPath, 'r');
    while (totalRead < readSize) {
      const n = readSync(fd, buf, totalRead, readSize - totalRead, startOffset + totalRead);
      if (n <= 0) break;
      totalRead += n;
    }
  } catch {
    return [];
  } finally {
    if (fd !== undefined) {
      try { closeSync(fd); } catch {}
    }
  }

  let text = buf.subarray(0, totalRead).toString('utf8');
  if (startOffset > 0) {
    const firstNl = text.indexOf('\n');
    if (firstNl >= 0) text = text.slice(firstNl + 1);
  }

  const pending = new Set();
  const finishedSet = new Set();
  for (const rawLine of text.split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line) continue;
    let parsed;
    try {
      parsed = JSON.parse(line);
    } catch {
      continue;
    }
    const { started, finished, resetPending } = extractBackgroundTaskLifecycle(parsed);
    if (resetPending) pending.clear();
    for (const id of started) {
      if (!finishedSet.has(id)) pending.add(id);
    }
    for (const id of finished) {
      pending.delete(id);
      finishedSet.add(id);
    }
  }
  const result = Array.from(pending);
  if (BG_INSPECT_CACHE.size > 64) BG_INSPECT_CACHE.clear();
  BG_INSPECT_CACHE.set(transcriptPath, { size: st.size, mtimeMs: st.mtimeMs, maxTailBytes, pending: result });
  return result;
}

/**
 * Incremental byte-offset tailer for Antigravity transcript.jsonl.
 * Uses raw Buffer carry-over so multi-byte UTF-8 sequences split across reads stay intact.
 */
export class TranscriptTailer extends EventEmitter {
  #appDataDir;
  #conversationId = '';
  #transcriptPath = '';
  #fullTranscriptPath = '';
  #fullIndex = new FullTranscriptIndex();
  #pathHints = new Map();
  #byteOffset = 0;
  #carryBuffer = Buffer.alloc(0);
  #messagesById = new Map();
  #pendingBackgroundTasks = new Map();
  #finishedBackgroundTasks = new Set();
  #watcher = null;
  #pollTimer = null;
  #isReading = false;
  #readQueued = false;

  constructor({ appDataDir = resolveAppDataDir() } = {}) {
    super();
    this.#appDataDir = appDataDir;
  }

  get conversationId() {
    return this.#conversationId;
  }

  get transcriptPath() {
    return this.#transcriptPath;
  }

  setPathHint(conversationId, transcriptPath) {
    if (!CONV_ID_RE.test(String(conversationId || '')) || !transcriptPath) return;
    if (this.#pathHints.has(conversationId)) this.#pathHints.delete(conversationId);
    this.#pathHints.set(conversationId, transcriptPath);
    if (this.#pathHints.size > 128) {
      const oldest = this.#pathHints.keys().next().value;
      if (oldest !== undefined) this.#pathHints.delete(oldest);
    }
    if (conversationId === this.#conversationId && transcriptPath !== this.#transcriptPath) {
      this.setConversation(conversationId, transcriptPath);
    }
  }

  getMessages() {
    return Array.from(this.#messagesById.values()).sort((a, b) => a.stepIndex - b.stepIndex);
  }

  #pruneExpiredBackgroundTasks() {
    const now = Date.now();
    for (const [id, ts] of this.#pendingBackgroundTasks.entries()) {
      if (now - ts > BG_TASK_TTL_MS) {
        this.#pendingBackgroundTasks.delete(id);
      }
    }
  }

  hasPendingBackgroundTasks() {
    this.#pruneExpiredBackgroundTasks();
    return this.#pendingBackgroundTasks.size > 0;
  }

  isBackgroundTaskFinished(taskId) {
    return this.#finishedBackgroundTasks.has(taskId);
  }

  #trackBackgroundTasks(parsed) {
    const { started, finished, resetPending } = extractBackgroundTaskLifecycle(parsed);
    if (resetPending) {
      this.#pendingBackgroundTasks.clear();
    }
    const now = Date.now();
    for (const id of started) {
      if (!this.#finishedBackgroundTasks.has(id)) {
        this.#pendingBackgroundTasks.set(id, now);
      }
    }
    for (const id of finished) {
      this.#pendingBackgroundTasks.delete(id);
      this.#finishedBackgroundTasks.add(id);
      if (this.#finishedBackgroundTasks.size > 200) {
        const oldest = this.#finishedBackgroundTasks.values().next().value;
        if (oldest !== undefined) this.#finishedBackgroundTasks.delete(oldest);
      }
    }
  }

  #resolvePath(conversationId, explicitPath = '') {
    if (explicitPath) return explicitPath;
    if (this.#pathHints.has(conversationId)) return this.#pathHints.get(conversationId);
    return join(this.#appDataDir, 'brain', conversationId, '.system_generated', 'logs', 'transcript.jsonl');
  }

  setConversation(conversationId, explicitPath = '') {
    const cleanId = String(conversationId || '').trim();
    const nextPath = cleanId && CONV_ID_RE.test(cleanId) ? this.#resolvePath(cleanId, explicitPath) : '';

    if (cleanId === this.#conversationId && nextPath === this.#transcriptPath) {
      this.pollOnce();
      return;
    }

    this.#stopWatching();
    this.#conversationId = cleanId;
    this.#transcriptPath = nextPath;
    this.#fullTranscriptPath = nextPath ? join(dirname(nextPath), 'transcript_full.jsonl') : '';
    this.#fullIndex.reset(this.#fullTranscriptPath);
    this.#byteOffset = 0;
    this.#carryBuffer = Buffer.alloc(0);
    this.#messagesById.clear();
    this.#pendingBackgroundTasks.clear();
    this.#finishedBackgroundTasks.clear();

    this.emit('reset', { conversationId: this.#conversationId, messages: [] });

    if (!this.#transcriptPath) return;
    this.pollOnce();
    this.#startWatching();
  }

  #attachFsWatcher() {
    if (this.#watcher || !this.#transcriptPath) return;
    const dir = dirname(this.#transcriptPath);
    if (!existsSync(dir)) return;
    try {
      this.#watcher = watch(dir, (_eventType, fileName) => {
        if (!fileName || fileName === 'transcript.jsonl') {
          this.pollOnce();
        }
      });
      this.#watcher.on('error', () => {
        try { this.#watcher?.close(); } catch {}
        this.#watcher = null;
      });
    } catch {
      // Poll timer below guarantees fallback delivery.
    }
  }

  #startWatching() {
    this.#attachFsWatcher();
    this.#pollTimer = setInterval(() => this.pollOnce(), 500);
    this.#pollTimer.unref?.();
  }

  #stopWatching() {
    if (this.#watcher) {
      try {
        this.#watcher.close();
      } catch {}
      this.#watcher = null;
    }
    if (this.#pollTimer) {
      clearInterval(this.#pollTimer);
      this.#pollTimer = null;
    }
  }

  pollOnce() {
    if (!this.#transcriptPath) return;
    if (this.#isReading) {
      this.#readQueued = true;
      return;
    }
    this.#isReading = true;
    try {
      this.#readIncremental();
    } finally {
      this.#isReading = false;
      if (this.#readQueued) {
        this.#readQueued = false;
        this.pollOnce();
      }
    }
  }

  #readIncremental() {
    if (!existsSync(this.#transcriptPath)) return;
    if (!this.#watcher && this.#pollTimer) this.#attachFsWatcher();
    let st;
    try {
      st = statSync(this.#transcriptPath);
    } catch {
      return;
    }

    if (st.size < this.#byteOffset) {
      // File was truncated or recreated: reset and re-read from byte 0.
      this.#byteOffset = 0;
      this.#carryBuffer = Buffer.alloc(0);
      this.#messagesById.clear();
      this.#pendingBackgroundTasks.clear();
      this.#finishedBackgroundTasks.clear();
      this.emit('reset', { conversationId: this.#conversationId, messages: [] });
    }

    if (st.size === this.#byteOffset) return;

    const bytesToRead = st.size - this.#byteOffset;
    const CHUNK_SIZE = 256 * 1024;
    const fd = openSync(this.#transcriptPath, 'r');
    const readChunks = [];
    let totalRead = 0;
    try {
      while (totalRead < bytesToRead) {
        const toRead = Math.min(CHUNK_SIZE, bytesToRead - totalRead);
        const buf = Buffer.allocUnsafe(toRead);
        const n = readSync(fd, buf, 0, toRead, this.#byteOffset + totalRead);
        if (n <= 0) break;
        readChunks.push(n === toRead ? buf : buf.subarray(0, n));
        totalRead += n;
      }
    } finally {
      closeSync(fd);
    }

    if (totalRead <= 0) return;
    const chunk = readChunks.length === 1 ? readChunks[0] : Buffer.concat(readChunks, totalRead);
    this.#byteOffset += totalRead;

    const combined = this.#carryBuffer.length
      ? Buffer.concat([this.#carryBuffer, chunk])
      : chunk;

    const lastNewlineIdx = combined.lastIndexOf(0x0a);
    if (lastNewlineIdx === -1) {
      this.#carryBuffer = Buffer.from(combined);
      return;
    }

    const completeText = combined.subarray(0, lastNewlineIdx).toString('utf8');
    this.#carryBuffer = Buffer.from(combined.subarray(lastNewlineIdx + 1));

    const updated = [];
    const lines = completeText.split(/\r?\n/);
    for (const rawLine of lines) {
      const line = rawLine.trim();
      if (!line) continue;
      let parsed;
      try {
        parsed = JSON.parse(line);
      } catch {
        continue;
      }
      this.#trackBackgroundTasks(parsed);
      const msg = normalizeTranscriptEntry(parsed, {
        fullPath: this.#fullTranscriptPath,
        fullLookup: (idx) => this.#fullIndex.lookup(idx),
      });
      if (!msg) continue;
      this.#messagesById.set(msg.id, msg);
      updated.push(msg);
    }

    if (updated.length > 0) {
      this.emit('messages', { conversationId: this.#conversationId, messages: updated });
    }
  }

  close() {
    this.#stopWatching();
    this.removeAllListeners();
  }
}
