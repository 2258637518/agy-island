export const SLASH_COMMANDS = [
  {
    id: 'region',
    command: '/region',
    title: '框选区域截图',
    desc: '冻结桌面，拖拽框选局部区域并附加至输入区',
    badge: '局部',
    shortcutKey: 'captureRegion',
    keywords: ['region', 'area', 'crop', 'snip', 'shot', 'capture', '框选', '区域', '截屏', '截图'],
  },
  {
    id: 'window',
    command: '/window',
    title: '截取来源窗口',
    desc: '排除主/子岛与面板，截取来源窗口并附加至输入区（无窗口则回退当前屏）',
    badge: '推荐',
    shortcutKey: 'captureWindow',
    keywords: ['window', 'win', 'shot', 'capture', '窗口', '截屏', '截图'],
  },
  {
    id: 'screen',
    command: '/screen',
    title: '截取当前屏幕',
    desc: '排除主/子岛与面板，截取当前显示器并附加至输入区',
    badge: '全屏',
    shortcutKey: 'captureScreen',
    keywords: ['screen', 'full', 'shot', 'capture', '屏幕', '全屏', '截屏', '截图'],
  },
  {
    id: 'side',
    command: '/side',
    title: '切换侧边停靠栏',
    desc: '贴靠屏幕侧边全高阅读（可拖拽调宽高或换边，Esc 先退出侧栏）',
    badge: '阅读',
    shortcutKey: 'toggleSideDock',
    keywords: ['side', 'dock', 'expand', 'wide', 'tall', '侧边', '贴边', '放大', '全高', '阅读'],
  },
  {
    id: 'copy',
    command: '/copy',
    title: '复制最新回复并收起',
    desc: '复制最新 AI 回复至剪贴板，桌面端同步收起面板并归还焦点',
    badge: '效率',
    shortcutKey: 'copyLastReply',
    keywords: ['copy', 'cp', '复制', '回答', '结果'],
  },
  {
    id: 'new',
    command: '/new',
    title: '新建空白草稿',
    desc: '将当前槽位重置为空白草稿（发送首条消息时创建对话）',
    badge: '对话',
    shortcutKey: 'newSession',
    keywords: ['new', 'chat', 'session', '新建', '草稿', '快问', '对话'],
  },
  {
    id: 'pin',
    command: '/pin',
    title: '保持面板展开',
    desc: '锁定当前面板，失焦时不自动收起',
    badge: '视图',
    shortcutKey: 'togglePin',
    keywords: ['pin', 'top', 'lock', '图钉', '保持', '固定', '置顶'],
  },
  {
    id: 'settings',
    command: '/settings',
    title: '打开偏好设置',
    desc: '配置主/子岛策略、停靠外观、壁纸、快捷键与命令门控',
    badge: '配置',
    shortcutKey: 'openSettings',
    keywords: ['settings', 'config', 'pref', '设置', '偏好', '配置'],
  },
];

/**
 * Detect active `/` command token only at string start or right after whitespace,
 * avoiding false positives on URLs (`https://...`) or file paths (`foo/bar`).
 */
export function detectSlashTrigger(value, cursorPos) {
  if (typeof value !== 'string') return null;
  const pos = Number.isFinite(cursorPos) ? Math.max(0, Math.min(value.length, cursorPos)) : value.length;
  const before = value.slice(0, pos);
  const match = before.match(/(?:^|\s)(\/[^\s/]*)$/);
  if (!match) return null;
  const token = match[1];
  const start = pos - token.length;
  return {
    start,
    end: pos,
    query: token.slice(1),
  };
}

export function filterSlashCommands(query, commands = SLASH_COMMANDS) {
  const q = String(query || '').trim().toLowerCase();
  if (!q) return [...commands];

  const prefixMatches = [];
  const otherMatches = [];
  for (const cmd of commands) {
    const id = String(cmd.id || '').toLowerCase();
    const command = String(cmd.command || '').toLowerCase();
    const title = String(cmd.title || '').toLowerCase();
    const desc = String(cmd.desc || '').toLowerCase();
    const keywords = Array.isArray(cmd.keywords) ? cmd.keywords.map((k) => String(k).toLowerCase()) : [];

    if (id.startsWith(q) || command.slice(1).startsWith(q)) {
      prefixMatches.push(cmd);
    } else if (
      id.includes(q) ||
      title.includes(q) ||
      desc.includes(q) ||
      keywords.some((k) => k.includes(q))
    ) {
      otherMatches.push(cmd);
    }
  }
  return [...prefixMatches, ...otherMatches];
}

export function stripSlashToken(value, trigger) {
  const src = String(value || '');
  if (!trigger || typeof trigger.start !== 'number' || typeof trigger.end !== 'number') {
    return { text: src, cursor: src.length };
  }
  const before = src.slice(0, Math.max(0, trigger.start));
  const after = src.slice(Math.max(trigger.start, trigger.end));
  const cleanBefore = before.replace(/[ \t]+$/, '');
  const cleanAfter = after.replace(/^[ \t]+/, '');
  const joiner = cleanBefore && cleanAfter ? ' ' : '';
  const text = `${cleanBefore}${joiner}${cleanAfter}`;
  const cursor = cleanBefore.length + joiner.length;
  return { text, cursor };
}
