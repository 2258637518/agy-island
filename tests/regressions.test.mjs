import assert from 'node:assert/strict';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';

import { CapsuleRegistry } from '../sidecars/island/capsule-registry.mjs';
import { MicroCardRegistry } from '../sidecars/island/card-registry.mjs';
import { ConversationTracker } from '../sidecars/island/conversation-tracker.mjs';
import { isSafeRegexPattern } from '../sidecars/island/runtime-paths.mjs';
import { createIslandServer } from '../sidecars/island/server.mjs';
import { sanitizeSettings } from '../sidecars/island/settings-store.mjs';
import { renderMarkdown } from '../ui/markdown.js';

test('sanitizeSettings ignores null/empty/boolean numeric fields instead of clamping them to minimums', () => {
  const s = sanitizeSettings({
    panelWidth: null,
    panelHeight: '',
    anchorXRatio: false,
    fontSize: null,
    opacity: '',
    animationFps: false,
  });
  assert.equal(s.panelWidth, 560);
  assert.equal(s.panelHeight, 540);
  assert.equal(s.anchorXRatio, 0.5);
  assert.equal(s.fontSize, 13);
  assert.equal(s.opacity, 1.0);
  assert.equal(s.animationFps, 120);
});

test('isSafeRegexPattern rejects nested-quantifier ReDoS patterns while accepting normal rules', () => {
  assert.equal(isSafeRegexPattern('(a+)+$'), false);
  assert.equal(isSafeRegexPattern('(\\w*)+'), false);
  assert.equal(isSafeRegexPattern('rm\\s+-rf'), true);
  assert.equal(isSafeRegexPattern('git\\s+push.*--force'), true);
});

test('MicroCardRegistry prioritizes tool_approval over host_attention and turn_complete', () => {
  const cards = new MicroCardRegistry();
  try {
    cards.showTurnCompleteCard({ conversationId: 'c1', title: 'done', preview: 'ok', createdAt: 100 });
    cards.showHostAttentionCard({ conversationId: 'c2', title: 'ask', summary: 'q' });
    cards.upsertCard({ cardId: 'a1', type: 'tool_approval', title: '审批', summary: 'rm -rf' });
    assert.equal(cards.getTopCard()?.type, 'tool_approval');
    cards.dismissCard('a1');
    assert.equal(cards.getTopCard()?.type, 'host_attention');
  } finally {
    cards.close();
  }
});

test('CapsuleRegistry prevents duplicate conversation binding and blocks unpinning blank draft slots', () => {
  const reg = new CapsuleRegistry();
  try {
    const d1 = reg.createDraftCapsule();
    const d2 = reg.createDraftCapsule();
    assert.equal(d1.ok && d2.ok, true);
    assert.equal(reg.unpinSlot(d1.slot.slotId).ok, false);
    assert.equal(reg.bindSlotConversation(d1.slot.slotId, '11111111-1111-1111-1111-111111111111').ok, true);
    assert.equal(reg.bindSlotConversation(d2.slot.slotId, '11111111-1111-1111-1111-111111111111').ok, false);
  } finally {
    reg.close();
  }
});

test('ConversationTracker falls back to flash for invalid model names', async () => {
  let capturedBody = null;
  const tracker = new ConversationTracker({
    lsAddress: '127.0.0.1:1234',
    csrfToken: 'tok',
    fetchImpl: async (url, init) => {
      if (url.endsWith('/CreateConversation')) {
        capturedBody = JSON.parse(init.body);
        return { ok: true, json: async () => ({ conversation: { id: 'aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa' } }) };
      }
      return { ok: true, json: async () => ({ conversations: [] }) };
    },
  });
  await tracker.createConversation({ model: 'invalid-nonexistent-model' });
  assert.equal(capturedBody.model, 'flash');
});

test('renderMarkdown survives unknown block placeholders, preserves URLs with asterisks, and handles &amp; inside code strings', () => {
  const res = renderMarkdown('raw \u0000BLOCK99\u0000 and [link](https://example.com/a*b*c)\n```js\nconst s = "a&b";\n```');
  assert.ok(res.html.includes('href="https://example.com/a*b*c"'));
  assert.ok(res.html.includes('<span class="tok-str">&quot;a&amp;b&quot;</span>'));
});

test('server security & lifecycle regressions: query token rejected, quit endpoint, command whitelist, malformed URI 400, unknown slot 404, ask_question decoupled', async () => {
  const tempRoot = mkdtempSync(join(tmpdir(), 'agy-island-reg-'));
  const srv = createIslandServer({
    runtimeDir: join(tempRoot, 'runtime'),
    appDataDir: join(tempRoot, 'appdata'),
    enablePolling: false,
    spawnNative: false,
  });
  try {
    const { port, token } = await srv.start();
    const headers = { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' };

    // Query token is rejected
    const qRes = await fetch(`http://127.0.0.1:${port}/api/state?token=${token}`);
    assert.equal(qRes.status, 401);

    // CSP header present on static HTML
    const htmlRes = await fetch(`http://127.0.0.1:${port}/`);
    assert.ok(htmlRes.headers.get('content-security-policy')?.includes("default-src 'self'"));

    // Invalid native action rejected
    const badCmd = await fetch(`http://127.0.0.1:${port}/api/native/action`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ command: 'arbitrary_evil_cmd' }),
    });
    assert.equal(badCmd.status, 400);

    // Malformed percent encoding returns 400, not 500
    const badUri = await fetch(`http://127.0.0.1:${port}/api/cards/%E0%A4%A/action`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ actionId: 'dismiss' }),
    });
    assert.equal(badUri.status, 400);

    // Unknown satellite slot returns 404 instead of creating orphan conversation
    const badSlot = await fetch(`http://127.0.0.1:${port}/api/messages`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ slotId: 'ghost-slot-99', text: 'hi' }),
    });
    assert.equal(badSlot.status, 404);

    // ask_question surfaces even when approvalMode === 'off'
    await fetch(`http://127.0.0.1:${port}/api/settings`, {
      method: 'PATCH',
      headers,
      body: JSON.stringify({ approvalMode: 'off' }),
    });
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({
        hookEventName: 'PreToolUse',
        conversationId: '44444444-4444-4444-4444-444444444444',
        toolCall: { id: 'aq2', name: 'ask_question', args: { questions: [{ question: '继续吗？' }] } },
      }),
    });
    const st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.ok(
      st.cards.some((c) => c.type === 'host_attention' && c.conversationId === '44444444-4444-4444-4444-444444444444'),
      `expected host_attention card in st.cards, got: ${JSON.stringify(st.cards)}`
    );

    // Explicit quit endpoint accepted
    const quitRes = await fetch(`http://127.0.0.1:${port}/api/native/quit`, {
      method: 'POST',
      headers,
      body: '{}',
    });
    assert.equal(quitRes.status, 200);
  } finally {
    await srv.close();
    rmSync(tempRoot, { recursive: true, force: true });
  }
});
