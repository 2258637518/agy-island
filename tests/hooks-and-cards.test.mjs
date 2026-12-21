import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

import { ConversationTracker } from '../sidecars/island/conversation-tracker.mjs';
import { createIslandServer } from '../sidecars/island/server.mjs';

const ROOT = resolve(fileURLToPath(new URL('..', import.meta.url)));

function runHookScript(scriptRel, stdinObj, envExtra = {}) {
  return new Promise((resolveRun, rejectRun) => {
    const child = execFile(
      process.execPath,
      [join(ROOT, scriptRel)],
      {
        cwd: ROOT,
        env: { ...process.env, ...envExtra },
        windowsHide: true,
        timeout: 8000,
      },
      (err, stdout, stderr) => {
        if (err) {
          rejectRun(new Error(`Hook exited with error: ${err.message}\nstderr=${stderr}`));
          return;
        }
        resolveRun({ stdout: stdout.trim(), stderr });
      }
    );
    child.stdin.end(JSON.stringify(stdinObj));
  });
}

test('report-event.mjs fails open with strict {} JSON even when sidecar is offline', async () => {
  const tempRoot = mkdtempSync(join(tmpdir(), 'agy-island-hook-off-'));
  try {
    const t0 = Date.now();
    const res = await runHookScript(
      'hooks/report-event.mjs',
      { hookEventName: 'PreToolUse', conversationId: '11111111-1111-1111-1111-111111111111' },
      { AGY_ISLAND_RUNTIME_DIR: tempRoot }
    );
    const elapsed = Date.now() - t0;
    assert.equal(res.stdout, '{}');
    assert.ok(elapsed < 2000, `Hook took too long: ${elapsed}ms`);
  } finally {
    rmSync(tempRoot, { recursive: true, force: true });
  }
});

test('pre-tool-gate.mjs passes through immediately in default host_default mode and handles allow/deny in custom_rules mode', async () => {
  const tempRoot = mkdtempSync(join(tmpdir(), 'agy-island-gate-'));
  const runtimeDir = join(tempRoot, 'runtime');
  const srv = createIslandServer({
    runtimeDir,
    appDataDir: join(tempRoot, 'appdata'),
    enablePolling: false,
    spawnNative: false,
  });

  try {
    const { port, token } = await srv.start();

    // 1. Default host_default mode: fast passthrough ({}) even on rm -rf
    const defaultRes = await runHookScript(
      'hooks/pre-tool-gate.mjs',
      {
        hookEventName: 'PreToolUse',
        conversationId: '11111111-1111-1111-1111-111111111111',
        toolCall: { id: 'tc1', name: 'run_command', args: { CommandLine: 'rm -rf ./dist' } },
      },
      { AGY_ISLAND_RUNTIME_DIR: runtimeDir }
    );
    assert.equal(defaultRes.stdout, '{}');

    // 2. Enable custom_rules mode
    await fetch(`http://127.0.0.1:${port}/api/settings`, {
      method: 'PATCH',
      headers: { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' },
      body: JSON.stringify({ approvalMode: 'custom_rules' }),
    });

    // 3. Safe command passes through without card
    const safeRes = await runHookScript(
      'hooks/pre-tool-gate.mjs',
      {
        hookEventName: 'PreToolUse',
        conversationId: '11111111-1111-1111-1111-111111111111',
        toolCall: { id: 'tc2', name: 'run_command', args: { CommandLine: 'git status' } },
      },
      { AGY_ISLAND_RUNTIME_DIR: runtimeDir }
    );
    assert.equal(safeRes.stdout, '{}');

    // 4. Dangerous command suspends and resolves when user clicks [允许] or [拒绝]
    const pendingAllow = runHookScript(
      'hooks/pre-tool-gate.mjs',
      {
        hookEventName: 'PreToolUse',
        conversationId: '11111111-1111-1111-1111-111111111111',
        toolCall: { id: 'tc3', name: 'run_command', args: { CommandLine: 'git push --force' } },
      },
      { AGY_ISLAND_RUNTIME_DIR: runtimeDir }
    );

    // Poll state until card appears, then click allow
    let cardId = '';
    for (let i = 0; i < 40; i++) {
      const st = await (await fetch(`http://127.0.0.1:${port}/api/state`, {
        headers: { Authorization: `Bearer ${token}` },
      })).json();
      if (st.topCard?.type === 'tool_approval') {
        cardId = st.topCard.cardId;
        break;
      }
      await new Promise((r) => setTimeout(r, 40));
    }
    assert.ok(cardId, 'Expected tool_approval micro card to appear');

    await fetch(`http://127.0.0.1:${port}/api/cards/${encodeURIComponent(cardId)}/action`, {
      method: 'POST',
      headers: { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' },
      body: JSON.stringify({ actionId: 'allow' }),
    });

    const allowOutcome = JSON.parse((await pendingAllow).stdout);
    assert.deepEqual(allowOutcome, { decision: 'allow' });

    // 5. Test deny flow
    const pendingDeny = runHookScript(
      'hooks/pre-tool-gate.mjs',
      {
        hookEventName: 'PreToolUse',
        conversationId: '11111111-1111-1111-1111-111111111111',
        toolCall: { id: 'tc4', name: 'run_command', args: { CommandLine: 'rm -rf /tmp/x' } },
      },
      { AGY_ISLAND_RUNTIME_DIR: runtimeDir }
    );

    let denyCardId = '';
    for (let i = 0; i < 40; i++) {
      const st = await (await fetch(`http://127.0.0.1:${port}/api/state`, {
        headers: { Authorization: `Bearer ${token}` },
      })).json();
      if (st.topCard?.type === 'tool_approval') {
        denyCardId = st.topCard.cardId;
        break;
      }
      await new Promise((r) => setTimeout(r, 40));
    }
    assert.ok(denyCardId);

    await fetch(`http://127.0.0.1:${port}/api/cards/${encodeURIComponent(denyCardId)}/action`, {
      method: 'POST',
      headers: { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' },
      body: JSON.stringify({ actionId: 'deny' }),
    });

    const denyOutcome = JSON.parse((await pendingDeny).stdout);
    assert.equal(denyOutcome.decision, 'deny');
    assert.ok(denyOutcome.reason);
  } finally {
    await srv.close();
    rmSync(tempRoot, { recursive: true, force: true });
  }
});

test('server tracks liveFocus and liveSteps from high-level hooks and ignores raw tool calls', async () => {
  const tempRoot = mkdtempSync(join(tmpdir(), 'agy-island-live-focus-'));
  const srv = createIslandServer({
    runtimeDir: join(tempRoot, 'runtime'),
    appDataDir: join(tempRoot, 'appdata'),
    tracker: new ConversationTracker({ lsAddress: '', csrfToken: '' }),
    enablePolling: false,
    spawnNative: false,
  });

  try {
    const { port, token } = await srv.start();
    const headers = { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' };
    const convId = '11111111-1111-1111-1111-111111111111';

    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({
        hookEventName: 'PreToolUse',
        conversationId: convId,
        toolCall: { id: 'f1', name: 'update_focus', args: { focus: '"分析思考路径展示方案"' } },
      }),
    });

    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({
        hookEventName: 'PreToolUse',
        conversationId: convId,
        toolCall: {
          id: 's1',
          name: 'update_steps',
          args: {
            steps: JSON.stringify([
              { title: '解析日志格式', status: 'done' },
              { title: '渲染前端时间线', status: 'in_progress' },
            ]),
          },
        },
      }),
    });

    // Raw tool call must NOT overwrite liveFocus
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({
        hookEventName: 'PreToolUse',
        conversationId: convId,
        toolCall: { id: 'r1', name: 'read_file', args: { Path: 'secret.txt' } },
      }),
    });

    let st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.equal(st.liveFocus, '分析思考路径展示方案');
    assert.equal(st.liveSteps.length, 2);
    assert.equal(st.liveSteps[1].status, 'in_progress');
    assert.equal(st.stepDone, 1);
    assert.equal(st.stepTotal, 2);
    assert.equal(st.capsuleText, '(2/2) 渲染前端时间线');

    // Background conversation B Stop must NOT clobber active conversation A's thinking/progress state.
    const bgConvId = '22222222-2222-2222-2222-222222222222';
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ hookEventName: 'Stop', conversationId: bgConvId }),
    });

    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.equal(st.phase, 'running_tool');
    assert.equal(st.liveFocus, '分析思考路径展示方案');
    assert.equal(st.stepDone, 1);
    assert.equal(st.stepTotal, 2);

    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ hookEventName: 'Stop', conversationId: convId }),
    });

    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.equal(st.liveFocus, '');
    assert.deepEqual(st.liveSteps, []);
    assert.equal(st.stepDone, 0);
    assert.equal(st.stepTotal, 0);
    assert.equal(st.capsuleText, 'Agy Island');

    // ask_question triggers an explicit host_attention card immediately and clears on PostToolUse
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({
        hookEventName: 'PreToolUse',
        conversationId: convId,
        toolCall: {
          id: 'aq1',
          name: 'ask_question',
          args: { questions: [{ question: '请选择侧边栏风格' }] },
        },
      }),
    });

    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.equal(st.topCard?.type, 'host_attention');
    assert.equal(st.topCard?.title, 'AI 正在提问');
    assert.ok(st.topCard?.summary.includes('请选择侧边栏风格'));

    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({
        hookEventName: 'PostToolUse',
        conversationId: convId,
        toolCall: { id: 'aq1', name: 'ask_question' },
      }),
    });

    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.notEqual(st.topCard?.type, 'host_attention');

    // With notifyOnTurnComplete enabled (even in Peek mode), Stop emits a turn_complete card
    // so native shell can render the anchored popup or inline taskbar ticker while keeping the orb stationary.
    const peekConvId = '33333333-3333-3333-3333-333333333333';
    await fetch(`http://127.0.0.1:${port}/api/settings`, {
      method: 'PATCH',
      headers,
      body: JSON.stringify({ capsuleAutoPeek: true, notifyOnTurnComplete: true }),
    });
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ hookEventName: 'Stop', conversationId: peekConvId }),
    });
    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.equal(
      st.cards.filter((c) => c.type === 'turn_complete' && c.conversationId === peekConvId).length,
      1
    );

    // When notifyOnTurnComplete is false, Stop must NOT emit a turn_complete card.
    const quietConvId = '44444444-4444-4444-4444-444444444444';
    await fetch(`http://127.0.0.1:${port}/api/settings`, {
      method: 'PATCH',
      headers,
      body: JSON.stringify({ notifyOnTurnComplete: false }),
    });
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ hookEventName: 'Stop', conversationId: quietConvId }),
    });
    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.equal(
      st.cards.filter((c) => c.type === 'turn_complete' && c.conversationId === quietConvId).length,
      0
    );

    // Interim Stop while a background task is still running must NOT fire a green turn_complete card;
    // once the background task finishes and the next final Stop fires, turn_complete emits cleanly.
    const bgTaskConvId = '55555555-5555-5555-5555-555555555555';
    await fetch(`http://127.0.0.1:${port}/api/settings`, {
      method: 'PATCH',
      headers,
      body: JSON.stringify({ notifyOnTurnComplete: true }),
    });
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({
        hookEventName: 'PostToolUse',
        conversationId: bgTaskConvId,
        toolCall: { name: 'run_command', id: 'tc-bg-1' },
        toolResult: 'Tool is running as a background task with task id: 55555555/task-901\nLog output...',
      }),
    });
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ hookEventName: 'Stop', conversationId: bgTaskConvId }),
    });
    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.equal(
      st.cards.filter((c) => c.type === 'turn_complete' && c.conversationId === bgTaskConvId).length,
      0
    );
    // While bgTaskConvId is waiting on a background task and active conversation is convId,
    // effectiveBackgroundRunning must include bgTaskConvId and capsuleText must show [+1].
    assert.ok(st.backgroundRunning.some((b) => b.id === bgTaskConvId));
    assert.ok(st.capsuleText.startsWith('[+1] '));

    // Simulate background task completion notification followed by final Stop.
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({
        hookEventName: 'PostToolUse',
        conversationId: bgTaskConvId,
        toolCall: { name: 'manage_task', id: 'tc-bg-2' },
        toolResult: 'Task id "55555555/task-901" finished with result: exit 0',
      }),
    });
    await fetch(`http://127.0.0.1:${port}/api/hooks/event`, {
      method: 'POST',
      headers,
      body: JSON.stringify({ hookEventName: 'Stop', conversationId: bgTaskConvId }),
    });
    st = await (await fetch(`http://127.0.0.1:${port}/api/state`, { headers })).json();
    assert.equal(
      st.cards.filter((c) => c.type === 'turn_complete' && c.conversationId === bgTaskConvId).length,
      1
    );
  } finally {
    await srv.close();
    rmSync(tempRoot, { recursive: true, force: true });
  }
});
