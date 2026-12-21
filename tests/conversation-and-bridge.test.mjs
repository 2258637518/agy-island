import assert from 'node:assert/strict';
import { existsSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';

import { AgentApiBridge } from '../sidecars/island/agentapi-bridge.mjs';
import { ConversationTracker } from '../sidecars/island/conversation-tracker.mjs';

function makeMockTrackerFetch(conversationsMap) {
  const calls = [];
  const fetchImpl = async (url, init) => {
    calls.push({ url, headers: init.headers, body: JSON.parse(init.body) });
    const method = url.split('/').pop();
    if (method === 'ListConversations') {
      return {
        ok: true,
        async json() {
          return { conversations: Array.from(conversationsMap.values()) };
        },
      };
    }
    if (method === 'GetConversation') {
      const conv = conversationsMap.get(JSON.parse(init.body).conversationId);
      return {
        ok: true,
        async json() {
          return { conversation: conv };
        },
      };
    }
    return {
      ok: true,
      async json() {
        return {};
      },
    };
  };
  return { fetchImpl, calls };
}

test('ConversationTracker uses official Connect headers and filters subagents/archived', async () => {
  const convs = new Map([
    ['11111111-1111-1111-1111-111111111111', {
      id: '11111111-1111-1111-1111-111111111111',
      metadata: { projectId: 'proj-a', parentConversationId: '' },
      annotations: { title: '主对话', archived: false },
      state: { runState: 'RUN_STATE_IDLE' },
    }],
    ['22222222-2222-2222-2222-222222222222', {
      id: '22222222-2222-2222-2222-222222222222',
      metadata: { projectId: 'proj-a', parentConversationId: '11111111-1111-1111-1111-111111111111' },
      annotations: { title: '子代理', archived: false },
      state: { runState: 'RUN_STATE_RUNNING' },
    }],
    ['33333333-3333-3333-3333-333333333333', {
      id: '33333333-3333-3333-3333-333333333333',
      metadata: { projectId: 'outside-of-project', parentConversationId: '' },
      annotations: { title: '已归档', archived: true },
      state: { runState: 'RUN_STATE_IDLE' },
    }],
  ]);

  const tempProjDir = mkdtempSync(join(tmpdir(), 'agy-island-proj-'));
  try {
    writeFileSync(
      join(tempProjDir, 'proj-a.json'),
      JSON.stringify({
        id: 'proj-a',
        name: 'Agy Island',
        projectResources: { resources: [{ folderUri: 'file:///g%3A/my_project/Agy%20Island' }] },
        isWorkspaceOnly: false,
      })
    );
    writeFileSync(
      join(tempProjDir, 'default-cli-project.json'),
      JSON.stringify({ id: 'default-cli-project', name: 'CLI Project' })
    );

    const { fetchImpl, calls } = makeMockTrackerFetch(convs);
    // Default standby mode: idle history must NOT be preloaded on cold start.
    const tracker = new ConversationTracker({
      lsAddress: '127.0.0.1:59999',
      csrfToken: 'csrf-xyz',
      fetchImpl,
      projectsDir: tempProjDir,
    });

    const snap = await tracker.refresh();
    assert.equal(snap.sessions.length, 1);
    assert.equal(snap.sessions[0].projectName, 'Agy Island');
    assert.equal(snap.activeConversationId, '');
    assert.equal(snap.isNewDraft, true);
    assert.equal(snap.projects.length, 1);
    assert.equal(snap.projects[0].name, 'Agy Island');
    assert.equal(calls[0].headers['Connect-Protocol-Version'], '1');
    assert.equal(calls[0].headers['x-antigravity-csrf-token'], 'csrf-xyz');

    // Selecting a draft project updates snapshot cleanly.
    const projSnap = tracker.setDraftProject('proj-a');
    assert.equal(projSnap.draftProjectId, 'proj-a');

    // Selecting a history conversation works, and entering newDraft clears back to empty draft.
    const histSnap = await tracker.selectConversation('11111111-1111-1111-1111-111111111111');
    assert.equal(histSnap.activeConversationId, '11111111-1111-1111-1111-111111111111');
    const draftSnap = tracker.enterNewDraft();
    assert.equal(draftSnap.activeConversationId, '');
    assert.equal(draftSnap.isNewDraft, true);

    // Optional resume_last mode preloads latest history on cold start.
    const resumeTracker = new ConversationTracker({
      lsAddress: '127.0.0.1:59999',
      csrfToken: 'csrf-xyz',
      fetchImpl,
      projectsDir: tempProjDir,
      getStartupSessionMode: () => 'resume_last',
    });
    const resumeSnap = await resumeTracker.refresh();
    assert.equal(resumeSnap.activeConversationId, '11111111-1111-1111-1111-111111111111');

    await assert.rejects(
      () => tracker.selectConversation('22222222-2222-2222-2222-222222222222'),
      /不可锁定子代理/
    );

    // Concurrent multi-conversation anti-ping-pong test:
    // When conv A is actively RUNNING, a newer RUNNING conv B must NOT hijack focus via refresh() or PreInvocation.
    const convA = 'aaaaaaaa-1111-1111-1111-111111111111';
    const convB = 'bbbbbbbb-2222-2222-2222-222222222222';
    const concurrentMap = new Map([
      [convA, { id: convA, metadata: { projectId: 'proj-a', parentConversationId: '' }, annotations: { title: '任务A' }, state: { runState: 'RUN_STATE_RUNNING' } }],
      [convB, { id: convB, metadata: { projectId: 'proj-a', parentConversationId: '' }, annotations: { title: '任务B' }, state: { runState: 'RUN_STATE_RUNNING' } }],
    ]);
    const ccTracker = new ConversationTracker({
      lsAddress: '127.0.0.1:59999',
      csrfToken: 'csrf-xyz',
      fetchImpl: makeMockTrackerFetch(concurrentMap).fetchImpl,
      projectsDir: tempProjDir,
    });
    let ccSnap = await ccTracker.refresh();
    assert.equal(ccSnap.activeConversationId, convA);
    assert.equal(ccSnap.backgroundRunning.length, 1);
    assert.equal(ccSnap.backgroundRunning[0].id, convB);

    // Reorder map so B appears before A (simulating B updating more recently) and trigger PreInvocation for B.
    concurrentMap.delete(convA);
    concurrentMap.set(convA, { id: convA, metadata: { projectId: 'proj-a', parentConversationId: '' }, annotations: { title: '任务A' }, state: { runState: 'RUN_STATE_RUNNING' } });
    await ccTracker.observeHookConversation(convB, { eventName: 'PreInvocation', currentIsRunning: true });
    ccSnap = await ccTracker.refresh();
    assert.equal(ccSnap.activeConversationId, convA);

    // Once A becomes IDLE, auto-follow smoothly shifts to still-running B.
    concurrentMap.get(convA).state.runState = 'RUN_STATE_IDLE';
    ccSnap = await ccTracker.refresh();
    assert.equal(ccSnap.activeConversationId, convB);
  } finally {
    rmSync(tempProjDir, { recursive: true, force: true });
  }
});

test('AgentApiBridge rejects subagents/archived, injects projectId selectively, handles --as-user fallback and image attachments', async () => {
  const tempRoot = mkdtempSync(join(tmpdir(), 'agy-island-bridge-'));
  const convs = new Map([
    ['aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa', {
      id: 'aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa',
      metadata: { projectId: 'proj-real', parentConversationId: '' },
      annotations: { title: '正常项目会话', archived: false },
    }],
    ['bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb', {
      id: 'bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb',
      metadata: { projectId: 'outside-of-project', parentConversationId: '' },
      annotations: { title: '外部会话', archived: false },
    }],
    ['cccccccc-cccc-cccc-cccc-cccccccccccc', {
      id: 'cccccccc-cccc-cccc-cccc-cccccccccccc',
      metadata: { projectId: 'proj-real', parentConversationId: 'aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa' },
      annotations: { archived: false },
    }],
    ['dddddddd-dddd-dddd-dddd-dddddddddddd', {
      id: 'dddddddd-dddd-dddd-dddd-dddddddddddd',
      metadata: { projectId: 'proj-real', parentConversationId: '' },
      annotations: { archived: true },
    }],
  ]);

  const { fetchImpl } = makeMockTrackerFetch(convs);
  const tracker = new ConversationTracker({
    lsAddress: '127.0.0.1:59999',
    csrfToken: 'csrf-xyz',
    fetchImpl,
  });

  const execCalls = [];
  let simulateLegacyNoFlag = false;
  const bridge = new AgentApiBridge({
    tracker,
    appDataDir: tempRoot,
    agentApiExe: 'C:\\mock\\Antigravity.exe',
    execImpl: async (file, args, opts) => {
      execCalls.push({ file, args, env: opts.env });
      if (simulateLegacyNoFlag && args.includes('--as-user')) {
        const e = new Error('unknown flag: --as-user');
        e.stderr = 'unknown flag: --as-user';
        throw e;
      }
      return { stdout: '{}', stderr: '' };
    },
  });

  try {
    await assert.rejects(
      () => bridge.sendComposerPayload({ conversationId: 'cccccccc-cccc-cccc-cccc-cccccccccccc', text: 'hi' }),
      /子代理/
    );
    await assert.rejects(
      () => bridge.sendComposerPayload({ conversationId: 'dddddddd-dddd-dddd-dddd-dddddddddddd', text: 'hi' }),
      /已归档/
    );

    // Real project + image attachment + context chip
    const pngBase64 = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=';
    const res1 = await bridge.sendComposerPayload({
      conversationId: 'aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa',
      text: '请看截图',
      contextChips: [{ label: '来自 VS Code', text: 'main.cpp', enabled: true }],
      attachments: [{ type: 'image', mimeType: 'image/png', dataBase64: pngBase64, name: 'clip.png' }],
    });

    assert.equal(res1.usedAsUser, true);
    assert.equal(res1.savedPaths.length, 1);
    assert.ok(existsSync(res1.savedPaths[0]));
    assert.equal(execCalls[0].file, 'C:\\mock\\Antigravity.exe');
    assert.equal(execCalls[0].args[0], 'agentapi');
    assert.equal(execCalls[0].args[1], 'send-message');
    assert.equal(execCalls[0].args[2], '--as-user');
    assert.equal(execCalls[0].env.ANTIGRAVITY_PROJECT_ID, 'proj-real');

    // outside-of-project must NOT inject ANTIGRAVITY_PROJECT_ID, and test --as-user fallback
    delete process.env.ANTIGRAVITY_PROJECT_ID;
    simulateLegacyNoFlag = true;
    const res2 = await bridge.sendComposerPayload({
      conversationId: 'bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb',
      text: 'hello',
    });
    assert.equal(res2.usedAsUser, false);
    const lastCall = execCalls[execCalls.length - 1];
    assert.equal(lastCall.env.ANTIGRAVITY_PROJECT_ID, undefined);
    assert.ok(!lastCall.args.includes('--as-user'));
  } finally {
    rmSync(tempRoot, { recursive: true, force: true });
  }
});
