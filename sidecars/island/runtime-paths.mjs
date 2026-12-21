import { existsSync, mkdirSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { homedir } from 'node:os';
import { basename, dirname, join, resolve } from 'node:path';

export const CONV_ID_RE = /^[0-9a-f-]{8,64}$/i;

/**
 * Resolve shared runtime directory for Agy Island (settings.json, runtime.json, logs).
 * Honors AGY_ISLAND_RUNTIME_DIR for isolated testing.
 */
export function resolveRuntimeDir() {
  const override = process.env.AGY_ISLAND_RUNTIME_DIR;
  if (override && override.trim()) {
    return resolve(override.trim());
  }
  const base = process.env.LOCALAPPDATA || process.env.XDG_RUNTIME_DIR || join(homedir(), '.local', 'share');
  return join(base, 'agy-island');
}

export function getRuntimeFilePath(runtimeDir = resolveRuntimeDir()) {
  return join(runtimeDir, 'runtime.json');
}

export function getSettingsFilePath(runtimeDir = resolveRuntimeDir()) {
  return join(runtimeDir, 'settings.json');
}

export function getPinnedCapsulesFilePath(runtimeDir = resolveRuntimeDir()) {
  return join(runtimeDir, 'pinned-capsules.json');
}

/**
 * Resolve Antigravity appDataDir (<geminiDir>/<appDataRelDir>) consistently with host sidecars.
 */
export function resolveAppDataDir() {
  const override = process.env.AGY_ISLAND_APP_DATA_DIR;
  if (override && override.trim()) {
    return resolve(override.trim());
  }
  const execDataDir = process.env.ANTIGRAVITY_EXECUTABLE_DATA_DIR;
  if (execDataDir) {
    for (let d = execDataDir; d !== dirname(d); d = dirname(d)) {
      if (basename(d) === 'sidecar_data') {
        return dirname(d);
      }
    }
  }
  const geminiDir = process.env.ANTIGRAVITY_GEMINI_DIR || join(homedir(), '.gemini');
  return resolve(geminiDir, process.env.ANTIGRAVITY_APP_DATA_DIR || 'antigravity');
}

/**
 * Resolve Antigravity projects metadata directory (<geminiDir>/config/projects).
 * Honors AGY_ISLAND_PROJECTS_DIR for isolated testing.
 */
export function resolveProjectsDir() {
  const override = process.env.AGY_ISLAND_PROJECTS_DIR;
  if (override && override.trim()) {
    return resolve(override.trim());
  }
  const appDataDir = resolveAppDataDir();
  const fromAppData = resolve(dirname(appDataDir), 'config', 'projects');
  if (existsSync(fromAppData)) {
    return fromAppData;
  }
  const geminiDir = process.env.ANTIGRAVITY_GEMINI_DIR || join(homedir(), '.gemini');
  return resolve(geminiDir, 'config', 'projects');
}

export function readJsonSafe(filePath, fallback = null) {
  try {
    if (!existsSync(filePath)) return fallback;
    const raw = readFileSync(filePath, 'utf8').trim();
    if (!raw) return fallback;
    return JSON.parse(raw);
  } catch {
    return fallback;
  }
}

export function writeJsonAtomic(filePath, data) {
  const dir = dirname(filePath);
  mkdirSync(dir, { recursive: true });
  const tmpPath = `${filePath}.tmp.${process.pid}.${Date.now()}`;
  const serialized = JSON.stringify(data, null, 2);
  try {
    writeFileSync(tmpPath, serialized, 'utf8');
    let lastErr = null;
    for (let attempt = 0; attempt < 4; attempt++) {
      try {
        renameSync(tmpPath, filePath);
        lastErr = null;
        break;
      } catch (err) {
        lastErr = err;
        if (err?.code !== 'EPERM' && err?.code !== 'EBUSY' && err?.code !== 'EACCES') {
          break;
        }
        // Brief busy-wait retry for transient Windows AV/indexer file locks during atomic replace.
        const end = Date.now() + 15 * (attempt + 1);
        while (Date.now() < end) {
          // intentional short spin
        }
      }
    }
    if (lastErr) throw lastErr;
  } catch (err) {
    try {
      rmSync(tmpPath, { force: true });
    } catch {}
    throw err;
  }
}

export function detectImageTypeFromBuffer(buf) {
  if (!Buffer.isBuffer(buf) || buf.length < 12) return null;
  if (buf[0] === 0x89 && buf[1] === 0x50 && buf[2] === 0x4e && buf[3] === 0x47) {
    return { ext: '.png', mime: 'image/png' };
  }
  if (buf[0] === 0xff && buf[1] === 0xd8 && buf[2] === 0xff) {
    return { ext: '.jpg', mime: 'image/jpeg' };
  }
  if (buf[0] === 0x47 && buf[1] === 0x49 && buf[2] === 0x46 && buf[3] === 0x38) {
    return { ext: '.gif', mime: 'image/gif' };
  }
  if (
    buf[0] === 0x52 && buf[1] === 0x49 && buf[2] === 0x46 && buf[3] === 0x46 &&
    buf[8] === 0x57 && buf[9] === 0x45 && buf[10] === 0x42 && buf[11] === 0x50
  ) {
    return { ext: '.webp', mime: 'image/webp' };
  }
  return null;
}

/**
 * Reject obviously catastrophic-backtracking regex patterns (ReDoS) before compiling user rules.
 */
export function isSafeRegexPattern(pattern) {
  if (typeof pattern !== 'string') return false;
  const p = pattern.trim();
  if (!p || p.length > 256) return false;
  // Detect nested quantifiers like (a+)+, (\w*)+, ([^x]+){2,} and overlapping alternation quantifiers.
  if (/\([^)]*(?:[+*]|\{\d+,\d*\})[^)]*\)\s*(?:[+*]|\{\d+,\d*\})/.test(p)) {
    return false;
  }
  if (/\\([1-9])/.test(p) && /[+*]/.test(p)) {
    return false;
  }
  if (/^(?:.*\|.*){4,}/.test(p) && /\)\s*[+*]/.test(p)) {
    return false;
  }
  return true;
}

export function compileSafeRegex(pattern, cache = null) {
  if (!isSafeRegexPattern(pattern)) return null;
  const key = pattern.trim();
  if (cache && cache.has(key)) return cache.get(key);
  try {
    const re = new RegExp(key, 'i');
    if (cache) {
      if (cache.size > 128) cache.clear();
      cache.set(key, re);
    }
    return re;
  } catch {
    if (cache) cache.set(key, null);
    return null;
  }
}

export function readStdin(timeoutMs = 300) {
  return new Promise((resolveStdin) => {
    const chunks = [];
    let settled = false;
    const finish = (val) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      resolveStdin(val);
    };
    const timer = setTimeout(() => finish(Buffer.concat(chunks).toString('utf8')), timeoutMs);
    timer.unref?.();
    process.stdin.on('data', (c) => chunks.push(c));
    process.stdin.on('end', () => finish(Buffer.concat(chunks).toString('utf8')));
    process.stdin.on('error', () => finish(''));
    process.stdin.resume();
  });
}
