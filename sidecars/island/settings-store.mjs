import { getSettingsFilePath, isSafeRegexPattern, readJsonSafe, resolveRuntimeDir, writeJsonAtomic } from './runtime-paths.mjs';

export const DEFAULT_APPROVAL_RULES = [
  'rm\\s+-rf',
  'Remove-Item.*-Recurse',
  'git\\s+push.*--force',
  'git\\s+reset\\s+--hard',
  'del\\s+/[fsq]',
  'format\\s+',
];

export const DEFAULT_SHORTCUTS = Object.freeze({
  toggleSideDock: 'Alt+D',
  togglePin: 'Alt+P',
  pinCapsule: 'Alt+K',
  focusHost: 'Alt+O',
  openSettings: 'Ctrl+,',
  captureWindow: 'Alt+W',
  captureScreen: 'Alt+S',
  captureRegion: 'Alt+R',
  copyLastReply: 'Alt+C',
  newSession: 'Alt+N',
  prevReply: 'Alt+Up',
  nextReply: 'Alt+Down',
});

export const SHORTCUT_KEYS = Object.freeze(Object.keys(DEFAULT_SHORTCUTS));

const SHORTCUT_LABELS = Object.freeze({
  toggleSideDock: '切换侧边停靠栏',
  togglePin: '保持面板展开',
  pinCapsule: '切换常驻子岛',
  focusHost: '切回 Antigravity 主窗口',
  openSettings: '打开 / 关闭偏好设置',
  captureWindow: '截取来源窗口',
  captureScreen: '截取当前屏幕',
  captureRegion: '框选区域截图',
  copyLastReply: '复制最新回复并收起',
  newSession: '新建空白草稿',
  prevReply: '上一条 AI 回复',
  nextReply: '下一条 AI 回复',
});

export const DEFAULT_SETTINGS = Object.freeze({
  hotkey: 'Alt+Q',
  anchorXRatio: 0.5,
  anchorYRatio: 0.0,
  panelWidth: 560,
  panelHeight: 540,
  sidePanelEdge: 'right',
  sidePanelWidth: 560,
  sidePanelHeight: 0,
  expandMode: 'top_drop',
  dockMode: 'edge',
  monitorMode: 'active',
  startupSessionMode: 'standby',
  theme: 'obsidian',
  customAccentColor: '',
  customSurfaceColor: '#121826',
  motionTier: 'spring',
  panelBackdrop: 'acrylic',
  wallpaperEnabled: false,
  wallpaperOpacity: 0.36,
  wallpaperBlur: 6,
  wallpaperFit: 'cover',
  wallpaperVersion: 0,
  fontSize: 13,
  opacity: 1.0,
  animationFps: 120,
  approvalMode: 'host_default',
  approvalRules: DEFAULT_APPROVAL_RULES,
  shortcuts: DEFAULT_SHORTCUTS,
  notifyOnTurnComplete: true,
  notifySoundOnComplete: true,
  fullscreenAutoHide: true,
  capsuleAutoPeek: false,
  multiCapsuleEnabled: true,
  maxAutoCapsules: 3,
  satelliteReclaimMode: 'burn_after_read',
  satelliteAutoCloseSec: 180,
});

const MODIFIER_ORDER = ['Ctrl', 'Alt', 'Shift', 'Win'];
const MODIFIER_ALIASES = new Map([
  ['ctrl', 'Ctrl'],
  ['control', 'Ctrl'],
  ['alt', 'Alt'],
  ['option', 'Alt'],
  ['shift', 'Shift'],
  ['win', 'Win'],
  ['meta', 'Win'],
  ['super', 'Win'],
]);

const ALLOWED_SPECIAL_KEYS = new Map([
  ['space', 'Space'],
  ['spacebar', 'Space'],
  ['tab', 'Tab'],
  ['enter', 'Enter'],
  ['return', 'Enter'],
  ['backspace', 'Backspace'],
  ['delete', 'Delete'],
  ['del', 'Delete'],
  ['insert', 'Insert'],
  ['ins', 'Insert'],
  ['home', 'Home'],
  ['end', 'End'],
  ['pageup', 'PageUp'],
  ['pgup', 'PageUp'],
  ['pagedown', 'PageDown'],
  ['pgdn', 'PageDown'],
  ['up', 'Up'],
  ['arrowup', 'Up'],
  ['down', 'Down'],
  ['arrowdown', 'Down'],
  ['left', 'Left'],
  ['arrowleft', 'Left'],
  ['right', 'Right'],
  ['arrowright', 'Right'],
  ['`', '`'],
  ['backquote', '`'],
  ['-', '-'],
  ['minus', '-'],
  ['=', '='],
  ['equal', '='],
  ['[', '['],
  [']', ']'],
  ['\\', '\\'],
  [';', ';'],
  ["'", "'"],
  [',', ','],
  ['.', '.'],
  ['/', '/'],
]);

/**
 * Validate and canonicalize a hotkey expression like "Alt+Q" or "Ctrl+Shift+Space".
 * Strictly forbids standalone or modified Esc/Escape to prevent global input hijacking.
 */
export function validateHotkeyString(input, { isGlobal = true } = {}) {
  if (typeof input !== 'string' || !input.trim()) {
    return { valid: false, error: '快捷键不能为空' };
  }
  const tokens = input
    .split('+')
    .map((t) => t.trim())
    .filter(Boolean);
  if (tokens.length === 0) {
    return { valid: false, error: '快捷键格式无效' };
  }

  const mods = new Set();
  let mainKey = '';

  for (const token of tokens) {
    const lower = token.toLowerCase();
    if (lower === 'esc' || lower === 'escape') {
      return { valid: false, error: isGlobal ? 'Esc 不可用于全局快捷键' : 'Esc 不可作为自定义快捷键' };
    }
    const mod = MODIFIER_ALIASES.get(lower);
    if (mod) {
      mods.add(mod);
      continue;
    }
    if (mainKey) {
      return { valid: false, error: '仅允许包含一个主键' };
    }
    if (/^[a-z0-9]$/i.test(token)) {
      mainKey = token.toUpperCase();
    } else if (/^f([1-9]|1[0-2])$/i.test(token)) {
      mainKey = token.toUpperCase();
    } else if (ALLOWED_SPECIAL_KEYS.has(lower)) {
      mainKey = ALLOWED_SPECIAL_KEYS.get(lower);
    } else {
      return { valid: false, error: `不支持的按键：${token}` };
    }
  }

  if (!mainKey) {
    return { valid: false, error: '缺少主键（如 Q、Space 或 F9）' };
  }
  const isFunctionKey = /^F([1-9]|1[0-2])$/.test(mainKey);
  if (mods.size === 0 && !isFunctionKey) {
    return { valid: false, error: '需至少包含 Ctrl / Alt / Shift / Win 修饰键之一（F1–F12 可单独使用）' };
  }

  const orderedMods = MODIFIER_ORDER.filter((m) => mods.has(m));
  const canonical = [...orderedMods, mainKey].join('+');
  return { valid: true, value: canonical };
}

/**
 * Validate a panel-local shortcut binding. Empty/whitespace disables the binding.
 */
export function validateShortcutString(input) {
  if (typeof input !== 'string') {
    return { valid: false, error: '快捷键必须是字符串' };
  }
  if (!input.trim()) {
    return { valid: true, value: '' };
  }
  return validateHotkeyString(input, { isGlobal: false });
}

function clamp(n, min, max) {
  return Math.min(max, Math.max(min, n));
}

function parseFiniteNumber(val) {
  if (typeof val === 'number') {
    return Number.isFinite(val) ? val : NaN;
  }
  if (typeof val === 'string' && val.trim() !== '') {
    const n = Number(val);
    return Number.isFinite(n) ? n : NaN;
  }
  return NaN;
}

export function sanitizeSettings(raw = {}) {
  const out = {
    ...DEFAULT_SETTINGS,
    approvalRules: [...DEFAULT_APPROVAL_RULES],
    shortcuts: { ...DEFAULT_SHORTCUTS },
  };

  if (raw && typeof raw === 'object') {
    if (typeof raw.hotkey === 'string') {
      const checked = validateHotkeyString(raw.hotkey);
      if (checked.valid) out.hotkey = checked.value;
    }
    const anchorX = parseFiniteNumber(raw.anchorXRatio);
    if (Number.isFinite(anchorX)) out.anchorXRatio = clamp(anchorX, 0.0, 1.0);
    const anchorY = parseFiniteNumber(raw.anchorYRatio);
    if (Number.isFinite(anchorY)) out.anchorYRatio = clamp(anchorY, 0.0, 0.88);
    const panelW = parseFiniteNumber(raw.panelWidth);
    if (Number.isFinite(panelW)) out.panelWidth = Math.round(clamp(panelW, 360, 1100));
    const panelH = parseFiniteNumber(raw.panelHeight);
    if (Number.isFinite(panelH)) out.panelHeight = Math.round(clamp(panelH, 340, 1000));
    if (raw.sidePanelEdge === 'left' || raw.sidePanelEdge === 'right') {
      out.sidePanelEdge = raw.sidePanelEdge;
    }
    const sideW = parseFiniteNumber(raw.sidePanelWidth);
    if (Number.isFinite(sideW)) out.sidePanelWidth = Math.round(clamp(sideW, 380, 1400));
    const sideH = parseFiniteNumber(raw.sidePanelHeight);
    if (Number.isFinite(sideH)) {
      out.sidePanelHeight = sideH <= 0 ? 0 : Math.round(clamp(sideH, 420, 2400));
    }
    if (raw.expandMode === 'top_drop' || raw.expandMode === 'spotlight') {
      out.expandMode = raw.expandMode;
    }
    if (raw.dockMode === 'edge' || raw.dockMode === 'taskbar_left' || raw.dockMode === 'taskbar_right') {
      out.dockMode = raw.dockMode;
    }
    if (raw.monitorMode === 'active' || raw.monitorMode === 'primary') {
      out.monitorMode = raw.monitorMode;
    }
    if (raw.startupSessionMode === 'standby' || raw.startupSessionMode === 'resume_last') {
      out.startupSessionMode = raw.startupSessionMode;
    }
    if (
      raw.theme === 'obsidian' ||
      raw.theme === 'titanium' ||
      raw.theme === 'warm' ||
      raw.theme === 'daylight' ||
      raw.theme === 'auto' ||
      raw.theme === 'custom'
    ) {
      out.theme = raw.theme;
    }
    if (typeof raw.customAccentColor === 'string') {
      const c = raw.customAccentColor.trim();
      if (c === '') {
        out.customAccentColor = '';
      } else if (/^#[0-9a-f]{6}$/i.test(c)) {
        out.customAccentColor = c.toLowerCase();
      }
    }
    if (typeof raw.customSurfaceColor === 'string') {
      const c = raw.customSurfaceColor.trim();
      if (/^#[0-9a-f]{6}$/i.test(c)) {
        out.customSurfaceColor = c.toLowerCase();
      }
    }
    if (raw.motionTier === 'spring' || raw.motionTier === 'subtle' || raw.motionTier === 'off') {
      out.motionTier = raw.motionTier;
    }
    if (raw.panelBackdrop === 'acrylic' || raw.panelBackdrop === 'solid') {
      out.panelBackdrop = raw.panelBackdrop;
    }
    if (typeof raw.wallpaperEnabled === 'boolean') {
      out.wallpaperEnabled = raw.wallpaperEnabled;
    }
    const wpOpacity = parseFiniteNumber(raw.wallpaperOpacity);
    if (Number.isFinite(wpOpacity)) out.wallpaperOpacity = Math.round(clamp(wpOpacity, 0.05, 0.85) * 100) / 100;
    const wpBlur = parseFiniteNumber(raw.wallpaperBlur);
    if (Number.isFinite(wpBlur)) out.wallpaperBlur = Math.round(clamp(wpBlur, 0, 24));
    if (raw.wallpaperFit === 'cover' || raw.wallpaperFit === 'contain') {
      out.wallpaperFit = raw.wallpaperFit;
    }
    const wpVer = parseFiniteNumber(raw.wallpaperVersion);
    if (Number.isFinite(wpVer)) out.wallpaperVersion = Math.max(0, Math.floor(wpVer));
    const fontSz = parseFiniteNumber(raw.fontSize);
    if (Number.isFinite(fontSz)) out.fontSize = Math.round(clamp(fontSz, 11, 18));
    const op = parseFiniteNumber(raw.opacity);
    if (Number.isFinite(op)) out.opacity = Math.round(clamp(op, 0.72, 1.0) * 100) / 100;
    const fps = parseFiniteNumber(raw.animationFps);
    if (Number.isFinite(fps)) out.animationFps = clamp(Math.round(fps), 30, 120);
    if (raw.approvalMode === 'host_default' || raw.approvalMode === 'custom_rules' || raw.approvalMode === 'off') {
      out.approvalMode = raw.approvalMode;
    }
    if (Array.isArray(raw.approvalRules)) {
      const validRules = [];
      for (const r of raw.approvalRules) {
        if (typeof r !== 'string') continue;
        const trimmed = r.trim();
        if (!trimmed || !isSafeRegexPattern(trimmed)) continue;
        try {
          new RegExp(trimmed, 'i');
          validRules.push(trimmed);
        } catch {
          // Skip invalid regex entries.
        }
      }
      out.approvalRules = validRules;
    }
    if (raw.shortcuts && typeof raw.shortcuts === 'object' && !Array.isArray(raw.shortcuts)) {
      for (const key of SHORTCUT_KEYS) {
        if (!Object.hasOwn(raw.shortcuts, key)) continue;
        const check = validateShortcutString(raw.shortcuts[key]);
        if (check.valid) {
          out.shortcuts[key] = check.value;
        }
      }
    }
    if (typeof raw.notifyOnTurnComplete === 'boolean') {
      out.notifyOnTurnComplete = raw.notifyOnTurnComplete;
    }
    if (typeof raw.notifySoundOnComplete === 'boolean') {
      out.notifySoundOnComplete = raw.notifySoundOnComplete;
    }
    if (typeof raw.fullscreenAutoHide === 'boolean') {
      out.fullscreenAutoHide = raw.fullscreenAutoHide;
    }
    if (typeof raw.capsuleAutoPeek === 'boolean') {
      out.capsuleAutoPeek = raw.capsuleAutoPeek;
    }
    if (typeof raw.multiCapsuleEnabled === 'boolean') {
      out.multiCapsuleEnabled = raw.multiCapsuleEnabled;
    }
    const maxAuto = parseFiniteNumber(raw.maxAutoCapsules);
    if (Number.isFinite(maxAuto)) out.maxAutoCapsules = Math.round(clamp(maxAuto, 2, 5));
    if (
      raw.satelliteReclaimMode === 'burn_after_read' ||
      raw.satelliteReclaimMode === 'auto_timer' ||
      raw.satelliteReclaimMode === 'manual'
    ) {
      out.satelliteReclaimMode = raw.satelliteReclaimMode;
    }
    const closeSec = parseFiniteNumber(raw.satelliteAutoCloseSec);
    if (Number.isFinite(closeSec)) out.satelliteAutoCloseSec = Math.round(clamp(closeSec, 15, 3600));
  }

  // Guard loaded corrupted configs so no two bindings share the same key.
  const seen = new Set([out.hotkey]);
  for (const key of SHORTCUT_KEYS) {
    const val = out.shortcuts[key];
    if (!val) continue;
    if (seen.has(val)) {
      const defVal = DEFAULT_SHORTCUTS[key];
      if (defVal && !seen.has(defVal)) {
        out.shortcuts[key] = defVal;
        seen.add(defVal);
      } else {
        out.shortcuts[key] = '';
      }
    } else {
      seen.add(val);
    }
  }

  return out;
}

export class SettingsStore {
  #filePath;
  #settings;
  #listeners = new Set();

  constructor({ runtimeDir = resolveRuntimeDir() } = {}) {
    this.#filePath = getSettingsFilePath(runtimeDir);
    const loaded = readJsonSafe(this.#filePath, null);
    this.#settings = sanitizeSettings(loaded || {});
    if (!loaded) {
      this.#persist();
    }
  }

  get filePath() {
    return this.#filePath;
  }

  get() {
    return {
      ...this.#settings,
      approvalRules: [...this.#settings.approvalRules],
      shortcuts: { ...this.#settings.shortcuts },
    };
  }

  onChange(listener) {
    this.#listeners.add(listener);
    return () => this.#listeners.delete(listener);
  }

  update(patch) {
    if (!patch || typeof patch !== 'object') {
      const err = new Error('设置载荷必须是对象');
      err.status = 400;
      throw err;
    }

    if (Object.hasOwn(patch, 'hotkey')) {
      const check = validateHotkeyString(patch.hotkey);
      if (!check.valid) {
        const err = new Error(check.error);
        err.status = 400;
        throw err;
      }
      patch = { ...patch, hotkey: check.value };
    }

    if (Object.hasOwn(patch, 'shortcuts')) {
      if (!patch.shortcuts || typeof patch.shortcuts !== 'object' || Array.isArray(patch.shortcuts)) {
        const err = new Error('快捷键配置格式无效');
        err.status = 400;
        throw err;
      }
      const validatedPatch = {};
      for (const key of SHORTCUT_KEYS) {
        if (!Object.hasOwn(patch.shortcuts, key)) continue;
        const check = validateShortcutString(patch.shortcuts[key]);
        if (!check.valid) {
          const err = new Error(`快捷键（${SHORTCUT_LABELS[key] || key}）无效：${check.error}`);
          err.status = 400;
          throw err;
        }
        validatedPatch[key] = check.value;
      }
      patch = {
        ...patch,
        shortcuts: { ...this.#settings.shortcuts, ...validatedPatch },
      };
    }

    const effectiveHotkey = Object.hasOwn(patch, 'hotkey') ? patch.hotkey : this.#settings.hotkey;
    const effectiveShortcuts = Object.hasOwn(patch, 'shortcuts') ? patch.shortcuts : this.#settings.shortcuts;
    const used = new Map([[effectiveHotkey, '全局唤醒键']]);
    for (const key of SHORTCUT_KEYS) {
      const val = effectiveShortcuts[key];
      if (!val) continue;
      if (used.has(val)) {
        const err = new Error(`快捷键 ${val} 冲突，已被「${used.get(val)}」占用`);
        err.status = 400;
        throw err;
      }
      used.set(val, SHORTCUT_LABELS[key] || key);
    }

    if (Object.hasOwn(patch, 'approvalRules') && Array.isArray(patch.approvalRules)) {
      for (const r of patch.approvalRules) {
        if (typeof r !== 'string' || !r.trim()) continue;
        const trimmed = r.trim();
        if (!isSafeRegexPattern(trimmed)) {
          const err = new Error(`正则规则存在回溯风险或过长：${trimmed}`);
          err.status = 400;
          throw err;
        }
        try {
          new RegExp(trimmed, 'i');
        } catch {
          const err = new Error(`正则规则语法无效：${trimmed}`);
          err.status = 400;
          throw err;
        }
      }
    }

    const next = sanitizeSettings({ ...this.#settings, ...patch });
    this.#settings = next;
    this.#persist();

    const snapshot = this.get();
    for (const fn of this.#listeners) {
      try {
        fn(snapshot);
      } catch {
        // Listener errors must not break settings persistence.
      }
    }
    return snapshot;
  }

  #persist() {
    writeJsonAtomic(this.#filePath, this.#settings);
  }
}
