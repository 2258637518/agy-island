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

export const SHORTCUT_DEFINITIONS = Object.freeze([
  {
    key: 'toggleSideDock',
    group: '视图与窗口',
    label: '切换侧边停靠栏',
    desc: '贴靠屏幕侧边全高阅读，再次触发或按 Esc 退出侧栏',
    defaultValue: DEFAULT_SHORTCUTS.toggleSideDock,
  },
  {
    key: 'togglePin',
    group: '视图与窗口',
    label: '保持面板展开',
    desc: '锁定当前面板，失焦时不自动收起',
    defaultValue: DEFAULT_SHORTCUTS.togglePin,
  },
  {
    key: 'pinCapsule',
    group: '视图与窗口',
    label: '切换常驻子岛',
    desc: '将当前对话固定为常驻子岛；已固定时再按关闭（总上限 5）',
    defaultValue: DEFAULT_SHORTCUTS.pinCapsule,
  },
  {
    key: 'focusHost',
    group: '视图与窗口',
    label: '切回 Antigravity 主窗口',
    desc: '将 Antigravity 主窗口切到前台（不会自动定位到当前槽位对话）',
    defaultValue: DEFAULT_SHORTCUTS.focusHost,
  },
  {
    key: 'openSettings',
    group: '视图与窗口',
    label: '打开 / 关闭偏好设置',
    desc: '在对话视图与偏好设置页之间切换',
    defaultValue: DEFAULT_SHORTCUTS.openSettings,
  },
  {
    key: 'captureWindow',
    group: '效率与截图',
    label: '截取来源窗口',
    desc: '排除主/子岛与面板，截取来源窗口并附加至输入区（无窗口则回退当前屏）',
    defaultValue: DEFAULT_SHORTCUTS.captureWindow,
  },
  {
    key: 'captureScreen',
    group: '效率与截图',
    label: '截取当前屏幕',
    desc: '排除主/子岛与面板，截取当前显示器并附加至输入区',
    defaultValue: DEFAULT_SHORTCUTS.captureScreen,
  },
  {
    key: 'captureRegion',
    group: '效率与截图',
    label: '框选区域截图',
    desc: '冻结桌面，拖拽框选局部区域并附加至输入区',
    defaultValue: DEFAULT_SHORTCUTS.captureRegion,
  },
  {
    key: 'copyLastReply',
    group: '效率与截图',
    label: '复制最新回复并收起',
    desc: '复制最新 AI 回复至剪贴板，桌面端同步收起面板并归还焦点',
    defaultValue: DEFAULT_SHORTCUTS.copyLastReply,
  },
  {
    key: 'newSession',
    group: '效率与截图',
    label: '新建空白草稿',
    desc: '将当前槽位重置为空白草稿（发送首条消息时创建对话）',
    defaultValue: DEFAULT_SHORTCUTS.newSession,
  },
  {
    key: 'prevReply',
    group: '阅读与导航',
    label: '上一条 AI 回复',
    desc: '长对话中向上定位上一条 AI 回复',
    defaultValue: DEFAULT_SHORTCUTS.prevReply,
  },
  {
    key: 'nextReply',
    group: '阅读与导航',
    label: '下一条 AI 回复',
    desc: '长对话中向下定位下一条 AI 回复',
    defaultValue: DEFAULT_SHORTCUTS.nextReply,
  },
]);

export function resolveShortcuts(settings) {
  const raw = settings && typeof settings.shortcuts === 'object' ? settings.shortcuts : {};
  const resolved = {};
  for (const def of SHORTCUT_DEFINITIONS) {
    if (Object.hasOwn(raw, def.key) && typeof raw[def.key] === 'string') {
      resolved[def.key] = raw[def.key];
    } else {
      resolved[def.key] = def.defaultValue;
    }
  }
  return resolved;
}

const CODE_MAIN_MAP = new Map([
  ['Space', 'Space'],
  ['Tab', 'Tab'],
  ['Enter', 'Enter'],
  ['Backspace', 'Backspace'],
  ['Delete', 'Delete'],
  ['Insert', 'Insert'],
  ['Home', 'Home'],
  ['End', 'End'],
  ['PageUp', 'PageUp'],
  ['PageDown', 'PageDown'],
  ['Backquote', '`'],
  ['Minus', '-'],
  ['Equal', '='],
  ['BracketLeft', '['],
  ['BracketRight', ']'],
  ['Backslash', '\\'],
  ['Semicolon', ';'],
  ['Quote', "'"],
  ['Comma', ','],
  ['Period', '.'],
  ['Slash', '/'],
]);

/**
 * Convert a KeyboardEvent into canonical shortcut syntax matching settings-store.mjs.
 * Returns null for lone modifier keys, or { error } for invalid keys (including Esc).
 */
export function keyEventToCanonicalShortcut(e) {
  if (!e) return null;
  if (['Control', 'Alt', 'Shift', 'Meta'].includes(e.key)) return null;
  if (e.key === 'Escape' || e.code === 'Escape') {
    return { error: 'Esc 不可作为自定义快捷键' };
  }

  const mods = [];
  if (e.ctrlKey) mods.push('Ctrl');
  if (e.altKey) mods.push('Alt');
  if (e.shiftKey) mods.push('Shift');
  if (e.metaKey) mods.push('Win');

  let main = '';
  const code = String(e.code || '');
  if (/^Key[A-Z]$/.test(code)) {
    main = code.slice(3);
  } else if (/^Digit[0-9]$/.test(code)) {
    main = code.slice(5);
  } else if (/^F([1-9]|1[0-2])$/.test(code)) {
    main = code;
  } else if (/^Arrow(Up|Down|Left|Right)$/.test(code)) {
    main = code.slice(5);
  } else if (CODE_MAIN_MAP.has(code)) {
    main = CODE_MAIN_MAP.get(code);
  }

  if (!main) {
    return { error: `不支持的按键：${code || e.key}` };
  }
  if (mods.length === 0 && !/^F([1-9]|1[0-2])$/.test(main)) {
    return { error: '需至少搭配 Ctrl / Alt / Shift / Win 修饰键之一（F1–F12 可单独使用）' };
  }
  return { hotkey: [...mods, main].join('+') };
}

export function findShortcutConflicts(globalHotkey, shortcuts) {
  const conflicts = [];
  const labelMap = new Map(SHORTCUT_DEFINITIONS.map((d) => [d.key, d.label]));
  const used = new Map();
  const normGlobal = String(globalHotkey || '').trim();
  if (normGlobal) {
    used.set(normGlobal, '全局唤醒键');
  }
  for (const def of SHORTCUT_DEFINITIONS) {
    const val = String(shortcuts?.[def.key] || '').trim();
    if (!val) continue;
    if (used.has(val)) {
      conflicts.push({
        key: def.key,
        hotkey: val,
        conflictWith: used.get(val),
      });
    } else {
      used.set(val, labelMap.get(def.key) || def.key);
    }
  }
  return conflicts;
}

export function matchShortcutAction(canonicalHotkey, shortcuts) {
  const needle = String(canonicalHotkey || '').trim();
  if (!needle || !shortcuts || typeof shortcuts !== 'object') return '';
  for (const def of SHORTCUT_DEFINITIONS) {
    if (String(shortcuts[def.key] || '').trim() === needle) {
      return def.key;
    }
  }
  return '';
}
