import { EventEmitter } from 'node:events';
import { randomUUID } from 'node:crypto';

/**
 * Extensible MicroCardRegistry for State B lightweight interactive cards.
 * Supports arbitrary card types ({ cardId, type, title, summary, actions }).
 */
export class MicroCardRegistry extends EventEmitter {
  #cards = new Map();
  #pendingApprovals = new Map();
  #expiryTimers = new Map();

  #clearExpiryTimer(cardId) {
    const t = this.#expiryTimers.get(cardId);
    if (t) {
      clearTimeout(t);
      this.#expiryTimers.delete(cardId);
    }
  }

  list() {
    return Array.from(this.#cards.values()).sort((a, b) => b.createdAt - a.createdAt);
  }

  getTopCard() {
    const all = this.list();
    if (all.length === 0) return null;
    // Strictly prioritize blocking tool approvals over host attention notices and passive cards.
    return (
      all.find((c) => c.type === 'tool_approval') ||
      all.find((c) => c.type === 'host_attention') ||
      all[0]
    );
  }

  upsertCard(card) {
    const normalized = {
      cardId: card.cardId || randomUUID(),
      type: card.type || 'notice',
      title: card.title || 'Agy Island',
      summary: String(card.summary || '').slice(0, 180),
      detail: String(card.detail || '').slice(0, 500),
      conversationId: card.conversationId || '',
      actions: Array.isArray(card.actions) ? card.actions : [],
      createdAt: card.createdAt || Date.now(),
      expiresAt: card.expiresAt || null,
    };

    this.#clearExpiryTimer(normalized.cardId);
    this.#cards.set(normalized.cardId, normalized);
    this.emit('upsert', normalized);

    if (normalized.expiresAt && normalized.expiresAt > Date.now()) {
      const delay = normalized.expiresAt - Date.now();
      const timer = setTimeout(() => {
        this.#expiryTimers.delete(normalized.cardId);
        if (this.#cards.has(normalized.cardId)) {
          this.dismissCard(normalized.cardId);
        }
      }, delay);
      timer.unref?.();
      this.#expiryTimers.set(normalized.cardId, timer);
    }
    return normalized;
  }

  dismissCard(cardId) {
    const existed = this.#cards.get(cardId);
    if (!existed) return false;
    this.#clearExpiryTimer(cardId);
    this.#cards.delete(cardId);
    this.emit('remove', { cardId });

    const pending = this.#pendingApprovals.get(cardId);
    if (pending) {
      clearTimeout(pending.timer);
      this.#pendingApprovals.delete(cardId);
      pending.resolve({ decision: 'ask', reason: '卡片已关闭，交还主窗口处理' });
    }
    return true;
  }

  dismissByTypeAndConversation(type, conversationId = '') {
    for (const [id, card] of this.#cards.entries()) {
      if (card.type === type && (!conversationId || card.conversationId === conversationId)) {
        this.dismissCard(id);
      }
    }
  }

  createApprovalRequest({ conversationId, command, toolName = 'run_command', timeoutMs = 110000 }) {
    const cardId = `approval-${randomUUID()}`;
    const shortCmd = String(command || toolName).replace(/\s+/g, ' ').slice(0, 120);

    return new Promise((resolve) => {
      const timer = setTimeout(() => {
        if (this.#pendingApprovals.has(cardId)) {
          this.#clearExpiryTimer(cardId);
          this.#pendingApprovals.delete(cardId);
          this.#cards.delete(cardId);
          this.emit('remove', { cardId });
          resolve({ decision: 'ask', reason: 'Agy Island 审批超时，转交主窗口处理' });
        }
      }, timeoutMs);
      timer.unref?.();

      this.#pendingApprovals.set(cardId, { resolve, timer });
      this.upsertCard({
        cardId,
        type: 'tool_approval',
        title: '命令审批',
        summary: shortCmd,
        detail: String(command || ''),
        conversationId,
        actions: [
          { id: 'allow', label: '允许', variant: 'primary' },
          { id: 'deny', label: '拒绝', variant: 'danger' },
        ],
      });
    });
  }

  showHostAttentionCard({
    conversationId,
    title = 'AI 正在提问',
    summary = '',
    actionLabel = '前往主窗口',
  }) {
    const resolvedSummary = summary || 'Antigravity 正在主窗口等待你的回答';
    return this.upsertCard({
      cardId: `host-attn-${conversationId || 'global'}`,
      type: 'host_attention',
      title,
      summary: resolvedSummary,
      conversationId,
      actions: [
        { id: 'focus_host', label: actionLabel, variant: 'primary' },
        { id: 'dismiss', label: '忽略', variant: 'ghost' },
      ],
      expiresAt: Date.now() + 120000,
    });
  }

  showTurnCompleteCard({ conversationId, title = '回复完成', preview = '' }) {
    return this.upsertCard({
      cardId: `turn-done-${conversationId || 'global'}`,
      type: 'turn_complete',
      title: String(title || '回复完成').slice(0, 48),
      summary: String(preview || '本轮回复已生成').replace(/\s+/g, ' ').slice(0, 120),
      conversationId,
      actions: [
        { id: 'open_panel', label: '查看', variant: 'primary' },
        { id: 'dismiss', label: '忽略', variant: 'ghost' },
      ],
      expiresAt: Date.now() + 12000,
    });
  }

  resolveCardAction(cardId, actionId) {
    const card = this.#cards.get(cardId);
    if (!card) {
      return { ok: false, error: '卡片不存在或已过期' };
    }

    this.#clearExpiryTimer(cardId);
    const pending = this.#pendingApprovals.get(cardId);
    if (pending) {
      clearTimeout(pending.timer);
      this.#pendingApprovals.delete(cardId);
      this.#cards.delete(cardId);
      this.emit('remove', { cardId });

      if (actionId === 'allow') {
        pending.resolve({ decision: 'allow' });
      } else {
        pending.resolve({
          decision: 'deny',
          reason: '已在 Agy Island 拒绝执行该命令',
        });
      }
      return { ok: true, card, actionId };
    }

    this.#cards.delete(cardId);
    this.emit('remove', { cardId });
    return { ok: true, card, actionId };
  }

  close() {
    for (const timer of this.#expiryTimers.values()) {
      clearTimeout(timer);
    }
    this.#expiryTimers.clear();
    for (const [cardId, pending] of this.#pendingApprovals.entries()) {
      clearTimeout(pending.timer);
      pending.resolve({ decision: 'ask', reason: '本地服务正在停止' });
      this.#pendingApprovals.delete(cardId);
    }
    this.#cards.clear();
    this.removeAllListeners();
  }
}
