// node --test web/test/*.mjs   (OR2_GAME=folder also packs a real copy of the game)
import test from 'node:test';
import assert from 'node:assert/strict';
import { openAsBlob } from 'node:fs';
import { readdir } from 'node:fs/promises';
import path from 'node:path';
import { openFolder, EXE_NAME, FULL_GAME } from '../lib/game.js';
import { pack, ROOT } from '../lib/pack.js';
import { STRINGS } from '../lib/i18n.js';

const code = (c) => (e) => e.code === c;

test('folders that are not the game are refused', async () => {
  await assert.rejects(openFolder([{ path: 'x/readme.txt', blob: new Blob(['a']) }]), code('no-exe'));
  await assert.rejects(openFolder([{ path: `x/${EXE_NAME}`, blob: new Blob(['a']) }]), code('missing'));
});

test('both languages have the same texts, and the page uses only those', async () => {
  assert.deepEqual(Object.keys(STRINGS.en), Object.keys(STRINGS.es));
  for (const k of Object.keys(STRINGS.en)) assert.deepEqual((STRINGS.en[k].match(/\{\w+\}/g) || []).sort(), (STRINGS.es[k].match(/\{\w+\}/g) || []).sort(), k);
  const html = await (await openAsBlob(new URL('../index.html', import.meta.url))).text();
  for (const [, k] of html.matchAll(/data-i18n="(\w+)"/g)) assert.ok(k in STRINGS.en, k);
});

test('the index of the ZIP is right when the sink takes the memory away', async () => {
  const files = Array.from({ length: 300 }, (_, i) => ({ path: `Sound/FILE${i}.BIN`, blob: new Blob([new Uint8Array(i * 700)]) }));
  const parts = [];
  await pack({ files, sink: new WritableStream({ write(c) { const b = structuredClone(c, { transfer: [c.buffer] }); parts.push(Buffer.from(b)); } }) });
  const zip = Buffer.concat(parts), end = zip.length - 22, size = zip.readUInt32LE(end + 12), at = zip.readUInt32LE(end + 16);
  assert.equal(zip.readUInt32LE(end), 0x06054b50);
  assert.equal(at + size, end);
  let pos = at, n = 0;
  for (; pos < end; n++) {
    assert.equal(zip.readUInt32LE(pos), 0x02014b50);
    assert.equal(zip.readUInt32LE(zip.readUInt32LE(pos + 42)), 0x04034b50);
    pos += 46 + zip.readUInt16LE(pos + 28) + zip.readUInt16LE(pos + 30);
  }
  assert.equal(n, files.length);
});

const dir = process.env.OR2_GAME;
test('a real copy of the game', { skip: !dir }, async () => {
  const names = (await readdir(dir, { recursive: true, withFileTypes: true })).filter((e) => e.isFile()).map((e) => path.join(e.parentPath, e.name));
  const items = await Promise.all(names.map(async (n) => ({ path: 'Steam/Game/' + path.relative(dir, n), blob: await openAsBlob(n) })));
  const game = await openFolder(items);
  assert.deepEqual([game.files.length, game.bytes, game.complete], [FULL_GAME.files, FULL_GAME.bytes, true]);
  assert.ok(!game.files.some((f) => /\.dll$|^SaveGame/i.test(f.path)));
  const bad = items.map((i) => (i.path.endsWith(EXE_NAME) ? { ...i, blob: new Blob(['x']) } : i));
  await assert.rejects(openFolder(bad), code('bad-exe'));
  let bytes = 0;
  const out = process.env.OR2_ZIP && (await import('node:fs')).createWriteStream(process.env.OR2_ZIP);
  const r = await pack({ files: game.files, sink: new WritableStream({ write(c) { bytes += c.length; if (out) return new Promise((ok) => out.write(Buffer.from(c), ok)); }, close() { return out && new Promise((ok) => out.end(ok)); } }) });
  assert.equal(r.files, FULL_GAME.files);
  assert.ok(bytes > r.bytes && bytes < r.bytes + 1000000);
  assert.ok(ROOT === 'data/outrun2-vita/game/');
});
