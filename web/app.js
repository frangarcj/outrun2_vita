import { STRINGS, detectLang, saveLang, format } from './lib/i18n.js';
import { openFolder, readDropped, FULL_GAME, GameError } from './lib/game.js';
import { pack } from './lib/pack.js';
import { hasFilePicker, openFileSink, openServiceWorkerSink, SinkError } from './lib/sink.js';

const $ = (id) => document.getElementById(id);
const show = (id, on) => { $(id).hidden = !on; };
const ZIP_NAME = 'outrun2-vita-data.zip';
const useServiceWorker = () => new URLSearchParams(location.search).get('sink') === 'sw' || !hasFilePicker();
let lang = detectLang();
let game = null, abort = null, selection = 0;
let status = null, error = null, summary = null; // { kind?, key, vars }: kept to be written again in the other language

const t = (key, vars) => {
  const v = { ...vars };
  if (typeof v.size === 'number') v.size = fmtBytes(v.size);
  return format(STRINGS[lang][key] ?? key, v);
};
const num = (v, d) => v.toLocaleString(lang, { minimumFractionDigits: d, maximumFractionDigits: d });
const fmtBytes = (n) => (n >= 1e9 ? num(n / 1e9, 2) + ' GB' : num(n / 1e6, 0) + ' MB');
const fmtTime = (s) => (s >= 60 ? `${Math.floor(s / 60)} min ${Math.round(s % 60)} s` : `${Math.round(s)} s`);

function render() {
  document.documentElement.lang = lang;
  for (const el of document.querySelectorAll('[data-i18n]')) el.textContent = t(el.dataset.i18n);
  $('langBtn').textContent = t('toggle');
  $('gameStatus').className = 'status ' + (status?.kind || '');
  $('gameStatus').textContent = status ? t(status.key, status.vars) : '';
  $('errText').textContent = error ? t(error.key, error.vars) : '';
  $('doneSummary').textContent = summary ? t('doneSummary', summary) : '';
  renderChoice();
}
function renderChoice() {
  if (game) $('startHelp').textContent = t(useServiceWorker() ? 'helpSw' : 'helpFile', { size: game.bytes });
}

$('langBtn').addEventListener('click', () => { lang = lang === 'en' ? 'es' : 'en'; saveLang(lang); render(); });

function errorOf(e) {
  const keys = {
    'bad-exe': 'errBadExe', 'no-exe': 'errNoExe', missing: 'errMissing',
    'no-sw': 'errNoSink', 'sw-timeout': 'errDownload', 'download-not-started': 'errDownload', 'download-cancelled': 'errCancelled',
  };
  if ((e instanceof GameError || e instanceof SinkError) && keys[e.code]) return { key: keys[e.code], vars: { name: e.detail } };
  return { key: 'errGeneric', vars: { msg: e?.message || String(e) } };
}

async function select(open) {
  const mine = ++selection; // only the last folder chosen counts
  game = null; error = null;
  for (const id of ['build', 'done', 'error']) show(id, false);
  status = { key: 'checking' }; render();
  try {
    const g = await open();
    if (mine !== selection) return;
    game = g;
    status = { kind: g.complete ? 'ok' : 'warn', key: g.complete ? 'gameOk' : 'gamePartial', vars: { n: g.files.length, all: FULL_GAME.files, size: g.bytes } };
    show('build', true);
  } catch (e) {
    if (mine !== selection) return;
    console.error(e);
    status = { kind: 'err', ...errorOf(e) };
  }
  render();
}

$('folderBtn').addEventListener('click', () => $('folderInput').click());
$('folderInput').addEventListener('change', (e) => {
  const items = [...e.target.files].map((f) => ({ path: f.webkitRelativePath || f.name, blob: f }));
  if (items.length) select(() => openFolder(items));
  e.target.value = '';
});
for (const n of ['dragover', 'drop']) window.addEventListener(n, (e) => e.preventDefault());
for (const n of ['dragenter', 'dragover']) $('drop').addEventListener(n, () => $('drop').classList.add('over'));
for (const n of ['dragleave', 'drop']) $('drop').addEventListener(n, () => $('drop').classList.remove('over'));
$('drop').addEventListener('drop', (e) => {
  const entry = e.dataTransfer?.items?.[0]?.webkitGetAsEntry?.(); // gone once the event ends
  if (entry) select(async () => openFolder(await readDropped(entry)));
});

const stay = (e) => { e.preventDefault(); e.returnValue = ''; };

$('startBtn').addEventListener('click', async () => {
  if (abort || !game) return;
  abort = new AbortController();
  const { signal } = abort;
  error = null; show('error', false); show('done', false);
  let sink;
  try {
    // before anything else: the save dialog needs the click
    sink = useServiceWorker()
      ? await openServiceWorkerSink(ZIP_NAME, { onStall: ({ seconds }) => { $('stallNote').textContent = t('stall', { s: seconds }); show('stallNote', seconds > 0); } })
      : await openFileSink(ZIP_NAME);
  } catch (e) {
    abort = null;
    if (e?.name === 'AbortError') return;
    error = errorOf(e); show('error', true); render();
    return;
  }
  for (const id of ['needs', 'pick', 'build']) show(id, false);
  show('progress', true); show('stallNote', false);
  window.addEventListener('beforeunload', stay);
  const start = performance.now();
  let drawn = 0;
  try {
    const r = await pack({
      files: game.files, sink: sink.writable, signal,
      onProgress: ({ done, total, file }) => {
        const now = performance.now();
        if (now - drawn < 100 && done < total) return;
        drawn = now;
        const pct = (100 * done) / total, rate = done / ((now - start) / 1000);
        $('barFill').style.width = pct.toFixed(1) + '%';
        $('bar').setAttribute('aria-valuenow', pct.toFixed(0));
        $('detailText').textContent = `${fmtBytes(done)} / ${fmtBytes(total)}  ${file}`;
        $('speedText').textContent = now - start > 1500 && rate > 0 ? t('speed', { v: num(rate / 1e6, 0), t: fmtTime((total - done) / rate) }) : '';
      },
    });
    summary = { n: r.files, size: r.bytes };
    show('done', true);
  } catch (e) {
    for (const id of ['needs', 'pick', 'build']) show(id, true);
    if (signal.aborted) status = { key: 'cancelled' };
    else { console.error(e); error = errorOf(e); show('error', true); }
  } finally {
    show('progress', false);
    window.removeEventListener('beforeunload', stay);
    abort = null;
    render();
  }
});
$('cancelBtn').addEventListener('click', () => abort?.abort());
$('againBtn').addEventListener('click', () => {
  show('done', false);
  for (const id of ['needs', 'pick', 'build']) show(id, true);
});

render();
