import { EventEmitter } from 'node:events';
import { getPinnedCapsulesFilePath, readJsonSafe, writeJsonAtomic } from './runtime-paths.mjs';

export const HARD_MAX_CAPSULES = 5;

/**
 * Orchestrates multi-capsule (Multi-Island) slots:
 * - Always maintains 1 primary capsule slot tracking the active/default view.
 * - Auto-spawns satellite capsules for concurrent running conversations up to `maxAutoCapsules` (2..5).
 * - Allows manually pinning any conversation into a persistent satellite capsule, bypassing `maxAutoCapsules`
 *   while strictly enforcing the desktop hard cap of `HARD_MAX_CAPSULES` (5 total).
 * - Implements 3 reclaim modes for auto satellites: `burn_after_read`, `auto_timer`, and `manual`.
 */
export class CapsuleRegistry extends EventEmitter {
  #satellites = new Map(); // slotId -> slot state
  #closedAutoConvIds = new Set(); // prevents immediately re-spawning a manually closed auto slot until a new run starts
  #orderSeq = 1;
  #pinnedFile = '';

  constructor({ runtimeDir = '' } = {}) {
    super();
    if (runtimeDir && String(runtimeDir).trim()) {
      this.#pinnedFile = getPinnedCapsulesFilePath(String(runtimeDir).trim());
      this.#loadPinned();
    }
  }

  #sanitizeDockOverride(raw) {
    if (!raw || typeof raw !== 'object') return null;
    const out = {};
    if (raw.dockMode === 'edge' || raw.dockMode === 'taskbar_left' || raw.dockMode === 'taskbar_right') {
      out.dockMode = raw.dockMode;
    }
    if (Number.isFinite(Number(raw.anchorXRatio))) {
      out.anchorXRatio = Math.max(0, Math.min(1, Number(raw.anchorXRatio)));
    }
    if (Number.isFinite(Number(raw.anchorYRatio))) {
      out.anchorYRatio = Math.max(0, Math.min(1, Number(raw.anchorYRatio)));
    }
    return Object.keys(out).length > 0 ? out : null;
  }

  #loadPinned() {
    if (!this.#pinnedFile) return;
    const raw = readJsonSafe(this.#pinnedFile, null);
    const list = Array.isArray(raw) ? raw : Array.isArray(raw?.pinned) ? raw.pinned : [];
    const maxSats = HARD_MAX_CAPSULES - 1;
    const seenConvIds = new Set();
    let maxOrder = 0;

    for (const item of list) {
      if (this.#satellites.size >= maxSats) break;
      if (!item || typeof item !== 'object') continue;
      const slotId = String(item.slotId || '').trim();
      if (!slotId || slotId === 'primary' || this.#satellites.has(slotId)) continue;
      const isDraft = Boolean(item.isDraft);
      const convId = isDraft ? '' : String(item.conversationId || '').trim();
      if (!isDraft && (!convId || seenConvIds.has(convId))) continue;
      if (convId) seenConvIds.add(convId);

      const order = Number.isFinite(Number(item.order)) && Number(item.order) > 0
        ? Math.round(Number(item.order))
        : this.#orderSeq++;
      if (order > maxOrder) maxOrder = order;

      this.#satellites.set(slotId, {
        slotId,
        kind: 'pinned',
        isDraft,
        draftProjectId: isDraft ? String(item.draftProjectId || '').trim() : '',
        conversationId: convId,
        order,
        wasRunning: false,
        readAfterReply: false,
        autoCloseTimer: null,
        dockOverride: this.#sanitizeDockOverride(item.dockOverride),
        createdAt: Date.now(),
      });
    }
    if (maxOrder >= this.#orderSeq) {
      this.#orderSeq = maxOrder + 1;
    }
  }

  #savePinned() {
    if (!this.#pinnedFile) return;
    const pinned = Array.from(this.#satellites.values())
      .filter((s) => s.kind === 'pinned')
      .sort((a, b) => a.order - b.order)
      .slice(0, HARD_MAX_CAPSULES - 1)
      .map((s) => ({
        slotId: s.slotId,
        isDraft: Boolean(s.isDraft),
        draftProjectId: s.isDraft ? String(s.draftProjectId || '') : '',
        conversationId: s.isDraft ? '' : String(s.conversationId || ''),
        dockOverride: s.dockOverride || null,
        order: s.order,
      }));
    try {
      writeJsonAtomic(this.#pinnedFile, pinned);
    } catch {
      // Ignore transient disk write failures.
    }
  }

  listPinnedConversationIds() {
    const out = [];
    for (const slot of this.#satellites.values()) {
      if (slot.kind === 'pinned' && !slot.isDraft && slot.conversationId) {
        out.push(slot.conversationId);
      }
    }
    return out;
  }

  pruneMissingPinned(invalidConvIds) {
    if (!invalidConvIds || invalidConvIds.size === 0) return false;
    let changed = false;
    for (const [slotId, slot] of Array.from(this.#satellites.entries())) {
      if (slot.kind === 'pinned' && !slot.isDraft && invalidConvIds.has(slot.conversationId)) {
        this.#clearSlotTimer(slot);
        this.#satellites.delete(slotId);
        changed = true;
      }
    }
    if (changed) {
      this.#savePinned();
      this.#emitChanged();
    }
    return changed;
  }

  getSatelliteCount() {
    return this.#satellites.size;
  }

  getTotalCount() {
    return 1 + this.#satellites.size;
  }

  getSlot(slotId) {
    return this.#satellites.get(String(slotId || '')) || null;
  }

  findSlotByConversation(convId) {
    return this.#findSlotByConvId(String(convId || '').trim());
  }

  hasSatelliteForConversation(convId) {
    return Boolean(this.findSlotByConversation(convId));
  }

  listTrackedConversationIds() {
    const ids = new Set();
    for (const slot of this.#satellites.values()) {
      if (!slot.isDraft && slot.conversationId) {
        ids.add(slot.conversationId);
      }
    }
    return ids;
  }

  #findSlotByConvId(convId) {
    if (!convId) return null;
    for (const slot of this.#satellites.values()) {
      if (slot.conversationId === convId) return slot;
    }
    return null;
  }

  #clearSlotTimer(slot) {
    if (slot?.autoCloseTimer) {
      clearTimeout(slot.autoCloseTimer);
      slot.autoCloseTimer = null;
    }
  }

  #countAutoSlots() {
    let n = 0;
    for (const slot of this.#satellites.values()) {
      if (slot.kind === 'auto') n += 1;
    }
    return n;
  }

  #emitChanged() {
    this.emit('change');
  }

  #scheduleAutoTimer(slot, autoCloseSec) {
    this.#clearSlotTimer(slot);
    if (slot.kind !== 'auto') return;
    const ms = Math.max(1000, Math.round(Number(autoCloseSec || 180) * 1000));
    slot.autoCloseTimer = setTimeout(() => {
      slot.autoCloseTimer = null;
      if (this.#satellites.has(slot.slotId) && slot.kind === 'auto') {
        this.#satellites.delete(slot.slotId);
        this.#emitChanged();
      }
    }, ms);
    slot.autoCloseTimer.unref?.();
  }

  /**
   * Synchronize auto-spawned satellites with current concurrent running conversations & phases.
   */
  sync({
    activeConversationId = '',
    backgroundRunning = [],
    convStates = new Map(),
    sessions = [],
    settings = {},
    silent = false,
  } = {}) {
    const multiEnabled = settings.multiCapsuleEnabled !== false;
    const maxAuto = Math.max(2, Math.min(HARD_MAX_CAPSULES, Number(settings.maxAutoCapsules) || 3));
    const reclaimMode = settings.satelliteReclaimMode || 'burn_after_read';
    const autoCloseSec = Number(settings.satelliteAutoCloseSec) || 180;

    let changed = false;

    if (!multiEnabled) {
      // Clear auto satellites when user turns off Multi-Island (keep pinned metadata dormant until re-enabled).
      for (const [slotId, slot] of Array.from(this.#satellites.entries())) {
        if (slot.kind === 'auto') {
          this.#clearSlotTimer(slot);
          this.#satellites.delete(slotId);
          changed = true;
        }
      }
      if (changed && !silent) this.#emitChanged();
      return;
    }

    const runningIds = new Set();
    for (const item of backgroundRunning || []) {
      if (item?.id) runningIds.add(item.id);
    }

    // Clear manually-closed suppression for conversations that are no longer running (so a future new run can spawn).
    for (const suppressedId of Array.from(this.#closedAutoConvIds)) {
      if (!runningIds.has(suppressedId)) {
        this.#closedAutoConvIds.delete(suppressedId);
      }
    }

    // 1. Auto-spawn satellites for concurrent background running conversations within `maxAuto` & `HARD_MAX_CAPSULES`.
    for (const item of backgroundRunning || []) {
      const convId = item?.id;
      if (!convId || convId === activeConversationId) continue;
      if (this.#closedAutoConvIds.has(convId)) continue;

      const existing = this.#findSlotByConvId(convId);
      if (existing) {
        if (existing.autoCloseTimer) {
          this.#clearSlotTimer(existing);
        }
        existing.wasRunning = true;
        existing.readAfterReply = false;
        continue;
      }

      const totalCount = 1 + this.#satellites.size;
      const autoSlotTotal = 1 + this.#countAutoSlots(); // primary + auto satellites
      if (totalCount >= HARD_MAX_CAPSULES || autoSlotTotal >= maxAuto) {
        continue;
      }

      const slotId = `sat-${convId.slice(0, 8)}-${this.#orderSeq++}`;
      this.#satellites.set(slotId, {
        slotId,
        conversationId: convId,
        kind: 'auto',
        order: this.#orderSeq,
        wasRunning: true,
        readAfterReply: false,
        autoCloseTimer: null,
        dockOverride: null, // null = join primary's dock zone queue automatically
        createdAt: Date.now(),
      });
      changed = true;
    }

    // 2. Update existing auto satellites whose tasks finished or were switched away.
    const sessionById = new Map((sessions || []).map((s) => [s.id, s]));
    for (const [slotId, slot] of Array.from(this.#satellites.entries())) {
      if (slot.kind !== 'auto') continue;
      const convId = slot.conversationId;
      const st = convStates.get(convId);
      const sess = sessionById.get(convId);
      const isRunning =
        runningIds.has(convId) ||
        sess?.runState === 'RUN_STATE_RUNNING' ||
        st?.phase === 'thinking' ||
        st?.phase === 'running_tool';

      if (isRunning) {
        slot.wasRunning = true;
        slot.readAfterReply = false;
        this.#clearSlotTimer(slot);
        continue;
      }

      // Conversation is no longer running -> mark finished state & apply reclaim strategy.
      if (slot.wasRunning) {
        slot.finishedAt = slot.finishedAt || Date.now();
        if (reclaimMode === 'auto_timer' && !slot.autoCloseTimer) {
          this.#scheduleAutoTimer(slot, autoCloseSec);
        } else if (reclaimMode !== 'auto_timer' && slot.autoCloseTimer) {
          this.#clearSlotTimer(slot);
        }
      }
    }

    if (changed && !silent) this.#emitChanged();
  }

  /**
   * Manually pin a conversation into a persistent satellite capsule.
   * Bypasses `maxAutoCapsules`, but strictly enforces `HARD_MAX_CAPSULES` (5 total).
   */
  pinConversation(conversationId, { dockOverride = null } = {}) {
    const cleanId = String(conversationId || '').trim();
    if (!cleanId) {
      const err = new Error('请先选择一个有效对话，再固定为常驻子岛');
      err.status = 400;
      throw err;
    }

    const existing = this.#findSlotByConvId(cleanId);
    if (existing) {
      existing.kind = 'pinned';
      this.#clearSlotTimer(existing);
      existing.readAfterReply = false;
      if (dockOverride) existing.dockOverride = dockOverride;
      this.#savePinned();
      this.#emitChanged();
      return { ok: true, slot: existing, upgraded: true };
    }

    if (1 + this.#satellites.size >= HARD_MAX_CAPSULES) {
      const err = new Error(`桌面同时最多保留 ${HARD_MAX_CAPSULES} 个主/子岛，请先关闭一个后再操作`);
      err.status = 400;
      throw err;
    }

    const slotId = `pin-${cleanId.slice(0, 8)}-${this.#orderSeq++}`;
    const slot = {
      slotId,
      conversationId: cleanId,
      kind: 'pinned',
      order: this.#orderSeq,
      wasRunning: false,
      readAfterReply: false,
      autoCloseTimer: null,
      dockOverride,
      createdAt: Date.now(),
    };
    this.#satellites.set(slotId, slot);
    this.#closedAutoConvIds.delete(cleanId);
    this.#savePinned();
    this.#emitChanged();
    return { ok: true, slot, upgraded: false };
  }

  /**
   * Create a brand-new independent empty draft satellite capsule (never disturbs primary).
   * Once the user sends the first message, `bindSlotConversation` binds it to the new conversation.
   */
  createDraftCapsule({ projectId = '', dockOverride = null } = {}) {
    if (1 + this.#satellites.size >= HARD_MAX_CAPSULES) {
      return {
        ok: false,
        error: `桌面同时最多保留 ${HARD_MAX_CAPSULES} 个主/子岛，请先关闭一个后再新建`,
      };
    }
    const seq = this.#orderSeq++;
    const slotId = `draft-${seq}`;
    const slot = {
      slotId,
      kind: 'pinned',
      isDraft: true,
      draftProjectId: String(projectId || '').trim(),
      conversationId: '',
      order: seq,
      createdAt: Date.now(),
      dockOverride: dockOverride || null,
      wasRunning: false,
      readAfterReply: false,
      autoCloseTimer: null,
    };
    this.#satellites.set(slotId, slot);
    this.#savePinned();
    this.#emitChanged();
    return { ok: true, slot };
  }

  bindSlotConversation(slotId, conversationId) {
    const slot = this.#satellites.get(String(slotId || ''));
    const cleanId = String(conversationId || '').trim();
    if (!slot || !cleanId) return { ok: false };
    const existing = this.#findSlotByConvId(cleanId);
    if (existing && existing.slotId !== slot.slotId) {
      return { ok: false, error: '该对话已绑定至另一个子岛', existingSlotId: existing.slotId };
    }
    slot.isDraft = false;
    slot.conversationId = cleanId;
    slot.wasRunning = true;
    this.#closedAutoConvIds.delete(cleanId);
    if (slot.kind === 'pinned') this.#savePinned();
    this.#emitChanged();
    return { ok: true, slot };
  }

  updateDraftProject(slotId, projectId) {
    const slot = this.#satellites.get(String(slotId || ''));
    if (!slot || !slot.isDraft) return { ok: false };
    slot.draftProjectId = String(projectId || '').trim();
    if (slot.kind === 'pinned') this.#savePinned();
    this.#emitChanged();
    return { ok: true, slot };
  }

  resetSlotToDraft(slotId, projectId = '') {
    const slot = this.#satellites.get(String(slotId || ''));
    if (!slot) return { ok: false };
    this.#clearSlotTimer(slot);
    slot.kind = 'pinned';
    slot.isDraft = true;
    slot.conversationId = '';
    slot.draftProjectId = String(projectId || '').trim();
    slot.wasRunning = false;
    slot.readAfterReply = false;
    this.#savePinned();
    this.#emitChanged();
    return { ok: true, slot };
  }

  pinSlot(slotId) {
    const slot = this.#satellites.get(slotId);
    if (!slot) return { ok: false, error: '目标子岛不存在' };
    slot.kind = 'pinned';
    this.#clearSlotTimer(slot);
    slot.readAfterReply = false;
    this.#savePinned();
    this.#emitChanged();
    return { ok: true, slot };
  }

  unpinSlot(slotId, { settings = {} } = {}) {
    const slot = this.#satellites.get(slotId);
    if (!slot) return { ok: false, error: '目标子岛不存在' };
    if (slot.isDraft && !slot.conversationId) {
      return { ok: false, error: '空白草稿子岛暂不支持转为自动回收，请直接关闭或先发送消息' };
    }
    slot.kind = 'auto';
    if ((settings.satelliteReclaimMode || 'burn_after_read') === 'auto_timer') {
      this.#scheduleAutoTimer(slot, settings.satelliteAutoCloseSec || 180);
    }
    this.#savePinned();
    this.#emitChanged();
    return { ok: true, slot };
  }

  closeSlot(slotId) {
    if (!slotId || slotId === 'primary') {
      return { ok: false, error: '主岛不可关闭' };
    }
    const slot = this.#satellites.get(slotId);
    if (!slot) {
      return { ok: false, error: '目标子岛不存在' };
    }
    const wasPinned = slot.kind === 'pinned';
    this.#clearSlotTimer(slot);
    if (slot.kind === 'auto' && slot.conversationId) {
      this.#closedAutoConvIds.add(slot.conversationId);
    }
    this.#satellites.delete(slotId);
    if (wasPinned) this.#savePinned();
    this.#emitChanged();
    return { ok: true, slotId, conversationId: slot.conversationId };
  }

  updateSlotDock(slotId, patch = {}) {
    const slot = this.#satellites.get(slotId);
    if (!slot) return { ok: false, error: '目标子岛不存在' };
    if (patch.resetToQueue) {
      slot.dockOverride = null;
      if (slot.kind === 'pinned') this.#savePinned();
      this.#emitChanged();
      return { ok: true, slot };
    }
    const cur = slot.dockOverride || {};
    const next = { ...cur };
    if (patch.dockMode === 'edge' || patch.dockMode === 'taskbar_left' || patch.dockMode === 'taskbar_right') {
      next.dockMode = patch.dockMode;
    }
    if (Number.isFinite(Number(patch.anchorXRatio))) {
      next.anchorXRatio = Math.max(0, Math.min(1, Number(patch.anchorXRatio)));
    }
    if (Number.isFinite(Number(patch.anchorYRatio))) {
      next.anchorYRatio = Math.max(0, Math.min(1, Number(patch.anchorYRatio)));
    }
    slot.dockOverride = next;
    if (slot.kind === 'pinned') this.#savePinned();
    this.#emitChanged();
    return { ok: true, slot };
  }

  markSlotActivated(slotId, { convStates = new Map(), sessions = [] } = {}) {
    const slot = this.#satellites.get(slotId);
    if (!slot) return null;
    if (slot.kind === 'auto') {
      const st = convStates.get(slot.conversationId);
      const sess = (sessions || []).find((s) => s.id === slot.conversationId);
      const stillRunning =
        sess?.runState === 'RUN_STATE_RUNNING' ||
        st?.phase === 'thinking' ||
        st?.phase === 'running_tool';
      if (!stillRunning) {
        slot.readAfterReply = true;
      }
    }
    return slot;
  }

  /**
   * Called when an independent panel (or all panels) collapses: triggers burn_after_read cleanup
   * for read finished auto satellites.
   */
  onPanelCollapsed({ settings = {}, slotId = '', slotIds = null } = {}) {
    if ((settings.satelliteReclaimMode || 'burn_after_read') !== 'burn_after_read') {
      return false;
    }
    const cleanSlotId = String(slotId || '').trim();
    const hasFilter =
      Boolean(cleanSlotId) || (Array.isArray(slotIds) && slotIds.length > 0);
    const targetIds = hasFilter
      ? new Set([
          ...(Array.isArray(slotIds) ? slotIds.map((x) => String(x || '').trim()).filter(Boolean) : []),
          ...(cleanSlotId ? [cleanSlotId] : []),
        ])
      : null;

    let removed = false;
    for (const [id, slot] of Array.from(this.#satellites.entries())) {
      if (targetIds && !targetIds.has(id)) continue;
      if (slot.kind === 'auto' && slot.readAfterReply) {
        this.#clearSlotTimer(slot);
        this.#satellites.delete(id);
        removed = true;
      }
    }
    if (removed) this.#emitChanged();
    return removed;
  }

  /**
   * Build the ordered array of desktop capsules for SSE `state.capsules`.
   */
  buildCapsulesSnapshot({
    primaryCapsule,
    convStates = new Map(),
    sessions = [],
    projects = [],
    cards = [],
    settings = {},
    getStatusLabel = (p) => p,
  } = {}) {
    const multiEnabled = settings.multiCapsuleEnabled !== false;
    const out = [
      {
        slotId: 'primary',
        kind: 'primary',
        isDraft: Boolean(primaryCapsule.isDraft),
        draftProjectId: primaryCapsule.draftProjectId || '',
        followLatest: Boolean(primaryCapsule.followLatest),
        conversationId: primaryCapsule.conversationId || '',
        phase: primaryCapsule.phase || 'idle',
        phaseLabel: primaryCapsule.phaseLabel || getStatusLabel(primaryCapsule.phase || 'idle'),
        toolName: primaryCapsule.toolName || '',
        liveFocus: primaryCapsule.liveFocus || '',
        liveSteps: Array.isArray(primaryCapsule.liveSteps) ? primaryCapsule.liveSteps : [],
        title: primaryCapsule.title || 'Agy Island',
        capsuleText: primaryCapsule.capsuleText || 'Agy Island',
        stepDone: primaryCapsule.stepDone || 0,
        stepTotal: primaryCapsule.stepTotal || 0,
        topCard: primaryCapsule.topCard || null,
        dockMode: settings.dockMode || 'edge',
        anchorXRatio: Number.isFinite(Number(settings.anchorXRatio)) ? Number(settings.anchorXRatio) : 0.5,
        anchorYRatio: Number.isFinite(Number(settings.anchorYRatio)) ? Number(settings.anchorYRatio) : 0.0,
        hasCustomDock: false,
      },
    ];

    if (!multiEnabled) {
      return out;
    }

    const sessionById = new Map((sessions || []).map((s) => [s.id, s]));
    const projectById = new Map((projects || []).map((p) => [p.id, p]));
    const ordered = Array.from(this.#satellites.values()).sort((a, b) => a.order - b.order);

    for (const slot of ordered) {
      const ov = slot.dockOverride;
      if (slot.isDraft && !slot.conversationId) {
        const proj = slot.draftProjectId ? projectById.get(slot.draftProjectId) : null;
        const title = proj ? `常驻草稿 · ${proj.name}` : '常驻草稿';
        out.push({
          slotId: slot.slotId,
          kind: slot.kind,
          isDraft: true,
          draftProjectId: slot.draftProjectId || '',
          followLatest: false,
          conversationId: '',
          phase: 'idle',
          phaseLabel: '草稿',
          toolName: '',
          liveFocus: '',
          liveSteps: [],
          title,
          capsuleText: title,
          stepDone: 0,
          stepTotal: 0,
          topCard: null,
          dockMode: ov?.dockMode || settings.dockMode || 'edge',
          anchorXRatio: Number.isFinite(ov?.anchorXRatio) ? ov.anchorXRatio : Number(settings.anchorXRatio ?? 0.5),
          anchorYRatio: Number.isFinite(ov?.anchorYRatio) ? ov.anchorYRatio : Number(settings.anchorYRatio ?? 0.0),
          hasCustomDock: Boolean(ov),
        });
        continue;
      }

      const sess = sessionById.get(slot.conversationId);
      const st = convStates.get(slot.conversationId);
      const slotTopCard =
        (Array.isArray(cards) ? cards.find((c) => c?.conversationId === slot.conversationId) : null) || null;
      let phase = st?.phase || (sess?.runState === 'RUN_STATE_RUNNING' ? 'thinking' : 'idle');
      if (slotTopCard && (slotTopCard.type === 'tool_approval' || slotTopCard.type === 'host_attention')) {
        phase = 'waiting_approval';
      } else if (slot.kind === 'auto' && slot.wasRunning && phase === 'idle') {
        // Keep auto satellite visibly green ("replied") once completed until reclaimed.
        phase = 'replied';
      }
      const title = sess?.title || slot.conversationId.slice(0, 8);
      const steps = Array.isArray(st?.liveSteps) ? st.liveSteps : [];
      const stepTotal = steps.length;
      const stepDone = stepTotal > 0 ? steps.filter((s) => s.status === 'done').length : 0;

      let capsuleText = title;
      if (phase === 'thinking' || phase === 'running_tool') {
        const activeStep = steps.find((s) => s.status === 'in_progress');
        if (activeStep) {
          capsuleText = `(${Math.min(stepDone + 1, stepTotal)}/${stepTotal}) ${activeStep.title}`;
        } else if (st?.liveFocus) {
          capsuleText = st.liveFocus;
        }
      } else if (phase === 'replied') {
        capsuleText = title;
      }

      out.push({
        slotId: slot.slotId,
        kind: slot.kind,
        isDraft: false,
        draftProjectId: '',
        followLatest: false,
        conversationId: slot.conversationId,
        phase,
        phaseLabel: getStatusLabel(phase),
        toolName: st?.toolName || '',
        liveFocus: st?.liveFocus || '',
        liveSteps: steps,
        title,
        capsuleText,
        stepDone,
        stepTotal,
        topCard: slotTopCard,
        dockMode: ov?.dockMode || settings.dockMode || 'edge',
        anchorXRatio: Number.isFinite(ov?.anchorXRatio) ? ov.anchorXRatio : Number(settings.anchorXRatio ?? 0.5),
        anchorYRatio: Number.isFinite(ov?.anchorYRatio) ? ov.anchorYRatio : Number(settings.anchorYRatio ?? 0.0),
        hasCustomDock: Boolean(ov),
      });
    }

    return out;
  }

  close() {
    for (const slot of this.#satellites.values()) {
      this.#clearSlotTimer(slot);
    }
    this.#satellites.clear();
    this.removeAllListeners();
  }
}
