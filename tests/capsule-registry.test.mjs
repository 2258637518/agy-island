import assert from 'node:assert/strict';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';

import { CapsuleRegistry, HARD_MAX_CAPSULES } from '../sidecars/island/capsule-registry.mjs';
import { ConversationTracker } from '../sidecars/island/conversation-tracker.mjs';

test('CapsuleRegistry enforces maxAutoCapsules, allows pinned bypass up to HARD_MAX_CAPSULES (5), and handles reclaim modes', async () => {
  const reg = new CapsuleRegistry();
  const convStates = new Map();
  const baseSettings = {
    multiCapsuleEnabled: true,
    maxAutoCapsules: 3, // 1 primary + 2 auto satellites
    satelliteReclaimMode: 'burn_after_read',
    satelliteAutoCloseSec: 180,
    dockMode: 'taskbar_left',
  };

  // 1. Auto-spawn up to maxAutoCapsules (3 total -> 2 auto satellites) even if 4 background tasks run.
  const bg = [
    { id: 'conv-b', title: '任务B', runState: 'RUN_STATE_RUNNING' },
    { id: 'conv-c', title: '任务C', runState: 'RUN_STATE_RUNNING' },
    { id: 'conv-d', title: '任务D', runState: 'RUN_STATE_RUNNING' },
    { id: 'conv-e', title: '任务E', runState: 'RUN_STATE_RUNNING' },
  ];
  reg.sync({
    activeConversationId: 'conv-a',
    backgroundRunning: bg,
    convStates,
    sessions: [{ id: 'conv-a', title: '主任务A' }, ...bg],
    settings: baseSettings,
  });

  let caps = reg.buildCapsulesSnapshot({
    primaryCapsule: { conversationId: 'conv-a', phase: 'thinking', capsuleText: '主任务A' },
    convStates,
    sessions: [{ id: 'conv-a', title: '主任务A' }, ...bg],
    settings: baseSettings,
  });
  assert.equal(caps.length, 3);
  assert.equal(caps[0].slotId, 'primary');
  assert.equal(caps[1].kind, 'auto');
  assert.equal(caps[2].kind, 'auto');

  // 2. Manual pin bypasses maxAutoCapsules (3), allowing slots 4 and 5 up to HARD_MAX_CAPSULES (5).
  const pin4 = reg.pinConversation('conv-d');
  assert.equal(pin4.ok, true);
  assert.equal(reg.getTotalCount(), 4);

  const pin5 = reg.pinConversation('conv-e');
  assert.equal(pin5.ok, true);
  assert.equal(reg.getTotalCount(), HARD_MAX_CAPSULES);

  // 6th capsule is rejected by hard cap (5).
  assert.throws(() => reg.pinConversation('conv-f'), /最多保留 5 个主\/子岛/);

  // 3. Burn-after-read: when conv-b finishes, it stays green ('replied'), then reclaims on panel collapse after activation.
  // Pinned capsules must NEVER be reclaimed automatically.
  reg.sync({
    activeConversationId: 'conv-a',
    backgroundRunning: bg.filter((x) => x.id !== 'conv-b'),
    convStates,
    sessions: [{ id: 'conv-a', title: '主任务A' }, { id: 'conv-b', title: '任务B', runState: 'RUN_STATE_IDLE' }, ...bg.slice(1)],
    settings: baseSettings,
  });
  caps = reg.buildCapsulesSnapshot({
    primaryCapsule: { conversationId: 'conv-a', phase: 'idle', capsuleText: '主任务A' },
    convStates,
    sessions: [{ id: 'conv-a', title: '主任务A' }, { id: 'conv-b', title: '任务B', runState: 'RUN_STATE_IDLE' }, ...bg.slice(1)],
    settings: baseSettings,
  });
  const satB = caps.find((c) => c.conversationId === 'conv-b');
  assert.ok(satB);
  assert.equal(satB.phase, 'replied');

  reg.markSlotActivated(satB.slotId, {
    convStates,
    sessions: [{ id: 'conv-b', title: '任务B', runState: 'RUN_STATE_IDLE' }],
  });
  // Sync right after activation must NOT kill satB while its independent panel is open.
  reg.sync({
    activeConversationId: 'conv-a',
    backgroundRunning: bg.filter((x) => x.id !== 'conv-b'),
    convStates,
    sessions: [{ id: 'conv-a', title: '主任务A' }, { id: 'conv-b', title: '任务B', runState: 'RUN_STATE_IDLE' }, ...bg.slice(1)],
    settings: baseSettings,
  });
  assert.ok(reg.getSlot(satB.slotId), 'finished auto satellite must remain alive after activation until collapsed');
  // Collapsing primary must NOT reclaim satB.
  assert.equal(reg.onPanelCollapsed({ settings: baseSettings, slotId: 'primary' }), false);
  assert.ok(reg.getSlot(satB.slotId));
  // Collapsing satB itself reclaims it cleanly.
  const reclaimed = reg.onPanelCollapsed({ settings: baseSettings, slotId: satB.slotId });
  assert.equal(reclaimed, true);
  assert.equal(reg.getTotalCount(), 4); // satB removed; pinned conv-d & conv-e untouched!

  // 4. Master toggle off: snapshot cleanly falls back to single primary capsule.
  const disabledCaps = reg.buildCapsulesSnapshot({
    primaryCapsule: { conversationId: 'conv-a', phase: 'idle', capsuleText: '主任务A' },
    convStates,
    sessions: [],
    settings: { ...baseSettings, multiCapsuleEnabled: false },
  });
  assert.equal(disabledCaps.length, 1);
  assert.equal(disabledCaps[0].slotId, 'primary');

  // 5. Closing primary is rejected; closing pinned works cleanly.
  assert.equal(reg.closeSlot('primary').ok, false);
  assert.equal(reg.closeSlot(pin5.slot.slotId).ok, true);

  // 6. Independent draft satellite capsule creates cleanly, updates project, and binds on first send.
  const draftRes = reg.createDraftCapsule({ projectId: 'proj-1' });
  assert.equal(draftRes.ok, true);
  assert.equal(draftRes.slot.isDraft, true);
  reg.updateDraftProject(draftRes.slot.slotId, 'proj-2');
  const draftSnap = reg.buildCapsulesSnapshot({
    primaryCapsule: { conversationId: 'conv-a', phase: 'idle', capsuleText: '主任务A' },
    convStates,
    sessions: [],
    projects: [{ id: 'proj-2', name: 'MiniRTC' }],
    settings: baseSettings,
  });
  const draftEntry = draftSnap.find((c) => c.slotId === draftRes.slot.slotId);
  assert.equal(draftEntry.isDraft, true);
  assert.equal(draftEntry.title, '常驻草稿 · MiniRTC');
  assert.equal(draftEntry.phaseLabel, '草稿');

  const bound = reg.bindSlotConversation(draftRes.slot.slotId, 'conv-new-1');
  assert.equal(bound.ok, true);
  assert.equal(bound.slot.isDraft, false);
  assert.equal(bound.slot.conversationId, 'conv-new-1');
  assert.equal(reg.hasSatelliteForConversation('conv-new-1'), true);
  assert.equal(reg.hasSatelliteForConversation('conv-unrelated'), false);

  reg.close();
});

test('ConversationTracker auto-follow skips conversations already owned by independent satellite capsules', async () => {
  const reg = new CapsuleRegistry();
  const convA = '11111111-1111-4111-8111-111111111111';
  const convB = '22222222-2222-4222-8222-222222222222';
  const convC = '33333333-3333-4333-8333-333333333333';
  reg.pinConversation(convB);

  const sessions = [
    { id: convA, annotations: { title: '主任务A' }, state: { runState: 'RUN_STATE_IDLE' } },
    { id: convB, annotations: { title: '独立卫星任务B' }, state: { runState: 'RUN_STATE_RUNNING' } },
    { id: convC, annotations: { title: '无卫星任务C' }, state: { runState: 'RUN_STATE_IDLE' } },
  ];

  const tracker = new ConversationTracker({
    lsAddress: '127.0.0.1:9999',
    csrfToken: 'tok',
    fetchImpl: async (url, init) => {
      const body = JSON.parse(init?.body || '{}');
      if (String(url).includes('ListConversations')) {
        return { ok: true, json: async () => ({ conversations: sessions }) };
      }
      if (String(url).includes('GetConversation')) {
        const found = sessions.find((s) => s.id === body.conversationId);
        return { ok: true, json: async () => ({ conversation: found }) };
      }
      return { ok: true, json: async () => ({}) };
    },
    isExcludedFromAutoFollow: (id) => reg.hasSatelliteForConversation(id),
  });

  // Start on convA in auto-follow mode.
  await tracker.observeHookConversation(convA, { eventName: 'PreInvocation' });
  assert.equal(tracker.activeConversationId, convA);

  // convB is running and emits PreInvocation, but owns a satellite -> auto-follow MUST stay on convA!
  await tracker.observeHookConversation(convB, { eventName: 'PreInvocation' });
  assert.equal(tracker.activeConversationId, convA);
  await tracker.refresh();
  assert.equal(tracker.activeConversationId, convA);

  // convC does NOT own a satellite -> auto-follow smoothly switches to convC when it runs!
  sessions[2].state.runState = 'RUN_STATE_RUNNING';
  await tracker.refresh();
  assert.equal(tracker.activeConversationId, convC);

  reg.close();
});

test('CapsuleRegistry persists pinned satellites with dockOverride and routes satellite topCard with waiting_approval phase', () => {
  const tempDir = mkdtempSync(join(tmpdir(), 'agy-island-pin-'));
  try {
    const reg1 = new CapsuleRegistry({ runtimeDir: tempDir });
    const pin1 = reg1.pinConversation('conv-pin-1');
    reg1.updateSlotDock(pin1.slot.slotId, { dockMode: 'edge', anchorXRatio: 0.25, anchorYRatio: 0.0 });
    const draft = reg1.createDraftCapsule({ projectId: 'proj-x' });
    // Also spawn an auto satellite -> must NOT be persisted across restarts.
    reg1.sync({
      activeConversationId: 'conv-main',
      backgroundRunning: [{ id: 'conv-auto-1', title: 'AutoTask', runState: 'RUN_STATE_RUNNING' }],
      settings: { multiCapsuleEnabled: true, maxAutoCapsules: 3 },
    });
    assert.equal(reg1.getSatelliteCount(), 3);
    reg1.close();

    // Reload from same runtimeDir: only the 2 pinned slots (conv-pin-1 + draft) are restored.
    const reg2 = new CapsuleRegistry({ runtimeDir: tempDir });
    assert.equal(reg2.getSatelliteCount(), 2);
    const restoredPin = reg2.findSlotByConversation('conv-pin-1');
    assert.ok(restoredPin);
    assert.equal(restoredPin.kind, 'pinned');
    assert.equal(restoredPin.dockOverride?.dockMode, 'edge');
    assert.equal(restoredPin.dockOverride?.anchorXRatio, 0.25);
    assert.ok(reg2.getSlot(draft.slot.slotId)?.isDraft);
    assert.equal(reg2.hasSatelliteForConversation('conv-auto-1'), false);

    // Per-slot topCard routing & waiting_approval phase override for satellites.
    const cards = [
      { cardId: 'c-approve', type: 'tool_approval', conversationId: 'conv-pin-1', title: '审批', summary: 'rm -rf' },
      { cardId: 'c-primary', type: 'turn_complete', conversationId: 'conv-main', title: '完成', summary: 'done' },
    ];
    const snap = reg2.buildCapsulesSnapshot({
      primaryCapsule: { conversationId: 'conv-main', phase: 'idle', topCard: cards[1] },
      sessions: [{ id: 'conv-pin-1', title: '固定会话' }],
      cards,
      settings: { multiCapsuleEnabled: true },
      getStatusLabel: (p) => (p === 'waiting_approval' ? '待确认' : p),
    });
    const satSnap = snap.find((c) => c.conversationId === 'conv-pin-1');
    assert.ok(satSnap);
    assert.equal(satSnap.phase, 'waiting_approval');
    assert.equal(satSnap.phaseLabel, '待确认');
    assert.equal(satSnap.topCard?.cardId, 'c-approve');
    assert.equal(snap[0].topCard?.cardId, 'c-primary');
    reg2.close();
  } finally {
    rmSync(tempDir, { recursive: true, force: true });
  }
});
