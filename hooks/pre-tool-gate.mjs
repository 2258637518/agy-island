import { request } from 'node:http';
import {
  compileSafeRegex,
  getRuntimeFilePath,
  getSettingsFilePath,
  readJsonSafe,
  readStdin,
  resolveRuntimeDir,
} from '../sidecars/island/runtime-paths.mjs';

function postGate(port, token, body, timeoutMs = 115000) {
  return new Promise((resolve) => {
    const payload = JSON.stringify(body);
    const req = request(
      {
        host: '127.0.0.1',
        port,
        path: '/api/hooks/pre-tool-gate',
        method: 'POST',
        timeout: timeoutMs,
        headers: {
          'Content-Type': 'application/json',
          'Content-Length': Buffer.byteLength(payload),
          Authorization: `Bearer ${token}`,
        },
      },
      (res) => {
        const chunks = [];
        res.on('data', (c) => chunks.push(c));
        res.on('end', () => {
          try {
            resolve(JSON.parse(Buffer.concat(chunks).toString('utf8')));
          } catch {
            resolve(null);
          }
        });
      }
    );
    req.on('timeout', () => {
      req.destroy();
      resolve({ decision: 'ask' });
    });
    req.on('error', () => resolve(null));
    req.end(payload);
  });
}

function emitAndExit(obj) {
  // Strict protojson contract: only emit known top-level PreToolUse fields.
  process.stdout.write(`${JSON.stringify(obj)}\n`);
  process.exit(0);
}

async function main() {
  let customRulesActive = false;
  try {
    const runtimeDir = resolveRuntimeDir();
    const settings = readJsonSafe(getSettingsFilePath(runtimeDir), null);
    if (!settings || settings.approvalMode !== 'custom_rules') {
      emitAndExit({});
      return;
    }
    customRulesActive = true;

    const raw = await readStdin(400);
    if (!raw.trim()) {
      emitAndExit({ decision: 'ask' });
      return;
    }
    const payload = JSON.parse(raw);
    const cmd = String(payload?.toolCall?.args?.CommandLine || '');
    const rules = Array.isArray(settings.approvalRules) ? settings.approvalRules : [];
    const hit = Boolean(cmd) && rules.some((p) => {
      const re = compileSafeRegex(p);
      return re ? re.test(cmd) : false;
    });
    if (!hit) {
      emitAndExit({});
      return;
    }

    const rt = readJsonSafe(getRuntimeFilePath(runtimeDir), null);
    if (!rt?.port || !rt?.token) {
      emitAndExit({ decision: 'ask' });
      return;
    }

    const resp = await postGate(rt.port, rt.token, payload, 115000);
    if (resp?.decision === 'allow') {
      emitAndExit({ decision: 'allow' });
    } else if (resp?.decision === 'deny') {
      emitAndExit({
        decision: 'deny',
        reason: resp.reason || '已在 Agy Island 拒绝执行该命令',
      });
    } else if (resp?.decision === 'passthrough') {
      emitAndExit({});
    } else {
      emitAndExit({ decision: 'ask' });
    }
  } catch {
    emitAndExit(customRulesActive ? { decision: 'ask' } : {});
  }
}

main();
