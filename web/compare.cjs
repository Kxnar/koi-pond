// Compare the actual deployment binary, including its incremental canvas blit.
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const { readFileSync } = require('node:fs');
const wasm = new WebAssembly.Module(readFileSync('build/site/pond.wasm'));
const badDescriptor = () => 8;
const pond = new WebAssembly.Instance(wasm, {
  wasi_snapshot_preview1: { fd_close: badDescriptor, fd_seek: badDescriptor, fd_write: badDescriptor }
}).exports;
pond._initialize();

let frames = 0, cells = 0, chars = 0, colours = 0, bitmaps = 0;
for (const [w, h] of [[1920, 1080], [1728, 1080], [1080, 1440], [780, 1688], [720, 1280]]) {
  // The pond hashes fixed coordinates. Seed the input stream, including
  // idle stretches long enough for the fish to rejoin their routes.
  let seed = 0x4b4f49;
  const random = n => ((seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) % n);
  const trace = Array.from({ length: 180 }, (_, i) => {
    const move = i >= 8 && i < 72 && i % 3 === 0;
    return [i / 30, Math.floor(i / 60), Math.floor(i / 45), +(i >= 120),
            move ? random(w) : -1, move ? random(h) : -1, +(move && i % 12 === 0),
            +(i % 45 === 30)];
  });
  const native = spawnSync('build/native-pond', {
    input: [[w, h], ...trace].map(row => row.join(' ')).join('\n'),
    maxBuffer: 64 * 1024 * 1024
  });
  if (native.error) throw native.error;
  assert.equal(native.status, 0, native.stderr.toString());
  const reference = new Uint32Array(native.stdout.buffer, native.stdout.byteOffset, native.stdout.length / 4);
  const cols = Math.ceil(w / 7), size = cols * Math.ceil(h / 12);
  const stride = cols * 7, height = Math.ceil(h / 12) * 12;
  const screen = Buffer.alloc(stride * height * 4);
  let offset = 0;
  pond.resize(w, h);
  for (const [t, palette, weather, chase, x, y, press, bitmap] of trace) {
    pond.configure(palette, weather, 0, chase);
    if (x >= 0) pond.pointer(x, y, t, press);
    const address = pond.frame(t);
    const pixels = pond.paint();
    const grid = new Uint32Array(pond.memory.buffer, address, size);
    for (let i = 0; i < size; ++i) {
      const diff = reference[offset++] ^ grid[i];
      if (diff >>> 24) ++chars;
      if (diff & 0xffffff) ++colours;
    }
    cells += size;
    ++frames;
    // Replay only the submitted rectangles into a persistent canvas. Include
    // the padding beyond the visible edges to catch partial last cells.
    const frame = Buffer.from(pond.memory.buffer, pixels, screen.length);
    const rects = new Int32Array(pond.memory.buffer, pond.damage(), pond.damageCount() * 4);
    for (let i = 0; i < rects.length; i += 4) {
      const x = rects[i], y = rects[i + 1], width = rects[i + 2], rows = rects[i + 3];
      assert(x >= 0 && y >= 0 && width > 0 && rows > 0 && x + width <= stride && y + rows <= height);
      for (let row = y; row < y + rows; ++row) {
        const start = 4 * (row * stride + x);
        frame.copy(screen, start, start, start + 4 * width);
      }
    }
    assert(screen.equals(frame), `stale pixels at ${w}×${h} t=${t}`);
    if (!bitmap) continue;
    const rgba = new Uint32Array(pond.memory.buffer, pixels, cols * 7 * h);
    for (let row = 0; row < h; ++row) {
      for (let col = 0; col < w; ++col) {
        const rgb = reference[offset++];
        const expected = (0xff000000 | ((rgb & 255) << 16) | (rgb & 0xff00) | (rgb >>> 16)) >>> 0;
        const actual = rgba[row * cols * 7 + col];
        if (actual !== expected)
          assert.fail(`${w}×${h} t=${t}, pixel (${col},${row}): ${actual} vs native ${expected}`);
      }
    }
    ++bitmaps;
  }
  assert.equal(offset, reference.length);
  pond.paint();
  assert.equal(pond.damageCount(), 0, 'unchanged frame should make no Canvas calls');
}
console.log({ frames, cells, characterDifferences: chars, colourDifferences: colours, bitmaps });
assert.equal(chars + colours, 0);
