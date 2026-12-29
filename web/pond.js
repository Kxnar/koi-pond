const canvas = document.querySelector('canvas');
const ctx = canvas.getContext('2d', { alpha: false });
const status = document.querySelector('#status');
const toggle = document.querySelector('#toggle');
const options = document.querySelector('#options');
const panel = document.querySelector('#panel');
const reduce = matchMedia('(prefers-reduced-motion: reduce)');

async function start() {
  // libc links file descriptor operations for error reporting. No filesystem.
  const badDescriptor = () => 8;
  const { instance } = await WebAssembly.instantiateStreaming(fetch('pond.wasm'), {
    wasi_snapshot_preview1: { fd_close: badDescriptor, fd_seek: badDescriptor, fd_write: badDescriptor }
  });
  const pond = instance.exports;
  pond._initialize();

  const aim = document.querySelector('#aim');
  let fade, image, time = 0, last, request, carry = 0;
  let playing = !reduce.matches;
  let x = 0.5, y = 0.5;

  function draw() {
    pond.frame(time);
    const address = pond.paint();
    // Growing Wasm memory detaches the previous ImageData view.
    if (!image || image.data.buffer !== pond.memory.buffer || image.data.byteOffset !== address) {
      // The last row and column may extend past the edge. putImageData
      // clips them to the viewport, just like the desktop renderer.
      const width = Math.ceil(canvas.width / 7) * 7;
      const height = Math.ceil(canvas.height / 12) * 12;
      const bytes = new Uint8ClampedArray(pond.memory.buffer, address, width * height * 4);
      image = new ImageData(bytes, width, height);
    }
    const rects = new Int32Array(pond.memory.buffer, pond.damage(), pond.damageCount() * 4);
    for (let i = 0; i < rects.length; i += 4)
      ctx.putImageData(image, 0, 0, rects[i], rects[i + 1], rects[i + 2], rects[i + 3]);
  }

  function configure() {
    pond.configure(...Array.from(panel.querySelectorAll('select'), s => s.selectedIndex),
                   panel.querySelector('input').checked);
    draw();
  }

  function resize() {
    // Keep the baked 7×12 glyphs and the pond's aspect ratio on either axis.
    const w = canvas.clientWidth, h = canvas.clientHeight;
    if (!w || !h) return;
    const scale = Math.min(2, 1920 / Math.max(w, h), 1080 / Math.min(w, h));
    const width = Math.max(1, Math.round(w * scale));
    const height = Math.max(1, Math.round(h * scale));
    if (image && width === canvas.width && height === canvas.height) return;
    canvas.width = width;
    canvas.height = height;
    image = null;
    pond.resize(width, height);
    configure();
  }

  function tick(now) {
    request = requestAnimationFrame(tick);
    // Carry fractional frames across refreshes on displays such as 75 Hz.
    const interval = 1000 / 30;
    carry += Math.min(now - (last ?? now), 100);
    last = now;
    if (carry < interval - 0.01) return;
    const steps = Math.floor((carry + 0.01) / interval);
    carry -= steps * interval;
    time += steps / 30;
    draw();
  }

  function sync() {
    aim.hidden = true;
    cancelAnimationFrame(request);
    last = undefined;
    carry = 0;
    if (playing && !document.hidden) request = requestAnimationFrame(tick);
    const action = playing ? 'Pause' : 'Play';
    toggle.setAttribute('aria-label', action);
    toggle.title = action + ' (Space)';
  }

  function point(u, v, press) {
    if (!playing) return;
    x = Math.max(0, Math.min(1, u));
    y = Math.max(0, Math.min(1, v));
    pond.pointer(x * canvas.width, y * canvas.height, time, press);
    if (press) draw();
  }

  function interact(event) {
    if (!event.isPrimary) return;
    aim.hidden = true;
    point(event.clientX / canvas.clientWidth, event.clientY / canvas.clientHeight,
          event.type === 'pointerdown');
  }

  function showOptions(open) {
    panel.hidden = !open;
    options.setAttribute('aria-expanded', String(open));
  }

  // The browser can discard the backing store even while paused.
  canvas.addEventListener('contextrestored', () => {
    if (image) ctx.putImageData(image, 0, 0);
  });
  canvas.addEventListener('pointermove', interact);
  canvas.addEventListener('pointerdown', interact);
  toggle.onclick = () => { playing = !playing; sync(); };
  options.onclick = () => showOptions(panel.hidden);
  panel.onchange = configure;
  document.addEventListener('pointerdown', event => {
    if (!event.target.closest('footer')) showOptions(false);
  });
  document.addEventListener('keydown', event => {
    if (event.key === 'Escape' && !panel.hidden) {
      showOptions(false);
      options.focus();
      return;
    }
    if (event.altKey || event.ctrlKey || event.metaKey || event.target.closest('#panel')) return;
    if (event.target.closest('footer') && !event.key.startsWith('Arrow')) return;
    switch (event.key) {
      case ' ': if (!event.repeat) toggle.click(); break;
      case 'Enter': point(x, y, true); break;
      case 'ArrowLeft': point(x - 42 / canvas.width, y, false); break;
      case 'ArrowRight': point(x + 42 / canvas.width, y, false); break;
      case 'ArrowUp': point(x, y - 42 / canvas.height, false); break;
      case 'ArrowDown': point(x, y + 42 / canvas.height, false); break;
      default: return;
    }
    event.preventDefault();
    if (playing && event.key.startsWith('Arrow')) {
      canvas.focus({ preventScroll: true });
      aim.style.left = x * 100 + '%';
      aim.style.top = y * 100 + '%';
      aim.hidden = false;
      clearTimeout(fade);
      fade = setTimeout(() => { aim.hidden = true; }, 3000);
    }
  });

  reduce.addEventListener('change', () => { playing = !reduce.matches; sync(); });
  document.addEventListener('visibilitychange', sync);
  window.addEventListener('resize', resize);
  resize();
  sync();
  status.hidden = true;
}

start().catch(error => {
  status.textContent = 'Could not load the pond. Check WebAssembly support and reload.';
  console.error(error);
});
