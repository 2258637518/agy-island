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

test('server filters subagent hooks from spawning satellites and routes subagent interactive cards to parent', async () => {
  const tempRoot = mkdtempSync(join(tmpdir(), 'agy-island-subagent-'));
  const runtimeDir = join(tempRoot, 'runtime');
  const appDataDir = join(tempRoot, 'appdata');
  const token = 'subagent-test-token';
  const convMain = '11111111-1111-4111-8111-111111111111';
  const convSub = '22222222-2222-4222-8222-222222222222';

  const convMap = new Map([
    [
      convMain,
      {
        id: convMain,
        metadata: { projectId: 'proj-a', parentConversationId: '' },
        annotations: { title: '主对话' },
        state: { runState: 'RUN_STATE_RUNNING' },
      },
    ],
    [
      convSub,
      {
        id: convSub,
        metadata: { projectId: 'proj-a', parentConversationId: convMain },
        annotations: { title: '子代理任务' },
        state: { runState: 'RUN_STATE_RUNNING' },
      },
    ],
  ]);

  const tracker = new ConversationTracker({
    lsAddress: '127.0.0.1:1',
    csrfToken: 'tok',
    fetchImpl: async (url, init) => {
      const body = JSON.parse(init?.body || '{}');
      if (String(url).includes('ListConversations')) {
        return { ok: true, json: async () => ({ conversations: Array.from(convMap.values()) }) };
      }
      if (String(url).includes('GetConversation')) {
        return { ok: true, json: async () => ({ conversation: convMap.get(body.conversationId) || null }) };
      }
      return { ok: true, json: async () => ({}) };
    },
  });

  const srv = createIslandServer({
    runtimeDir,
    appDataDir,
    port: 0,
    token,
    tracker,
    enablePolling: false,
    spawnNative: false,
  });
  const { port } = await srv.start();
  const headers = {
    Authorization: `Bearer ${token}`,
    'Content-Type': 'application/json',
  };

  try {
    await tracker.refresh();
    // Main conversation starts
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ hookEventName: 'PreInvocation', conversationId: convMain }),
    });

    // Subagent lifecycle events must NOT spawn a satellite or enter backgroundRunning
    for (const ev of [
      { hookEventName: 'PreInvocation', conversationId: convSub },
      { hookEventName: 'PreToolUse', conversationId: convSub, toolCall: { id: 't1', name: 'read_file', args: {} } },
      { hookEventName: 'PostToolUse', conversationId: convSub, toolCall: { id: 't1', name: 'read_file', args: {} } },
    ]) {
      await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
        method: 'POST',
        headers,
        body: JSON.stringify(ev),
      });
    }

    let st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.equal(st.capsules.length, 1, 'subagent must not spawn a satellite capsule');
    assert.equal(st.backgroundRunning.some((b) => b.id === convSub), false);

    // Subagent Stop must NOT emit a turn_complete card
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ hookEventName: 'Stop', conversationId: convSub }),
    });
    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.equal(st.cards.some((c) => c.type === 'turn_complete'), false);

    // Subagent ask_question routes host_attention card to parent conversation
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({
        hookEventName: 'PreToolUse',
        conversationId: convSub,
        toolCall: { id: 'aq-sub', name: 'ask_question', args: { questions: [{ question: '子代理提问' }] } },
      }),
    });
    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.ok(
      st.cards.some((c) => c.type === 'host_attention' && c.conversationId === convMain),
      `expected subagent ask_question card routed to parent ${convMain}, got ${JSON.stringify(st.cards)}`
    );

    // Subagent run_command gate routes tool_approval card to parent conversation
    await fetch(`http://127.0.0.1:${port}/api/settings`, {
      method: 'PATCH',
      headers,
      body: JSON.stringify({ approvalMode: 'custom_rules', approvalRules: ['rm -rf'] }),
    });
    const gatePromise = fetch(`http://127.0.0.1:${port}/api/hooks/pre-tool-gate`, {
      method: 'POST',
      headers,
      body: JSON.stringify({
        hookEventName: 'PreToolUse',
        conversationId: convSub,
        toolCall: { id: 'cmd-sub', name: 'run_command', args: { CommandLine: 'rm -rf /tmp/x' } },
      }),
    });
    // Wait briefly for approval card to register
    let approvalCard = null;
    for (let i = 0; i < 20; i++) {
      st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
      approvalCard = st.cards.find((c) => c.type === 'tool_approval');
      if (approvalCard) break;
      await new Promise((r) => setTimeout(r, 15));
    }
    assert.ok(approvalCard, 'expected tool_approval card');
    assert.equal(approvalCard.conversationId, convMain);

    await fetch(`http://127.0.0.1:${port}/api/cards/${encodeURIComponent(approvalCard.cardId)}/action`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ actionId: 'allow' }),
    });
    const gateRes = await (await gatePromise).json();
    assert.equal(gateRes.decision, 'allow');
  } finally {
    await srv.close();
    rmSync(tempRoot, { recursive: true, force: true });
  }
});

test('burn_after_read auto satellite survives activation click and reclaims only when its own panel collapses', async () => {
  const tempRoot = mkdtempSync(join(tmpdir(), 'agy-island-burn-'));
  const runtimeDir = join(tempRoot, 'runtime');
  const appDataDir = join(tempRoot, 'appdata');
  const token = 'burn-test-token';
  const convMain = 'aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa';
  const convBg = 'bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb';

  const srv = createIslandServer({
    runtimeDir,
    appDataDir,
    port: 0,
    token,
    enablePolling: false,
    spawnNative: false,
  });
  const { port } = await srv.start();
  const headers = {
    Authorization: `Bearer ${token}`,
    'Content-Type': 'application/json',
  };

  try {
    await fetch(`http://127.0.0.1:${port}/api/settings`, {
      method: 'PATCH',
      headers,
      body: JSON.stringify({ multiCapsuleEnabled: true, satelliteReclaimMode: 'burn_after_read' }),
    });
    // Main conv becomes active & running, then convBg runs concurrently -> spawns auto satellite
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ hookEventName: 'PreInvocation', conversationId: convMain }),
    });
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ hookEventName: 'PreInvocation', conversationId: convBg }),
    });
    let st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    const sat = st.capsules.find((c) => c.conversationId === convBg);
    assert.ok(sat && sat.kind === 'auto', 'expected auto satellite for concurrent background conversation');

    // convBg finishes -> auto satellite enters replied state
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ hookEventName: 'Stop', conversationId: convBg }),
    });

    // Clicking the finished auto satellite calls /api/capsules/activate; satellite MUST stay alive!
    const actRes = await fetch(`http://127.0.0.1:${port}/api/capsules/activate`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ slotId: sat.slotId, conversationId: convBg }),
    });
    assert.equal(actRes.status, 200);
    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.ok(
      st.capsules.some((c) => c.slotId === sat.slotId),
      'auto satellite must NOT be immediately destroyed upon activation'
    );

    // Collapsing primary panel must NOT destroy the open satellite
    await fetch(`http://127.0.0.1:${port}/api/capsules/panel-collapsed`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ slotId: 'primary' }),
    });
    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.ok(st.capsules.some((c) => c.slotId === sat.slotId));

    // Collapsing the satellite's own panel reclaims it cleanly
    await fetch(`http://127.0.0.1:${port}/api/capsules/panel-collapsed`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ slotId: sat.slotId }),
    });
    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.equal(st.capsules.some((c) => c.slotId === sat.slotId), false);
  } finally {
    await srv.close();
    rmSync(tempRoot, { recursive: true, force: true });
  }
});
