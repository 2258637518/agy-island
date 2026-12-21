import { formatModelName, renderMarkdown } from './markdown.js';
import {
  DEFAULT_SHORTCUTS,
  SHORTCUT_DEFINITIONS,
  findShortcutConflicts,
  keyEventToCanonicalShortcut,
  matchShortcutAction,
  resolveShortcuts,
} from './shortcuts.js';
import { SLASH_COMMANDS, detectSlashTrigger, filterSlashCommands, stripSlashToken } from './slash-commands.js';

const bootstrap = window.__AGY_ISLAND_BOOTSTRAP__ || {};
const urlObj = new URL(window.location.href);
const previewToken = urlObj.searchParams.get('previewToken') || '';
const apiToken = bootstrap.token || previewToken || '';
const mySlotId = String(bootstrap.slotId || urlObj.searchParams.get('slot') || 'primary').trim() || 'primary';

if (previewToken) {
  urlObj.searchParams.delete('previewToken');
  window.history.replaceState({}, '', urlObj.pathname + urlObj.search + urlObj.hash);
}

/**
 * Project the global Sidecar SSE state snapshot onto this independent PanelWindow's own `mySlotId`,
 * so every capsule window maintains its own isolated conversation, phase, draft state, and messages.
 */
function projectSnapshotForSlot(rawSnap) {
  if (!rawSnap || mySlotId === 'primary') return rawSnap;
  const slot = Array.isArray(rawSnap.capsules)
    ? rawSnap.capsules.find((c) => c.slotId === mySlotId)
    : null;
  // Never fall back to Primary's snapshot if this satellite slot was just closed or reclaimed.
  if (!slot) return null;
  const convId = slot.isDraft ? '' : (slot.conversationId || '');
  const activeConv = convId
    ? (rawSnap.sessions || []).find((s) => s.id === convId) || { id: convId, title: slot.title || convId }
    : null;
  return {
    ...rawSnap,
    phase: slot.phase || 'idle',
    phaseLabel: slot.phaseLabel || '空闲',
    toolName: slot.toolName || '',
    liveFocus: slot.liveFocus || '',
    liveSteps: Array.isArray(slot.liveSteps) ? slot.liveSteps : [],
    stepDone: slot.stepDone || 0,
    stepTotal: slot.stepTotal || 0,
    activeConversationId: convId,
    activeConversation: activeConv,
    followLatest: false,
    isNewDraft: Boolean(slot.isDraft || !convId),
    draftProjectId: slot.draftProjectId || '',
  };
}

const el = {
  shell: document.getElementById('app'),
  topbar: document.querySelector('.topbar'),
  statusDot: document.getElementById('status-dot'),
  statusLabel: document.getElementById('status-label'),
  sessionPickerBtn: document.getElementById('session-picker-btn'),
  sessionPickerLabel: document.getElementById('session-picker-label'),
  sessionDropdown: document.getElementById('session-dropdown'),
  sessionContextMenu: document.getElementById('session-context-menu'),
  btnNewSession: document.getElementById('btn-new-session'),
  btnNewCapsule: document.getElementById('btn-new-capsule'),
  dragHandle: document.getElementById('drag-handle'),
  btnFocusHost: document.getElementById('btn-focus-host'),
  btnSideDock: document.getElementById('btn-side-dock'),
  btnPin: document.getElementById('btn-pin'),
  btnSettings: document.getElementById('btn-settings'),
  btnCollapse: document.getElementById('btn-collapse'),
  bgBanner: document.getElementById('bg-banner'),
  panelCards: document.getElementById('panel-cards'),
  chatStage: document.getElementById('chat-stage'),
  chatView: document.getElementById('chat-view'),
  messages: document.getElementById('messages'),
  liveThinking: document.getElementById('live-thinking'),
  liveThinkingTitle: document.getElementById('live-thinking-title'),
  liveThinkingSub: document.getElementById('live-thinking-sub'),
  emptyState: document.getElementById('empty-state'),
  emptyTitle: document.getElementById('empty-title'),
  emptySub: document.getElementById('empty-sub'),
  draftProjectBar: document.getElementById('draft-project-bar'),
  draftProjectSelect: document.getElementById('draft-project-select'),
  turnNav: document.getElementById('turn-nav'),
  btnPrevReply: document.getElementById('btn-prev-reply'),
  btnNextReply: document.getElementById('btn-next-reply'),
  turnNavCounter: document.getElementById('turn-nav-counter'),
  settingsView: document.getElementById('settings-view'),
  settingsTabs: document.getElementById('settings-tabs'),
  btnSettingsBack: document.getElementById('btn-settings-back'),
  settingMultiCapsule: document.getElementById('setting-multi-capsule'),
  multiCapsuleOptions: document.getElementById('multi-capsule-options'),
  settingMaxAutoCapsules: document.getElementById('setting-max-auto-capsules'),
  settingReclaimMode: document.getElementById('setting-reclaim-mode'),
  autoCloseSecBox: document.getElementById('auto-close-sec-box'),
  settingAutoCloseSec: document.getElementById('setting-auto-close-sec'),
  settingHotkey: document.getElementById('setting-hotkey'),
  btnRecordHotkey: document.getElementById('btn-record-hotkey'),
  btnResetHotkey: document.getElementById('btn-reset-hotkey'),
  hotkeyHint: document.getElementById('hotkey-hint'),
  shortcutsList: document.getElementById('shortcuts-list'),
  btnResetAllShortcuts: document.getElementById('btn-reset-all-shortcuts'),
  shortcutsHint: document.getElementById('shortcuts-hint'),
  themePicker: document.getElementById('theme-picker'),
  swatchCustom: document.getElementById('swatch-custom'),
  settingCustomAccent: document.getElementById('setting-custom-accent'),
  customAccentHex: document.getElementById('custom-accent-hex'),
  btnResetAccent: document.getElementById('btn-reset-accent'),
  settingCustomSurface: document.getElementById('setting-custom-surface'),
  customSurfaceHex: document.getElementById('custom-surface-hex'),
  accentSwatches: document.getElementById('accent-swatches'),
  wallpaperLayer: document.getElementById('wallpaper-layer'),
  wallpaperImg: document.getElementById('wallpaper-img'),
  wallpaperThumb: document.getElementById('wallpaper-thumb'),
  wallpaperFileInput: document.getElementById('wallpaper-file-input'),
  btnChooseWallpaper: document.getElementById('btn-choose-wallpaper'),
  btnClearWallpaper: document.getElementById('btn-clear-wallpaper'),
  settingWallpaperEnabled: document.getElementById('setting-wallpaper-enabled'),
  settingWallpaperOpacity: document.getElementById('setting-wallpaper-opacity'),
  wallpaperOpacityVal: document.getElementById('wallpaper-opacity-val'),
  settingWallpaperBlur: document.getElementById('setting-wallpaper-blur'),
  wallpaperBlurVal: document.getElementById('wallpaper-blur-val'),
  settingWallpaperFit: document.getElementById('setting-wallpaper-fit'),
  settingMotionTier: document.getElementById('setting-motion-tier'),
  settingPanelBackdrop: document.getElementById('setting-panel-backdrop'),
  settingStartupSessionMode: document.getElementById('setting-startup-session-mode'),
  settingDockMode: document.getElementById('setting-dock-mode'),
  settingExpandMode: document.getElementById('setting-expand-mode'),
  settingMonitorMode: document.getElementById('setting-monitor-mode'),
  settingApprovalMode: document.getElementById('setting-approval-mode'),
  customRulesBox: document.getElementById('custom-rules-box'),
  settingApprovalRules: document.getElementById('setting-approval-rules'),
  settingFontSize: document.getElementById('setting-font-size'),
  fontSizeVal: document.getElementById('font-size-val'),
  settingOpacity: document.getElementById('setting-opacity'),
  opacityVal: document.getElementById('opacity-val'),
  settingAnimFps: document.getElementById('setting-anim-fps'),
  animFpsVal: document.getElementById('anim-fps-val'),
  settingNotifyComplete: document.getElementById('setting-notify-complete'),
  settingNotifySound: document.getElementById('setting-notify-sound'),
  settingFullscreenHide: document.getElementById('setting-fullscreen-hide'),
  settingCapsulePeek: document.getElementById('setting-capsule-peek'),
  btnSaveSettings: document.getElementById('btn-save-settings'),
  settingsStatus: document.getElementById('settings-status'),
  composer: document.getElementById('composer'),
  composerBox: document.querySelector('.composer-box'),
  slashMenu: document.getElementById('slash-menu'),
  composerNotice: document.getElementById('composer-notice'),
  composerContext: document.getElementById('composer-context'),
  composerAttachments: document.getElementById('composer-attachments'),
  promptInput: document.getElementById('prompt-input'),
  btnSend: document.getElementById('btn-send'),
  lightbox: document.getElementById('image-lightbox'),
  lightboxImg: document.getElementById('lightbox-img'),
  lightboxCaption: document.getElementById('lightbox-caption'),
  btnLightboxClose: document.getElementById('btn-lightbox-close'),
};

const MAX_ATTACHMENT_BYTES = 10 * 1024 * 1024;
const MAX_TEXT_FILE_BYTES = 512 * 1024;
const MAX_TEXT_PREVIEW_CHARS = 4000;
const MAX_CACHED_BLOBS = 60;
const ALLOWED_IMAGE_MIME = new Set(['image/png', 'image/jpeg', 'image/webp', 'image/gif']);
const EXT_TO_MIME = {
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.webp': 'image/webp',
  '.gif': 'image/gif',
};
const TEXT_FILE_EXTS = new Set([
  '.txt', '.md', '.mdx', '.log', '.json', '.jsonl', '.csv', '.tsv',
  '.js', '.mjs', '.cjs', '.ts', '.tsx', '.jsx', '.css', '.scss', '.less', '.html', '.htm', '.xml', '.svg',
  '.c', '.cc', '.cpp', '.cxx', '.h', '.hh', '.hpp', '.hxx',
  '.py', '.ps1', '.sh', '.bash', '.zsh', '.bat', '.cmd',
  '.yaml', '.yml', '.toml', '.ini', '.conf', '.cfg', '.env', '.sql', '.rs', '.go', '.java', '.kt', '.cs', '.cmake',
]);
const attachmentResolvedUrls = new Map();
const attachmentPendingLoads = new Map();

function isLightboxOpen() {
  return Boolean(el.lightbox && !el.lightbox.classList.contains('hidden'));
}

function openLightbox(srcUrl, caption = '') {
  if (!el.lightbox || !srcUrl) return;
  el.lightboxImg.src = srcUrl;
  el.lightboxCaption.textContent = caption || '';
  el.lightbox.classList.remove('hidden');
  syncNativeOverlayState();
}

function closeLightbox() {
  if (!el.lightbox || el.lightbox.classList.contains('hidden')) return;
  el.lightbox.classList.add('hidden');
  el.lightboxImg.removeAttribute('src');
  el.lightboxCaption.textContent = '';
  syncNativeOverlayState();
}

function rememberBlobUrl(apiPath, blobUrl) {
  if (attachmentResolvedUrls.size >= MAX_CACHED_BLOBS) {
    const oldestKey = attachmentResolvedUrls.keys().next().value;
    const oldestUrl = attachmentResolvedUrls.get(oldestKey);
    attachmentResolvedUrls.delete(oldestKey);
    if (oldestUrl) {
      try {
        URL.revokeObjectURL(oldestUrl);
      } catch {}
    }
  }
  attachmentResolvedUrls.set(apiPath, blobUrl);
}

async function loadAttachmentBlobUrl(apiPath) {
  if (attachmentResolvedUrls.has(apiPath)) {
    return attachmentResolvedUrls.get(apiPath);
  }
  if (attachmentPendingLoads.has(apiPath)) {
    return attachmentPendingLoads.get(apiPath);
  }
  const promise = (async () => {
    const headers = {};
    if (apiToken) headers.Authorization = `Bearer ${apiToken}`;
    const res = await fetch(apiPath, { headers });
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    const blob = await res.blob();
    const blobUrl = URL.createObjectURL(blob);
    rememberBlobUrl(apiPath, blobUrl);
    return blobUrl;
  })().finally(() => {
    attachmentPendingLoads.delete(apiPath);
  });
  attachmentPendingLoads.set(apiPath, promise);
  return promise;
}

function hydrateAttachmentImage(imgEl, cardEl, att) {
  const apiPath = att?.url || '';
  if (!apiPath) return;
  const caption = att?.name || '图片附件';
  const cached = attachmentResolvedUrls.get(apiPath);
  if (cached) {
    imgEl.src = cached;
    imgEl.classList.add('loaded');
    cardEl.addEventListener('click', () => openLightbox(cached, caption));
    return;
  }

  loadAttachmentBlobUrl(apiPath)
    .then((blobUrl) => {
      imgEl.src = blobUrl;
      imgEl.classList.add('loaded');
      cardEl.addEventListener('click', () => openLightbox(blobUrl, caption));
    })
    .catch(() => {
      cardEl.innerHTML = '';
      const errSpan = document.createElement('span');
      errSpan.className = 'msg-img-error';
      errSpan.textContent = '图片加载失败';
      cardEl.appendChild(errSpan);
      cardEl.style.cursor = 'default';
    });
}

function isSameMessage(a, b) {
  if (!a || !b) return false;
  if (
    a.text !== b.text ||
    a.role !== b.role ||
    a.status !== b.status ||
    (a.thinking || '') !== (b.thinking || '') ||
    (a.thinkingSummary || '') !== (b.thinkingSummary || '') ||
    (a.summary || '') !== (b.summary || '') ||
    (a.focus || '') !== (b.focus || '')
  ) {
    return false;
  }
  const attA = Array.isArray(a.attachments) ? a.attachments : [];
  const attB = Array.isArray(b.attachments) ? b.attachments : [];
  if (attA.length !== attB.length) return false;
  for (let i = 0; i < attA.length; i++) {
    if (attA[i]?.url !== attB[i]?.url) return false;
  }
  const stepsA = Array.isArray(a.steps) ? a.steps : [];
  const stepsB = Array.isArray(b.steps) ? b.steps : [];
  if (stepsA.length !== stepsB.length) return false;
  for (let i = 0; i < stepsA.length; i++) {
    if (stepsA[i]?.title !== stepsB[i]?.title || stepsA[i]?.status !== stepsB[i]?.status) return false;
  }
  return true;
}

const state = {
  snapshot: null,
  messages: new Map(),
  activeConvId: '',
  isPinned: false,
  isSideDock: false,
  sidePanelEdge: 'right',
  inSettings: false,
  recordingTarget: null,
  draftShortcuts: { ...DEFAULT_SHORTCUTS },
  pendingAttachments: [],
  contextChip: null,
  slashOpen: false,
  sessionMenuOpen: false,
  sessionCtxOpen: false,
  slashTrigger: null,
  slashItems: [],
  slashActiveIdx: 0,
  captureBusy: false,
  pendingCaptureReqId: '',
  sendingPending: false,
  panelExpanded: true,
  pendingRevealLatestReply: false,
  lastAssistantRenderId: '',
  lastSeenAssistantSig: '',
  visualPatchSeq: 0,
  visualPatchInFlight: false,
  fileDialogOpen: false,
  draftAccentColor: '',
  draftSurfaceColor: '#121826',
  thoughtToggleState: new Map(),
  expandedCodeBlocks: new Set(),
};

let lastOverlaySent = false;
function syncNativeOverlayState() {
  const open = Boolean(
    isLightboxOpen() ||
    state.slashOpen ||
    state.sessionMenuOpen ||
    state.sessionCtxOpen ||
    state.recordingTarget !== null ||
    state.fileDialogOpen
  );
  if (open !== lastOverlaySent) {
    lastOverlaySent = open;
    postNative({ type: 'set_ui_overlay', open });
  }
}

function closeSessionContextMenu() {
  if (!el.sessionContextMenu) return;
  el.sessionContextMenu.classList.add('hidden');
  el.sessionContextMenu.innerHTML = '';
  state.sessionCtxOpen = false;
  syncNativeOverlayState();
}

function closeSessionDropdown() {
  closeSessionContextMenu();
  if (!el.sessionDropdown || !el.sessionPickerBtn) return;
  el.sessionDropdown.classList.add('hidden');
  el.sessionPickerBtn.setAttribute('aria-expanded', 'false');
  state.sessionMenuOpen = false;
  syncNativeOverlayState();
}

function positionSessionDropdown() {
  if (!el.sessionDropdown || !el.sessionPickerBtn) return;
  const r = el.sessionPickerBtn.getBoundingClientRect();
  const top = Math.round(r.bottom + 6);
  const left = Math.max(10, Math.min(Math.round(r.left), Math.max(10, window.innerWidth - 362)));
  el.sessionDropdown.style.top = `${top}px`;
  el.sessionDropdown.style.left = `${left}px`;
}

function openSessionDropdown() {
  if (!el.sessionDropdown || !el.sessionPickerBtn) return;
  closeSessionContextMenu();
  positionSessionDropdown();
  el.sessionDropdown.classList.remove('hidden');
  el.sessionPickerBtn.setAttribute('aria-expanded', 'true');
  state.sessionMenuOpen = true;
  syncNativeOverlayState();
}

async function selectSessionByValue(val) {
  closeSessionDropdown();
  const body =
    val === '__follow__'
      ? { slotId: mySlotId, followLatest: true }
      : { slotId: mySlotId, conversationId: val };
  try {
    const data = await apiFetch('/api/sessions/select', {
      method: 'POST',
      body: JSON.stringify(body),
    });
    if (data?.messages) {
      state.thoughtToggleState.clear();
      state.expandedCodeBlocks.clear();
      state.sendingPending = false;
      state.activeConvId = data.activeConversationId || '';
      state.messages.clear();
      for (const m of data.messages) state.messages.set(m.id, m);
      renderAllMessages();
    }
  } catch (err) {
    showComposerNotice(err?.message || '切换对话失败', { isError: true });
  }
}

async function createNewDraftCapsule() {
  closeSessionDropdown();
  try {
    const res = await apiFetch('/api/capsules/new-draft', {
      method: 'POST',
      body: JSON.stringify({ openPanel: true }),
    });
    if (!res?.ok) {
      showComposerNotice(res?.error || '派生常驻子岛失败', { isError: true });
      return;
    }
    showComposerNotice('已派生新的常驻草稿子岛');
  } catch (err) {
    showComposerNotice(err.message || '派生常驻子岛失败', { isError: true });
  }
}

async function pinOrToggleConversationCapsule(convId, displayTitle = '', { mode = 'toggle' } = {}) {
  const targetId = String(convId || '').trim();
  if (!targetId) {
    showComposerNotice('请先选择一个对话，再固定为常驻子岛', { isError: true });
    return;
  }
  const capsules = Array.isArray(state.snapshot?.capsules) ? state.snapshot.capsules : [];
  const existingPinned = capsules.find((c) => c.kind === 'pinned' && c.conversationId === targetId);
  const shortName = displayTitle ? `「${displayTitle.slice(0, 14)}${displayTitle.length > 14 ? '…' : ''}」` : '该对话';
  try {
    if (mode === 'close' || (mode === 'toggle' && existingPinned)) {
      if (!existingPinned) return;
      await apiFetch(`/api/capsules/${encodeURIComponent(existingPinned.slotId)}`, {
        method: 'DELETE',
      });
      showComposerNotice(`已关闭 ${shortName} 的常驻子岛`);
    } else if (mode === 'unpin') {
      if (!existingPinned) return;
      await apiFetch('/api/capsules/unpin', {
        method: 'POST',
        body: JSON.stringify({ slotId: existingPinned.slotId }),
      });
      showComposerNotice(`已将 ${shortName} 转为自动回收`);
    } else {
      const res = await apiFetch('/api/capsules/pin', {
        method: 'POST',
        body: JSON.stringify({ conversationId: targetId }),
      });
      showComposerNotice(res.upgraded ? `已将 ${shortName} 升级为常驻子岛` : `已将 ${shortName} 固定为常驻子岛`);
    }
  } catch (err) {
    showComposerNotice(err.message || '操作常驻子岛失败', { isError: true });
  }
}

function openSessionContextMenu(clientX, clientY, sessionInfo) {
  if (!el.sessionContextMenu || !sessionInfo?.id) return;
  const capsules = Array.isArray(state.snapshot?.capsules) ? state.snapshot.capsules : [];
  const existingPinned = capsules.find((c) => c.kind === 'pinned' && c.conversationId === sessionInfo.id);
  const existingAuto = capsules.find((c) => c.kind === 'auto' && c.conversationId === sessionInfo.id);
  const titleText = sessionInfo.title || sessionInfo.id;

  el.sessionContextMenu.innerHTML = '';

  const header = document.createElement('div');
  header.className = 'session-ctx-header';
  header.textContent = sessionInfo.projectName ? `[${sessionInfo.projectName}] ${titleText}` : titleText;
  el.sessionContextMenu.appendChild(header);

  const addItem = (label, onClick, { danger = false } = {}) => {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = `session-ctx-item${danger ? ' danger' : ''}`;
    btn.setAttribute('role', 'menuitem');
    btn.textContent = label;
    btn.addEventListener('click', async (ev) => {
      ev.stopPropagation();
      closeSessionContextMenu();
      await onClick();
    });
    el.sessionContextMenu.appendChild(btn);
  };

  if (existingPinned) {
    addItem('关闭常驻子岛', () =>
      pinOrToggleConversationCapsule(sessionInfo.id, titleText, { mode: 'close' }),
      { danger: true }
    );
    addItem('转为自动回收', () =>
      pinOrToggleConversationCapsule(sessionInfo.id, titleText, { mode: 'unpin' })
    );
  } else {
    addItem(existingAuto ? '升级为常驻子岛' : '固定为常驻子岛', () =>
      pinOrToggleConversationCapsule(sessionInfo.id, titleText, { mode: 'pin' })
    );
  }

  addItem('切换到此对话', () => selectSessionByValue(sessionInfo.id));

  el.sessionContextMenu.classList.remove('hidden');
  state.sessionCtxOpen = true;
  syncNativeOverlayState();

  const rect = el.sessionContextMenu.getBoundingClientRect();
  const maxX = Math.max(8, window.innerWidth - rect.width - 8);
  const maxY = Math.max(8, window.innerHeight - rect.height - 8);
  el.sessionContextMenu.style.left = `${Math.max(8, Math.min(Math.round(clientX), maxX))}px`;
  el.sessionContextMenu.style.top = `${Math.max(8, Math.min(Math.round(clientY), maxY))}px`;
}

let noticeTimer = null;
function showComposerNotice(text, { isError = false, autoHideMs = 2600 } = {}) {
  if (!el.composerNotice) return;
  if (noticeTimer) {
    clearTimeout(noticeTimer);
    noticeTimer = null;
  }
  if (!text) {
    el.composerNotice.classList.add('hidden');
    el.composerNotice.textContent = '';
    return;
  }
  el.composerNotice.textContent = text;
  el.composerNotice.classList.toggle('error', Boolean(isError));
  el.composerNotice.classList.remove('hidden');
  if (autoHideMs > 0) {
    noticeTimer = setTimeout(() => {
      el.composerNotice.classList.add('hidden');
      noticeTimer = null;
    }, autoHideMs);
  }
}

function postNative(payload) {
  if (window.chrome?.webview?.postMessage) {
    window.chrome.webview.postMessage(payload);
  }
}

async function apiFetch(path, options = {}) {
  const headers = new Headers(options.headers || {});
  if (apiToken) headers.set('Authorization', `Bearer ${apiToken}`);
  if (options.body && !headers.has('Content-Type')) {
    headers.set('Content-Type', 'application/json');
  }
  const res = await fetch(path, { ...options, headers });
  const data = await res.json().catch(() => ({}));
  if (!res.ok) {
    throw new Error(data.error || `HTTP ${res.status}`);
  }
  return data;
}

const systemLightMql = typeof window.matchMedia === 'function'
  ? window.matchMedia('(prefers-color-scheme: light)')
  : null;
let configuredThemeSetting = 'obsidian';
let loadedWallpaperVersion = -1;
let currentWallpaperBlobUrl = '';
let wallpaperLoadSeq = 0;

const CUSTOM_SURFACE_CSS_VARS = [
  '--bg-sunken', '--bg-base', '--bg-surface', '--bg-elevated', '--bg-hover',
  '--bg-base-acrylic', '--bg-surface-acrylic',
  '--border-subtle', '--border-strong', '--specular', '--sheen',
  '--text-primary', '--text-secondary', '--text-muted',
  '--user-bubble-bg', '--user-bubble-border',
  '--code-bg', '--code-header-bg', '--code-fg', '--code-fade-end',
  '--inline-code-bg', '--inline-code-fg',
  '--tok-kw', '--tok-str', '--tok-com', '--tok-num',
];
const CUSTOM_ACCENT_CSS_VARS = [
  '--accent', '--accent-hover', '--accent-soft', '--accent-border', '--prism-cobalt',
];

function parseHexRgb(hex) {
  if (typeof hex !== 'string') return null;
  const m = hex.trim().match(/^#([0-9a-f]{2})([0-9a-f]{2})([0-9a-f]{2})$/i);
  if (!m) return null;
  return [parseInt(m[1], 16), parseInt(m[2], 16), parseInt(m[3], 16)];
}

function rgbToHex([r, g, b]) {
  const clampByte = (v) => Math.max(0, Math.min(255, Math.round(v)));
  return `#${clampByte(r).toString(16).padStart(2, '0')}${clampByte(g).toString(16).padStart(2, '0')}${clampByte(b).toString(16).padStart(2, '0')}`;
}

function mixRgb(a, b, t) {
  const c = Math.max(0, Math.min(1, t));
  return [
    a[0] + (b[0] - a[0]) * c,
    a[1] + (b[1] - a[1]) * c,
    a[2] + (b[2] - a[2]) * c,
  ];
}

function rgbaStr([r, g, b], a) {
  return `rgba(${Math.round(r)}, ${Math.round(g)}, ${Math.round(b)}, ${a})`;
}

function resolveEffectiveTheme(rawTheme) {
  if (rawTheme === 'auto') {
    return systemLightMql && systemLightMql.matches ? 'daylight' : 'obsidian';
  }
  if (rawTheme === 'titanium' || rawTheme === 'warm' || rawTheme === 'daylight' || rawTheme === 'custom') {
    return rawTheme;
  }
  return 'obsidian';
}

function applyCustomColorTokens(effTheme, settings) {
  const rootStyle = document.documentElement.style;
  for (const k of CUSTOM_SURFACE_CSS_VARS) rootStyle.removeProperty(k);
  for (const k of CUSTOM_ACCENT_CSS_VARS) rootStyle.removeProperty(k);
  rootStyle.removeProperty('color-scheme');

  let isLightSurface = effTheme === 'daylight';

  if (effTheme === 'custom') {
    const surfaceRgb = parseHexRgb(settings.customSurfaceColor) || [18, 24, 38];
    const lum = (0.2126 * surfaceRgb[0] + 0.7152 * surfaceRgb[1] + 0.0722 * surfaceRgb[2]) / 255;
    isLightSurface = lum >= 0.56;
    rootStyle.setProperty('color-scheme', isLightSurface ? 'light' : 'dark');

    if (isLightSurface) {
      const sunken = mixRgb(surfaceRgb, [215, 224, 238], 0.34);
      const base = mixRgb(surfaceRgb, [248, 250, 254], 0.25);
      const surface = mixRgb(surfaceRgb, [255, 255, 255], 0.55);
      const elevated = mixRgb(surfaceRgb, [226, 234, 246], 0.30);
      const hover = mixRgb(surfaceRgb, [205, 218, 236], 0.36);
      rootStyle.setProperty('--bg-sunken', rgbToHex(sunken));
      rootStyle.setProperty('--bg-base', rgbToHex(base));
      rootStyle.setProperty('--bg-surface', rgbToHex(surface));
      rootStyle.setProperty('--bg-elevated', rgbToHex(elevated));
      rootStyle.setProperty('--bg-hover', rgbToHex(hover));
      rootStyle.setProperty('--bg-base-acrylic', rgbaStr(base, 0.80));
      rootStyle.setProperty('--bg-surface-acrylic', rgbaStr(surface, 0.84));
      rootStyle.setProperty('--border-subtle', 'rgba(15, 23, 42, 0.095)');
      rootStyle.setProperty('--border-strong', 'rgba(15, 23, 42, 0.17)');
      rootStyle.setProperty('--specular', 'rgba(255, 255, 255, 0.92)');
      rootStyle.setProperty('--sheen', 'linear-gradient(172deg, rgba(255, 255, 255, 0.72) 0%, rgba(255, 255, 255, 0) 42%)');
      rootStyle.setProperty('--text-primary', '#0f172a');
      rootStyle.setProperty('--text-secondary', '#334155');
      rootStyle.setProperty('--text-muted', '#64748b');
      rootStyle.setProperty('--user-bubble-bg', rgbaStr(mixRgb(surfaceRgb, [37, 99, 235], 0.12), 0.78));
      rootStyle.setProperty('--user-bubble-border', 'rgba(15, 23, 42, 0.15)');
      rootStyle.setProperty('--code-bg', rgbToHex(elevated));
      rootStyle.setProperty('--code-header-bg', 'rgba(15, 23, 42, 0.045)');
      rootStyle.setProperty('--code-fg', '#1e293b');
      rootStyle.setProperty('--code-fade-end', rgbaStr(elevated, 0.96));
      rootStyle.setProperty('--inline-code-bg', 'rgba(15, 23, 42, 0.07)');
      rootStyle.setProperty('--inline-code-fg', '#1e293b');
      rootStyle.setProperty('--tok-kw', '#1d4ed8');
      rootStyle.setProperty('--tok-str', '#166534');
      rootStyle.setProperty('--tok-com', '#64748b');
      rootStyle.setProperty('--tok-num', '#b45309');
    } else {
      const sunken = mixRgb(surfaceRgb, [0, 0, 0], 0.42);
      const base = mixRgb(surfaceRgb, [0, 0, 0], 0.24);
      const surface = surfaceRgb;
      const elevated = mixRgb(surfaceRgb, [255, 255, 255], 0.075);
      const hover = mixRgb(surfaceRgb, [255, 255, 255], 0.14);
      rootStyle.setProperty('--bg-sunken', rgbToHex(sunken));
      rootStyle.setProperty('--bg-base', rgbToHex(base));
      rootStyle.setProperty('--bg-surface', rgbToHex(surface));
      rootStyle.setProperty('--bg-elevated', rgbToHex(elevated));
      rootStyle.setProperty('--bg-hover', rgbToHex(hover));
      rootStyle.setProperty('--bg-base-acrylic', rgbaStr(base, 0.78));
      rootStyle.setProperty('--bg-surface-acrylic', rgbaStr(surface, 0.80));
      rootStyle.setProperty('--border-subtle', 'rgba(255, 255, 255, 0.095)');
      rootStyle.setProperty('--border-strong', 'rgba(255, 255, 255, 0.17)');
      rootStyle.setProperty('--specular', 'rgba(255, 255, 255, 0.12)');
      rootStyle.setProperty('--sheen', 'linear-gradient(172deg, rgba(255, 255, 255, 0.045) 0%, rgba(255, 255, 255, 0) 42%)');
      rootStyle.setProperty('--text-primary', '#f3f5fa');
      rootStyle.setProperty('--text-secondary', '#c3cadb');
      rootStyle.setProperty('--text-muted', '#8f99b0');
      rootStyle.setProperty('--user-bubble-bg', 'rgba(255, 255, 255, 0.075)');
      rootStyle.setProperty('--user-bubble-border', 'rgba(255, 255, 255, 0.15)');
      rootStyle.setProperty('--code-bg', rgbToHex(sunken));
      rootStyle.setProperty('--code-header-bg', 'rgba(255, 255, 255, 0.035)');
      rootStyle.setProperty('--code-fg', '#dce3f2');
      rootStyle.setProperty('--code-fade-end', rgbaStr(sunken, 0.96));
      rootStyle.setProperty('--inline-code-bg', 'rgba(255, 255, 255, 0.09)');
      rootStyle.setProperty('--inline-code-fg', '#dae2f2');
    }
  }

  const accentRgb = parseHexRgb(settings.customAccentColor);
  if (accentRgb) {
    const hoverRgb = mixRgb(accentRgb, isLightSurface ? [0, 0, 0] : [255, 255, 255], 0.14);
    rootStyle.setProperty('--accent', rgbToHex(accentRgb));
    rootStyle.setProperty('--accent-hover', rgbToHex(hoverRgb));
    rootStyle.setProperty('--accent-soft', rgbaStr(accentRgb, isLightSurface ? 0.13 : 0.18));
    rootStyle.setProperty('--accent-border', rgbaStr(accentRgb, 0.46));
    rootStyle.setProperty('--prism-cobalt', rgbToHex(accentRgb));
  }

  if (el.swatchCustom) {
    const sHex = parseHexRgb(settings.customSurfaceColor) ? settings.customSurfaceColor : '#121826';
    const aHex = accentRgb ? rgbToHex(accentRgb) : '#a78bfa';
    el.swatchCustom.style.background = `linear-gradient(135deg, ${sHex} 48%, ${aHex} 100%)`;
  }
}

async function refreshWallpaperImage(version, { showInLayer = true } = {}) {
  const seq = ++wallpaperLoadSeq;
  try {
    const headers = {};
    if (apiToken) headers.Authorization = `Bearer ${apiToken}`;
    const res = await fetch(`/api/wallpaper?v=${encodeURIComponent(String(version || 0))}`, {
      headers,
      cache: 'no-store',
    });
    if (seq !== wallpaperLoadSeq) return;
    if (!res.ok) {
      loadedWallpaperVersion = version;
      if (currentWallpaperBlobUrl) {
        URL.revokeObjectURL(currentWallpaperBlobUrl);
        currentWallpaperBlobUrl = '';
      }
      if (el.wallpaperImg) el.wallpaperImg.style.backgroundImage = '';
      if (el.wallpaperThumb) {
        el.wallpaperThumb.style.backgroundImage = '';
        el.wallpaperThumb.classList.add('empty');
      }
      if (el.wallpaperLayer) el.wallpaperLayer.classList.add('hidden');
      document.documentElement.dataset.wallpaper = 'off';
      return;
    }
    const blob = await res.blob();
    if (seq !== wallpaperLoadSeq) return;
    const nextUrl = URL.createObjectURL(blob);
    if (currentWallpaperBlobUrl) URL.revokeObjectURL(currentWallpaperBlobUrl);
    currentWallpaperBlobUrl = nextUrl;
    loadedWallpaperVersion = version;

    const cssUrl = `url("${nextUrl}")`;
    if (el.wallpaperImg) el.wallpaperImg.style.backgroundImage = cssUrl;
    if (el.wallpaperThumb) {
      el.wallpaperThumb.style.backgroundImage = cssUrl;
      el.wallpaperThumb.classList.remove('empty');
    }
    if (showInLayer) {
      if (el.wallpaperLayer) el.wallpaperLayer.classList.remove('hidden');
      document.documentElement.dataset.wallpaper = 'on';
    }
  } catch {
    // Keep existing state on transient fetch error.
  }
}

function syncWallpaperAppearance(settings) {
  if (!settings) return;
  const opacity = Number.isFinite(Number(settings.wallpaperOpacity)) ? Number(settings.wallpaperOpacity) : 0.36;
  const blur = Number.isFinite(Number(settings.wallpaperBlur)) ? Number(settings.wallpaperBlur) : 6;
  const fit = settings.wallpaperFit === 'contain' ? 'contain' : 'cover';
  const enabled = Boolean(settings.wallpaperEnabled);
  const version = Number(settings.wallpaperVersion) || 0;

  document.documentElement.style.setProperty('--wp-opacity', String(Math.max(0.05, Math.min(0.85, opacity))));
  document.documentElement.style.setProperty('--wp-blur', `${Math.max(0, Math.min(24, blur))}px`);
  document.documentElement.style.setProperty('--wp-fit', fit);

  if (enabled) {
    if (version !== loadedWallpaperVersion || !currentWallpaperBlobUrl) {
      refreshWallpaperImage(version, { showInLayer: true });
    } else {
      if (el.wallpaperLayer) el.wallpaperLayer.classList.remove('hidden');
      document.documentElement.dataset.wallpaper = 'on';
    }
  } else {
    if (el.wallpaperLayer) el.wallpaperLayer.classList.add('hidden');
    document.documentElement.dataset.wallpaper = 'off';
    if (version !== loadedWallpaperVersion && version > 0) {
      refreshWallpaperImage(version, { showInLayer: false });
    }
  }
}

let lastAppearanceKey = '';
function applyAppearance(settings) {
  if (!settings) return;
  const key = JSON.stringify([
    settings.fontSize || '',
    settings.theme || 'obsidian',
    settings.customAccentColor || '',
    settings.customSurfaceColor || '#121826',
    settings.motionTier || 'spring',
    settings.panelBackdrop || 'acrylic',
    Boolean(settings.wallpaperEnabled),
    settings.wallpaperOpacity ?? 0.36,
    settings.wallpaperBlur ?? 6,
    settings.wallpaperFit || 'cover',
    settings.wallpaperVersion || 0,
    resolveEffectiveTheme(settings.theme || 'obsidian'),
  ]);
  if (key === lastAppearanceKey) return;
  lastAppearanceKey = key;

  if (settings.fontSize) {
    document.documentElement.style.setProperty('--font-size', `${settings.fontSize}px`);
  }
  configuredThemeSetting = settings.theme || 'obsidian';
  const effTheme = resolveEffectiveTheme(configuredThemeSetting);
  document.documentElement.dataset.theme = effTheme;
  document.documentElement.dataset.motion = settings.motionTier || 'spring';
  document.documentElement.dataset.backdrop = settings.panelBackdrop || 'acrylic';
  applyCustomColorTokens(effTheme, settings);
  syncWallpaperAppearance(settings);
}

if (systemLightMql && typeof systemLightMql.addEventListener === 'function') {
  systemLightMql.addEventListener('change', () => {
    if (configuredThemeSetting === 'auto') {
      const effTheme = resolveEffectiveTheme('auto');
      document.documentElement.dataset.theme = effTheme;
      applyCustomColorTokens(effTheme, state.snapshot?.settings || {});
      lastAppearanceKey = '';
    }
  });
}

let lastSessionSelectKey = '';
let lastProjectSelectKey = '';
let lastBgBannerKey = '';
function escapeHtmlAttr(str) {
  return String(str || '')
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

function renderStatus(snap) {
  if (!snap) return;
  const phase = snap.phase || 'idle';
  document.documentElement.dataset.phase = phase;
  el.statusDot.className = `status-dot status-${phase}`;
  el.statusDot.title = snap.phaseLabel || phase;
  el.statusLabel.textContent = snap.phaseLabel || '空闲';

  const isNewDraft = !snap.activeConversationId;
  const draftProjectId = snap.draftProjectId || '';
  const projects = Array.isArray(snap.projects) ? snap.projects : [];
  const draftProject = draftProjectId ? projects.find((p) => p.id === draftProjectId) : null;

  const rawActiveTitle = String(snap.activeConversation?.title || '').trim();
  const shortActiveTitle = rawActiveTitle
    ? (rawActiveTitle.length > 26 ? `${rawActiveTitle.slice(0, 26)}…` : rawActiveTitle)
    : '';
  const newDraftLabel = draftProject
    ? `新建对话 · ${draftProject.name}`
    : '新建对话（通用）';
  const followText = snap.followLatest
    ? shortActiveTitle
      ? `自动跟随 · ${shortActiveTitle}`
      : '自动跟随活跃对话'
    : '恢复自动跟随活跃对话';

  const capsules = Array.isArray(snap.capsules) ? snap.capsules : [];
  const capsuleKindByConv = new Map();
  for (const c of capsules) {
    if (c.conversationId && c.kind !== 'primary') {
      capsuleKindByConv.set(c.conversationId, c.kind);
    }
  }

  const isDraftSatellite = isNewDraft && mySlotId !== 'primary';
  let currentTriggerLabel = isDraftSatellite
    ? (draftProject ? `常驻草稿 · ${draftProject.name}` : '常驻草稿')
    : newDraftLabel;
  if (!isNewDraft) {
    if (snap.followLatest) {
      currentTriggerLabel = followText;
    } else {
      const activeSess = (snap.sessions || []).find((s) => s.id === snap.activeConversationId);
      const projPrefix = activeSess?.projectName ? `[${activeSess.projectName}] ` : '';
      currentTriggerLabel = `${projPrefix}${rawActiveTitle || activeSess?.title || snap.activeConversationId}`;
    }
  }
  if (el.sessionPickerLabel) {
    el.sessionPickerLabel.textContent = currentTriggerLabel;
  }

  const sessionKey = JSON.stringify([
    Boolean(snap.followLatest),
    isNewDraft,
    draftProjectId,
    snap.activeConversationId || '',
    newDraftLabel,
    followText,
    (snap.sessions || []).map((s) => [
      s.id,
      s.title || '',
      s.projectName || '',
      s.runState || '',
      capsuleKindByConv.get(s.id) || '',
    ]),
  ]);
  if (sessionKey !== lastSessionSelectKey && el.sessionDropdown) {
    lastSessionSelectKey = sessionKey;
    el.sessionDropdown.innerHTML = '';

    const appendSpecialItem = (value, title, sub, selected) => {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = `session-menu-item${selected ? ' selected' : ''}`;
      btn.setAttribute('role', 'option');
      btn.setAttribute('aria-selected', String(selected));
      const main = document.createElement('div');
      main.className = 'session-menu-main';
      const t = document.createElement('div');
      t.className = 'session-menu-title';
      t.textContent = title;
      main.appendChild(t);
      if (sub) {
        const sEl = document.createElement('div');
        sEl.className = 'session-menu-sub';
        sEl.textContent = sub;
        main.appendChild(sEl);
      }
      btn.appendChild(main);
      btn.addEventListener('click', () => selectSessionByValue(value));
      el.sessionDropdown.appendChild(btn);
    };

    if (!isNewDraft && mySlotId === 'primary') {
      appendSpecialItem('__follow__', followText, '自动跟随 Antigravity 活跃对话', Boolean(snap.followLatest));
    }

    const historySessions = snap.sessions || [];
    if (historySessions.length > 0) {
      const div = document.createElement('div');
      div.className = 'session-menu-divider';
      el.sessionDropdown.appendChild(div);

      const sec = document.createElement('div');
      sec.className = 'session-menu-section';
      sec.innerHTML = '<span>历史对话</span><span class="session-menu-tip">右键管理子岛</span>';
      el.sessionDropdown.appendChild(sec);

      for (const s of historySessions) {
        const selected = !isNewDraft && !snap.followLatest && s.id === snap.activeConversationId;
        const capKind = capsuleKindByConv.get(s.id) || '';
        const isRunning = s.runState === 'RUN_STATE_RUNNING';

        const btn = document.createElement('button');
        btn.type = 'button';
        btn.className = `session-menu-item${selected ? ' selected' : ''}`;
        btn.setAttribute('role', 'option');
        btn.setAttribute('aria-selected', String(selected));
        btn.title =
          capKind === 'pinned'
            ? '左键切换 · 右键管理或关闭常驻子岛'
            : capKind === 'auto'
              ? '左键切换 · 右键升级为常驻子岛'
              : '左键切换 · 右键固定为常驻子岛';

        const dot = document.createElement('span');
        dot.className = `session-menu-dot${isRunning ? ' running' : capKind === 'pinned' ? ' pinned' : ''}`;
        btn.appendChild(dot);

        const main = document.createElement('div');
        main.className = 'session-menu-main';
        const t = document.createElement('div');
        t.className = 'session-menu-title';
        t.textContent = s.title || s.id;
        main.appendChild(t);
        if (s.projectName) {
          const sub = document.createElement('div');
          sub.className = 'session-menu-sub';
          sub.textContent = s.projectName;
          main.appendChild(sub);
        }
        btn.appendChild(main);

        if (isRunning || capKind) {
          const badges = document.createElement('div');
          badges.className = 'session-menu-badges';
          if (isRunning) {
            const b = document.createElement('span');
            b.className = 'session-menu-badge running';
            b.textContent = '运行中';
            badges.appendChild(b);
          }
          if (capKind === 'pinned') {
            const b = document.createElement('span');
            b.className = 'session-menu-badge pinned';
            b.textContent = '常驻';
            badges.appendChild(b);
          } else if (capKind === 'auto') {
            const b = document.createElement('span');
            b.className = 'session-menu-badge auto';
            b.textContent = '自动';
            badges.appendChild(b);
          }
          btn.appendChild(badges);
        }

        btn.addEventListener('click', () => selectSessionByValue(s.id));
        btn.addEventListener('contextmenu', (ev) => {
          ev.preventDefault();
          ev.stopPropagation();
          openSessionContextMenu(ev.clientX, ev.clientY, s);
        });
        el.sessionDropdown.appendChild(btn);
      }
    }
  }

  // Sync draft project selector shown cleanly inside the new-conversation empty state.
  if (el.draftProjectBar && el.draftProjectSelect) {
    el.draftProjectBar.classList.toggle('hidden', !isNewDraft);
    const projectKey = JSON.stringify([
      draftProjectId,
      projects.map((p) => [p.id, p.name]),
    ]);
    if (projectKey !== lastProjectSelectKey) {
      lastProjectSelectKey = projectKey;
      const pOpts = [`<option value="" ${!draftProjectId ? 'selected' : ''}>通用对话（不绑定项目）</option>`];
      for (const p of projects) {
        const sel = p.id === draftProjectId ? 'selected' : '';
        pOpts.push(`<option value="${escapeHtmlAttr(p.id)}" ${sel}>${escapeHtmlAttr(p.name)}</option>`);
      }
      el.draftProjectSelect.innerHTML = pOpts.join('');
    }
  }
  if (el.emptyTitle && el.emptySub) {
    if (isNewDraft) {
      el.emptyTitle.textContent = draftProject ? `在「${draftProject.name}」下新建对话` : '空白草稿';
      el.emptySub.textContent = '发送首条消息时创建对话，或从顶部列表选择历史记录继续';
    } else {
      el.emptyTitle.textContent = '已就绪，与宿主窗口实时同步';
      el.emptySub.textContent = 'Markdown · Ctrl+V 贴图/文本 · 输入 / 调起指令 · Esc 分层退出';
    }
  }

  if (Array.isArray(snap.backgroundRunning) && snap.backgroundRunning.length > 0) {
    const bgKey = JSON.stringify(
      snap.backgroundRunning.map((b) => [b.id, b.title || '', b.projectName || ''])
    );
    if (bgKey !== lastBgBannerKey || el.bgBanner.classList.contains('hidden')) {
      lastBgBannerKey = bgKey;
      el.bgBanner.innerHTML = '';
      const label = document.createElement('span');
      label.className = 'bg-banner-label';
      const dot = document.createElement('span');
      dot.className = 'bg-banner-dot';
      label.append(dot, document.createTextNode(`并发运行 (${snap.backgroundRunning.length})`));
      el.bgBanner.appendChild(label);

      for (const b of snap.backgroundRunning) {
        const chip = document.createElement('button');
        chip.type = 'button';
        chip.className = 'bg-task-chip';
        const shortTitle = (b.title || b.id).length > 20 ? `${(b.title || b.id).slice(0, 20)}…` : (b.title || b.id);
        chip.textContent = b.projectName ? `[${b.projectName}] ${shortTitle}` : shortTitle;
        chip.title = `左键切换 · 右键管理子岛：${b.title || b.id}`;
        chip.addEventListener('click', () => selectSessionByValue(b.id));
        chip.addEventListener('contextmenu', (ev) => {
          ev.preventDefault();
          ev.stopPropagation();
          openSessionContextMenu(ev.clientX, ev.clientY, b);
        });
        el.bgBanner.appendChild(chip);
      }
      el.bgBanner.classList.remove('hidden');
    }
  } else if (!el.bgBanner.classList.contains('hidden')) {
    lastBgBannerKey = '';
    el.bgBanner.innerHTML = '';
    el.bgBanner.classList.add('hidden');
  }

  if (snap.phase === 'thinking' || snap.phase === 'running_tool') {
    state.sendingPending = false;
  }
  const slotConvId = snap.activeConversationId || '';
  const visibleCards = (snap.cards || []).filter(
    (c) => !c?.conversationId || c.conversationId === slotConvId
  );
  renderCards(visibleCards);
  if (!state.visualPatchInFlight) {
    if (state.inSettings) {
      applyAppearance({
        ...(snap.settings || {}),
        theme: state.draftTheme || snap.settings?.theme || 'obsidian',
        customAccentColor: state.draftAccentColor ?? snap.settings?.customAccentColor ?? '',
        customSurfaceColor: state.draftSurfaceColor || snap.settings?.customSurfaceColor || '#121826',
        motionTier: el.settingMotionTier ? el.settingMotionTier.value : snap.settings?.motionTier || 'spring',
        panelBackdrop: el.settingPanelBackdrop
          ? el.settingPanelBackdrop.value
          : snap.settings?.panelBackdrop || 'acrylic',
        wallpaperEnabled: el.settingWallpaperEnabled
          ? el.settingWallpaperEnabled.checked
          : Boolean(snap.settings?.wallpaperEnabled),
        wallpaperOpacity: el.settingWallpaperOpacity
          ? Number(el.settingWallpaperOpacity.value) / 100
          : snap.settings?.wallpaperOpacity ?? 0.36,
        wallpaperBlur: el.settingWallpaperBlur
          ? Number(el.settingWallpaperBlur.value)
          : snap.settings?.wallpaperBlur ?? 6,
        wallpaperFit: el.settingWallpaperFit
          ? el.settingWallpaperFit.value
          : snap.settings?.wallpaperFit || 'cover',
        fontSize: el.settingFontSize ? Number(el.settingFontSize.value) || snap.settings?.fontSize : snap.settings?.fontSize,
      });
    } else {
      applyAppearance(snap.settings);
    }
  }
  syncShortcutHints();
  renderLiveThinking();
}

let lastCardsKey = '';
function renderCards(cards) {
  const key = JSON.stringify((cards || []).map((c) => [c.cardId, c.summary, (c.actions || []).map((a) => a.id)]));
  if (key === lastCardsKey) return;
  lastCardsKey = key;

  if (!cards || cards.length === 0) {
    el.panelCards.innerHTML = '';
    el.panelCards.classList.add('hidden');
    return;
  }
  el.panelCards.classList.remove('hidden');
  el.panelCards.innerHTML = '';
  for (const card of cards) {
    const wrap = document.createElement('div');
    wrap.className = 'micro-card';

    const info = document.createElement('div');
    info.className = 'micro-card-info';
    const title = document.createElement('div');
    title.className = 'micro-card-title';
    title.textContent = card.title || card.type;
    const summary = document.createElement('div');
    summary.className = 'micro-card-summary';
    summary.textContent = card.summary || '';
    info.append(title, summary);

    const actions = document.createElement('div');
    actions.className = 'micro-card-actions';
    for (const act of card.actions || []) {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = `card-btn ${act.variant || ''}`;
      btn.textContent = act.label;
      btn.addEventListener('click', async () => {
        await apiFetch(`/api/cards/${encodeURIComponent(card.cardId)}/action`, {
          method: 'POST',
          body: JSON.stringify({ actionId: act.id }),
        }).catch(() => {});
      });
      actions.appendChild(btn);
    }

    wrap.append(info, actions);
    el.panelCards.appendChild(wrap);
  }
}

function createMessageElement(msg) {
  const node = document.createElement('div');
  node.dataset.msgId = msg.id;

  if (msg.role === 'user') {
    node.className = 'msg msg-user';
    const atts = Array.isArray(msg.attachments) ? msg.attachments.filter((a) => a && a.kind === 'image' && a.url) : [];
    if (atts.length > 0) {
      const mediaWrap = document.createElement('div');
      mediaWrap.className = atts.length === 1 ? 'msg-attachments single' : 'msg-attachments';
      for (const att of atts) {
        const card = document.createElement('button');
        card.type = 'button';
        card.className = 'msg-img-card';
        card.title = `${att.name || '图片附件'}（点击查看大图）`;
        const img = document.createElement('img');
        img.alt = att.name || '图片附件';
        card.appendChild(img);
        hydrateAttachmentImage(img, card, att);
        mediaWrap.appendChild(card);
      }
      node.appendChild(mediaWrap);
    }
    if (msg.text && msg.text.trim()) {
      const textDiv = document.createElement('div');
      textDiv.className = 'msg-user-text';
      textDiv.textContent = msg.text;
      node.appendChild(textDiv);
    }
    return node;
  }

  if (msg.role === 'tool_progress') {
    // Defensive guard: never display intermediate tool execution chatter.
    node.className = 'hidden';
    return node;
  }

  if (msg.role === 'error') {
    node.className = 'msg msg-error';
    node.textContent = msg.text;
    return node;
  }

  node.className = 'msg msg-assistant';
  const meta = document.createElement('div');
  meta.className = 'msg-meta';
  const brandSpan = document.createElement('span');
  brandSpan.textContent = 'Antigravity';
  const metaRight = document.createElement('div');
  metaRight.className = 'msg-meta-right';

  const friendlyModel = formatModelName(msg.model || '');
  if (friendlyModel) {
    const modelSpan = document.createElement('span');
    modelSpan.className = 'msg-model';
    modelSpan.textContent = friendlyModel;
    if (msg.model) modelSpan.title = msg.model;
    metaRight.appendChild(modelSpan);
  }

  const copyMsgBtn = document.createElement('button');
  copyMsgBtn.type = 'button';
  copyMsgBtn.className = 'copy-msg-btn';
  copyMsgBtn.title = '复制整条回复';
  copyMsgBtn.textContent = '复制';
  copyMsgBtn.addEventListener('click', async () => {
    try {
      await navigator.clipboard.writeText(msg.text || '');
      copyMsgBtn.textContent = '已复制';
      copyMsgBtn.classList.add('copied');
      setTimeout(() => {
        copyMsgBtn.textContent = '复制';
        copyMsgBtn.classList.remove('copied');
      }, 1400);
    } catch {
      copyMsgBtn.textContent = '复制失败';
      setTimeout(() => {
        copyMsgBtn.textContent = '复制';
      }, 1400);
    }
  });
  metaRight.appendChild(copyMsgBtn);
  meta.append(brandSpan, metaRight);

  node.append(meta);

  if (msg.thinking && msg.thinking.trim()) {
    const details = document.createElement('details');
    details.className = 'inline-thought';
    const sum = document.createElement('summary');
    sum.textContent = `思考过程 · ${msg.thinkingSummary || '查看详情'}`;
    const thBody = document.createElement('div');
    thBody.className = 'inline-thought-body';
    thBody.textContent = msg.thinking;
    details.append(sum, thBody);
    node.appendChild(details);
  }

  const body = document.createElement('div');
  body.className = 'md-body';
  const { html, codeSnippets } = renderMarkdown(msg.text);
  body.innerHTML = html;

  body.querySelectorAll('.code-block').forEach((block) => {
    const idx = Number(block.dataset.codeIdx);
    const btn = block.querySelector('.copy-code-btn');
    if (btn && codeSnippets[idx] !== undefined) {
      btn.addEventListener('click', async () => {
        try {
          await navigator.clipboard.writeText(codeSnippets[idx]);
          btn.textContent = '已复制';
          btn.classList.add('copied');
          setTimeout(() => {
            btn.textContent = '复制';
            btn.classList.remove('copied');
          }, 1400);
        } catch {
          btn.textContent = '复制失败';
          setTimeout(() => {
            btn.textContent = '复制';
          }, 1400);
        }
      });
    }

    if (block.classList.contains('is-collapsible')) {
      const codeKey = `${msg.id}:${idx}`;
      const lineCount = Number(block.dataset.lineCount || 0);
      const toggleBtn = block.querySelector('.code-toggle-btn');
      const syncCollapseUi = (expanded) => {
        block.classList.toggle('is-collapsed', !expanded);
        if (toggleBtn) {
          toggleBtn.setAttribute('aria-expanded', String(expanded));
          toggleBtn.textContent = expanded ? '收起代码块 ▴' : `展开全部（${lineCount} 行）▾`;
        }
      };

      syncCollapseUi(state.expandedCodeBlocks.has(codeKey));
      if (toggleBtn) {
        toggleBtn.addEventListener('click', () => {
          const nextExpanded = block.classList.contains('is-collapsed');
          if (nextExpanded) state.expandedCodeBlocks.add(codeKey);
          else state.expandedCodeBlocks.delete(codeKey);
          syncCollapseUi(nextExpanded);
          updateTurnNav();
        });
      }
    }
  });

  body.querySelectorAll('.file-chip').forEach((chip) => {
    const filePath = chip.dataset.filePath || '';
    const isNative = Boolean(window.chrome?.webview?.postMessage);
    if (isNative && filePath) {
      chip.title = `${filePath}（单击打开 · Alt+单击定位文件 · 右键复制路径）`;
    }
    const copyChipPath = async () => {
      if (!filePath) return;
      const origTitle = chip.title;
      try {
        await navigator.clipboard.writeText(filePath);
        chip.classList.add('copied');
        chip.title = `已复制：${filePath}`;
        showComposerNotice(`已复制路径：${filePath}`, { autoHideMs: 1800 });
        setTimeout(() => {
          chip.classList.remove('copied');
          chip.title = origTitle;
        }, 1200);
      } catch {
        showComposerNotice(`路径：${filePath}`, { autoHideMs: 2400 });
      }
    };
    chip.addEventListener('click', (e) => {
      if (!filePath) return;
      if (isNative) {
        postNative({ type: 'open_file', path: filePath, reveal: Boolean(e.altKey) });
        showComposerNotice(
          e.altKey ? `已在资源管理器中定位：${filePath}` : `已请求打开：${filePath}`,
          { autoHideMs: 1800 }
        );
        return;
      }
      copyChipPath();
    });
    chip.addEventListener('contextmenu', (e) => {
      if (!filePath) return;
      e.preventDefault();
      copyChipPath();
    });
  });

  node.appendChild(body);
  return node;
}

function isConversationActive() {
  const phase = state.snapshot?.phase || 'idle';
  const runState = state.snapshot?.activeConversation?.runState || '';
  return (
    state.sendingPending ||
    phase === 'thinking' ||
    phase === 'running_tool' ||
    runState === 'RUN_STATE_RUNNING'
  );
}

function groupMessagesForRender(sortedMessages) {
  const items = [];
  let curGroup = null;
  for (const msg of sortedMessages) {
    if (!msg || msg.role === 'tool_progress') continue;
    if (msg.role === 'thought') {
      if (!curGroup) {
        curGroup = { type: 'thought_group', id: `tg-${msg.id}`, items: [msg] };
        items.push(curGroup);
      } else {
        curGroup.items.push(msg);
      }
    } else {
      curGroup = null;
      items.push({ type: 'message', id: msg.id, msg });
    }
  }
  return items;
}

function stepStatusIcon(status) {
  if (status === 'done') return '✓';
  if (status === 'in_progress') return '●';
  if (status === 'failed') return '×';
  if (status === 'skipped') return '−';
  return '○';
}

function createThoughtGroupElement(group, { isActiveGroup, expanded }) {
  const wrap = document.createElement('div');
  wrap.className = expanded ? 'thought-group is-expanded' : 'thought-group';

  const latestItem = group.items[group.items.length - 1];
  const header = document.createElement('button');
  header.type = 'button';
  header.className = 'thought-header';
  header.setAttribute('aria-expanded', String(expanded));

  const dot = document.createElement('span');
  dot.className = isActiveGroup ? 'thought-dot active' : 'thought-dot';

  const label = document.createElement('span');
  label.className = 'thought-label';
  label.textContent = isActiveGroup ? '思考中' : '思考过程';

  const count = document.createElement('span');
  count.className = 'thought-count';
  count.textContent = `${group.items.length} 步`;

  const summary = document.createElement('span');
  summary.className = 'thought-summary';
  summary.textContent = latestItem?.summary || (isActiveGroup ? '推理中' : '已完成');

  const chevron = document.createElement('span');
  chevron.className = 'thought-chevron';
  chevron.textContent = expanded ? '▾' : '▸';

  header.append(dot, label, count, summary, chevron);
  header.addEventListener('click', () => {
    const nextExpanded = !wrap.classList.contains('is-expanded');
    state.thoughtToggleState.set(group.id, nextExpanded);
    wrap.classList.toggle('is-expanded', nextExpanded);
    header.setAttribute('aria-expanded', String(nextExpanded));
    chevron.textContent = nextExpanded ? '▾' : '▸';
  });
  wrap.appendChild(header);

  const bodyWrap = document.createElement('div');
  bodyWrap.className = 'thought-body-wrap';
  const bodyInner = document.createElement('div');
  bodyInner.className = 'thought-body-inner';
  const body = document.createElement('div');
  body.className = 'thought-body';

  let latestSteps = null;
  for (let i = group.items.length - 1; i >= 0; i--) {
    if (Array.isArray(group.items[i].steps) && group.items[i].steps.length > 0) {
      latestSteps = group.items[i].steps;
      break;
    }
  }

  if (latestSteps) {
    const stepsBox = document.createElement('div');
    stepsBox.className = 'thought-steps';
    for (const s of latestSteps) {
      const row = document.createElement('div');
      row.className = `thought-step-check ${s.status}`;
      const icon = document.createElement('span');
      icon.className = 'step-icon';
      icon.textContent = stepStatusIcon(s.status);
      const title = document.createElement('span');
      title.textContent = s.title;
      row.append(icon, title);
      stepsBox.appendChild(row);
    }
    body.appendChild(stepsBox);
  }

  const timeline = document.createElement('div');
  timeline.className = 'thought-timeline';
  let lastFocus = '';
  let timelineEntries = 0;

  for (const item of group.items) {
    const focus = (item.focus || '').trim();
    const text = (item.thinking || item.text || '').trim();
    const showFocus = Boolean(focus && focus !== lastFocus);
    if (focus) lastFocus = focus;
    if (!showFocus && !text) continue;

    timelineEntries += 1;
    const stepEl = document.createElement('div');
    stepEl.className = 'thought-step-item';

    if (showFocus) {
      const fEl = document.createElement('div');
      fEl.className = 'thought-step-focus';
      fEl.textContent = focus;
      stepEl.appendChild(fEl);
    }

    if (text) {
      const tEl = document.createElement('div');
      tEl.className = 'thought-step-text';
      if (text.length > 320) {
        const preview = `${text.slice(0, 319).trimEnd()}…`;
        tEl.textContent = preview;
        const toggleBtn = document.createElement('button');
        toggleBtn.type = 'button';
        toggleBtn.className = 'thought-expand-btn';
        toggleBtn.textContent = '展开全文';
        let fullShown = false;
        toggleBtn.addEventListener('click', () => {
          fullShown = !fullShown;
          tEl.textContent = fullShown ? text : preview;
          toggleBtn.textContent = fullShown ? '收起' : '展开全文';
        });
        stepEl.append(tEl, toggleBtn);
      } else {
        tEl.textContent = text;
        stepEl.appendChild(tEl);
      }
    }

    timeline.appendChild(stepEl);
  }

  if (timelineEntries > 0) {
    body.appendChild(timeline);
  }
  bodyInner.appendChild(body);
  bodyWrap.appendChild(bodyInner);
  wrap.appendChild(bodyWrap);
  return wrap;
}

function getLatestTurnSteps(sortedMessages) {
  let lastUserIdx = -1;
  for (let i = sortedMessages.length - 1; i >= 0; i--) {
    if (sortedMessages[i]?.role === 'user') {
      lastUserIdx = i;
      break;
    }
  }
  for (let i = sortedMessages.length - 1; i > lastUserIdx; i--) {
    const m = sortedMessages[i];
    if (Array.isArray(m?.steps) && m.steps.length > 0) return m.steps;
  }
  return [];
}

function renderLiveThinking({ allowScroll = false } = {}) {
  if (!el.liveThinking) return;
  if (!isConversationActive()) {
    if (!el.liveThinking.classList.contains('hidden')) {
      el.liveThinking.classList.add('hidden');
    }
    return;
  }

  const sorted = Array.from(state.messages.values()).sort((a, b) => a.stepIndex - b.stepIndex);
  const snap = state.snapshot || {};
  let latestThoughtSummary = '';
  let lastUserIdx = -1;
  for (let i = sorted.length - 1; i >= 0; i--) {
    if (sorted[i]?.role === 'user') {
      lastUserIdx = i;
      break;
    }
  }
  for (let i = sorted.length - 1; i > lastUserIdx; i--) {
    if (sorted[i]?.role === 'thought' && sorted[i].summary) {
      latestThoughtSummary = sorted[i].summary;
      break;
    }
  }

  let title = '';
  if (snap.liveFocus) {
    title = snap.liveFocus;
  } else if (latestThoughtSummary) {
    title = latestThoughtSummary;
  } else if (state.sendingPending) {
    title = '已发送，等待宿主响应…';
  } else if (snap.phase === 'running_tool') {
    title = '正在执行步骤…';
  } else {
    title = '思考中…';
  }

  const steps = Array.isArray(snap.liveSteps) && snap.liveSteps.length > 0
    ? snap.liveSteps
    : getLatestTurnSteps(sorted);

  let sub = '';
  if (steps.length > 0) {
    const doneCount = steps.filter((s) => s.status === 'done').length;
    const active = steps.find((s) => s.status === 'in_progress');
    sub = active
      ? `步骤 ${Math.min(doneCount + 1, steps.length)}/${steps.length} · ${active.title}`
      : `已完成 ${doneCount}/${steps.length}`;
  }

  const wasHidden = el.liveThinking.classList.contains('hidden');
  const prevTitle = el.liveThinkingTitle.textContent;
  const prevSub = el.liveThinkingSub.textContent;

  el.liveThinkingTitle.textContent = title;
  if (sub) {
    el.liveThinkingSub.textContent = sub;
    el.liveThinkingSub.classList.remove('hidden');
  } else {
    el.liveThinkingSub.textContent = '';
    el.liveThinkingSub.classList.add('hidden');
  }
  el.liveThinking.classList.remove('hidden');

  if (allowScroll && (wasHidden || prevTitle !== title || prevSub !== sub)) {
    scrollToBottom({ instant: true });
  }
}

function buildRenderKey(item, { isActiveGroup, expanded }) {
  if (item.type === 'thought_group') {
    const inner = item.items
      .map(
        (m) =>
          `${m.id}:${m.summary || ''}:${m.focus || ''}:${m.thinking || ''}:${JSON.stringify(m.steps || [])}`
      )
      .join('|');
    return `tg:${item.id}:${isActiveGroup ? 1 : 0}:${expanded ? 1 : 0}:${inner}`;
  }
  const m = item.msg;
  const attUrls = Array.isArray(m.attachments) ? m.attachments.map((a) => a.url).join(',') : '';
  return `msg:${m.id}:${m.role}:${m.status}:${m.text}:${m.thinking || ''}:${attUrls}`;
}

function getLatestTurnAssistantNode() {
  if (!el.messages) return null;
  const children = Array.from(el.messages.children);
  let lastAssistantNode = null;
  for (let i = 0; i < children.length; i++) {
    const child = children[i];
    if (child.classList.contains('msg-user')) {
      lastAssistantNode = null;
    } else if (child.classList.contains('msg-assistant')) {
      lastAssistantNode = child;
    }
  }
  return lastAssistantNode;
}

function getLatestAssistantSignature() {
  const sorted = Array.from(state.messages.values()).sort((a, b) => a.stepIndex - b.stepIndex);
  for (let i = sorted.length - 1; i >= 0; i--) {
    const m = sorted[i];
    if (m?.role === 'user') return '';
    if (m?.role === 'assistant' && m.text && m.text.trim()) {
      return `${m.id}:${m.text.length}`;
    }
  }
  return '';
}

function scrollToLatestAssistantStart({ instant = true } = {}) {
  const apply = () => {
    if (!el.chatView) return;
    const target = getLatestTurnAssistantNode();
    if (!target) {
      scrollToBottom({ instant });
      return;
    }
    target.scrollIntoView({ block: 'start', behavior: instant ? 'instant' : 'smooth' });
    requestAnimationFrame(() => {
      if (!el.chatView) return;
      const maxScroll = Math.max(0, el.chatView.scrollHeight - el.chatView.clientHeight);
      const targetTop = Math.min(Math.max(0, target.offsetTop - 10), maxScroll);
      if (Math.abs(el.chatView.scrollTop - targetTop) > 4) {
        if (instant) {
          const prevBehavior = el.chatView.style.scrollBehavior;
          el.chatView.style.scrollBehavior = 'auto';
          el.chatView.scrollTop = targetTop;
          el.chatView.style.scrollBehavior = prevBehavior;
        } else {
          el.chatView.scrollTo({ top: targetTop, behavior: 'smooth' });
        }
      }
      updateTurnNav();
    });
  };
  requestAnimationFrame(apply);
}

const nodeRenderKeys = new WeakMap();
const seenRenderIds = new Set();

function syncMessageListDom({ forceScroll = false, scrollMode = 'auto' } = {}) {
  const distanceFromBottom = el.chatView.scrollHeight - el.chatView.scrollTop - el.chatView.clientHeight;
  const atBottom = distanceFromBottom <= 36;
  const prevLastAssistantId = state.lastAssistantRenderId;
  const prevScrollTop = el.chatView.scrollTop;

  const sorted = Array.from(state.messages.values()).sort((a, b) => a.stepIndex - b.stepIndex);
  const items = groupMessagesForRender(sorted);

  if (items.length === 0) {
    el.messages.innerHTML = '';
    el.emptyState.classList.remove('hidden');
    state.lastAssistantRenderId = '';
    renderLiveThinking({ allowScroll: forceScroll || atBottom });
    return;
  }
  el.emptyState.classList.add('hidden');

  const existingById = new Map();
  for (const child of Array.from(el.messages.children)) {
    if (child.dataset.renderId) {
      existingById.set(child.dataset.renderId, child);
    }
  }

  const active = isConversationActive();
  const nextNodes = [];
  let domChanged = false;

  items.forEach((item, idx) => {
    const isLast = idx === items.length - 1;
    const isActiveGroup = item.type === 'thought_group' && isLast && active;
    const expanded =
      item.type === 'thought_group'
        ? state.thoughtToggleState.has(item.id)
          ? state.thoughtToggleState.get(item.id)
          : isActiveGroup
        : false;

    const key = buildRenderKey(item, { isActiveGroup, expanded: false });
    const existing = existingById.get(item.id);
    if (existing && nodeRenderKeys.get(existing) === key) {
      if (item.type === 'thought_group') {
        existing.classList.toggle('is-expanded', expanded);
        const hdr = existing.querySelector('.thought-header');
        const chv = existing.querySelector('.thought-chevron');
        if (hdr) hdr.setAttribute('aria-expanded', String(expanded));
        if (chv) chv.textContent = expanded ? '▾' : '▸';
      }
      nextNodes.push(existing);
      return;
    }

    domChanged = true;
    const fresh =
      item.type === 'thought_group'
        ? createThoughtGroupElement(item, { isActiveGroup, expanded })
        : createMessageElement(item.msg);
    fresh.dataset.renderId = item.id;
    if (!seenRenderIds.has(item.id)) {
      seenRenderIds.add(item.id);
      if (item.type !== 'thought_group') {
        fresh.classList.add('msg-enter');
      }
    }
    nodeRenderKeys.set(fresh, key);
    nextNodes.push(fresh);
  });

  // Remove stale nodes and patch order minimally so loaded images never flicker.
  const keepSet = new Set(nextNodes);
  for (const child of Array.from(el.messages.children)) {
    if (!keepSet.has(child)) {
      el.messages.removeChild(child);
      domChanged = true;
    }
  }

  nextNodes.forEach((node, idx) => {
    const curAtIdx = el.messages.children[idx];
    if (curAtIdx !== node) {
      el.messages.insertBefore(node, curAtIdx || null);
      domChanged = true;
    }
  });

  const latestTurnAssistant = getLatestTurnAssistantNode();
  const nextLastAssistantId = latestTurnAssistant?.dataset.renderId || '';
  const latestSig = getLatestAssistantSignature();

  if (!state.panelExpanded && latestSig && latestSig !== state.lastSeenAssistantSig) {
    state.pendingRevealLatestReply = true;
  }

  let allowLiveThinkingScroll = false;
  if (scrollMode === 'assistant_start') {
    scrollToLatestAssistantStart({ instant: true });
    if (state.panelExpanded && latestSig) {
      state.lastSeenAssistantSig = latestSig;
      state.pendingRevealLatestReply = false;
    }
  } else if (forceScroll) {
    scrollToBottom({ instant: true });
    allowLiveThinkingScroll = true;
  } else if (domChanged) {
    if (latestTurnAssistant) {
      const isNewTurnAssistant = nextLastAssistantId !== prevLastAssistantId;
      const anchorTop = Math.max(0, latestTurnAssistant.offsetTop - 10);
      if (isNewTurnAssistant && atBottom) {
        // Anchor at the start of the new AI reply (short replies clamp naturally to bottom).
        scrollToLatestAssistantStart({ instant: true });
      } else if (atBottom) {
        const fitsInViewport = latestTurnAssistant.offsetHeight <= Math.max(120, el.chatView.clientHeight - 36);
        const userExplicitlyScrolledPastStart = prevScrollTop > anchorTop + 24;
        if (fitsInViewport || userExplicitlyScrolledPastStart) {
          scrollToBottom({ instant: true });
        }
      }
    } else if (atBottom) {
      scrollToBottom({ instant: true });
      allowLiveThinkingScroll = true;
    }
  } else if (!latestTurnAssistant && atBottom) {
    allowLiveThinkingScroll = true;
  }

  state.lastAssistantRenderId = nextLastAssistantId;
  if (state.panelExpanded && latestSig) {
    state.lastSeenAssistantSig = latestSig;
  }

  renderLiveThinking({ allowScroll: allowLiveThinkingScroll });
  requestAnimationFrame(updateTurnNav);
}

function getAssistantMessageNodes() {
  if (!el.messages) return [];
  return Array.from(el.messages.querySelectorAll(':scope > .msg-assistant'));
}

function updateTurnNav() {
  if (!el.turnNav || !el.chatView) return;
  const nodes = getAssistantMessageNodes();
  const isScrollable = el.chatView.scrollHeight > el.chatView.clientHeight + 40;
  if (nodes.length <= 1 || !isScrollable) {
    el.turnNav.classList.add('hidden');
    return;
  }

  const probeY = el.chatView.scrollTop + 28;
  let activeIdx = 0;
  for (let i = 0; i < nodes.length; i++) {
    if (nodes[i].offsetTop <= probeY) {
      activeIdx = i;
    } else {
      break;
    }
  }
  el.turnNavCounter.textContent = `${activeIdx + 1}/${nodes.length}`;
  el.turnNav.classList.remove('hidden');
}

function jumpAssistantTurn(delta) {
  const nodes = getAssistantMessageNodes();
  if (nodes.length === 0 || !el.chatView) {
    showComposerNotice('当前对话暂无可跳转的 AI 回复');
    return;
  }

  const curTop = el.chatView.scrollTop;
  let targetIdx = 0;
  if (delta < 0) {
    // Find nearest previous assistant turn strictly above current scroll position.
    targetIdx = 0;
    for (let i = nodes.length - 1; i >= 0; i--) {
      if (nodes[i].offsetTop < curTop - 14) {
        targetIdx = i;
        break;
      }
    }
  } else {
    // Find nearest next assistant turn below current scroll position.
    targetIdx = nodes.length - 1;
    for (let i = 0; i < nodes.length; i++) {
      if (nodes[i].offsetTop > curTop + 24) {
        targetIdx = i;
        break;
      }
    }
  }

  const target = nodes[targetIdx];
  if (!target) return;
  target.scrollIntoView({ block: 'start', behavior: 'smooth' });
  requestAnimationFrame(() => {
    if (!el.chatView) return;
    el.chatView.scrollTo({
      top: Math.max(0, target.offsetTop - 8),
      behavior: 'smooth',
    });
  });
  target.classList.remove('msg-jump-highlight');
  void target.offsetWidth;
  target.classList.add('msg-jump-highlight');
  setTimeout(() => target.classList.remove('msg-jump-highlight'), 650);
  if (el.turnNavCounter) {
    el.turnNavCounter.textContent = `${targetIdx + 1}/${nodes.length}`;
  }
}

function renderAllMessages() {
  syncMessageListDom({ scrollMode: 'assistant_start' });
}

function upsertMessages(list) {
  if (!Array.isArray(list) || list.length === 0) return;
  let changed = false;
  for (const msg of list) {
    const prev = state.messages.get(msg.id);
    if (isSameMessage(prev, msg)) {
      continue;
    }
    changed = true;
    state.messages.set(msg.id, msg);
  }
  if (changed) {
    state.sendingPending = false;
    syncMessageListDom({ forceScroll: false });
  }
}

function scrollToBottom({ instant = false } = {}) {
  requestAnimationFrame(() => {
    if (instant) {
      const prevBehavior = el.chatView.style.scrollBehavior;
      el.chatView.style.scrollBehavior = 'auto';
      el.chatView.scrollTop = el.chatView.scrollHeight;
      el.chatView.style.scrollBehavior = prevBehavior;
    } else {
      el.chatView.scrollTop = el.chatView.scrollHeight;
    }
  });
}

function renderContextChip() {
  if (!el.composerContext) return;
  const chip = state.contextChip;
  if (!chip || chip.dismissed || !chip.text) {
    el.composerContext.classList.add('hidden');
    el.composerContext.innerHTML = '';
    return;
  }
  el.composerContext.classList.remove('hidden');
  el.composerContext.innerHTML = '';

  const wrap = document.createElement('div');
  wrap.className = chip.enabled ? 'ctx-chip active' : 'ctx-chip';
  wrap.title = chip.enabled
    ? `发送时附带来源窗口上下文：${chip.text}（点击取消）`
    : `点击附带来源窗口上下文：${chip.text}`;

  const badge = document.createElement('span');
  badge.className = 'ctx-chip-badge';
  badge.textContent = chip.enabled ? '✓ 上下文' : '+ 上下文';

  const label = document.createElement('span');
  label.className = 'ctx-chip-label';
  label.textContent = chip.displayText || chip.text;

  const dismiss = document.createElement('button');
  dismiss.type = 'button';
  dismiss.className = 'ctx-chip-dismiss';
  dismiss.title = '隐藏来源窗口上下文';
  dismiss.textContent = '×';
  dismiss.addEventListener('click', (ev) => {
    ev.stopPropagation();
    chip.enabled = false;
    chip.dismissed = true;
    renderContextChip();
  });

  wrap.addEventListener('click', () => {
    chip.enabled = !chip.enabled;
    renderContextChip();
    el.promptInput.focus({ preventScroll: true });
  });

  wrap.append(badge, label, dismiss);
  el.composerContext.appendChild(wrap);
}

function updatePrevWindowContext(prevCtx) {
  if (!prevCtx || typeof prevCtx !== 'object') return;
  const proc = String(prevCtx.process || '').trim();
  const title = String(prevCtx.title || '').trim();
  if (!proc && !title) return;
  const cleanProc = proc.replace(/\.exe$/i, '');
  const parts = [];
  if (cleanProc) parts.push(cleanProc);
  if (title) parts.push(title);
  const fullText = parts.join(' · ').slice(0, 200);
  const displayText = fullText.length > 48 ? `${fullText.slice(0, 48)}…` : fullText;

  if (state.contextChip && state.contextChip.text === fullText && !state.contextChip.dismissed) {
    return;
  }
  state.contextChip = {
    label: '来源窗口',
    text: fullText,
    displayText,
    enabled: false,
    dismissed: false,
  };
  renderContextChip();
}

function renderComposerExtras() {
  renderContextChip();
  if (state.pendingAttachments.length === 0) {
    el.composerAttachments.classList.add('hidden');
    el.composerAttachments.innerHTML = '';
  } else {
    el.composerAttachments.classList.remove('hidden');
    el.composerAttachments.innerHTML = '';
    state.pendingAttachments.forEach((att, idx) => {
      if (att.type === 'image') {
        const card = document.createElement('div');
        card.className = 'att-card-img';
        const img = document.createElement('img');
        img.src = att.previewUrl;
        img.alt = att.name || '截图预览';
        img.title = `${att.name || '截图'}（点击查看大图）`;
        img.addEventListener('click', () => openLightbox(att.previewUrl, att.name || '待发送截图'));
        const rm = document.createElement('button');
        rm.type = 'button';
        rm.className = 'att-card-remove';
        rm.title = '移除图片';
        rm.textContent = '×';
        rm.addEventListener('click', (ev) => {
          ev.stopPropagation();
          state.pendingAttachments.splice(idx, 1);
          renderComposerExtras();
        });
        card.append(img, rm);
        el.composerAttachments.appendChild(card);
        return;
      }

      const item = document.createElement('div');
      item.className = 'att-thumb';
      item.title = att.name || '文本附件';
      const nameSpan = document.createElement('span');
      nameSpan.textContent = att.name || '附件';
      const metaSpan = document.createElement('span');
      metaSpan.className = 'att-file-meta';
      if (att.type === 'text' && att.text) {
        metaSpan.textContent = `${att.text.length} 字符`;
      }
      const rm = document.createElement('button');
      rm.type = 'button';
      rm.className = 'att-remove';
      rm.title = '移除附件';
      rm.textContent = '×';
      rm.addEventListener('click', () => {
        state.pendingAttachments.splice(idx, 1);
        renderComposerExtras();
      });
      item.append(nameSpan);
      if (metaSpan.textContent) item.append(metaSpan);
      item.append(rm);
      el.composerAttachments.appendChild(item);
    });
  }
}

function autoResizePrompt() {
  el.promptInput.style.height = 'auto';
  el.promptInput.style.height = `${Math.min(110, Math.max(24, el.promptInput.scrollHeight))}px`;
}

async function sendMessage() {
  if (state.sendingPending || el.btnSend.disabled) return;
  const rawInput = el.promptInput.value;
  const text = rawInput.trim();
  const attachments = state.pendingAttachments.map((a) => ({
    type: a.type,
    mimeType: a.mimeType,
    dataBase64: a.dataBase64,
    text: a.text,
    name: a.name,
  }));

  if (!text && attachments.length === 0) return;

  const estimatedBytes =
    text.length * 3 +
    attachments.reduce(
      (sum, a) => sum + (a.dataBase64 ? a.dataBase64.length : 0) + (a.text ? a.text.length * 3 : 0),
      0
    );
  if (estimatedBytes > 15 * 1024 * 1024) {
    showComposerNotice('附件总大小超出 15 MB 限制，请移除部分图片后重试', { isError: true, autoHideMs: 4200 });
    return;
  }

  const contextChips =
    state.contextChip && state.contextChip.enabled && !state.contextChip.dismissed && state.contextChip.text
      ? [{ label: state.contextChip.label, text: state.contextChip.text, enabled: true }]
      : [];

  const sentSlotId = mySlotId;
  const sentConvId = state.snapshot?.activeConversationId || '';
  const sentAttCount = state.pendingAttachments.length;

  el.btnSend.disabled = true;
  state.sendingPending = true;
  scrollToBottom({ instant: true });
  renderLiveThinking({ allowScroll: true });
  try {
    const selectedProjectId = !sentConvId
      ? (el.draftProjectSelect ? el.draftProjectSelect.value : state.snapshot?.draftProjectId || '')
      : '';
    const sent = await apiFetch('/api/messages', {
      method: 'POST',
      body: JSON.stringify({
        slotId: sentSlotId,
        conversationId: sentConvId,
        projectId: selectedProjectId,
        text,
        attachments,
        contextChips,
      }),
    });
    const curConvId = state.snapshot?.activeConversationId || '';
    const sameContext = mySlotId === sentSlotId && curConvId === sentConvId;
    if (sameContext && sent?.conversationId && state.snapshot) {
      state.snapshot.activeConversationId = sent.conversationId;
      state.activeConvId = sent.conversationId;
    }
    if (sameContext && el.promptInput.value === rawInput) {
      el.promptInput.value = '';
      autoResizePrompt();
    }
    if (sameContext && state.pendingAttachments.length === sentAttCount) {
      state.pendingAttachments = [];
    }
    if (sameContext && state.contextChip) {
      state.contextChip.enabled = false;
    }
    if (sameContext) {
      renderComposerExtras();
      if (state.snapshot && (state.snapshot.phase === 'idle' || state.snapshot.phase === 'replied')) {
        state.snapshot.phase = 'thinking';
      }
    }
    state.sendingPending = false;
    renderLiveThinking({ allowScroll: true });
  } catch (err) {
    state.sendingPending = false;
    renderLiveThinking();
    showComposerNotice(`发送失败：${err.message}`, { isError: true, autoHideMs: 5000 });
  } finally {
    el.btnSend.disabled = false;
    el.promptInput.focus({ preventScroll: true });
  }
}

function inferImageMimeType(file) {
  const raw = String(file?.type || '').toLowerCase();
  if (ALLOWED_IMAGE_MIME.has(raw)) return raw;
  const name = String(file?.name || '').toLowerCase();
  const dot = name.lastIndexOf('.');
  if (dot >= 0) {
    return EXT_TO_MIME[name.slice(dot)] || '';
  }
  return '';
}

function addImageFileAsAttachment(file, fallbackName = '截图.png') {
  if (!file) return false;
  const mimeType = inferImageMimeType(file);
  if (!mimeType) return false;
  if (typeof file.size === 'number' && (file.size <= 0 || file.size > MAX_ATTACHMENT_BYTES)) {
    return false;
  }
  const reader = new FileReader();
  reader.onload = () => {
    const dataUrl = String(reader.result || '');
    if (!dataUrl) return;
    state.pendingAttachments.push({
      type: 'image',
      mimeType,
      dataBase64: dataUrl,
      previewUrl: dataUrl,
      name: file.name || fallbackName,
    });
    renderComposerExtras();
  };
  reader.readAsDataURL(file);
  return true;
}

function isSupportedTextFile(file) {
  if (!file) return false;
  const mime = String(file.type || '').toLowerCase();
  if (mime.startsWith('text/') || mime === 'application/json' || mime === 'application/xml' || mime === 'application/javascript') {
    return true;
  }
  const name = String(file.name || '').toLowerCase();
  const dot = name.lastIndexOf('.');
  return dot >= 0 && TEXT_FILE_EXTS.has(name.slice(dot));
}

function addTextFileAsAttachment(file) {
  if (!isSupportedTextFile(file)) return false;
  if (typeof file.size === 'number' && (file.size <= 0 || file.size > MAX_TEXT_FILE_BYTES)) {
    showComposerNotice(`文本文件 ${file.name || ''} 超出 512 KB 上限`, { isError: true });
    return true;
  }
  const reader = new FileReader();
  reader.onload = () => {
    const raw = String(reader.result || '');
    if (!raw.trim()) return;
    const truncated = raw.length > MAX_TEXT_PREVIEW_CHARS;
    const text = truncated ? `${raw.slice(0, MAX_TEXT_PREVIEW_CHARS)}\n…（已截断）` : raw;
    state.pendingAttachments.push({
      type: 'text',
      name: file.name || '文本片段.txt',
      text,
    });
    renderComposerExtras();
    showComposerNotice(
      truncated
        ? `已附加文本 ${file.name || ''}（超长已截取前 ${MAX_TEXT_PREVIEW_CHARS} 字符）`
        : `已附加文本：${file.name || ''}`
    );
  };
  reader.readAsText(file, 'utf-8');
  return true;
}

function addFileAsAttachment(file, fallbackImageName = '截图.png') {
  if (!file) return false;
  if (addImageFileAsAttachment(file, fallbackImageName)) return true;
  return addTextFileAsAttachment(file);
}

function setSideDockUi(active, edge = 'right') {
  state.isSideDock = Boolean(active);
  state.sidePanelEdge = edge === 'left' ? 'left' : 'right';
  if (el.shell) {
    el.shell.classList.toggle('mode-side-dock', state.isSideDock);
  }
  if (el.btnSideDock) {
    el.btnSideDock.classList.toggle('active', state.isSideDock);
    el.btnSideDock.setAttribute('aria-pressed', String(state.isSideDock));
  }
  syncShortcutHints();
  requestAnimationFrame(updateTurnNav);
}

function requestToggleSideDock() {
  if (window.chrome?.webview?.postMessage) {
    postNative({ type: 'toggle_side_dock' });
  } else {
    setSideDockUi(!state.isSideDock, state.sidePanelEdge);
  }
}

function syncShortcutHints() {
  const sc = resolveShortcuts(state.snapshot?.settings);
  const fmt = (key, base) => {
    const k = sc[key];
    return k ? `${base} (${k})` : base;
  };
  if (el.dragHandle) {
    el.dragHandle.title = fmt('toggleSideDock', '拖拽调整位置或尺寸（任务栏仅调尺寸）· 双击切换侧边停靠栏');
  }
  if (el.btnSideDock) {
    const base = state.isSideDock ? '退出侧边停靠栏（拖拽可调宽高或换边）' : '切换侧边停靠栏';
    el.btnSideDock.title = fmt('toggleSideDock', base);
  }
  if (el.btnPin) {
    el.btnPin.title = fmt('togglePin', '保持面板展开（失焦不自动收起）');
  }
  if (el.btnFocusHost) {
    el.btnFocusHost.title = fmt('focusHost', '切回 Antigravity 主窗口');
  }
  if (el.btnSettings) {
    el.btnSettings.title = fmt('openSettings', '偏好设置');
  }
  if (el.btnNewSession) {
    el.btnNewSession.title = fmt('newSession', '重置当前槽位为空白草稿');
  }
  if (el.btnPrevReply) {
    el.btnPrevReply.title = fmt('prevReply', '上一条 AI 回复');
  }
  if (el.btnNextReply) {
    el.btnNextReply.title = fmt('nextReply', '下一条 AI 回复');
  }
}

function stopShortcutRecording({ restoreText = '' } = {}) {
  const prevTarget = state.recordingTarget;
  state.recordingTarget = null;
  if (el.settingHotkey) el.settingHotkey.classList.remove('recording');
  if (el.btnRecordHotkey) el.btnRecordHotkey.textContent = '录制';
  if (prevTarget === 'global' && restoreText && el.hotkeyHint) {
    el.hotkeyHint.textContent = restoreText;
  } else if (prevTarget && prevTarget !== 'global' && restoreText && el.shortcutsHint) {
    el.shortcutsHint.textContent = restoreText;
  }
  renderShortcutSettings();
  syncNativeOverlayState();
}

function renderShortcutSettings() {
  if (!el.shortcutsList) return;
  const globalHotkey = el.settingHotkey?.value || state.snapshot?.settings?.hotkey || 'Alt+Q';
  const conflicts = findShortcutConflicts(globalHotkey, state.draftShortcuts);
  const conflictMap = new Map(conflicts.map((c) => [c.key, c]));

  el.shortcutsList.innerHTML = '';
  let lastGroup = '';

  for (const def of SHORTCUT_DEFINITIONS) {
    if (def.group !== lastGroup) {
      lastGroup = def.group;
      const gTitle = document.createElement('div');
      gTitle.className = 'shortcut-group-title';
      gTitle.textContent = def.group;
      el.shortcutsList.appendChild(gTitle);
    }

    const row = document.createElement('div');
    row.className = 'shortcut-row';
    row.title = def.desc;

    const meta = document.createElement('div');
    meta.className = 'shortcut-meta';
    const nameEl = document.createElement('div');
    nameEl.className = 'shortcut-name';
    nameEl.textContent = def.label;
    meta.appendChild(nameEl);

    const controls = document.createElement('div');
    controls.className = 'shortcut-controls';

    const isRecording = state.recordingTarget === def.key;
    const conflict = conflictMap.get(def.key);

    const input = document.createElement('input');
    input.type = 'text';
    input.readOnly = true;
    input.className = 'shortcut-key-input';
    if (isRecording) input.classList.add('recording');
    if (conflict) input.classList.add('conflict');
    input.value = isRecording ? '请按键...' : state.draftShortcuts[def.key] || '未设置';
    if (conflict) {
      input.title = `与「${conflict.conflictWith}」冲突`;
    }

    const btnRec = document.createElement('button');
    btnRec.type = 'button';
    btnRec.className = 'action-btn compact-btn';
    btnRec.textContent = isRecording ? '取消' : '录制';
    btnRec.addEventListener('click', () => {
      if (state.recordingTarget === def.key) {
        stopShortcutRecording({ restoreText: '已取消本次录制' });
        return;
      }
      state.recordingTarget = def.key;
      if (el.settingHotkey) el.settingHotkey.classList.remove('recording');
      if (el.btnRecordHotkey) el.btnRecordHotkey.textContent = '录制';
      if (el.shortcutsHint) {
        el.shortcutsHint.textContent = `正在录制「${def.label}」，请按下组合键（Esc 取消）`;
      }
      renderShortcutSettings();
      syncNativeOverlayState();
    });

    const btnClear = document.createElement('button');
    btnClear.type = 'button';
    btnClear.className = 'ghost-btn compact-btn';
    btnClear.textContent = '清空';
    btnClear.addEventListener('click', () => {
      state.recordingTarget = null;
      state.draftShortcuts[def.key] = '';
      if (el.shortcutsHint) el.shortcutsHint.textContent = `已禁用「${def.label}」（需点击应用生效）`;
      renderShortcutSettings();
      syncNativeOverlayState();
    });

    const btnReset = document.createElement('button');
    btnReset.type = 'button';
    btnReset.className = 'ghost-btn compact-btn';
    btnReset.textContent = '默认';
    btnReset.addEventListener('click', () => {
      state.recordingTarget = null;
      state.draftShortcuts[def.key] = def.defaultValue;
      if (el.shortcutsHint) el.shortcutsHint.textContent = `已恢复「${def.label}」默认 (${def.defaultValue})，需点击应用生效`;
      renderShortcutSettings();
      syncNativeOverlayState();
    });

    controls.append(input, btnRec, btnClear, btnReset);
    row.append(meta, controls);
    el.shortcutsList.appendChild(row);
  }

  if (conflicts.length > 0 && el.shortcutsHint) {
    el.shortcutsHint.textContent = `快捷键 ${conflicts[0].hotkey} 与「${conflicts[0].conflictWith}」冲突，请调整后再应用`;
  }
}

function populateSettingsForm(s) {
  if (!s) return;
  el.settingHotkey.value = s.hotkey || 'Alt+Q';
  state.draftShortcuts = resolveShortcuts(s);
  state.recordingTarget = null;
  el.settingHotkey.classList.remove('recording');
  el.btnRecordHotkey.textContent = '录制';
  state.draftTheme = s.theme || 'obsidian';
  state.draftAccentColor = s.customAccentColor || '';
  state.draftSurfaceColor = s.customSurfaceColor || '#121826';
  if (el.themePicker) {
    el.themePicker.querySelectorAll('.theme-card').forEach((btn) => {
      const isActive = btn.dataset.themeVal === state.draftTheme;
      btn.classList.toggle('active', isActive);
      btn.setAttribute('aria-checked', isActive ? 'true' : 'false');
    });
  }
  if (el.settingCustomAccent) {
    el.settingCustomAccent.value = state.draftAccentColor || '#5b89d6';
  }
  if (el.customAccentHex) {
    el.customAccentHex.textContent = state.draftAccentColor ? state.draftAccentColor.toUpperCase() : '预设默认';
  }
  if (el.accentSwatches) {
    el.accentSwatches.querySelectorAll('.accent-dot').forEach((dot) => {
      dot.classList.toggle('active', Boolean(state.draftAccentColor) && dot.dataset.color === state.draftAccentColor);
    });
  }
  if (el.settingCustomSurface) {
    el.settingCustomSurface.value = state.draftSurfaceColor;
  }
  if (el.customSurfaceHex) {
    el.customSurfaceHex.textContent = state.draftSurfaceColor.toUpperCase();
  }
  if (el.settingWallpaperEnabled) {
    el.settingWallpaperEnabled.checked = Boolean(s.wallpaperEnabled);
  }
  const wpOpacityPct = Math.round((s.wallpaperOpacity ?? 0.36) * 100);
  if (el.settingWallpaperOpacity) el.settingWallpaperOpacity.value = String(wpOpacityPct);
  if (el.wallpaperOpacityVal) el.wallpaperOpacityVal.textContent = String(wpOpacityPct);
  const wpBlur = Math.round(s.wallpaperBlur ?? 6);
  if (el.settingWallpaperBlur) el.settingWallpaperBlur.value = String(wpBlur);
  if (el.wallpaperBlurVal) el.wallpaperBlurVal.textContent = String(wpBlur);
  if (el.settingWallpaperFit) el.settingWallpaperFit.value = s.wallpaperFit || 'cover';
  if (s.wallpaperVersion > 0 && !currentWallpaperBlobUrl) {
    refreshWallpaperImage(s.wallpaperVersion, { showInLayer: Boolean(s.wallpaperEnabled) });
  }
  if (el.settingMotionTier) el.settingMotionTier.value = s.motionTier || 'spring';
  if (el.settingPanelBackdrop) el.settingPanelBackdrop.value = s.panelBackdrop || 'acrylic';
  if (el.settingStartupSessionMode) el.settingStartupSessionMode.value = s.startupSessionMode || 'standby';
  if (el.settingDockMode) el.settingDockMode.value = s.dockMode || 'edge';
  el.settingExpandMode.value = s.expandMode || 'top_drop';
  el.settingMonitorMode.value = s.monitorMode || 'active';
  el.settingApprovalMode.value = s.approvalMode || 'host_default';
  el.settingApprovalRules.value = (s.approvalRules || []).join('\n');
  el.customRulesBox.classList.toggle('hidden', el.settingApprovalMode.value !== 'custom_rules');
  el.settingFontSize.value = String(s.fontSize || 13);
  el.fontSizeVal.textContent = el.settingFontSize.value;
  el.settingOpacity.value = String(Math.round((s.opacity ?? 1.0) * 100));
  el.opacityVal.textContent = el.settingOpacity.value;
  el.settingAnimFps.value = String(s.animationFps || 120);
  el.animFpsVal.textContent = el.settingAnimFps.value;
  el.settingNotifyComplete.checked = s.notifyOnTurnComplete !== false;
  if (el.settingNotifySound) el.settingNotifySound.checked = s.notifySoundOnComplete !== false;
  el.settingFullscreenHide.checked = s.fullscreenAutoHide !== false;
  if (el.settingCapsulePeek) el.settingCapsulePeek.checked = Boolean(s.capsuleAutoPeek);
  if (el.settingMultiCapsule) {
    el.settingMultiCapsule.checked = s.multiCapsuleEnabled !== false;
  }
  if (el.multiCapsuleOptions) {
    el.multiCapsuleOptions.classList.toggle('disabled', s.multiCapsuleEnabled === false);
  }
  if (el.settingMaxAutoCapsules) {
    el.settingMaxAutoCapsules.value = String(s.maxAutoCapsules || 3);
  }
  if (el.settingReclaimMode) {
    el.settingReclaimMode.value = s.satelliteReclaimMode || 'burn_after_read';
  }
  if (el.autoCloseSecBox && el.settingReclaimMode) {
    el.autoCloseSecBox.classList.toggle('hidden', el.settingReclaimMode.value !== 'auto_timer');
  }
  if (el.settingAutoCloseSec) {
    el.settingAutoCloseSec.value = String(s.satelliteAutoCloseSec || 180);
  }
  renderShortcutSettings();
  syncNativeOverlayState();
}

function toggleSettings(show) {
  state.inSettings = show;
  if (show) closeSlashMenu();
  if (!show && state.recordingTarget !== null) {
    stopShortcutRecording();
  }
  el.settingsView.classList.toggle('hidden', !show);
  if (el.chatStage) el.chatStage.classList.toggle('hidden', show);
  el.composer.classList.toggle('hidden', show);
  if (show && state.snapshot?.settings) {
    populateSettingsForm(state.snapshot.settings);
    el.settingsStatus.textContent = '';
  } else if (!show) {
    if (state.snapshot?.settings) {
      applyAppearance(state.snapshot.settings);
    }
    const latestSig = getLatestAssistantSignature();
    if (state.pendingRevealLatestReply || (latestSig && latestSig !== state.lastSeenAssistantSig)) {
      state.pendingRevealLatestReply = false;
      state.lastSeenAssistantSig = latestSig;
      requestAnimationFrame(() => scrollToLatestAssistantStart({ instant: true }));
    }
    requestAnimationFrame(updateTurnNav);
    el.promptInput.focus({ preventScroll: true });
  }
}

function setPinnedState(nextPinned) {
  state.isPinned = Boolean(nextPinned);
  el.btnPin.classList.toggle('active', state.isPinned);
  el.btnPin.setAttribute('aria-pressed', String(state.isPinned));
  postNative({ type: 'set_pinned', pinned: state.isPinned });
}

async function createNewQuickSession() {
  try {
    const data = await apiFetch('/api/sessions/select', {
      method: 'POST',
      body: JSON.stringify({ slotId: mySlotId, newDraft: true }),
    });
    if (data) {
      state.thoughtToggleState.clear();
      state.expandedCodeBlocks.clear();
      state.sendingPending = false;
      state.activeConvId = '';
      state.messages.clear();
      if (state.snapshot) {
        state.snapshot.activeConversationId = '';
        state.snapshot.activeConversation = null;
        state.snapshot.isNewDraft = true;
        renderStatus(state.snapshot);
      }
      renderAllMessages();
    }
    toggleSettings(false);
    el.promptInput.focus({ preventScroll: true });
  } catch (err) {
    showComposerNotice(err?.message || '重置空白草稿失败', { isError: true });
  }
}

function closeSlashMenu() {
  if (!state.slashOpen && el.slashMenu?.classList.contains('hidden')) return;
  state.slashOpen = false;
  state.slashTrigger = null;
  state.slashItems = [];
  state.slashActiveIdx = 0;
  if (el.slashMenu) {
    el.slashMenu.classList.add('hidden');
    el.slashMenu.innerHTML = '';
  }
  syncNativeOverlayState();
}

function renderSlashMenu() {
  if (!el.slashMenu) return;
  if (!state.slashOpen || state.slashItems.length === 0) {
    closeSlashMenu();
    return;
  }

  el.slashMenu.innerHTML = '';
  const header = document.createElement('div');
  header.className = 'slash-menu-header';
  header.innerHTML = '<span>快捷功能</span><span>↑↓ 选择 · Enter / Tab 执行 · Esc 关闭</span>';
  el.slashMenu.appendChild(header);

  state.slashItems.forEach((cmd, idx) => {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = idx === state.slashActiveIdx ? 'slash-item active' : 'slash-item';
    btn.setAttribute('role', 'option');
    btn.setAttribute('aria-selected', String(idx === state.slashActiveIdx));

    const main = document.createElement('div');
    main.className = 'slash-item-main';

    const top = document.createElement('div');
    top.className = 'slash-item-top';
    const cmdSpan = document.createElement('span');
    cmdSpan.className = 'slash-cmd';
    cmdSpan.textContent = cmd.command;
    const titleSpan = document.createElement('span');
    titleSpan.className = 'slash-title';
    titleSpan.textContent = cmd.title;
    top.append(cmdSpan, titleSpan);

    const desc = document.createElement('div');
    desc.className = 'slash-desc';
    desc.textContent = cmd.desc;
    main.append(top, desc);

    const activeShortcuts = resolveShortcuts(state.snapshot?.settings);
    const shortcutText = cmd.shortcutKey ? activeShortcuts[cmd.shortcutKey] || '' : '';
    const badge = document.createElement('span');
    badge.className = shortcutText ? 'slash-shortcut' : 'slash-badge';
    badge.textContent = shortcutText || cmd.badge || '';

    btn.append(main, badge);
    btn.addEventListener('mousedown', (e) => {
      e.preventDefault();
      executeSlashCommand(cmd);
    });
    el.slashMenu.appendChild(btn);
  });

  el.slashMenu.classList.remove('hidden');
  const activeNode = el.slashMenu.querySelector('.slash-item.active');
  activeNode?.scrollIntoView({ block: 'nearest' });
}

function updateSlashMenuFromInput() {
  if (state.inSettings) {
    closeSlashMenu();
    return;
  }
  const cursor = el.promptInput.selectionStart ?? el.promptInput.value.length;
  const trigger = detectSlashTrigger(el.promptInput.value, cursor);
  if (!trigger) {
    closeSlashMenu();
    return;
  }
  const matches = filterSlashCommands(trigger.query, SLASH_COMMANDS);
  if (matches.length === 0) {
    closeSlashMenu();
    return;
  }
  state.slashOpen = true;
  state.slashTrigger = trigger;
  state.slashItems = matches;
  if (state.slashActiveIdx >= matches.length) state.slashActiveIdx = 0;
  renderSlashMenu();
  syncNativeOverlayState();
}

let captureBusyTimer = null;
function clearCaptureBusy() {
  state.captureBusy = false;
  state.pendingCaptureReqId = '';
  if (captureBusyTimer) {
    clearTimeout(captureBusyTimer);
    captureBusyTimer = null;
  }
}

function requestNativeCapture(mode) {
  if (!window.chrome?.webview?.postMessage) {
    showComposerNotice('截图仅在 Agy Island 桌面端可用', { isError: true });
    return;
  }
  if (state.captureBusy) {
    showComposerNotice('正在处理上一张截图，请稍候…');
    return;
  }
  const reqId = `cap-${Date.now()}-${Math.random().toString(36).slice(2, 7)}`;
  state.captureBusy = true;
  state.pendingCaptureReqId = reqId;
  if (captureBusyTimer) clearTimeout(captureBusyTimer);
  captureBusyTimer = setTimeout(() => {
    if (state.captureBusy && state.pendingCaptureReqId === reqId) {
      clearCaptureBusy();
      showComposerNotice('截图响应超时，请重试', { isError: true });
    }
  }, mode === 'region' ? 60000 : 15000);
  const noticeMsg =
    mode === 'region'
      ? '拖动框选区域（松开确认 · Esc / 右键取消）…'
      : mode === 'screen'
        ? '正在截取当前显示器…'
        : '正在截取来源窗口…';
  showComposerNotice(noticeMsg, {
    autoHideMs: mode === 'region' ? 12000 : 5000,
  });
  postNative({ type: 'capture_screen', mode, requestId: reqId });
}

function copyLastReplyAndMaybeCollapse() {
  const sorted = Array.from(state.messages.values()).sort((a, b) => a.stepIndex - b.stepIndex);
  const lastReply = [...sorted].reverse().find((m) => m.role === 'assistant' && m.text && m.text.trim());
  if (!lastReply) {
    showComposerNotice('当前对话暂无可复制的 AI 回复', { isError: true });
    el.promptInput.focus({ preventScroll: true });
    return;
  }
  navigator.clipboard
    .writeText(lastReply.text)
    .then(() => {
      if (window.chrome?.webview?.postMessage) {
        showComposerNotice('已复制最新回复，正在归还焦点…', { autoHideMs: 1200 });
        setTimeout(() => postNative({ type: 'collapse' }), 160);
      } else {
        showComposerNotice('已复制最新 AI 回复至剪贴板');
      }
    })
    .catch(() => {
      showComposerNotice('复制失败，请检查剪贴板权限', { isError: true });
    });
}

function executeActionByKey(actionKey) {
  switch (actionKey) {
    case 'toggleSideDock':
      if (state.inSettings) toggleSettings(false);
      requestToggleSideDock();
      if (!state.inSettings) el.promptInput.focus({ preventScroll: true });
      break;
    case 'togglePin':
      setPinnedState(!state.isPinned);
      showComposerNotice(state.isPinned ? '保持展开已开启（失焦不收起）' : '已恢复失焦自动收起');
      if (!state.inSettings) el.promptInput.focus({ preventScroll: true });
      break;
    case 'pinCapsule':
      pinCurrentConversationCapsule();
      break;
    case 'focusHost':
      if (window.chrome?.webview?.postMessage) {
        postNative({ type: 'focus_host' });
      } else {
        apiFetch('/api/native/action', {
          method: 'POST',
          body: JSON.stringify({ command: 'focus_host' }),
        }).catch(() => {});
      }
      break;
    case 'openSettings':
      toggleSettings(!state.inSettings);
      break;
    case 'captureWindow':
      if (state.inSettings) toggleSettings(false);
      requestNativeCapture('window');
      el.promptInput.focus({ preventScroll: true });
      break;
    case 'captureScreen':
      if (state.inSettings) toggleSettings(false);
      requestNativeCapture('screen');
      el.promptInput.focus({ preventScroll: true });
      break;
    case 'captureRegion':
      if (state.inSettings) toggleSettings(false);
      requestNativeCapture('region');
      el.promptInput.focus({ preventScroll: true });
      break;
    case 'copyLastReply':
      copyLastReplyAndMaybeCollapse();
      break;
    case 'newSession':
      createNewQuickSession();
      break;
    case 'prevReply':
      if (!state.inSettings) jumpAssistantTurn(-1);
      break;
    case 'nextReply':
      if (!state.inSettings) jumpAssistantTurn(1);
      break;
    default:
      break;
  }
}

function executeSlashCommand(cmd) {
  if (!cmd) return;
  const stripped = stripSlashToken(el.promptInput.value, state.slashTrigger);
  el.promptInput.value = stripped.text;
  try {
    el.promptInput.setSelectionRange(stripped.cursor, stripped.cursor);
  } catch {}
  autoResizePrompt();
  closeSlashMenu();

  if (cmd.shortcutKey) {
    executeActionByKey(cmd.shortcutKey);
  }
}

function bindEvents() {
  let lastHeaderClickAt = 0;
  let lastHeaderClickX = 0;
  let lastHeaderClickY = 0;
  const handleHeaderPointerDown = (e) => {
    if (e.button !== 0) return;
    e.preventDefault();
    const now = performance.now();
    const isDoubleClick =
      now - lastHeaderClickAt < 340 &&
      Math.hypot(e.clientX - lastHeaderClickX, e.clientY - lastHeaderClickY) < 8;
    if (isDoubleClick) {
      lastHeaderClickAt = 0;
      requestToggleSideDock();
      return;
    }
    lastHeaderClickAt = now;
    lastHeaderClickX = e.clientX;
    lastHeaderClickY = e.clientY;
    postNative({ type: 'begin_drag' });
  };

  if (el.dragHandle) {
    el.dragHandle.addEventListener('mousedown', handleHeaderPointerDown);
  }

  if (el.topbar) {
    el.topbar.addEventListener('mousedown', (e) => {
      if (e.target.closest('button, select, option, input, a, #drag-handle')) return;
      handleHeaderPointerDown(e);
    });
  }

  el.btnCollapse.addEventListener('click', () => postNative({ type: 'collapse' }));

  el.btnFocusHost.addEventListener('click', () => executeActionByKey('focusHost'));

  if (el.btnSideDock) {
    el.btnSideDock.addEventListener('click', () => executeActionByKey('toggleSideDock'));
  }

  el.btnPin.addEventListener('click', () => {
    executeActionByKey('togglePin');
  });

  async function pinCurrentConversationCapsule() {
    const activeId = state.snapshot?.activeConversationId || '';
    if (!activeId) {
      showComposerNotice('请先打开或发送一个对话，再切换常驻子岛', { isError: true });
      return;
    }
    const title = state.snapshot?.activeConversation?.title || '';
    await pinOrToggleConversationCapsule(activeId, title, { mode: 'toggle' });
  }

  if (el.settingsTabs) {
    el.settingsTabs.addEventListener('click', (e) => {
      const btn = e.target.closest('[data-settings-tab]');
      if (!btn) return;
      const tab = btn.dataset.settingsTab;
      el.settingsTabs.querySelectorAll('[data-settings-tab]').forEach((b) => {
        const active = b === btn;
        b.classList.toggle('active', active);
        b.setAttribute('aria-selected', active ? 'true' : 'false');
      });
      el.settingsView.querySelectorAll('[data-settings-pane]').forEach((pane) => {
        pane.classList.toggle('active', pane.dataset.settingsPane === tab);
      });
    });
  }

  if (el.settingMultiCapsule) {
    el.settingMultiCapsule.addEventListener('change', () => {
      const enabled = el.settingMultiCapsule.checked;
      if (el.multiCapsuleOptions) el.multiCapsuleOptions.classList.toggle('disabled', !enabled);
      persistVisualSetting(
        { multiCapsuleEnabled: enabled },
        enabled ? '已开启多子岛并发模式' : '已关闭多子岛模式（常驻子岛已暂隐）'
      );
    });
  }
  if (el.settingMaxAutoCapsules) {
    el.settingMaxAutoCapsules.addEventListener('change', () => {
      const val = Number(el.settingMaxAutoCapsules.value);
      persistVisualSetting({ maxAutoCapsules: val }, `最大自动槽位数已设为 ${val} 个`);
    });
  }
  if (el.settingReclaimMode) {
    el.settingReclaimMode.addEventListener('change', () => {
      const mode = el.settingReclaimMode.value;
      if (el.autoCloseSecBox) el.autoCloseSecBox.classList.toggle('hidden', mode !== 'auto_timer');
      persistVisualSetting({ satelliteReclaimMode: mode }, '临时子岛回收策略已生效');
    });
  }
  if (el.settingAutoCloseSec) {
    el.settingAutoCloseSec.addEventListener('change', () => {
      const sec = Number(el.settingAutoCloseSec.value);
      const label = sec >= 60 && sec % 60 === 0 ? `${sec / 60} 分钟` : `${sec} 秒`;
      persistVisualSetting({ satelliteAutoCloseSec: sec }, `自动销毁延时已设为 ${label}`);
    });
  }

  if (el.btnPrevReply) {
    el.btnPrevReply.addEventListener('click', () => jumpAssistantTurn(-1));
  }
  if (el.btnNextReply) {
    el.btnNextReply.addEventListener('click', () => jumpAssistantTurn(1));
  }

  let turnNavScrollRaf = 0;
  if (el.chatView) {
    el.chatView.addEventListener('scroll', () => {
      if (turnNavScrollRaf) return;
      turnNavScrollRaf = requestAnimationFrame(() => {
        turnNavScrollRaf = 0;
        updateTurnNav();
      });
    });
    if (typeof ResizeObserver === 'function') {
      const ro = new ResizeObserver(() => updateTurnNav());
      ro.observe(el.chatView);
    }
  }

  el.btnSettings.addEventListener('click', () => toggleSettings(!state.inSettings));
  el.btnSettingsBack.addEventListener('click', () => toggleSettings(false));

  if (el.sessionPickerBtn) {
    el.sessionPickerBtn.addEventListener('click', (e) => {
      e.stopPropagation();
      if (state.sessionMenuOpen) closeSessionDropdown();
      else openSessionDropdown();
    });
  }

  document.addEventListener('mousedown', (e) => {
    if (state.sessionCtxOpen && el.sessionContextMenu && !el.sessionContextMenu.contains(e.target)) {
      closeSessionContextMenu();
    }
    if (
      state.sessionMenuOpen &&
      el.sessionDropdown &&
      !el.sessionDropdown.contains(e.target) &&
      el.sessionPickerBtn &&
      !el.sessionPickerBtn.contains(e.target) &&
      (!el.sessionContextMenu || !el.sessionContextMenu.contains(e.target))
    ) {
      closeSessionDropdown();
    }
  });

  window.addEventListener('resize', () => {
    if (state.sessionMenuOpen) positionSessionDropdown();
    if (state.sessionCtxOpen) closeSessionContextMenu();
  });

  if (el.draftProjectSelect) {
    el.draftProjectSelect.addEventListener('change', async () => {
      const projectId = el.draftProjectSelect.value || '';
      await apiFetch('/api/sessions/select', {
        method: 'POST',
        body: JSON.stringify({ slotId: mySlotId, setDraftProject: true, projectId }),
      }).catch(() => null);
      el.promptInput.focus({ preventScroll: true });
    });
  }

  if (el.settingStartupSessionMode) {
    el.settingStartupSessionMode.addEventListener('change', () => {
      persistVisualSetting(
        { startupSessionMode: el.settingStartupSessionMode.value },
        '冷启动对话策略已生效'
      );
    });
  }

  el.btnNewSession.addEventListener('click', () => {
    createNewQuickSession();
  });

  if (el.btnNewCapsule) {
    el.btnNewCapsule.addEventListener('click', () => {
      createNewDraftCapsule();
    });
  }

  if (el.btnLightboxClose) {
    el.btnLightboxClose.addEventListener('click', closeLightbox);
  }
  if (el.lightbox) {
    el.lightbox.addEventListener('click', (e) => {
      if (e.target === el.lightbox) closeLightbox();
    });
  }

  document.addEventListener('mousedown', (e) => {
    if (
      state.slashOpen &&
      el.slashMenu &&
      !el.slashMenu.contains(e.target) &&
      e.target !== el.promptInput
    ) {
      closeSlashMenu();
    }
  });

  el.promptInput.addEventListener('input', () => {
    autoResizePrompt();
    updateSlashMenuFromInput();
  });
  el.promptInput.addEventListener('click', updateSlashMenuFromInput);
  el.promptInput.addEventListener('keyup', (e) => {
    if (['ArrowUp', 'ArrowDown', 'Enter', 'Tab', 'Escape'].includes(e.key)) return;
    updateSlashMenuFromInput();
  });
  el.promptInput.addEventListener('keydown', (e) => {
    if (e.isComposing || e.keyCode === 229) return;
    if (state.slashOpen && state.slashItems.length > 0) {
      if (e.key === 'ArrowDown') {
        e.preventDefault();
        state.slashActiveIdx = (state.slashActiveIdx + 1) % state.slashItems.length;
        renderSlashMenu();
        return;
      }
      if (e.key === 'ArrowUp') {
        e.preventDefault();
        state.slashActiveIdx = (state.slashActiveIdx - 1 + state.slashItems.length) % state.slashItems.length;
        renderSlashMenu();
        return;
      }
      if (e.key === 'Enter' || e.key === 'Tab') {
        e.preventDefault();
        executeSlashCommand(state.slashItems[state.slashActiveIdx]);
        return;
      }
      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        closeSlashMenu();
        return;
      }
    }

    if (e.key === 'Enter' && !e.shiftKey) {
      e.preventDefault();
      sendMessage();
    }
  });

  el.promptInput.addEventListener('paste', (e) => {
    let handledImage = false;
    const items = e.clipboardData?.items;
    if (items) {
      for (const item of items) {
        if (item.type && item.type.startsWith('image/')) {
          const file = item.getAsFile();
          if (addImageFileAsAttachment(file, '截图.png')) {
            handledImage = true;
          }
        }
      }
    }
    if (!handledImage && e.clipboardData?.files) {
      for (const file of e.clipboardData.files) {
        if (addFileAsAttachment(file, file.name || '图片.png')) {
          handledImage = true;
        }
      }
    }
    if (handledImage) {
      e.preventDefault();
    }
  });

  if (el.composer) {
    el.composer.addEventListener('dragover', (e) => {
      if (e.dataTransfer?.types?.includes('Files')) {
        e.preventDefault();
        el.composerBox?.classList.add('drag-over');
      }
    });
    el.composer.addEventListener('dragleave', (e) => {
      if (!el.composer.contains(e.relatedTarget)) {
        el.composerBox?.classList.remove('drag-over');
      }
    });
    el.composer.addEventListener('drop', (e) => {
      el.composerBox?.classList.remove('drag-over');
      const files = e.dataTransfer?.files;
      if (!files || files.length === 0) return;
      let added = false;
      for (const file of files) {
        if (addFileAsAttachment(file, file.name || '拖入图片.png')) {
          added = true;
        }
      }
      if (added) {
        e.preventDefault();
      }
    });
  }

  el.btnSend.addEventListener('click', sendMessage);

  el.settingApprovalMode.addEventListener('change', () => {
    el.customRulesBox.classList.toggle('hidden', el.settingApprovalMode.value !== 'custom_rules');
  });

  el.settingFontSize.addEventListener('input', () => {
    const val = Number(el.settingFontSize.value);
    el.fontSizeVal.textContent = String(val);
    scheduleVisualPersist({ fontSize: val }, `已自动同步字号 ${val}px`);
  });

  el.settingOpacity.addEventListener('input', () => {
    const pct = Number(el.settingOpacity.value);
    el.opacityVal.textContent = String(pct);
    scheduleVisualPersist({ opacity: pct / 100 }, `已自动同步不透明度 ${pct}%`);
  });

  el.settingAnimFps.addEventListener('input', () => {
    const fps = Number(el.settingAnimFps.value);
    el.animFpsVal.textContent = String(fps);
    scheduleVisualPersist({ animationFps: fps }, `已自动同步帧率上限 ${fps} FPS`);
  });

  if (el.settingDockMode) {
    el.settingDockMode.addEventListener('change', () => {
      scheduleVisualPersist({ dockMode: el.settingDockMode.value }, '停靠位置已自动同步');
    });
  }
  if (el.settingExpandMode) {
    el.settingExpandMode.addEventListener('change', () => {
      scheduleVisualPersist({ expandMode: el.settingExpandMode.value }, '展开位置模式已自动同步');
    });
  }
  if (el.settingMonitorMode) {
    el.settingMonitorMode.addEventListener('change', () => {
      scheduleVisualPersist({ monitorMode: el.settingMonitorMode.value }, '显示器定位已自动同步');
    });
  }
  if (el.settingNotifyComplete) {
    el.settingNotifyComplete.addEventListener('change', () => {
      scheduleVisualPersist(
        { notifyOnTurnComplete: el.settingNotifyComplete.checked },
        '完成摘要提醒已自动同步'
      );
    });
  }
  if (el.settingNotifySound) {
    el.settingNotifySound.addEventListener('change', () => {
      scheduleVisualPersist(
        { notifySoundOnComplete: el.settingNotifySound.checked },
        '提示音设置已自动同步'
      );
    });
  }
  if (el.settingFullscreenHide) {
    el.settingFullscreenHide.addEventListener('change', () => {
      scheduleVisualPersist(
        { fullscreenAutoHide: el.settingFullscreenHide.checked },
        '全屏隐藏设置已自动同步'
      );
    });
  }
  if (el.settingCapsulePeek) {
    el.settingCapsulePeek.addEventListener('change', () => {
      scheduleVisualPersist(
        { capsuleAutoPeek: el.settingCapsulePeek.checked },
        '静默指示模式已自动同步'
      );
    });
  }

  async function persistVisualSetting(patch, successHint) {
    const seq = ++state.visualPatchSeq;
    state.visualPatchInFlight = true;
    if (state.snapshot?.settings) {
      state.snapshot.settings = { ...state.snapshot.settings, ...patch };
    }
    applyAppearance({
      ...(state.snapshot?.settings || {}),
      ...patch,
    });
    if (el.settingsStatus && successHint) {
      el.settingsStatus.textContent = '正在同步配置…';
    }
    try {
      const res = await apiFetch('/api/settings', {
        method: 'PATCH',
        body: JSON.stringify(patch),
      });
      if (seq !== state.visualPatchSeq) return;
      if (state.snapshot) state.snapshot.settings = res.settings;
      applyAppearance(res.settings);
      if (el.settingsStatus && successHint) {
        el.settingsStatus.textContent = successHint;
      }
    } catch (err) {
      if (seq !== state.visualPatchSeq) return;
      if (el.settingsStatus) {
        el.settingsStatus.textContent = `配置写入失败：${err.message}`;
      }
    } finally {
      if (seq === state.visualPatchSeq) {
        state.visualPatchInFlight = false;
      }
    }
  }

  if (el.themePicker) {
    el.themePicker.addEventListener('click', (e) => {
      const card = e.target.closest('.theme-card');
      if (!card) return;
      const val = card.dataset.themeVal || 'obsidian';
      state.draftTheme = val;
      el.themePicker.querySelectorAll('.theme-card').forEach((btn) => {
        const isActive = btn === card;
        btn.classList.toggle('active', isActive);
        btn.setAttribute('aria-checked', isActive ? 'true' : 'false');
      });
      persistVisualSetting({ theme: val }, '主题已同步至面板与主/子岛');
    });
  }

  let visualDebounceTimer = null;
  let pendingVisualPatch = {};
  let pendingVisualHint = '';
  function scheduleVisualPersist(patch, successHint, delayMs = 180) {
    if (state.snapshot?.settings) {
      state.snapshot.settings = { ...state.snapshot.settings, ...patch };
    }
    applyAppearance({
      ...(state.snapshot?.settings || {}),
      ...patch,
    });
    Object.assign(pendingVisualPatch, patch);
    if (successHint) pendingVisualHint = successHint;
    if (visualDebounceTimer) clearTimeout(visualDebounceTimer);
    visualDebounceTimer = setTimeout(() => {
      const merged = pendingVisualPatch;
      const hint = pendingVisualHint;
      pendingVisualPatch = {};
      pendingVisualHint = '';
      visualDebounceTimer = null;
      persistVisualSetting(merged, hint);
    }, delayMs);
  }

  function syncThemePickerActiveUi(themeVal) {
    if (!el.themePicker) return;
    el.themePicker.querySelectorAll('.theme-card').forEach((btn) => {
      const isActive = btn.dataset.themeVal === themeVal;
      btn.classList.toggle('active', isActive);
      btn.setAttribute('aria-checked', isActive ? 'true' : 'false');
    });
  }

  function syncAccentUi(accentHex) {
    state.draftAccentColor = accentHex || '';
    if (el.settingCustomAccent && accentHex) {
      el.settingCustomAccent.value = accentHex;
    }
    if (el.customAccentHex) {
      el.customAccentHex.textContent = accentHex ? accentHex.toUpperCase() : '预设默认';
    }
    if (el.accentSwatches) {
      el.accentSwatches.querySelectorAll('.accent-dot').forEach((dot) => {
        dot.classList.toggle('active', Boolean(accentHex) && dot.dataset.color === accentHex.toLowerCase());
      });
    }
  }

  if (el.settingCustomAccent) {
    el.settingCustomAccent.addEventListener('input', () => {
      const hex = el.settingCustomAccent.value.toLowerCase();
      syncAccentUi(hex);
      scheduleVisualPersist({ customAccentColor: hex }, `已应用自定义强调色 ${hex.toUpperCase()}`);
    });
  }

  if (el.accentSwatches) {
    el.accentSwatches.addEventListener('click', (e) => {
      const dot = e.target.closest('.accent-dot');
      if (!dot?.dataset.color) return;
      const hex = dot.dataset.color.toLowerCase();
      syncAccentUi(hex);
      persistVisualSetting({ customAccentColor: hex }, `已应用强调色 ${hex.toUpperCase()}`);
    });
  }

  if (el.btnResetAccent) {
    el.btnResetAccent.addEventListener('click', () => {
      syncAccentUi('');
      persistVisualSetting({ customAccentColor: '' }, '已恢复当前主题默认强调色');
    });
  }

  if (el.settingCustomSurface) {
    el.settingCustomSurface.addEventListener('input', () => {
      const hex = el.settingCustomSurface.value.toLowerCase();
      state.draftSurfaceColor = hex;
      state.draftTheme = 'custom';
      if (el.customSurfaceHex) el.customSurfaceHex.textContent = hex.toUpperCase();
      syncThemePickerActiveUi('custom');
      scheduleVisualPersist(
        { theme: 'custom', customSurfaceColor: hex },
        `已应用自定义底色 ${hex.toUpperCase()}`
      );
    });
  }

  // Wallpaper studio controls
  if (el.btnChooseWallpaper && el.wallpaperFileInput) {
    el.btnChooseWallpaper.addEventListener('click', () => {
      state.fileDialogOpen = true;
      syncNativeOverlayState();
      el.wallpaperFileInput.value = '';
      el.wallpaperFileInput.click();
      // Release overlay guard once window regains focus if user clicked Cancel.
      const releaseOnce = () => {
        setTimeout(() => {
          state.fileDialogOpen = false;
          syncNativeOverlayState();
        }, 250);
      };
      window.addEventListener('focus', releaseOnce, { once: true });
    });

    el.wallpaperFileInput.addEventListener('change', async () => {
      state.fileDialogOpen = false;
      syncNativeOverlayState();
      const file = el.wallpaperFileInput.files?.[0];
      if (!file) return;
      if (file.size > 8 * 1024 * 1024) {
        if (el.settingsStatus) el.settingsStatus.textContent = '壁纸文件不可超过 8 MB';
        return;
      }
      try {
        if (el.settingsStatus) el.settingsStatus.textContent = '正在应用壁纸…';
        const dataUrl = await new Promise((resolve, reject) => {
          const reader = new FileReader();
          reader.onload = () => resolve(String(reader.result || ''));
          reader.onerror = () => reject(new Error('读取图片文件失败'));
          reader.readAsDataURL(file);
        });
        const res = await apiFetch('/api/wallpaper', {
          method: 'POST',
          body: JSON.stringify({ dataBase64: dataUrl }),
        });
        if (state.snapshot) state.snapshot.settings = res.settings;
        if (el.settingWallpaperEnabled) el.settingWallpaperEnabled.checked = true;
        applyAppearance(res.settings);
        if (el.settingsStatus) el.settingsStatus.textContent = `壁纸已生效（${file.name}）`;
      } catch (err) {
        if (el.settingsStatus) el.settingsStatus.textContent = `壁纸设置失败：${err.message}`;
      }
    });
  }

  if (el.btnClearWallpaper) {
    el.btnClearWallpaper.addEventListener('click', async () => {
      try {
        const res = await apiFetch('/api/wallpaper', { method: 'DELETE' });
        if (state.snapshot) state.snapshot.settings = res.settings;
        if (el.settingWallpaperEnabled) el.settingWallpaperEnabled.checked = false;
        if (currentWallpaperBlobUrl) {
          URL.revokeObjectURL(currentWallpaperBlobUrl);
          currentWallpaperBlobUrl = '';
        }
        loadedWallpaperVersion = res.settings?.wallpaperVersion ?? -1;
        if (el.wallpaperImg) el.wallpaperImg.style.backgroundImage = '';
        if (el.wallpaperThumb) {
          el.wallpaperThumb.style.backgroundImage = '';
          el.wallpaperThumb.classList.add('empty');
        }
        applyAppearance(res.settings);
        if (el.settingsStatus) el.settingsStatus.textContent = '已清除壁纸';
      } catch (err) {
        if (el.settingsStatus) el.settingsStatus.textContent = `清除壁纸失败：${err.message}`;
      }
    });
  }

  if (el.settingWallpaperEnabled) {
    el.settingWallpaperEnabled.addEventListener('change', () => {
      const enabled = el.settingWallpaperEnabled.checked;
      persistVisualSetting(
        { wallpaperEnabled: enabled },
        enabled ? '已启用壁纸' : '已禁用壁纸'
      );
    });
  }

  if (el.settingWallpaperOpacity) {
    el.settingWallpaperOpacity.addEventListener('input', () => {
      const pct = Number(el.settingWallpaperOpacity.value);
      if (el.wallpaperOpacityVal) el.wallpaperOpacityVal.textContent = String(pct);
      scheduleVisualPersist({ wallpaperOpacity: pct / 100 }, `壁纸不透明度已设为 ${pct}%`);
    });
  }

  if (el.settingWallpaperBlur) {
    el.settingWallpaperBlur.addEventListener('input', () => {
      const px = Number(el.settingWallpaperBlur.value);
      if (el.wallpaperBlurVal) el.wallpaperBlurVal.textContent = String(px);
      scheduleVisualPersist({ wallpaperBlur: px }, `模糊半径已设为 ${px}px`);
    });
  }

  if (el.settingWallpaperFit) {
    el.settingWallpaperFit.addEventListener('change', () => {
      const fit = el.settingWallpaperFit.value;
      persistVisualSetting({ wallpaperFit: fit }, '填充模式已生效');
    });
  }

  if (el.settingMotionTier) {
    el.settingMotionTier.addEventListener('change', () => {
      const val = el.settingMotionTier.value;
      persistVisualSetting({ motionTier: val }, '动效曲线已生效');
    });
  }
  if (el.settingPanelBackdrop) {
    el.settingPanelBackdrop.addEventListener('change', () => {
      const val = el.settingPanelBackdrop.value;
      persistVisualSetting({ panelBackdrop: val }, '底板材质已生效');
    });
  }

  el.btnRecordHotkey.addEventListener('click', () => {
    if (state.recordingTarget === 'global') {
      stopShortcutRecording({ restoreText: '已取消全局唤醒键录制' });
      return;
    }
    state.recordingTarget = 'global';
    el.settingHotkey.classList.add('recording');
    el.btnRecordHotkey.textContent = '取消';
    el.hotkeyHint.textContent = '请按下新组合键（如 Alt+Q、Ctrl+Shift+Space；Esc 取消）';
    renderShortcutSettings();
    syncNativeOverlayState();
  });

  el.btnResetHotkey.addEventListener('click', () => {
    el.settingHotkey.value = 'Alt+Q';
    stopShortcutRecording({ restoreText: '已恢复默认 Alt+Q（需点击应用生效）' });
  });

  if (el.btnResetAllShortcuts) {
    el.btnResetAllShortcuts.addEventListener('click', () => {
      state.recordingTarget = null;
      state.draftShortcuts = { ...DEFAULT_SHORTCUTS };
      if (el.shortcutsHint) el.shortcutsHint.textContent = '已恢复全部默认键位（需点击应用生效）';
      renderShortcutSettings();
      syncNativeOverlayState();
    });
  }

  window.addEventListener(
    'keydown',
    (e) => {
      if (state.recordingTarget !== null) {
        e.preventDefault();
        e.stopPropagation();
        if (e.key === 'Escape') {
          stopShortcutRecording({ restoreText: '已取消快捷键录制' });
          return;
        }
        const parsed = keyEventToCanonicalShortcut(e);
        if (!parsed) return;
        if (parsed.error) {
          if (state.recordingTarget === 'global') el.hotkeyHint.textContent = parsed.error;
          else if (el.shortcutsHint) el.shortcutsHint.textContent = parsed.error;
          return;
        }

        if (state.recordingTarget === 'global') {
          el.settingHotkey.value = parsed.hotkey;
          el.hotkeyHint.textContent = `已捕获：${parsed.hotkey}（需点击应用生效）`;
        } else {
          state.draftShortcuts[state.recordingTarget] = parsed.hotkey;
          if (el.shortcutsHint) {
            el.shortcutsHint.textContent = `已捕获：${parsed.hotkey}（需点击应用生效）`;
          }
        }
        stopShortcutRecording();
        return;
      }

      if (e.isComposing || e.keyCode === 229) return;

      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        if (state.sessionCtxOpen) {
          closeSessionContextMenu();
        } else if (state.sessionMenuOpen) {
          closeSessionDropdown();
        } else if (isLightboxOpen()) {
          closeLightbox();
        } else if (state.slashOpen) {
          closeSlashMenu();
        } else if (state.inSettings) {
          toggleSettings(false);
        } else {
          postNative({ type: 'escape_action' });
        }
        return;
      }

      const parsed = keyEventToCanonicalShortcut(e);
      if (!parsed || parsed.error || !parsed.hotkey) return;

      const activeShortcuts = resolveShortcuts(state.snapshot?.settings);
      const actionKey = matchShortcutAction(parsed.hotkey, activeShortcuts);
      if (!actionKey) return;
      if (state.inSettings && actionKey !== 'openSettings') return;

      e.preventDefault();
      e.stopPropagation();
      executeActionByKey(actionKey);
    },
    true
  );

  el.btnSaveSettings.addEventListener('click', async () => {
    const conflicts = findShortcutConflicts(el.settingHotkey.value, state.draftShortcuts);
    if (conflicts.length > 0) {
      el.settingsStatus.textContent = `应用失败：快捷键 ${conflicts[0].hotkey} 与「${conflicts[0].conflictWith}」冲突`;
      renderShortcutSettings();
      return;
    }

    const rules = el.settingApprovalRules.value
      .split(/\r?\n/)
      .map((r) => r.trim())
      .filter(Boolean);

    try {
      const res = await apiFetch('/api/settings', {
        method: 'PATCH',
        body: JSON.stringify({
          hotkey: el.settingHotkey.value,
          shortcuts: { ...state.draftShortcuts },
          theme: state.draftTheme || state.snapshot?.settings?.theme || 'obsidian',
          customAccentColor: state.draftAccentColor ?? state.snapshot?.settings?.customAccentColor ?? '',
          customSurfaceColor: state.draftSurfaceColor || state.snapshot?.settings?.customSurfaceColor || '#121826',
          motionTier: el.settingMotionTier ? el.settingMotionTier.value : 'spring',
          panelBackdrop: el.settingPanelBackdrop ? el.settingPanelBackdrop.value : 'acrylic',
          startupSessionMode: el.settingStartupSessionMode ? el.settingStartupSessionMode.value : 'standby',
          wallpaperEnabled: el.settingWallpaperEnabled ? el.settingWallpaperEnabled.checked : false,
          wallpaperOpacity: el.settingWallpaperOpacity ? Number(el.settingWallpaperOpacity.value) / 100 : 0.36,
          wallpaperBlur: el.settingWallpaperBlur ? Number(el.settingWallpaperBlur.value) : 6,
          wallpaperFit: el.settingWallpaperFit ? el.settingWallpaperFit.value : 'cover',
          dockMode: el.settingDockMode ? el.settingDockMode.value : 'edge',
          expandMode: el.settingExpandMode.value,
          monitorMode: el.settingMonitorMode.value,
          approvalMode: el.settingApprovalMode.value,
          approvalRules: rules,
          fontSize: Number(el.settingFontSize.value),
          opacity: Number(el.settingOpacity.value) / 100,
          animationFps: Number(el.settingAnimFps.value),
          notifyOnTurnComplete: el.settingNotifyComplete.checked,
          notifySoundOnComplete: el.settingNotifySound ? el.settingNotifySound.checked : true,
          fullscreenAutoHide: el.settingFullscreenHide.checked,
          capsuleAutoPeek: el.settingCapsulePeek ? el.settingCapsulePeek.checked : false,
          multiCapsuleEnabled: el.settingMultiCapsule ? el.settingMultiCapsule.checked : true,
          maxAutoCapsules: el.settingMaxAutoCapsules ? Number(el.settingMaxAutoCapsules.value) : 3,
          satelliteReclaimMode: el.settingReclaimMode ? el.settingReclaimMode.value : 'burn_after_read',
          satelliteAutoCloseSec: el.settingAutoCloseSec ? Number(el.settingAutoCloseSec.value) : 180,
        }),
      });
      if (state.snapshot) state.snapshot.settings = res.settings;
      applyAppearance(res.settings);
      syncShortcutHints();
      el.settingsStatus.textContent = '已应用并同步';
    } catch (err) {
      el.settingsStatus.textContent = `应用失败：${err.message}`;
    }
  });

  if (window.chrome?.webview) {
    window.chrome.webview.addEventListener('message', (event) => {
      const msg = event.data;
      if (!msg || typeof msg !== 'object') return;
      if (msg.type === 'focus_input') {
        state.panelExpanded = true;
        if (isLightboxOpen()) closeLightbox();
        if (state.slashOpen) closeSlashMenu();
        syncNativeOverlayState();
        if (msg.prevContext) {
          updatePrevWindowContext(msg.prevContext);
        }
        if (!state.inSettings) {
          const latestSig = getLatestAssistantSignature();
          if (state.pendingRevealLatestReply || (latestSig && latestSig !== state.lastSeenAssistantSig)) {
            state.pendingRevealLatestReply = false;
            state.lastSeenAssistantSig = latestSig;
            // Wait two frames so layout metrics settle cleanly right after SW_SHOW.
            requestAnimationFrame(() => scrollToLatestAssistantStart({ instant: true }));
          }
          el.promptInput.focus({ preventScroll: true });
        }
      } else if (msg.type === 'panel_enter') {
        const shell = document.getElementById('app');
        if (shell) {
          const ox = Number.isFinite(Number(msg.originX)) ? Number(msg.originX) : 50;
          const oy = Number.isFinite(Number(msg.originY)) ? Number(msg.originY) : 0;
          shell.style.setProperty('--origin-x', `${ox}%`);
          shell.style.setProperty('--origin-y', `${oy}%`);
          shell.classList.remove('shell-leaving');
          shell.classList.toggle('shell-css-fade', Boolean(msg.useCssFade));
          shell.classList.add('shell-entering');
          void shell.offsetWidth;
          requestAnimationFrame(() => {
            shell.classList.remove('shell-entering');
          });
        }
      } else if (msg.type === 'panel_leave') {
        const shell = document.getElementById('app');
        if (shell) {
          const ox = Number.isFinite(Number(msg.originX)) ? Number(msg.originX) : 50;
          const oy = Number.isFinite(Number(msg.originY)) ? Number(msg.originY) : 0;
          shell.style.setProperty('--origin-x', `${ox}%`);
          shell.style.setProperty('--origin-y', `${oy}%`);
          shell.classList.remove('shell-entering');
          shell.classList.toggle('shell-css-fade', Boolean(msg.useCssFade));
          shell.classList.add('shell-leaving');
        }
      } else if (msg.type === 'panel_collapsed') {
        state.panelExpanded = false;
        const shell = document.getElementById('app');
        if (shell) {
          shell.classList.remove('shell-entering', 'shell-leaving', 'shell-css-fade');
        }
      } else if (msg.type === 'side_dock_state') {
        setSideDockUi(Boolean(msg.active), msg.edge || 'right');
      } else if (msg.type === 'close_overlay') {
        if (isLightboxOpen()) {
          closeLightbox();
        } else if (state.slashOpen) {
          closeSlashMenu();
        } else if (state.recordingTarget !== null) {
          stopShortcutRecording({ restoreText: '已取消快捷键录制' });
        }
        syncNativeOverlayState();
      } else if (msg.type === 'capture_result') {
        if (state.pendingCaptureReqId && msg.requestId && msg.requestId !== state.pendingCaptureReqId) {
          return;
        }
        clearCaptureBusy();
        if (msg.ok && msg.dataUrl) {
          state.pendingAttachments.push({
            type: 'image',
            mimeType: msg.mimeType || 'image/png',
            dataBase64: msg.dataUrl,
            previewUrl: msg.dataUrl,
            name: msg.name || '截图.png',
          });
          renderComposerExtras();
          showComposerNotice(msg.label || '已附加截图');
        } else {
          showComposerNotice(msg.error || '截图失败', { isError: true });
        }
        if (!state.inSettings) {
          el.promptInput.focus({ preventScroll: true });
        }
      } else if (msg.type === 'hotkey_error') {
        toggleSettings(true);
        el.hotkeyHint.textContent = msg.message || '快捷键注册冲突，已回退';
        el.settingsStatus.textContent = msg.message || '快捷键冲突';
      } else if (msg.type === 'open_settings') {
        toggleSettings(true);
      }
    });
  }
}

async function connectSseLoop() {
  let backoffMs = 1200;
  while (true) {
    try {
      const headers = {};
      if (apiToken) headers.Authorization = `Bearer ${apiToken}`;
      const res = await fetch(`/events?slot=${encodeURIComponent(mySlotId)}`, { headers });
      if (res.status === 401 || res.status === 403) {
        if (el.statusLabel) el.statusLabel.textContent = '认证失效';
        showComposerNotice('本地连接认证失效，请重新打开面板', { isError: true, autoHideMs: 8000 });
        return;
      }
      if (!res.ok || !res.body) throw new Error(`SSE HTTP ${res.status}`);
      backoffMs = 1200;

      const reader = res.body.getReader();
      const decoder = new TextDecoder();
      let buffer = '';
      let eventName = 'message';
      let dataLines = [];

      while (true) {
        const { value, done } = await reader.read();
        if (done) break;
        buffer += decoder.decode(value, { stream: true });
        const lines = buffer.split(/\r?\n/);
        buffer = lines.pop() || '';

        for (const line of lines) {
          if (line === '') {
            if (dataLines.length > 0) {
              try {
                const payload = JSON.parse(dataLines.join('\n'));
                handleSseEvent(eventName, payload);
              } catch {
                // Ignore malformed SSE event payload rather than dropping the stream.
              }
            }
            eventName = 'message';
            dataLines = [];
          } else if (line.startsWith('event:')) {
            eventName = line.slice(6).trim();
          } else if (line.startsWith('data:')) {
            dataLines.push(line.slice(5).trim());
          }
        }
      }
    } catch {
      await new Promise((r) => setTimeout(r, backoffMs));
      backoffMs = Math.min(10000, Math.round(backoffMs * 1.8));
    }
  }
}

function handleSseEvent(eventName, payload) {
  if (eventName === 'state') {
    const viewSnap = projectSnapshotForSlot(payload);
    if (!viewSnap) return;
    state.snapshot = viewSnap;
    const expectedConv = viewSnap?.activeConversationId || '';
    if (expectedConv !== state.activeConvId) {
      // Slot conversation changed (e.g. newly bound or auto-followed); clear stale messages immediately
      // and refresh this slot's exact message history cleanly.
      state.activeConvId = expectedConv;
      seenRenderIds.clear();
      state.thoughtToggleState.clear();
      state.expandedCodeBlocks.clear();
      state.sendingPending = false;
      state.messages.clear();
      renderAllMessages();
      if (expectedConv) {
        apiFetch(`/api/state?slot=${encodeURIComponent(mySlotId)}`)
          .then((fresh) => {
            if (!fresh) return;
            const freshView = projectSnapshotForSlot(fresh);
            if (!freshView || (freshView.activeConversationId || '') !== state.activeConvId) return;
            state.messages.clear();
            for (const m of fresh.messages || []) state.messages.set(m.id, m);
            renderAllMessages();
          })
          .catch(() => {});
      }
    }
    renderStatus(viewSnap);
  } else if (eventName === 'messages_reset') {
    const expectedConvId = state.snapshot?.activeConversationId || state.activeConvId || '';
    const nextConvId = payload.conversationId || '';
    if (nextConvId !== expectedConvId) {
      return;
    }
    const incoming = payload.messages || [];
    // Skip full DOM rebuild & forced scroll if the visible message list has not actually changed.
    if (
      incoming.length === state.messages.size &&
      incoming.every((m) => isSameMessage(state.messages.get(m.id), m))
    ) {
      return;
    }
    state.messages.clear();
    for (const m of incoming) state.messages.set(m.id, m);
    renderAllMessages();
  } else if (eventName === 'messages') {
    const expectedConvId = state.snapshot?.activeConversationId || state.activeConvId || '';
    if (!payload.conversationId || !expectedConvId || payload.conversationId !== expectedConvId) {
      return;
    }
    upsertMessages(payload.messages || []);
  }
}

async function init() {
  bindEvents();
  try {
    const initial = await apiFetch(`/api/state?slot=${encodeURIComponent(mySlotId)}`);
    const viewSnap = projectSnapshotForSlot(initial);
    if (viewSnap) {
      state.snapshot = viewSnap;
      state.activeConvId = viewSnap.activeConversationId || '';
      renderStatus(viewSnap);
      for (const m of initial.messages || []) state.messages.set(m.id, m);
      renderAllMessages();
    }
  } catch (err) {
    el.statusLabel.textContent = '服务未连接';
    if (el.emptyTitle) el.emptyTitle.textContent = '本地服务未连接';
    if (el.emptySub) el.emptySub.textContent = '正在等待后台服务恢复，请确认 Agy Island 运行正常';
    el.emptyState.classList.remove('hidden');
  }
  connectSseLoop();
}

init();
