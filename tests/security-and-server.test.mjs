import assert from 'node:assert/strict';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';

import { createIslandServer } from '../sidecars/island/server.mjs';
import { validateHotkeyString } from '../sidecars/island/settings-store.mjs';

test('hotkey validation enforces modifiers and strictly forbids Esc', () => {
  assert.deepEqual(validateHotkeyString('alt + q'), { valid: true, value: 'Alt+Q' });
  assert.deepEqual(validateHotkeyString('shift+ctrl+space'), { valid: true, value: 'Ctrl+Shift+Space' });
  assert.deepEqual(validateHotkeyString('f9'), { valid: true, value: 'F9' });

  assert.equal(validateHotkeyString('Esc').valid, false);
  assert.equal(validateHotkeyString('Ctrl+Escape').valid, false);
  assert.equal(validateHotkeyString('Q').valid, false);
  assert.equal(validateHotkeyString('').valid, false);
});

test('server enforces loopback binding, Bearer token auth, Origin/Host checks, and settings persistence', async () => {
  const tempRoot = mkdtempSync(join(tmpdir(), 'agy-island-srv-'));
  const srv = createIslandServer({
    runtimeDir: join(tempRoot, 'runtime'),
    appDataDir: join(tempRoot, 'appdata'),
    enablePolling: false,
    spawnNative: false,
  });

  try {
    const { port, token } = await srv.start();
    assert.ok(port > 0);
    assert.equal(token.length, 64);

    // 1. Missing token -> 401
    const unauth = await fetch(`http://127.0.0.1:${port}/api/state`);
    assert.equal(unauth.status, 401);

    // 2. Wrong token -> 401
    const wrong = await fetch(`http://127.0.0.1:${port}/api/state`, {
      headers: { Authorization: 'Bearer wrong-token' },
    });
    assert.equal(wrong.status, 401);

    // 3. Cross-origin request -> 403
    const evilOrigin = await fetch(`http://127.0.0.1:${port}/api/state`, {
      headers: {
        Authorization: `Bearer ${token}`,
        Origin: 'https://evil.example.com',
      },
    });
    assert.equal(evilOrigin.status, 403);

    // 4. Authorized settings update & validation (including panel size and dock position)
    const patchOk = await fetch(`http://127.0.0.1:${port}/api/settings`, {
      method: 'PATCH',
      headers: {
        Authorization: `Bearer ${token}`,
        'Content-Type': 'application/json',
      },
      body: JSON.stringify({
        hotkey: 'ctrl+alt+k',
        expandMode: 'spotlight',
        dockMode: 'taskbar_left',
        approvalMode: 'custom_rules',
        panelWidth: 720,
        panelHeight: 680,
        sidePanelEdge: 'left',
        sidePanelWidth: 640,
        sidePanelHeight: 0,
        shortcuts: {
          toggleSideDock: 'Ctrl+Alt+S',
          copyLastReply: '',
        },
        anchorXRatio: 0.0,
        anchorYRatio: 0.35,
        animationFps: 120,
        capsuleAutoPeek: true,
        notifySoundOnComplete: false,
        theme: 'titanium',
        motionTier: 'subtle',
        panelBackdrop: 'solid',
      }),
    });
    assert.equal(patchOk.status, 200);
    const updated = await patchOk.json();
    assert.equal(updated.settings.hotkey, 'Ctrl+Alt+K');
    assert.equal(updated.settings.expandMode, 'spotlight');
    assert.equal(updated.settings.dockMode, 'taskbar_left');
    assert.equal(updated.settings.approvalMode, 'custom_rules');
    assert.equal(updated.settings.panelWidth, 720);
    assert.equal(updated.settings.panelHeight, 680);
    assert.equal(updated.settings.sidePanelEdge, 'left');
    assert.equal(updated.settings.sidePanelWidth, 640);
    assert.equal(updated.settings.sidePanelHeight, 0);
    assert.equal(updated.settings.shortcuts.toggleSideDock, 'Ctrl+Alt+S');
    assert.equal(updated.settings.shortcuts.copyLastReply, '');
    assert.equal(updated.settings.anchorXRatio, 0.0);
    assert.equal(updated.settings.anchorYRatio, 0.35);
    assert.equal(updated.settings.animationFps, 120);
    assert.equal(updated.settings.capsuleAutoPeek, true);
    assert.equal(updated.settings.notifySoundOnComplete, false);
    assert.equal(updated.settings.theme, 'titanium');
    assert.equal(updated.settings.motionTier, 'subtle');
    assert.equal(updated.settings.panelBackdrop, 'solid');

    // 4b. Static route serves /shortcuts.js with ETag caching (304) and PATCH rejects shortcut conflicts
    const shortcutsJsRes = await fetch(`http://127.0.0.1:${port}/shortcuts.js`);
    assert.equal(shortcutsJsRes.status, 200);
    const etag = shortcutsJsRes.headers.get('etag');
    assert.ok(etag, 'Expected ETag header on static asset');
    const shortcuts304 = await fetch(`http://127.0.0.1:${port}/shortcuts.js`, {
      headers: { 'If-None-Match': etag },
    });
    assert.equal(shortcuts304.status, 304);

    const patchConflict = await fetch(`http://127.0.0.1:${port}/api/settings`, {
      method: 'PATCH',
      headers: {
        Authorization: `Bearer ${token}`,
        'Content-Type': 'application/json',
      },
      body: JSON.stringify({
        shortcuts: { toggleSideDock: 'Ctrl+Alt+K' },
      }),
    });
    assert.equal(patchConflict.status, 400);

    // 5. Reject Esc hotkey via PATCH
    const patchEsc = await fetch(`http://127.0.0.1:${port}/api/settings`, {
      method: 'PATCH',
      headers: {
        Authorization: `Bearer ${token}`,
        'Content-Type': 'application/json',
      },
      body: JSON.stringify({ hotkey: 'Esc' }),
    });
    assert.equal(patchEsc.status, 400);

    // 6. Local attachment preview endpoint: auth + MIME + path traversal protection
    const convId = 'aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa';
    const attachDir = join(tempRoot, 'appdata', 'brain', convId, 'island_attachments');
    mkdirSync(attachDir, { recursive: true });
    const samplePng = Buffer.from(
      'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=',
      'base64'
    );
    writeFileSync(join(attachDir, 'paste-1-0.png'), samplePng);
    writeFileSync(join(attachDir, 'secret.txt'), 'nope', 'utf8');

    const attPath = `/api/attachments/${convId}/island_attachments/paste-1-0.png`;
    const attUnauth = await fetch(`http://127.0.0.1:${port}${attPath}`);
    assert.equal(attUnauth.status, 401);

    const attOk = await fetch(`http://127.0.0.1:${port}${attPath}`, {
      headers: { Authorization: `Bearer ${token}` },
    });
    assert.equal(attOk.status, 200);
    assert.equal(attOk.headers.get('content-type'), 'image/png');
    const attBytes = Buffer.from(await attOk.arrayBuffer());
    assert.deepEqual(attBytes, samplePng);

    const attBadBucket = await fetch(`http://127.0.0.1:${port}/api/attachments/${convId}/logs/paste-1-0.png`, {
      headers: { Authorization: `Bearer ${token}` },
    });
    assert.equal(attBadBucket.status, 400);

    const attTraversal = await fetch(
      `http://127.0.0.1:${port}/api/attachments/${convId}/island_attachments/..%2Fsecret.png`,
      { headers: { Authorization: `Bearer ${token}` } }
    );
    assert.equal(attTraversal.status, 400);

    const attBadExt = await fetch(
      `http://127.0.0.1:${port}/api/attachments/${convId}/island_attachments/secret.txt`,
      { headers: { Authorization: `Bearer ${token}` } }
    );
    assert.equal(attBadExt.status, 400);

    // Custom color settings persistence & validation
    const colorRes = await fetch(`http://127.0.0.1:${port}/api/settings`, {
      method: 'PATCH',
      headers: { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' },
      body: JSON.stringify({
        theme: 'custom',
        customAccentColor: '#F472B6',
        customSurfaceColor: '#102030',
        wallpaperOpacity: 0.55,
        wallpaperBlur: 10,
      }),
    });
    assert.equal(colorRes.status, 200);
    const colorJson = await colorRes.json();
    assert.equal(colorJson.settings.theme, 'custom');
    assert.equal(colorJson.settings.customAccentColor, '#f472b6');
    assert.equal(colorJson.settings.customSurfaceColor, '#102030');
    assert.equal(colorJson.settings.wallpaperOpacity, 0.55);
    assert.equal(colorJson.settings.wallpaperBlur, 10);

    // Wallpaper upload: reject non-image payload
    const badWp = await fetch(`http://127.0.0.1:${port}/api/wallpaper`, {
      method: 'POST',
      headers: { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' },
      body: JSON.stringify({ dataBase64: Buffer.from('not-an-image-at-all').toString('base64') }),
    });
    assert.equal(badWp.status, 400);

    // Wallpaper upload: accept valid PNG magic header, serve via GET, then clear via DELETE
    const pngBytes = Buffer.from([
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
      0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    ]);
    const okWp = await fetch(`http://127.0.0.1:${port}/api/wallpaper`, {
      method: 'POST',
      headers: { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' },
      body: JSON.stringify({ dataBase64: `data:image/png;base64,${pngBytes.toString('base64')}` }),
    });
    assert.equal(okWp.status, 200);
    const okWpJson = await okWp.json();
    assert.equal(okWpJson.settings.wallpaperEnabled, true);
    assert.ok(okWpJson.settings.wallpaperVersion >= 1);

    const getWp = await fetch(`http://127.0.0.1:${port}/api/wallpaper`, {
      headers: { Authorization: `Bearer ${token}` },
    });
    assert.equal(getWp.status, 200);
    assert.equal(getWp.headers.get('content-type'), 'image/png');

    const delWp = await fetch(`http://127.0.0.1:${port}/api/wallpaper`, {
      method: 'DELETE',
      headers: { Authorization: `Bearer ${token}` },
    });
    assert.equal(delWp.status, 200);
    const getWpAfter = await fetch(`http://127.0.0.1:${port}/api/wallpaper`, {
      headers: { Authorization: `Bearer ${token}` },
    });
    assert.equal(getWpAfter.status, 404);
  } finally {
    await srv.close();
    rmSync(tempRoot, { recursive: true, force: true });
  }
});
