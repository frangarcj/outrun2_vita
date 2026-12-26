/*
 * Download helper for browsers without the File System Access API (Firefox, Safari): the page
 * posts ZIP chunks over a MessagePort, and a navigation to ./__or2_dl__/<id>/<name> is answered
 * with a streaming "attachment" response. It makes no network requests and touches no others.
 */
const sessions = new Map();
self.addEventListener('install', () => self.skipWaiting());
self.addEventListener('activate', (event) => event.waitUntil(self.clients.claim()));
self.addEventListener('message', (ev) => {
  const d = ev.data;
  if (d && d.type === 'open' && ev.ports[0]) sessions.set(d.id, { port: ev.ports[0], filename: d.filename });
});
self.addEventListener('fetch', (event) => {
  const m = new URL(event.request.url).pathname.match(/\/__or2_dl__\/([^/]+)\/([^/]*)$/);
  if (!m) return;
  const s = sessions.get(m[1]);
  if (!s) { event.respondWith(new Response('Unknown download', { status: 404 })); return; }
  sessions.delete(m[1]);
  const port = s.port;
  const stream = new ReadableStream({
    start(controller) {
      port.onmessage = (e) => {
        const d = e.data;
        if (d.type === 'chunk') controller.enqueue(new Uint8Array(d.buf));
        else if (d.type === 'end') controller.close();
        else if (d.type === 'abort') controller.error(new Error('aborted'));
      };
    },
    pull() { port.postMessage({ type: 'pull' }); },
    cancel() { port.postMessage({ type: 'cancel' }); },
  }, new CountQueuingStrategy({ highWaterMark: 1 }));
  event.respondWith(new Response(stream, { headers: {
    'Content-Type': 'application/octet-stream',
    'Content-Disposition': `attachment; filename*=UTF-8''${encodeURIComponent(s.filename)}`,
    'Cache-Control': 'no-store',
  } }));
});
