// Writes the chosen files as a streamed ZIP (stored, not compressed) with the paths of the Vita.
import { makeZip } from '../vendor/client-zip/index.js';
import { blobStream } from './blobstream.js';

export const ROOT = 'data/outrun2-vita/game/';

export async function pack({ files, sink, signal, onProgress }) {
  const total = files.reduce((n, f) => n + f.blob.size, 0);
  let done = 0;
  const date = new Date();
  async function* entries() {
    for (const f of files) {
      signal?.throwIfAborted();
      onProgress?.({ done, total, file: f.path });
      let got = 0;
      const input = blobStream(f.blob, { signal, onBytes: (n) => { got += n; done += n; onProgress?.({ done, total, file: f.path }); } });
      yield { name: ROOT + f.path, input, size: f.blob.size, lastModified: date };
      if (got !== f.blob.size) throw new Error(`${f.path}: ${got} bytes read of ${f.blob.size}`);
    }
  }
  // client-zip adds up the size of its index after handing over each piece of it, and the download
  // helper takes the memory of what it is given away: small pieces go as copies, or the index
  // comes out too short and strict programs refuse the ZIP.
  const copies = new TransformStream({ transform(c, out) { out.enqueue(c.length < 65536 ? c.slice() : c); } });
  await makeZip(entries()).pipeThrough(copies).pipeTo(sink, { signal });
  return { files: files.length, bytes: total };
}
