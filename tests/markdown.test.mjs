import assert from 'node:assert/strict';
import test from 'node:test';

import { formatModelName, parseFileLinkTarget, renderMarkdown } from '../ui/markdown.js';

test('parseFileLinkTarget decodes Windows paths and extracts line ranges', () => {
  assert.deepEqual(
    parseFileLinkTarget('file:///g:/my_project/Agy%20Island/tests/transcript-tailer.test.mjs'),
    {
      filePath: 'g:/my_project/Agy Island/tests/transcript-tailer.test.mjs',
      lineRange: '',
    }
  );

  assert.deepEqual(
    parseFileLinkTarget('file:///g:/my_project/Agy%20Island/native/win32/src/panel_window.cpp#L10-L25'),
    {
      filePath: 'g:/my_project/Agy Island/native/win32/src/panel_window.cpp',
      lineRange: '10-25',
    }
  );
});

test('renderMarkdown converts file:/// links into typed file chips without raw URLs or XSS', () => {
  const md = [
    '- 扩充测试 [transcript-tailer.test.mjs](file:///g:/my_project/Agy%20Island/tests/transcript-tailer.test.mjs)',
    '- 部署脚本 [deploy-plugin.ps1](file:///g:/my_project/Agy%20Island/scripts/deploy-plugin.ps1)',
    '- 行号定位 [`panel_window.cpp`](file:///g:/my_project/Agy%20Island/native/win32/src/panel_window.cpp#L10-L25)',
    '- 含普通代码 `node --test` 与 [网页链接](https://example.com)',
    '- 尝试注入 [<img src=x onerror=alert(1)>](file:///g:/a%22b/evil.mjs)',
  ].join('\n');

  const { html } = renderMarkdown(md);

  assert.ok(!html.includes('file:///'));
  assert.ok(html.includes('class="file-chip"'));
  assert.ok(html.includes('ft-js">JS<'));
  assert.ok(html.includes('ft-shell">&gt;_<'));
  assert.ok(html.includes('ft-cpp">C++<'));
  assert.ok(html.includes('<span class="file-chip-name">panel_window.cpp</span><span class="file-chip-line">:10-25</span>'));
  assert.ok(!html.includes('<code class="inline-code">panel_window.cpp'));
  assert.ok(html.includes('<code class="inline-code">node --test</code>'));
  assert.ok(html.includes('href="https://example.com"'));
  assert.ok(!html.includes('<img src=x'));
  assert.ok(html.includes('&lt;img src=x onerror=alert(1)&gt;'));
});

test('renderMarkdown supports ordered lists, GFM tables, strikethrough, hr, and formatModelName', () => {
  const md = [
    '1. 第一步 ~~旧内容~~',
    '2. 第二步 **加粗**',
    '',
    '---',
    '',
    '| 文件 | 说明 |',
    '| :--- | :--- |',
    '| [app.js](file:///g:/my_project/Agy%20Island/ui/app.js) | 核心逻辑 |',
  ].join('\n');

  const { html } = renderMarkdown(md);
  assert.ok(html.includes('<ol><li>第一步 <del>旧内容</del></li><li>第二步 <strong>加粗</strong></li></ol>'));
  assert.ok(html.includes('<hr class="md-hr" />'));
  assert.ok(html.includes('<div class="md-table-wrap"><table class="md-table">'));
  assert.ok(html.includes('<th>文件</th><th>说明</th>'));
  assert.ok(html.includes('ft-js">JS<'));
  assert.ok(html.includes('<td>核心逻辑</td>'));

  assert.equal(formatModelName('gemini-4-hydrogen-high'), 'Gemini 4');
  assert.equal(formatModelName('gemini-2.5-pro'), 'Gemini 2.5 Pro');
  assert.equal(formatModelName('gemini-2.5-flash-lite'), 'Gemini 2.5 Flash Lite');
  assert.equal(formatModelName(''), '');
});

test('renderMarkdown collapses long code blocks (>16 lines) while keeping short blocks open', () => {
  const shortLines = Array.from({ length: 5 }, (_, i) => `const a${i} = ${i};`).join('\n');
  const longLines = Array.from({ length: 20 }, (_, i) => `const line${i} = ${i};`).join('\n');
  const md = `\`\`\`js\n${shortLines}\n\`\`\`\n\n\`\`\`js\n${longLines}\n\`\`\``;

  const { html } = renderMarkdown(md);
  assert.ok(html.includes('<div class="code-block" data-code-idx="0" data-line-count="5">'));
  assert.ok(html.includes('<div class="code-block is-collapsible is-collapsed" data-code-idx="1" data-line-count="20">'));
  assert.ok(html.includes('code-fade-mask'));
  assert.ok(html.includes('展开全部（20 行）'));
});

test('renderMarkdown scopes code highlight by language and supports task lists, nested lists, and multi-line blockquotes', () => {
  const md = [
    '```cpp',
    '#include <vector>',
    '// C++ comment',
    'int x = 42;',
    '```',
    '',
    '```css',
    '.box { color: #38bdf8; }',
    '```',
    '',
    '```py',
    '# python comment',
    'def run(): return True',
    '```',
    '',
    '- [x] 已完成任务',
    '- [ ] 待办任务',
    '',
    '- 外层项',
    '  - 嵌套子项',
    '',
    '> 引用第一行',
    '> 引用第二行',
  ].join('\n');

  const { html } = renderMarkdown(md);
  // C++ #include must NOT be highlighted as a comment
  assert.ok(!html.includes('<span class="tok-com">#include'));
  assert.ok(html.includes('<span class="tok-com">// C++ comment</span>'));
  // CSS hex color must NOT be highlighted as a comment
  assert.ok(!html.includes('<span class="tok-com">#38bdf8'));
  assert.ok(html.includes('<span class="tok-num">#38bdf8</span>'));
  // Python # comment IS highlighted as a comment
  assert.ok(html.includes('<span class="tok-com"># python comment</span>'));
  // Task list & nested list & merged blockquote
  assert.ok(html.includes('<ul class="md-task-list">'));
  assert.ok(html.includes('md-task-item checked'));
  assert.ok(html.includes('<ul><li>外层项<ul><li>嵌套子项</li></ul></li></ul>'));
  assert.ok(html.includes('<blockquote>引用第一行<br />引用第二行</blockquote>'));
});

test('renderMarkdown gracefully renders trailing unclosed fenced code block during streaming', () => {
  const md = '正在编写代码：\n```cpp\n#include <iostream>\nint main() {\n  return 0;';
  const { html, codeSnippets } = renderMarkdown(md);
  assert.ok(html.includes('class="code-block is-streaming"'));
  assert.ok(html.includes('code-streaming-badge'));
  assert.ok(html.includes('<span class="tok-kw">int</span>'));
  assert.ok(!html.includes('is-collapsed'));
  assert.equal(codeSnippets.length, 1);
  assert.ok(codeSnippets[0].includes('return 0;'));
});
