import assert from 'node:assert/strict';
import { existsSync, readFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

const ROOT = resolve(fileURLToPath(new URL('..', import.meta.url)));

const ALLOWED_PLUGIN_FIELDS = new Set([
  'name',
  'displayName',
  'description',
  'version',
  'logo',
  'author',
  'homepage',
  'repository',
  'suggestedPrompts',
  'disabled',
]);

test('plugin.json uses exact agy-island identity and official whitelist fields only', () => {
  const raw = readFileSync(join(ROOT, 'plugin.json'), 'utf8');
  const manifest = JSON.parse(raw);

  assert.equal(manifest.name, 'agy-island');
  assert.equal(manifest.displayName, 'Agy Island');
  assert.ok(Array.isArray(manifest.suggestedPrompts));
  assert.ok(manifest.suggestedPrompts.length >= 1 && manifest.suggestedPrompts.length <= 3);

  for (const key of Object.keys(manifest)) {
    assert.ok(ALLOWED_PLUGIN_FIELDS.has(key), `Unexpected top-level plugin.json field: ${key}`);
  }
  assert.ok(existsSync(join(ROOT, manifest.logo)), 'logo file must exist');
});

test('hooks.json sits in plugin root and configures expected lifecycle events', () => {
  const hooksPath = join(ROOT, 'hooks.json');
  assert.ok(existsSync(hooksPath), 'hooks.json must exist at plugin root');
  const hooks = JSON.parse(readFileSync(hooksPath, 'utf8'));
  const entry = hooks['agy-island-lifecycle'];
  assert.ok(entry);
  for (const ev of ['SessionStart', 'PreInvocation', 'PreToolUse', 'PostToolUse', 'Stop']) {
    assert.ok(Array.isArray(entry[ev]) && entry[ev].length > 0, `Missing hook event ${ev}`);
  }
});

test('sidecar.json and SKILL.md conform to plugin standards', () => {
  const sidecarPath = join(ROOT, 'sidecars', 'island', 'sidecar.json');
  const sidecar = JSON.parse(readFileSync(sidecarPath, 'utf8'));
  assert.equal(sidecar.command, 'node');
  assert.deepEqual(sidecar.args, ['server.mjs']);
  assert.equal(sidecar.restart_policy, 'always');

  const skillPath = join(ROOT, 'skills', 'agy-island', 'SKILL.md');
  assert.ok(existsSync(skillPath));
  const skillText = readFileSync(skillPath, 'utf8');
  assert.match(skillText, /^---\r?\nname:\s*agy-island\r?\n/m);
});
