import { existsSync, readdirSync, readFileSync, statSync, watch } from 'node:fs';
import { join } from 'node:path';
import { CONV_ID_RE, resolveProjectsDir } from './runtime-paths.mjs';

const VALID_MODELS = new Set(['flash', 'flash_lite', 'pro']);

function decodeFolderUri(uri) {
  if (typeof uri !== 'string' || !uri) return '';
  try {
    let p = uri.replace(/^file:\/\//i, '');
    p = decodeURIComponent(p);
    if (/^\/[A-Za-z]:\//.test(p)) p = p.slice(1);
    return p;
  } catch {
    return uri;
  }
}

/**
 * Official ConversationService Connect HTTP+JSON client and SessionManager slot.
 */
export class ConversationTracker {
  #lsAddress;
  #csrfToken;
  #fetchImpl;
  #projectsDir;
  #getStartupSessionMode;
  #isExcludedFromAutoFollow;
  #activeConversationId = '';
  #manualPinnedId = '';
  #inNewDraft = false;
  #draftProjectId = '';
  #sessions = [];
  #projects = [];
  #projectsCacheKey = '';
  #projectsDirty = true;
  #projectsWatcher = null;
  #lastProjectsRecentKey = '';
  #refreshSeq = 0;
  #pollTimer = null;
  #listeners = new Set();
  #convRelationCache = new Map(); // convId -> { isSubagent, parentConversationId, rootConversationId, archived, checkedAt }
  #inflightMetaChecks = new Map(); // convId -> Promise

  constructor({
    lsAddress = process.env.ANTIGRAVITY_LS_ADDRESS || '',
    csrfToken = process.env.ANTIGRAVITY_CSRF_TOKEN || '',
    fetchImpl = globalThis.fetch,
    projectsDir = resolveProjectsDir(),
    getStartupSessionMode = () => 'standby',
    isExcludedFromAutoFollow = () => false,
  } = {}) {
    this.#lsAddress = lsAddress;
    this.#csrfToken = csrfToken;
    this.#fetchImpl = fetchImpl;
    this.#projectsDir = projectsDir;
    this.#getStartupSessionMode = typeof getStartupSessionMode === 'function' ? getStartupSessionMode : () => 'standby';
    this.#isExcludedFromAutoFollow =
      typeof isExcludedFromAutoFollow === 'function' ? isExcludedFromAutoFollow : () => false;
  }

  setAutoFollowExcluder(fn) {
    this.#isExcludedFromAutoFollow = typeof fn === 'function' ? fn : () => false;
  }

  get isConfigured() {
    return Boolean(this.#lsAddress && this.#csrfToken && this.#fetchImpl);
  }

  get activeConversationId() {
    return this.#activeConversationId;
  }

  get isManualLock() {
    return Boolean(this.#manualPinnedId);
  }

  get draftProjectId() {
    return this.#draftProjectId;
  }

  #ensureProjectsWatcher() {
    if (this.#projectsWatcher || !this.#projectsDir || !existsSync(this.#projectsDir)) return;
    try {
      this.#projectsWatcher = watch(this.#projectsDir, () => {
        this.#projectsDirty = true;
      });
      this.#projectsWatcher.on('error', () => {
        this.#closeProjectsWatcher();
        this.#projectsDirty = true;
      });
      this.#projectsWatcher.unref?.();
    } catch {
      this.#projectsWatcher = null;
    }
  }

  #closeProjectsWatcher() {
    if (this.#projectsWatcher) {
      try {
        this.#projectsWatcher.close();
      } catch {}
      this.#projectsWatcher = null;
    }
  }

  #loadProjects() {
    if (!this.#projectsDir || !existsSync(this.#projectsDir)) {
      this.#projectsCacheKey = '';
      this.#closeProjectsWatcher();
      return [];
    }
    this.#ensureProjectsWatcher();
    const recentKey = this.#sessions.slice(0, 8).map((s) => s.projectId || '').join(',');
    if (
      this.#projectsWatcher &&
      !this.#projectsDirty &&
      recentKey === this.#lastProjectsRecentKey &&
      this.#projects.length > 0
    ) {
      return this.#projects;
    }
    let files = [];
    let dirMtime = 0;
    try {
      dirMtime = statSync(this.#projectsDir).mtimeMs;
      files = readdirSync(this.#projectsDir).filter(
        (f) => f.endsWith('.json') && f !== 'default-cli-project.json'
      );
    } catch {
      return this.#projects;
    }
    const metaParts = [String(dirMtime), recentKey];
    for (const file of files) {
      try {
        const st = statSync(join(this.#projectsDir, file));
        metaParts.push(`${file}:${st.mtimeMs}:${st.size}`);
      } catch {}
    }
    const cacheKey = metaParts.join('|');
    if (cacheKey === this.#projectsCacheKey && this.#projects.length > 0) {
      this.#projectsDirty = false;
      this.#lastProjectsRecentKey = recentKey;
      return this.#projects;
    }
    this.#projectsCacheKey = cacheKey;
    this.#projectsDirty = false;
    this.#lastProjectsRecentKey = recentKey;

    const items = [];
    for (const file of files) {
      try {
        const raw = JSON.parse(readFileSync(join(this.#projectsDir, file), 'utf8'));
        const id = String(raw?.id || '').trim();
        const name = String(raw?.name || '').trim();
        if (!id || !name || raw?.isWorkspaceOnly === true || raw?.sidecar) continue;
        const firstRes = raw?.projectResources?.resources?.[0] || {};
        const folderUri = firstRes.folderUri || firstRes.gitFolder?.folderUri || '';
        items.push({
          id,
          name,
          folderPath: decodeFolderUri(folderUri),
        });
      } catch {
        // Ignore unreadable or malformed project metadata files.
      }
    }
    const recentOrder = new Map();
    this.#sessions.forEach((s, idx) => {
      if (s.projectId && s.projectId !== 'outside-of-project' && !recentOrder.has(s.projectId)) {
        recentOrder.set(s.projectId, idx);
      }
    });
    items.sort((a, b) => {
      const ra = recentOrder.has(a.id) ? recentOrder.get(a.id) : 9999;
      const rb = recentOrder.has(b.id) ? recentOrder.get(b.id) : 9999;
      if (ra !== rb) return ra - rb;
      return a.name.localeCompare(b.name, 'zh-CN');
    });
    return items;
  }

  onChange(fn) {
    this.#listeners.add(fn);
    return () => this.#listeners.delete(fn);
  }

  #emit() {
    const snap = this.getSnapshot();
    for (const fn of this.#listeners) {
      try {
        fn(snap);
      } catch {
        // Ignore subscriber error.
      }
    }
  }

  async #callRpc(method, body = {}) {
    if (!this.#lsAddress || !this.#csrfToken) {
      throw new Error('缺少宿主对话服务连接配置');
    }
    const url = `http://${this.#lsAddress}/product.v1.ConversationService/${method}`;
    const opts = {
      method: 'POST',
      headers: {
        'Content-Type': 'application/json',
        'Connect-Protocol-Version': '1',
        'x-antigravity-csrf-token': this.#csrfToken,
      },
      body: JSON.stringify(body),
    };
    if (typeof AbortSignal?.timeout === 'function') {
      opts.signal = AbortSignal.timeout(8000);
    }
    const res = await this.#fetchImpl(url, opts);
    if (!res.ok) {
      const errText = await res.text().catch(() => '');
      throw new Error(`宿主服务请求失败 (${method} ${res.status}): ${errText}`);
    }
    return res.json();
  }

  static isEligibleTopLevel(conv) {
    if (!conv || !conv.id) return false;
    if (conv.metadata?.parentConversationId) return false;
    if (conv.annotations?.archived) return false;
    return true;
  }

  static getDisplayTitle(conv) {
    if (!conv) return '未跟踪对话';
    const raw =
      (conv.annotations?.title && conv.annotations.title.trim()) ||
      (conv.state?.summary && conv.state.summary.trim()) ||
      conv.id.slice(0, 8);
    return raw.replace(/\s+/g, ' ').slice(0, 72);
  }

  static summarize(conv) {
    return {
      id: conv.id,
      title: ConversationTracker.getDisplayTitle(conv),
      runState: conv.state?.runState || 'RUN_STATE_IDLE',
      updateTime: conv.state?.updateTime || conv.metadata?.createTime || '',
      projectId: conv.metadata?.projectId || '',
      tags: Array.isArray(conv.annotations?.tags)
        ? conv.annotations.tags
        : Array.isArray(conv.metadata?.tags)
          ? conv.metadata.tags
          : [],
      archived: Boolean(conv.annotations?.archived),
      parentConversationId: conv.metadata?.parentConversationId || '',
    };
  }

  #cacheConvRelation(convId, entry) {
    if (!convId) return;
    if (this.#convRelationCache.has(convId)) {
      this.#convRelationCache.delete(convId);
    }
    this.#convRelationCache.set(convId, entry);
    while (this.#convRelationCache.size > 256) {
      const oldestKey = this.#convRelationCache.keys().next().value;
      if (!oldestKey) break;
      this.#convRelationCache.delete(oldestKey);
    }
  }

  isKnownSubagent(conversationId) {
    const cleanId = String(conversationId || '').trim();
    if (!cleanId) return false;
    const cached = this.#convRelationCache.get(cleanId);
    return Boolean(cached && cached.isSubagent === true);
  }

  async inspectConversationEligibility(conversationId) {
    const cleanId = String(conversationId || '').trim();
    if (!CONV_ID_RE.test(cleanId)) {
      return {
        eligible: false,
        isSubagent: false,
        archived: false,
        parentConversationId: '',
        rootConversationId: '',
      };
    }

    if (this.#sessions.some((s) => s.id === cleanId)) {
      const entry = {
        isSubagent: false,
        parentConversationId: '',
        rootConversationId: cleanId,
        archived: false,
        checkedAt: Date.now(),
      };
      this.#cacheConvRelation(cleanId, entry);
      return { eligible: true, ...entry };
    }

    if (!this.isConfigured) {
      return {
        eligible: true,
        isSubagent: false,
        archived: false,
        parentConversationId: '',
        rootConversationId: cleanId,
      };
    }

    const cached = this.#convRelationCache.get(cleanId);
    if (cached && Date.now() - cached.checkedAt < 300000) {
      return {
        eligible: !cached.isSubagent && !cached.archived,
        isSubagent: cached.isSubagent,
        archived: cached.archived,
        parentConversationId: cached.parentConversationId,
        rootConversationId: cached.rootConversationId,
      };
    }

    if (this.#inflightMetaChecks.has(cleanId)) {
      return this.#inflightMetaChecks.get(cleanId);
    }

    const checkPromise = (async () => {
      try {
        const conv = await this.getConversation(cleanId);
        const parentId = String(conv?.metadata?.parentConversationId || '').trim();
        const archived = Boolean(conv?.annotations?.archived);
        const isSubagent = Boolean(parentId);
        let rootConversationId = isSubagent ? parentId : cleanId;

        if (isSubagent) {
          const seen = new Set([cleanId]);
          let cur = parentId;
          for (let depth = 0; depth < 2 && cur && !seen.has(cur); depth++) {
            seen.add(cur);
            if (this.#sessions.some((s) => s.id === cur)) {
              rootConversationId = cur;
              break;
            }
            const cachedParent = this.#convRelationCache.get(cur);
            if (cachedParent && Date.now() - cachedParent.checkedAt < 300000) {
              rootConversationId = cachedParent.rootConversationId || cur;
              break;
            }
            if (!CONV_ID_RE.test(cur)) break;
            try {
              const parentConv = await this.getConversation(cur);
              const grandParentId = String(parentConv?.metadata?.parentConversationId || '').trim();
              if (!grandParentId) {
                rootConversationId = cur;
                break;
              }
              rootConversationId = grandParentId;
              cur = grandParentId;
            } catch {
              break;
            }
          }
        }

        const entry = {
          isSubagent,
          parentConversationId: parentId,
          rootConversationId,
          archived,
          checkedAt: Date.now(),
        };
        this.#cacheConvRelation(cleanId, entry);
        return {
          eligible: !isSubagent && !archived,
          isSubagent,
          archived,
          parentConversationId: parentId,
          rootConversationId,
        };
      } catch {
        // Fail-open on transient RPC error so normal new conversations are not dropped.
        return {
          eligible: true,
          isSubagent: false,
          archived: false,
          parentConversationId: '',
          rootConversationId: cleanId,
        };
      } finally {
        this.#inflightMetaChecks.delete(cleanId);
      }
    })();

    this.#inflightMetaChecks.set(cleanId, checkPromise);
    return checkPromise;
  }

  async listConversations({ pageSize = 20, includeArchived = false, parentConversationId = '' } = {}) {
    const data = await this.#callRpc('ListConversations', {
      pageSize,
      includeArchived,
      parentConversationId,
    });
    const list = Array.isArray(data?.conversations) ? data.conversations : [];
    return list.filter((c) => includeArchived || ConversationTracker.isEligibleTopLevel(c));
  }

  async getConversation(conversationId) {
    if (!CONV_ID_RE.test(String(conversationId || ''))) {
      throw new Error(`非法 conversationId: ${conversationId}`);
    }
    const data = await this.#callRpc('GetConversation', { conversationId });
    return data?.conversation || data;
  }

  async createConversation({
    title = '',
    model = 'flash',
    tags = ['agy-island'],
    projectId = '',
    prompt = [],
    keepActive = false,
  } = {}) {
    const payload = {
      tags: Array.isArray(tags) && tags.length ? tags : ['agy-island'],
      model: VALID_MODELS.has(model) ? model : 'flash',
    };
    if (title) payload.title = title;
    if (projectId && projectId !== 'outside-of-project') payload.projectId = projectId;
    if (Array.isArray(prompt) && prompt.length > 0) payload.prompt = prompt;

    const data = await this.#callRpc('CreateConversation', payload);
    const created = data?.conversation || data;
    if (created?.id) {
      if (!keepActive) {
        this.#inNewDraft = false;
        this.#manualPinnedId = '';
        this.#activeConversationId = created.id;
      }
      await this.refresh();
    }
    return created;
  }

  async updateConversation(conversationId, annotations) {
    if (!CONV_ID_RE.test(String(conversationId || ''))) {
      throw new Error(`非法 conversationId: ${conversationId}`);
    }
    return this.#callRpc('UpdateConversation', { conversationId, annotations });
  }

  async deleteConversation(conversationId) {
    if (!CONV_ID_RE.test(String(conversationId || ''))) {
      throw new Error(`非法 conversationId: ${conversationId}`);
    }
    return this.#callRpc('DeleteConversation', { conversationId });
  }

  /**
   * Called by LifecycleHooks when a host conversation becomes active.
   * Only switches tracked ID if user did not manually pin another conversation,
   * and verifies the target is a top-level non-archived conversation.
   */
  async observeHookConversation(conversationId, { eventName = '', currentIsRunning = false } = {}) {
    if (!CONV_ID_RE.test(String(conversationId || ''))) return;
    if (this.#manualPinnedId) return;
    if (conversationId === this.#activeConversationId) return;
    // Never hijack Primary auto-follow onto a conversation that already owns an independent satellite window.
    if (this.#isExcludedFromAutoFollow(conversationId)) return;

    // Anti-ping-pong guard: while the currently focused conversation is still actively running,
    // concurrent PreInvocation hooks from other background conversations must NOT hijack focus.
    const curActive = this.#activeConversationId
      ? this.#sessions.find((s) => s.id === this.#activeConversationId)
      : null;
    const activeStillRunning = Boolean(
      currentIsRunning || (curActive && curActive.runState === 'RUN_STATE_RUNNING')
    );
    if (this.#activeConversationId && activeStillRunning && eventName !== 'SessionStart') {
      return;
    }

    if (!this.isConfigured) {
      this.#inNewDraft = false;
      this.#activeConversationId = conversationId;
      this.#emit();
      return;
    }

    try {
      const conv = await this.getConversation(conversationId);
      // Re-check auto-follow guards after await so user actions during RPC never get overridden.
      if (this.#manualPinnedId) return;
      if (this.#isExcludedFromAutoFollow(conversationId)) return;
      const curNow = this.#activeConversationId
        ? this.#sessions.find((s) => s.id === this.#activeConversationId)
        : null;
      if (
        this.#activeConversationId &&
        curNow &&
        curNow.runState === 'RUN_STATE_RUNNING' &&
        eventName !== 'SessionStart'
      ) {
        return;
      }
      if (ConversationTracker.isEligibleTopLevel(conv)) {
        this.#inNewDraft = false;
        this.#activeConversationId = conv.id;
        await this.refresh();
      }
    } catch {
      // Fallback safely on transient RPC error.
    }
  }

  enterNewDraft({ projectId } = {}) {
    this.#manualPinnedId = '';
    this.#activeConversationId = '';
    this.#inNewDraft = true;
    if (typeof projectId === 'string') {
      const clean = projectId.trim();
      this.#draftProjectId = clean === 'outside-of-project' ? '' : clean;
    }
    this.#projects = this.#loadProjects();
    this.#emit();
    return this.getSnapshot();
  }

  setDraftProject(projectId = '') {
    const clean = String(projectId || '').trim();
    this.#draftProjectId = clean === 'outside-of-project' ? '' : clean;
    this.#emit();
    return this.getSnapshot();
  }

  async selectConversation(conversationId, { followLatest = false, newDraft = false, projectId } = {}) {
    if (newDraft) {
      return this.enterNewDraft({ projectId });
    }
    if (followLatest) {
      this.#manualPinnedId = '';
      this.#inNewDraft = false;
      await this.refresh();
      return this.getSnapshot();
    }
    if (!CONV_ID_RE.test(String(conversationId || ''))) {
      const err = new Error('无效的对话 ID');
      err.status = 400;
      throw err;
    }
    if (this.isConfigured) {
      const conv = await this.getConversation(conversationId);
      if (!ConversationTracker.isEligibleTopLevel(conv)) {
        const err = new Error('不可锁定子代理或已归档对话');
        err.status = 400;
        throw err;
      }
    }
    this.#inNewDraft = false;
    this.#manualPinnedId = conversationId;
    this.#activeConversationId = conversationId;
    await this.refresh();
    return this.getSnapshot();
  }

  async refresh() {
    const seq = ++this.#refreshSeq;
    if (!this.isConfigured) {
      this.#projects = this.#loadProjects();
      this.#emit();
      return this.getSnapshot();
    }
    const list = await this.listConversations({ pageSize: 20, includeArchived: false, parentConversationId: '' });
    if (seq !== this.#refreshSeq) {
      return this.getSnapshot();
    }
    this.#sessions = list.map((c) => ConversationTracker.summarize(c));
    this.#projects = this.#loadProjects();
    const projNameById = new Map(this.#projects.map((p) => [p.id, p.name]));
    for (const s of this.#sessions) {
      s.projectName = projNameById.get(s.projectId) || '';
    }

    if (this.#manualPinnedId) {
      const stillInList = this.#sessions.find((s) => s.id === this.#manualPinnedId);
      if (stillInList) {
        this.#activeConversationId = stillInList.id;
      } else {
        try {
          const single = await this.getConversation(this.#manualPinnedId);
          if (seq !== this.#refreshSeq) {
            return this.getSnapshot();
          }
          if (ConversationTracker.isEligibleTopLevel(single)) {
            const summary = ConversationTracker.summarize(single);
            summary.projectName = projNameById.get(summary.projectId) || '';
            this.#sessions.unshift(summary);
            this.#activeConversationId = summary.id;
          } else {
            this.#manualPinnedId = '';
          }
        } catch {
          if (seq !== this.#refreshSeq) {
            return this.getSnapshot();
          }
          this.#manualPinnedId = '';
        }
      }
    }

    if (!this.#manualPinnedId) {
      const envId = process.env.ANTIGRAVITY_CONVERSATION_ID || '';
      const running = this.#sessions.find(
        (s) => s.runState === 'RUN_STATE_RUNNING' && !this.#isExcludedFromAutoFollow(s.id)
      );
      const curActive = this.#activeConversationId
        ? this.#sessions.find((s) => s.id === this.#activeConversationId)
        : null;
      if (curActive) {
        // Stay locked onto the currently tracked conversation while it is still running so
        // multiple concurrent conversations never ping-pong back and forth.
        if (curActive.runState !== 'RUN_STATE_RUNNING' && running && running.id !== curActive.id) {
          this.#inNewDraft = false;
          this.#activeConversationId = running.id;
        }
      } else if (running) {
        this.#inNewDraft = false;
        this.#activeConversationId = running.id;
      } else if (!this.#inNewDraft && this.#getStartupSessionMode() === 'resume_last' && this.#sessions.length > 0) {
        const firstEligible = this.#sessions.find((s) => !this.#isExcludedFromAutoFollow(s.id)) || this.#sessions[0];
        this.#activeConversationId = firstEligible.id;
      } else if (!this.#inNewDraft && this.#getStartupSessionMode() === 'resume_last' && CONV_ID_RE.test(envId)) {
        this.#activeConversationId = envId;
      } else {
        // Default standby / new-draft mode: do NOT preload stale history on cold start.
        this.#activeConversationId = '';
      }
    }

    this.#emit();
    return this.getSnapshot();
  }

  getSnapshot() {
    const active = this.#sessions.find((s) => s.id === this.#activeConversationId) || null;
    const backgroundRunning = this.#sessions.filter(
      (s) => s.runState === 'RUN_STATE_RUNNING' && s.id !== this.#activeConversationId
    );
    return {
      activeConversationId: this.#activeConversationId,
      activeConversation: active,
      followLatest: !this.#manualPinnedId,
      isNewDraft: !this.#activeConversationId,
      draftProjectId: this.#draftProjectId,
      projects: this.#projects,
      sessions: this.#sessions,
      backgroundRunning,
    };
  }

  startPolling(intervalMs = 3000) {
    this.stopPolling();
    this.#pollTimer = setInterval(() => {
      this.refresh().catch(() => {});
    }, intervalMs);
    this.#pollTimer.unref?.();
  }

  stopPolling() {
    if (this.#pollTimer) {
      clearInterval(this.#pollTimer);
      this.#pollTimer = null;
    }
    this.#closeProjectsWatcher();
  }
}
