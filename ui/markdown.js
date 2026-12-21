function escapeHtml(str) {
  return String(str)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;')
    .replace(/'/g, '&#39;');
}

const HASH_COMMENT_LANGS = new Set([
  'py', 'python', 'sh', 'bash', 'zsh', 'shell', 'ps1', 'powershell', 'pwsh',
  'yaml', 'yml', 'toml', 'ini', 'conf', 'cfg', 'rb', 'ruby', 'r', 'cmake', 'makefile', 'dockerfile',
]);
const CSS_LANGS = new Set(['css', 'scss', 'less']);
const HASH_TOKEN_RE =
  /(#[^\n]*|&quot;(?:\\.|(?!&quot;|\n).)*?&quot;|&#39;(?:\\.|(?!&#39;|\n).)*?&#39;|\b(?:def|class|import|from|as|if|elif|else|for|while|return|yield|try|except|finally|raise|with|lambda|pass|break|continue|async|await|in|not|and|or|is|True|False|None|function|param|local|export|fi|then|do|done|esac)\b|\b\d+(?:\.\d+)?\b)/g;
const CSS_TOKEN_RE =
  /(\/\*[\s\S]*?\*\/|&quot;(?:\\.|(?!&quot;|\n).)*?&quot;|&#39;(?:\\.|(?!&#39;|\n).)*?&#39;|#[0-9a-fA-F]{3,8}\b|\b(?:px|em|rem|vh|vw|fr|ms|s|deg|important|flex|grid|none|block|inline-flex|absolute|relative|fixed|solid|auto)\b|\b\d+(?:\.\d+)?\b)/g;
const CLIKE_TOKEN_RE =
  /(\/\/[^\n]*|\/\*[\s\S]*?\*\/|&quot;(?:\\.|(?!&quot;|\n).)*?&quot;|&#39;(?:\\.|(?!&#39;|\n).)*?&#39;|^[ \t]*#[a-zA-Z_]\w*|\b(?:const|let|var|function|async|await|return|import|export|from|if|else|switch|case|default|for|while|do|break|continue|class|struct|enum|interface|type|public|private|protected|namespace|using|template|typename|constexpr|static|virtual|override|auto|void|int|float|double|bool|char|size_t|uint8_t|uint32_t|uint64_t|try|catch|throw|new|delete|sizeof|true|false|null|nullptr|undefined|fn|mut|pub|impl|match|package|func|go|defer)\b|\b0x[0-9a-fA-F]+\b|\b\d+(?:\.\d+)?\b)/gm;

function highlightCode(codeText, lang = '') {
  const escaped = escapeHtml(codeText);
  const normLang = String(lang || '').trim().toLowerCase();
  // Single-pass token highlighting on already HTML-escaped text, scoped by language family
  // so C/C++ #include or CSS #hex colors are never mis-colored as comments.
  if (HASH_COMMENT_LANGS.has(normLang)) {
    return escaped.replace(HASH_TOKEN_RE, (m) => {
      if (m.startsWith('#')) return `<span class="tok-com">${m}</span>`;
      if (m.startsWith('&quot;') || m.startsWith('&#39;')) return `<span class="tok-str">${m}</span>`;
      if (/^\d/.test(m)) return `<span class="tok-num">${m}</span>`;
      return `<span class="tok-kw">${m}</span>`;
    });
  }
  if (CSS_LANGS.has(normLang)) {
    return escaped.replace(CSS_TOKEN_RE, (m) => {
      if (m.startsWith('/*')) return `<span class="tok-com">${m}</span>`;
      if (m.startsWith('&quot;') || m.startsWith('&#39;')) return `<span class="tok-str">${m}</span>`;
      if (m.startsWith('#') || /^\d/.test(m)) return `<span class="tok-num">${m}</span>`;
      return `<span class="tok-kw">${m}</span>`;
    });
  }
  return escaped.replace(CLIKE_TOKEN_RE, (m) => {
    if (m.startsWith('//') || m.startsWith('/*')) return `<span class="tok-com">${m}</span>`;
    if (m.startsWith('&quot;') || m.startsWith('&#39;')) return `<span class="tok-str">${m}</span>`;
    if (/^\d|^0x/i.test(m)) return `<span class="tok-num">${m}</span>`;
    return `<span class="tok-kw">${m}</span>`;
  });
}

const FILE_EXT_BADGES = new Map([
  ['.js', { badgeText: 'JS', badgeKind: 'js' }],
  ['.mjs', { badgeText: 'JS', badgeKind: 'js' }],
  ['.cjs', { badgeText: 'JS', badgeKind: 'js' }],
  ['.ts', { badgeText: 'TS', badgeKind: 'ts' }],
  ['.tsx', { badgeText: 'TS', badgeKind: 'ts' }],
  ['.jsx', { badgeText: 'JSX', badgeKind: 'jsx' }],
  ['.ps1', { badgeText: '>_', badgeKind: 'shell' }],
  ['.sh', { badgeText: '>_', badgeKind: 'shell' }],
  ['.bash', { badgeText: '>_', badgeKind: 'shell' }],
  ['.zsh', { badgeText: '>_', badgeKind: 'shell' }],
  ['.bat', { badgeText: '>_', badgeKind: 'shell' }],
  ['.cmd', { badgeText: '>_', badgeKind: 'shell' }],
  ['.cpp', { badgeText: 'C++', badgeKind: 'cpp' }],
  ['.cc', { badgeText: 'C++', badgeKind: 'cpp' }],
  ['.cxx', { badgeText: 'C++', badgeKind: 'cpp' }],
  ['.c', { badgeText: 'C', badgeKind: 'cpp' }],
  ['.h', { badgeText: 'H', badgeKind: 'header' }],
  ['.hpp', { badgeText: 'H', badgeKind: 'header' }],
  ['.hh', { badgeText: 'H', badgeKind: 'header' }],
  ['.json', { badgeText: '{}', badgeKind: 'json' }],
  ['.jsonl', { badgeText: '{}', badgeKind: 'json' }],
  ['.css', { badgeText: '#', badgeKind: 'css' }],
  ['.scss', { badgeText: '#', badgeKind: 'css' }],
  ['.less', { badgeText: '#', badgeKind: 'css' }],
  ['.html', { badgeText: '<>', badgeKind: 'html' }],
  ['.htm', { badgeText: '<>', badgeKind: 'html' }],
  ['.md', { badgeText: 'MD', badgeKind: 'md' }],
  ['.mdx', { badgeText: 'MD', badgeKind: 'md' }],
  ['.py', { badgeText: 'PY', badgeKind: 'py' }],
  ['.png', { badgeText: 'IMG', badgeKind: 'img' }],
  ['.jpg', { badgeText: 'IMG', badgeKind: 'img' }],
  ['.jpeg', { badgeText: 'IMG', badgeKind: 'img' }],
  ['.webp', { badgeText: 'IMG', badgeKind: 'img' }],
  ['.gif', { badgeText: 'IMG', badgeKind: 'img' }],
  ['.svg', { badgeText: 'IMG', badgeKind: 'img' }],
  ['.yml', { badgeText: 'CFG', badgeKind: 'cfg' }],
  ['.yaml', { badgeText: 'CFG', badgeKind: 'cfg' }],
  ['.toml', { badgeText: 'CFG', badgeKind: 'cfg' }],
  ['.xml', { badgeText: 'CFG', badgeKind: 'cfg' }],
  ['.ini', { badgeText: 'CFG', badgeKind: 'cfg' }],
  ['.manifest', { badgeText: 'CFG', badgeKind: 'cfg' }],
]);

const GENERIC_FOLDER_SVG =
  '<svg viewBox="0 0 16 16" width="12" height="12" fill="none" stroke="currentColor" stroke-width="1.4"><path d="M2 4.2a1 1 0 0 1 1-1h3.2l1.2 1.3H13a1 1 0 0 1 1 1v6.3a1 1 0 0 1-1 1H3a1 1 0 0 1-1-1z" stroke-linejoin="round"/></svg>';
const GENERIC_FILE_SVG =
  '<svg viewBox="0 0 16 16" width="12" height="12" fill="none" stroke="currentColor" stroke-width="1.4"><path d="M4 2.3h5.3L12.7 5.7V13a.8.8 0 0 1-.8.8H4a.8.8 0 0 1-.8-.8V3.1a.8.8 0 0 1 .8-.8z" stroke-linejoin="round"/><path d="M9.2 2.4V5.8h3.4"/></svg>';

export function parseFileLinkTarget(rawUrl) {
  const src = String(rawUrl || '').trim();
  const hashIdx = src.indexOf('#');
  const rawBody = (hashIdx >= 0 ? src.slice(0, hashIdx) : src).replace(/^file:\/\/\/?/i, '');
  const hash = hashIdx >= 0 ? src.slice(hashIdx) : '';

  let filePath = rawBody;
  try {
    filePath = decodeURIComponent(rawBody);
  } catch {
    // Keep raw path if percent-encoding is malformed.
  }
  if (/^\/[A-Za-z]:/.test(filePath)) {
    filePath = filePath.slice(1);
  }

  let lineRange = '';
  const lineMatch = hash.match(/^#L(\d+)(?:-L?(\d+))?$/i);
  if (lineMatch) {
    lineRange = lineMatch[2] ? `${lineMatch[1]}-${lineMatch[2]}` : lineMatch[1];
  }
  return { filePath, lineRange };
}

function resolveFileBadge(label, filePath) {
  const cleanPath = String(filePath || '').trim();
  const cleanLabel = String(label || '').trim();
  const isFolder = cleanPath.endsWith('/') || cleanPath.endsWith('\\') || cleanLabel.endsWith('/');
  if (isFolder) {
    return { badgeText: '', badgeKind: 'generic', isFolder: true };
  }
  const probe = (cleanPath || cleanLabel).toLowerCase();
  const slashIdx = Math.max(probe.lastIndexOf('/'), probe.lastIndexOf('\\'));
  const baseName = slashIdx >= 0 ? probe.slice(slashIdx + 1) : probe;
  const dotIdx = baseName.lastIndexOf('.');
  if (dotIdx > 0) {
    const ext = baseName.slice(dotIdx);
    const mapped = FILE_EXT_BADGES.get(ext);
    if (mapped) return { ...mapped, isFolder: false };
  }
  return { badgeText: '', badgeKind: 'generic', isFolder: false };
}

function renderFileChip(label, rawUrl) {
  const cleanLabel = String(label || '').trim().replace(/^`+|`+$/g, '') || '文件';
  const { filePath, lineRange } = parseFileLinkTarget(rawUrl);
  const { badgeText, badgeKind, isFolder } = resolveFileBadge(cleanLabel, filePath);
  const iconHtml = badgeText
    ? escapeHtml(badgeText)
    : isFolder
      ? GENERIC_FOLDER_SVG
      : GENERIC_FILE_SVG;
  const lineHtml = lineRange ? `<span class="file-chip-line">:${escapeHtml(lineRange)}</span>` : '';
  const safePath = escapeHtml(filePath || cleanLabel);
  return (
    `<button type="button" class="file-chip" data-file-path="${safePath}" title="${safePath}（点击复制路径）">` +
    `<span class="file-chip-icon ft-${badgeKind}">${iconHtml}</span>` +
    `<span class="file-chip-name">${escapeHtml(cleanLabel)}</span>` +
    lineHtml +
    `</button>`
  );
}

function renderInline(raw) {
  const fileTokens = [];
  let text = String(raw || '').replace(/\[([^\]]+)\]\((file:\/\/\/[^\s)]+)\)/gi, (_m, label, url) => {
    const idx = fileTokens.length;
    fileTokens.push(renderFileChip(label, url));
    return `\u0000FILE${idx}\u0000`;
  });

  const codeTokens = [];
  text = text.replace(/`([^`\n]+)`/g, (_m, code) => {
    const idx = codeTokens.length;
    codeTokens.push(`<code class="inline-code">${escapeHtml(code)}</code>`);
    return `\u0000CODE${idx}\u0000`;
  });

  const linkTokens = [];
  text = text.replace(/\[([^\]]+)\]\((https?:\/\/[^\s)]+)\)/g, (_m, label, url) => {
    const idx = linkTokens.length;
    linkTokens.push(`<a href="${escapeHtml(url)}" target="_blank" rel="noopener noreferrer">${escapeHtml(label)}</a>`);
    return `\u0000LINK${idx}\u0000`;
  });

  text = escapeHtml(text);
  text = text.replace(/\*\*([^*\n]+)\*\*/g, '<strong>$1</strong>');
  text = text.replace(/~~([^~\n]+)~~/g, '<del>$1</del>');
  text = text.replace(/\*([^*\n]+)\*/g, '<em>$1</em>');

  text = text.replace(/\u0000LINK(\d+)\u0000/g, (_m, i) => linkTokens[Number(i)] || '');
  text = text.replace(/\u0000CODE(\d+)\u0000/g, (_m, i) => codeTokens[Number(i)] || '');
  return text.replace(/\u0000FILE(\d+)\u0000/g, (_m, i) => fileTokens[Number(i)] || '');
}

const PUBLIC_MODEL_TIERS = new Set(['pro', 'flash', 'ultra', 'lite', 'mini', 'sonnet', 'opus', 'haiku']);

export function formatModelName(rawModel) {
  const s = String(rawModel || '').trim();
  if (!s) return '';
  const gem = s.match(/^gemini[-_\s]*(\d+(?:\.\d+)?)(?:[-_\s]+(.*))?$/i);
  if (gem) {
    const ver = gem[1];
    const tailParts = (gem[2] || '')
      .split(/[-_\s]+/)
      .filter((p) => PUBLIC_MODEL_TIERS.has(p.toLowerCase()))
      .map((p) => p.charAt(0).toUpperCase() + p.slice(1).toLowerCase());
    return tailParts.length > 0 ? `Gemini ${ver} ${tailParts.join(' ')}` : `Gemini ${ver}`;
  }
  return s
    .split(/[-_]+/)
    .filter(Boolean)
    .map((p) => p.charAt(0).toUpperCase() + p.slice(1))
    .join(' ');
}

function splitTableCells(line) {
  let trimmed = String(line || '').trim();
  if (trimmed.startsWith('|')) trimmed = trimmed.slice(1);
  if (trimmed.endsWith('|')) trimmed = trimmed.slice(0, -1);
  return trimmed.split(/(?<!\\)\|/).map((cell) => cell.replace(/\\\|/g, '|').trim());
}

function isTableSeparatorLine(line) {
  const trimmed = String(line || '').trim();
  if (!trimmed.includes('|')) return false;
  const cells = splitTableCells(trimmed);
  return cells.length >= 2 && cells.every((c) => /^:?-{2,}:?$/.test(c));
}

export const CODE_COLLAPSE_LINE_THRESHOLD = 16;

export function renderMarkdown(markdownText) {
  const src = String(markdownText || '').replace(/\r\n/g, '\n');
  const codeBlocks = [];
  const pushCodeBlock = (lang, code, { streaming = false } = {}) => {
    const idx = codeBlocks.length;
    const cleanCode = code.replace(/\n$/, '');
    const langLabel = escapeHtml(lang || 'text');
    const lineCount = cleanCode ? cleanCode.split('\n').length : 0;
    const isCollapsible = !streaming && lineCount > CODE_COLLAPSE_LINE_THRESHOLD;
    const blockClass = streaming
      ? 'code-block is-streaming'
      : isCollapsible
        ? 'code-block is-collapsible is-collapsed'
        : 'code-block';
    const linesBadge = streaming
      ? '<span class="code-streaming-badge">生成中…</span>'
      : isCollapsible
        ? `<span class="code-lines-badge">${lineCount} 行</span>`
        : '';
    const toggleHtml = isCollapsible
      ? `<div class="code-fade-mask"></div><button type="button" class="code-toggle-btn" aria-expanded="false">展开全部（${lineCount} 行）▾</button>`
      : '';
    const html =
      `<div class="${blockClass}" data-code-idx="${idx}" data-line-count="${lineCount}">` +
      `<div class="code-header"><span>${langLabel}${linesBadge}</span>` +
      `<button type="button" class="copy-code-btn">复制</button></div>` +
      `<pre><code>${highlightCode(cleanCode, lang)}</code></pre>${toggleHtml}</div>`;
    codeBlocks.push({ html, raw: cleanCode });
    return `\n\u0000BLOCK${idx}\u0000\n`;
  };

  let withPlaceholders = src.replace(/```([a-zA-Z0-9_+-]*)\n([\s\S]*?)```/g, (_m, lang, code) =>
    pushCodeBlock(lang, code, { streaming: false })
  );

  // Gracefully render trailing unclosed fenced code blocks during live streaming.
  withPlaceholders = withPlaceholders.replace(/(?:^|\n)```([a-zA-Z0-9_+-]*)\n([\s\S]*)$/, (_m, lang, code) =>
    pushCodeBlock(lang, code, { streaming: true })
  );

  const lines = withPlaceholders.split('\n');
  const out = [];
  const listStack = [];
  const quoteLines = [];

  const flushQuote = () => {
    if (quoteLines.length > 0) {
      out.push(`<blockquote>${quoteLines.map((q) => renderInline(q)).join('<br />')}</blockquote>`);
      quoteLines.length = 0;
    }
  };

  const closeAllLists = () => {
    while (listStack.length > 0) {
      const top = listStack.pop();
      if (top.liOpen) out.push('</li>');
      out.push(`</${top.type}>`);
    }
  };

  const openOrAdjustList = (type, indent, isTask = false) => {
    while (listStack.length > 0 && indent < listStack[listStack.length - 1].indent) {
      const top = listStack.pop();
      if (top.liOpen) out.push('</li>');
      out.push(`</${top.type}>`);
    }
    if (listStack.length === 0) {
      const cls = isTask ? ' class="md-task-list"' : '';
      out.push(`<${type}${cls}>`);
      listStack.push({ type, indent, isTask, liOpen: false });
      return;
    }
    const cur = listStack[listStack.length - 1];
    if (indent >= cur.indent + 2) {
      const cls = isTask ? ' class="md-task-list"' : '';
      out.push(`<${type}${cls}>`);
      listStack.push({ type, indent, isTask, liOpen: false });
      return;
    }
    if (cur.type !== type || cur.isTask !== isTask) {
      if (cur.liOpen) out.push('</li>');
      out.push(`</${cur.type}>`);
      listStack.pop();
      const cls = isTask ? ' class="md-task-list"' : '';
      out.push(`<${type}${cls}>`);
      listStack.push({ type, indent, isTask, liOpen: false });
    } else if (cur.liOpen) {
      out.push('</li>');
      cur.liOpen = false;
    }
  };

  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    const blockMatch = line.trim().match(/^\u0000BLOCK(\d+)\u0000$/);
    if (blockMatch && codeBlocks[Number(blockMatch[1])]) {
      flushQuote();
      closeAllLists();
      out.push(codeBlocks[Number(blockMatch[1])].html);
      continue;
    }

    // GFM Table: header row containing '|' followed by separator row
    if (line.includes('|') && i + 1 < lines.length && isTableSeparatorLine(lines[i + 1])) {
      flushQuote();
      closeAllLists();
      const headers = splitTableCells(line);
      const colCount = headers.length;
      const headHtml = `<thead><tr>${headers.map((h) => `<th>${renderInline(h)}</th>`).join('')}</tr></thead>`;
      const bodyRows = [];
      i += 1; // Skip separator row
      while (i + 1 < lines.length) {
        const nextLine = lines[i + 1];
        if (!nextLine.trim() || !nextLine.includes('|') || /^\u0000BLOCK\d+\u0000$/.test(nextLine.trim())) {
          break;
        }
        i += 1;
        const cells = splitTableCells(nextLine);
        while (cells.length < colCount) cells.push('');
        const tds = cells.slice(0, colCount).map((c) => `<td>${renderInline(c)}</td>`).join('');
        bodyRows.push(`<tr>${tds}</tr>`);
      }
      out.push(`<div class="md-table-wrap"><table class="md-table">${headHtml}<tbody>${bodyRows.join('')}</tbody></table></div>`);
      continue;
    }

    if (/^\s*(?:---|\*\*\*|___)\s*$/.test(line)) {
      flushQuote();
      closeAllLists();
      out.push('<hr class="md-hr" />');
      continue;
    }

    const headingMatch = line.match(/^(#{1,4})\s+(.+)$/);
    if (headingMatch) {
      flushQuote();
      closeAllLists();
      const level = headingMatch[1].length;
      out.push(`<h${level}>${renderInline(headingMatch[2])}</h${level}>`);
      continue;
    }

    const taskMatch = line.match(/^(\s*)[-*]\s+\[([ xX])\]\s+(.+)$/);
    if (taskMatch) {
      flushQuote();
      const indent = taskMatch[1].replace(/\t/g, '  ').length;
      const checked = taskMatch[2].toLowerCase() === 'x';
      openOrAdjustList('ul', indent, true);
      const top = listStack[listStack.length - 1];
      out.push(
        `<li class="md-task-item${checked ? ' checked' : ''}">` +
          `<span class="md-task-box">${checked ? '✓' : ''}</span>` +
          `<span class="md-task-text">${renderInline(taskMatch[3])}</span>`
      );
      top.liOpen = true;
      continue;
    }

    const ulMatch = line.match(/^(\s*)[-*]\s+(.+)$/);
    if (ulMatch) {
      flushQuote();
      const indent = ulMatch[1].replace(/\t/g, '  ').length;
      openOrAdjustList('ul', indent, false);
      const top = listStack[listStack.length - 1];
      out.push(`<li>${renderInline(ulMatch[2])}`);
      top.liOpen = true;
      continue;
    }

    const olMatch = line.match(/^(\s*)\d+\.\s+(.+)$/);
    if (olMatch) {
      flushQuote();
      const indent = olMatch[1].replace(/\t/g, '  ').length;
      openOrAdjustList('ol', indent, false);
      const top = listStack[listStack.length - 1];
      out.push(`<li>${renderInline(olMatch[2])}`);
      top.liOpen = true;
      continue;
    }

    const quoteMatch = line.match(/^>\s?(.*)$/);
    if (quoteMatch) {
      closeAllLists();
      quoteLines.push(quoteMatch[1]);
      continue;
    }

    if (!line.trim()) {
      flushQuote();
      closeAllLists();
      continue;
    }

    flushQuote();
    closeAllLists();
    out.push(`<p>${renderInline(line)}</p>`);
  }

  flushQuote();
  closeAllLists();
  return {
    html: out.join(''),
    codeSnippets: codeBlocks.map((b) => b.raw),
  };
}
