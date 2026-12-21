import assert from 'node:assert/strict';
import test from 'node:test';

import {
  SLASH_COMMANDS,
  detectSlashTrigger,
  filterSlashCommands,
  stripSlashToken,
} from '../ui/slash-commands.js';

test('detectSlashTrigger triggers at start or after whitespace and ignores URLs/paths', () => {
  assert.deepEqual(detectSlashTrigger('/', 1), { start: 0, end: 1, query: '' });
  assert.deepEqual(detectSlashTrigger('请看下 /win', 8), { start: 4, end: 8, query: 'win' });
  assert.deepEqual(detectSlashTrigger('第一行\n/截屏', 7), { start: 4, end: 7, query: '截屏' });

  // Should NOT trigger inside URLs or file paths
  assert.equal(detectSlashTrigger('https://example.com/window', 26), null);
  assert.equal(detectSlashTrigger('src/main', 8), null);
  assert.equal(detectSlashTrigger('/window 已输入空格 ', 14), null);
});

test('filterSlashCommands matches commands, keywords, and prioritizes prefixes', () => {
  assert.equal(filterSlashCommands('').length, SLASH_COMMANDS.length);

  const byWin = filterSlashCommands('win');
  assert.equal(byWin[0].id, 'window');

  const byScreen = filterSlashCommands('screen');
  assert.equal(byScreen[0].id, 'screen');

  const bySideEn = filterSlashCommands('dock');
  assert.equal(bySideEn[0].id, 'side');
  assert.equal(bySideEn[0].shortcutKey, 'toggleSideDock');

  const bySideZh = filterSlashCommands('贴边');
  assert.equal(bySideZh[0].id, 'side');

  const byRegion = filterSlashCommands('reg');
  assert.equal(byRegion[0].id, 'region');
  assert.equal(byRegion[0].shortcutKey, 'captureRegion');

  const byZhShot = filterSlashCommands('截屏');
  assert.deepEqual(
    byZhShot.map((c) => c.id),
    ['region', 'window', 'screen']
  );

  const byCopy = filterSlashCommands('复制');
  assert.equal(byCopy[0].id, 'copy');

  assert.equal(filterSlashCommands('not_exist_cmd').length, 0);
});

test('stripSlashToken cleanly removes slash token while keeping surrounding text', () => {
  const t1 = detectSlashTrigger('/win', 4);
  assert.deepEqual(stripSlashToken('/win', t1), { text: '', cursor: 0 });

  const t2 = detectSlashTrigger('请看报错 /window', 12);
  assert.deepEqual(stripSlashToken('请看报错 /window', t2), { text: '请看报错', cursor: 4 });

  const t3 = detectSlashTrigger('前面 /pin 后面', 7);
  assert.deepEqual(stripSlashToken('前面 /pin 后面', t3), { text: '前面 后面', cursor: 3 });
});
