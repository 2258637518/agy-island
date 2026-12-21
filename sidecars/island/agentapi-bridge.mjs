import { execFile } from 'node:child_process';
import { mkdirSync, readdirSync, realpathSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { promisify } from 'node:util';
import { CONV_ID_RE, detectImageTypeFromBuffer, resolveAppDataDir } from './runtime-paths.mjs';

const execFileAsync = promisify(execFile);
const MAX_IMAGE_BYTES = 10 * 1024 * 1024;
const ALLOWED_IMAGE_EXT = new Map([
  ['image/png', '.png'],
  ['image/jpeg', '.jpg'],
  ['image/webp', '.webp'],
  ['image/gif', '.gif'],
]);

function isPathInside(targetPath, rootDir) {
  const rel = resolve(targetPath).toLowerCase();
  const root = resolve(rootDir).toLowerCase();
  return rel === root || rel.startsWith(root.endsWith('\\') || root.endsWith('/') ? root : `${root}\\`) || rel.startsWith(`${root}/`);
}

function defaultExecFile(file, args, options) {
  return execFileAsync(file, args, {
    ...options,
    windowsHide: true,
    encoding: 'utf8',
    maxBuffer: 4 * 1024 * 1024,
  });
}

function formatBridgeError(err, fallbackMsg) {
  const detail = [err?.stderr, err?.stdout, err?.message]
    .filter((v) => typeof v === 'string' && v.trim())
    .join(' | ');
  const out = new Error(detail ? `${fallbackMsg}: ${detail.slice(0, 300)}` : fallbackMsg);
  out.status = err?.status || 502;
  return out;
}

/**
 * Safe async bridge to official `agentapi send-message --as-user` with ComposerPayload support.
 */
export class AgentApiBridge {
  #tracker;
  #appDataDir;
  #execImpl;
  #agentApiExe;

  constructor({
    tracker,
    appDataDir = resolveAppDataDir(),
    execImpl = defaultExecFile,
    agentApiExe = process.env.ANTIGRAVITY_AGENTAPI_EXE || '',
  } = {}) {
    this.#tracker = tracker;
    this.#appDataDir = appDataDir;
    this.#execImpl = execImpl;
    this.#agentApiExe = agentApiExe;
  }

  #buildCommand(args) {
    const exe = this.#agentApiExe || process.env.ANTIGRAVITY_AGENTAPI_EXE || '';
    if (exe) {
      return { file: exe, execArgs: ['agentapi', ...args] };
    }
    return { file: 'agentapi', execArgs: args };
  }

  #saveImageAttachment(conversationId, attachment, index) {
    const mime = String(attachment?.mimeType || 'image/png').toLowerCase();
    const ext = ALLOWED_IMAGE_EXT.get(mime);
    if (!ext) {
      const err = new Error(`不支持的图片格式: ${mime}`);
      err.status = 400;
      throw err;
    }

    const rawBase64 = String(attachment?.dataBase64 || '').replace(/^data:[^;]+;base64,/, '');
    if (!rawBase64) return null;

    const buf = Buffer.from(rawBase64, 'base64');
    if (buf.length === 0 || buf.length > MAX_IMAGE_BYTES) {
      const err = new Error('附件图片大小需在 1 B ~ 10 MB 之间');
      err.status = 400;
      throw err;
    }
    const detected = detectImageTypeFromBuffer(buf);
    if (!detected) {
      const err = new Error('图片内容校验失败（仅支持有效 PNG / JPG / WebP / GIF）');
      err.status = 400;
      throw err;
    }

    const convDir = join(this.#appDataDir, 'brain', conversationId);
    const attachDir = join(convDir, 'island_attachments');
    mkdirSync(attachDir, { recursive: true });
    const realAttachDir = realpathSync(attachDir);
    const fileName = `paste-${Date.now()}-${index}${detected.ext}`;
    const targetPath = resolve(realAttachDir, fileName);

    if (!isPathInside(targetPath, realAttachDir)) {
      const err = new Error('附件写入路径越界');
      err.status = 400;
      throw err;
    }
    writeFileSync(targetPath, buf);
    // Keep attachment directory bounded to prevent unbounded disk growth over time.
    try {
      const files = readdirSync(realAttachDir)
        .filter((f) => f.startsWith('paste-'))
        .map((f) => {
          const p = join(realAttachDir, f);
          return { p, mtime: statSync(p).mtimeMs };
        })
        .sort((a, b) => b.mtime - a.mtime);
      for (const old of files.slice(100)) {
        rmSync(old.p, { force: true });
      }
    } catch {}
    return targetPath;
  }

  #composeMessageText({ conversationId, text, attachments = [], contextChips = [] }) {
    const parts = [];
    const activeChips = Array.isArray(contextChips)
      ? contextChips.filter((c) => c && c.enabled !== false && (c.label || c.text))
      : [];

    if (activeChips.length > 0) {
      const chipLines = activeChips.map((c) => {
        const label = String(c.label || '上下文').trim();
        const detail = c.text ? `: ${String(c.text).trim().slice(0, 600)}` : '';
        return `[${label}${detail}]`;
      });
      parts.push(chipLines.join('\n'));
    }

    const savedPaths = [];
    if (Array.isArray(attachments)) {
      attachments.forEach((att, idx) => {
        if (att?.type === 'image') {
          const p = this.#saveImageAttachment(conversationId, att, idx);
          if (p) savedPaths.push(p);
        } else if (att?.type === 'text' && att.text) {
          const title = att.name ? `(${att.name})` : '';
          parts.push(`附带文本${title}:\n\`\`\`\n${String(att.text).slice(0, 4000)}\n\`\`\``);
        }
      });
    }

    if (savedPaths.length > 0) {
      const lines = savedPaths.map((p) => `- ${p}`).join('\n');
      parts.push(`用户粘贴了本地图片附件，请使用 read_file 查看以下图片后回答：\n${lines}`);
    }

    const cleanText = String(text || '').trim();
    if (cleanText) parts.push(cleanText);
    return { composedText: parts.join('\n\n'), savedPaths };
  }

  async sendComposerPayload({ conversationId, text = '', attachments = [], contextChips = [], model = '' } = {}) {
    const targetId = String(conversationId || this.#tracker?.activeConversationId || '').trim();
    if (!CONV_ID_RE.test(targetId)) {
      const err = new Error('当前无有效对话槽位');
      err.status = 400;
      throw err;
    }

    const hasText = Boolean(String(text || '').trim());
    const hasAttachments = Array.isArray(attachments) && attachments.length > 0;
    if (!hasText && !hasAttachments) {
      const err = new Error('消息内容不能为空');
      err.status = 400;
      throw err;
    }

    let projectId = '';
    if (this.#tracker && this.#tracker.isConfigured) {
      const conv = await this.#tracker.getConversation(targetId);
      if (!conv || !conv.id) {
        const err = new Error('目标对话不存在');
        err.status = 404;
        throw err;
      }
      if (conv.metadata?.parentConversationId) {
        const err = new Error('不可向子代理对话投递用户消息');
        err.status = 400;
        throw err;
      }
      if (conv.annotations?.archived) {
        const err = new Error('不可向已归档对话投递用户消息');
        err.status = 400;
        throw err;
      }
      projectId = conv.metadata?.projectId || '';
    }

    const { composedText, savedPaths } = this.#composeMessageText({
      conversationId: targetId,
      text,
      attachments,
      contextChips,
    });

    const childEnv = { ...process.env };
    if (projectId && projectId !== 'outside-of-project') {
      childEnv.ANTIGRAVITY_PROJECT_ID = projectId;
    }

    const safeModel =
      typeof model === 'string' && /^[A-Za-z0-9._:-]{1,64}$/.test(model.trim()) && !model.trim().startsWith('-')
        ? model.trim()
        : '';
    const argsWithFlag = ['send-message', '--as-user'];
    if (safeModel) argsWithFlag.push('--model', safeModel);
    argsWithFlag.push(targetId, composedText);

    const primaryCmd = this.#buildCommand(argsWithFlag);
    try {
      const res = await this.#execImpl(primaryCmd.file, primaryCmd.execArgs, { env: childEnv });
      return { ok: true, conversationId: targetId, usedAsUser: true, savedPaths, output: res?.stdout || '' };
    } catch (err) {
      const msg = `${err?.stderr || ''} ${err?.message || ''}`;
      if (/unknown flag|flag provided but not defined|--as-user/i.test(msg)) {
        const fallbackCmd = this.#buildCommand(['send-message', targetId, composedText]);
        try {
          const res = await this.#execImpl(fallbackCmd.file, fallbackCmd.execArgs, { env: childEnv });
          return { ok: true, conversationId: targetId, usedAsUser: false, savedPaths, output: res?.stdout || '' };
        } catch (fallbackErr) {
          throw formatBridgeError(fallbackErr, '消息投递失败（宿主通信异常）');
        }
      }
      throw formatBridgeError(err, '消息投递失败（宿主通信异常）');
    }
  }
}
