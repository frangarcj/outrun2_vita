// Finds the game in the folder that was chosen and checks that it is the Steam release the port
// reads. Files are only ever read in slices.
export const EXE_NAME = 'OR2006C2C.EXE';
export const EXE_SHA256 = '4876712f501640951d892069db826e431aede3e4ab87686fc1d556e26df9fec1';
/** What a complete Steam copy leaves after chooseFiles(). */
export const FULL_GAME = { files: 3432, bytes: 1047515854 };
/** Without these folders there is no game. */
const NEEDED = ['ANIMS', 'BK', 'CARS', 'CHR', 'COMMON', 'DRIVER', 'MEDIA', 'OBJ', 'OCP', 'OSO', 'SCRIPTS', 'SOUND', 'SPRANI', 'SPRITE', 'STAGE', 'TEXT'];
/** Only useful on Windows, or made while playing there. */
const SKIP_FILES = new Set(['TESTAPP.EXE', 'CONFIG.EXE', 'BINKW32.DLL', 'D3DX9_29.DLL', 'MANUAL.PDF', 'README.HTML', 'EULA_ENGLISH.TXT', 'OR2006C2C.ICO', 'OUTRUN2006.INI', 'OR2006C2C.CACHE']);

export class GameError extends Error {
  constructor(code, message, detail) { super(message); this.code = code; this.detail = detail; }
}

const hex = (d) => [...new Uint8Array(d)].map((b) => b.toString(16).padStart(2, '0')).join('');

function wanted(path) {
  const up = path.toUpperCase(), parts = up.split('/');
  if (parts.some((p) => p.startsWith('.'))) return false;
  if (parts.length === 1) return up === EXE_NAME;
  // Mods and tools add their own top folders: only the game's are copied.
  return (NEEDED.includes(parts[0]) || ['AS', 'CONFIG_TEXT', 'GHOSTS', 'MOTION', 'MV', 'RVT'].includes(parts[0])) && !SKIP_FILES.has(up);
}

/** `items` = [{ path: 'Any/Folder/Sound/X.OGG', blob }]: the game is where the executable is. */
export async function openFolder(items) {
  const all = items.map((i) => ({ path: i.path.replace(/\\/g, '/').replace(/^\/+/, ''), blob: i.blob }));
  const exes = all.filter((f) => f.path.split('/').pop().toUpperCase() === EXE_NAME)
    .sort((a, b) => a.path.split('/').length - b.path.split('/').length);
  if (!exes.length) throw new GameError('no-exe', `${EXE_NAME} not found`);
  const root = exes[0].path.slice(0, -EXE_NAME.length);
  const files = all.filter((f) => f.path.startsWith(root)).map((f) => ({ path: f.path.slice(root.length), blob: f.blob }))
    .filter((f) => wanted(f.path)).sort((a, b) => (a.path < b.path ? -1 : 1));
  for (const dir of NEEDED) if (!files.some((f) => f.path.toUpperCase().startsWith(dir + '/'))) throw new GameError('missing', `${dir} is missing`, dir);
  const digest = hex(await crypto.subtle.digest('SHA-256', await exes[0].blob.arrayBuffer()));
  if (digest !== EXE_SHA256) throw new GameError('bad-exe', `unexpected executable ${digest}`);
  for (const f of files) if (f.path.toUpperCase() === EXE_NAME) f.path = EXE_NAME;
  const bytes = files.reduce((n, f) => n + f.blob.size, 0);
  return { files, bytes, complete: files.length >= FULL_GAME.files && bytes >= FULL_GAME.bytes };
}

/** Every file under a folder dropped on the page. */
export async function readDropped(entry, prefix = '') {
  if (entry.isFile) return [{ path: prefix + entry.name, blob: await new Promise((ok, no) => entry.file(ok, no)) }];
  const reader = entry.createReader(), out = [];
  for (;;) {
    const part = await new Promise((ok, no) => reader.readEntries(ok, no));
    if (!part.length) return out;
    for (const e of part) out.push(...await readDropped(e, `${prefix}${entry.name}/`));
  }
}
