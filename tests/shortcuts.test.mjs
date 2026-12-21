import assert from 'node:assert/strict';
import test from 'node:test';

import {
  DEFAULT_SHORTCUTS,
  SHORTCUT_KEYS,
  sanitizeSettings,
  validateShortcutString,
} from '../sidecars/island/settings-store.mjs';
import {
  SHORTCUT_DEFINITIONS,
  findShortcutConflicts,
  keyEventToCanonicalShortcut,
  matchShortcutAction,
  resolveShortcuts,
} from '../ui/shortcuts.js';

test('default shortcuts have complete definitions and zero conflicts with Alt+Q', () => {
  assert.equal(SHORTCUT_KEYS.length, SHORTCUT_DEFINITIONS.length);
  const resolved = resolveShortcuts();
  assert.deepEqual(resolved, DEFAULT_SHORTCUTS);
  assert.deepEqual(findShortcutConflicts('Alt+Q', resolved), []);
});

test('validateShortcutString allows empty to disable and rejects Esc or bare keys', () => {
  assert.deepEqual(validateShortcutString(''), { valid: true, value: '' });
  assert.deepEqual(validateShortcutString('   '), { valid: true, value: '' });
  assert.deepEqual(validateShortcutString('ctrl + ,'), { valid: true, value: 'Ctrl+,' });
  assert.deepEqual(validateShortcutString('alt+arrowup'), { valid: true, value: 'Alt+Up' });

  assert.equal(validateShortcutString('Esc').valid, false);
  assert.equal(validateShortcutString('Alt+Escape').valid, false);
  assert.equal(validateShortcutString('D').valid, false);
});

test('findShortcutConflicts catches global hotkey and internal duplicate bindings', () => {
  const withGlobalConflict = { ...DEFAULT_SHORTCUTS, toggleSideDock: 'Alt+Q' };
  const c1 = findShortcutConflicts('Alt+Q', withGlobalConflict);
  assert.equal(c1.length, 1);
  assert.equal(c1[0].key, 'toggleSideDock');
  assert.equal(c1[0].conflictWith, '全局唤醒键');

  const withInternalConflict = { ...DEFAULT_SHORTCUTS, prevReply: 'Alt+D' };
  const c2 = findShortcutConflicts('Alt+Q', withInternalConflict);
  assert.equal(c2.length, 1);
  assert.equal(c2[0].key, 'prevReply');
});

test('sanitizeSettings repairs duplicate persisted shortcuts cleanly', () => {
  const sanitized = sanitizeSettings({
    hotkey: 'Alt+Q',
    shortcuts: {
      toggleSideDock: 'Alt+Q',
      copyLastReply: '',
      prevReply: 'alt+arrowup',
    },
  });
  assert.equal(sanitized.shortcuts.copyLastReply, '');
  assert.equal(sanitized.shortcuts.prevReply, 'Alt+Up');
  assert.notEqual(sanitized.shortcuts.toggleSideDock, 'Alt+Q');
});

test('keyEventToCanonicalShortcut and matchShortcutAction map keyboard events accurately', () => {
  assert.equal(keyEventToCanonicalShortcut({ key: 'Alt', altKey: true }), null);
  assert.ok(keyEventToCanonicalShortcut({ key: 'Escape', code: 'Escape' }).error);

  const parsed = keyEventToCanonicalShortcut({
    key: ',',
    code: 'Comma',
    ctrlKey: true,
    altKey: false,
    shiftKey: false,
    metaKey: false,
  });
  assert.deepEqual(parsed, { hotkey: 'Ctrl+,' });
  assert.equal(matchShortcutAction(parsed.hotkey, DEFAULT_SHORTCUTS), 'openSettings');
  assert.equal(matchShortcutAction('Ctrl+Shift+Z', DEFAULT_SHORTCUTS), '');
});
