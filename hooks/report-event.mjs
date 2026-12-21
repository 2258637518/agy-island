import { request } from 'node:http';
import { getRuntimeFilePath, readJsonSafe, readStdin, resolveRuntimeDir } from '../sidecars/island/runtime-paths.mjs';

function postJson(port, token, path, body, timeoutMs = 250) {
  return new Promise((resolve) => {
    const payload = JSON.stringify(body);
    const req = request(
      {
        host: '127.0.0.1',
        port,
        path,
        method: 'POST',
        timeout: timeoutMs,
        headers: {
          'Content-Type': 'application/json',
          'Content-Length': Buffer.byteLength(payload),
          Authorization: `Bearer ${token}`,
        },
      },
      (res) => {
        res.resume();
        resolve(true);
      }
    );
    req.on('timeout', () => {
      req.destroy();
      resolve(false);
    });
    req.on('error', () => resolve(false));
    req.end(payload);
  });
}

async function main() {
  try {
    const raw = await readStdin(150);
    const rt = readJsonSafe(getRuntimeFilePath(resolveRuntimeDir()), null);
    if (rt?.port && rt?.token && raw.trim()) {
      const payload = JSON.parse(raw);
      await postJson(rt.port, rt.token, '/api/hooks/event', payload, 250);
    }
  } catch {
    // Strictly fail-open: never stall or break the host agent loop.
  }
  process.stdout.write('{}\n');
  process.exit(0);
}

main();
