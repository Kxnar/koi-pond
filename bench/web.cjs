// node bench/web.cjs BASELINE CANDIDATE > results.json
// Exercise each ref's complete, unmodified page in headless Chromium.
const assert = require('node:assert/strict');
const { execFileSync } = require('node:child_process');
const { createHash } = require('node:crypto');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { chromium } = require('playwright');

const root = 'https://pond.test/koi-pond/';
const files = ['index.html', 'pond.js', 'pond.css', 'pond.wasm'];
const rounds = 18, frames = 30, warmup = 90;
const sha256 = data => createHash('sha256').update(data).digest('hex');
const git = (...args) => execFileSync('git', args, { maxBuffer: 64 * 1024 * 1024 });

function build(ref, dir) {
  const commit = git('rev-parse', '--verify', '--end-of-options', ref + '^{commit}').toString().trim();
  fs.mkdirSync(dir);
  execFileSync('tar', ['-xf', '-', '-C', dir], { input: git('archive', commit) });
  execFileSync('web/build', [], { cwd: dir, stdio: ['ignore', 2, 2] });
  const site = path.join(dir, 'build/site');
  const hashes = Object.fromEntries(files.map(file => [file, sha256(fs.readFileSync(path.join(site, file)))]));
  return { site, commit, hashes };
}

async function open(browser, site, viewport, weather) {
  const page = await browser.newPage({ viewport, reducedMotion: 'no-preference' });
  await page.route('**/*', route => {
    const url = route.request().url();
    const file = url.slice(root.length) || 'index.html';
    assert(url.startsWith(root) && files.includes(file), url);
    return route.fulfill({ path: path.join(site, file) });
  });
  // Control only the animation timestamps. Leave performance.now() on the real clock.
  await page.addInitScript(() => {
    let tick, n = 0;
    window.requestAnimationFrame = callback => { tick = callback; return 1; };
    window.cancelAnimationFrame = () => { tick = undefined; };
    window.step = () => {
      const callback = tick;
      tick = undefined;
      callback(n++ * 1000 / 30);
    };
  });
  await page.goto(root);
  await page.locator('#status').waitFor({ state: 'hidden', timeout: 5000 });
  await page.evaluate(({ weather, warmup }) => {
    const select = document.querySelector('#weather');
    select.selectedIndex = weather;
    select.dispatchEvent(new Event('change', { bubbles: true }));
    // First callback sets the time origin. Then let Wasm and the JS JIT warm up.
    for (let i = 0; i <= warmup; ++i) window.step();
  }, { weather, warmup });
  return page;
}

// Keep pixel readbacks and instrumentation on separate pages from the timings.
async function check(page) {
  const result = await page.evaluate(async n => {
    const canvas = document.querySelector('canvas');
    const { width, height } = canvas;
    const ctx = canvas.getContext('2d');
    let calls = 0, area = 0;
    const put = ctx.putImageData.bind(ctx);
    ctx.putImageData = (...args) => {
      const [image, dx, dy, x = 0, y = 0, w = image.width, h = image.height] = args;
      if (dx || dy || x < 0 || y < 0 || w <= 0 || h <= 0) throw Error('unexpected copy bounds');
      ++calls;
      area += Math.max(0, Math.min(width - x, w)) * Math.max(0, Math.min(height - y, h));
      put(...args);
    };
    const hashes = [];
    for (let i = 0; i < n; ++i) {
      const before = calls;
      window.step();
      if (before === calls) throw Error('missing frame ' + i);
      const pixels = ctx.getImageData(0, 0, width, height).data;
      const digest = await crypto.subtle.digest('SHA-256', pixels);
      hashes.push(Array.from(new Uint8Array(digest), b => b.toString(16).padStart(2, '0')).join(''));
    }
    return { width, height, hashes, callsPerFrame: calls / n, areaShare: area / (width * height * n) };
  }, rounds * frames);
  await page.close();
  return result;
}

function median(values) {
  const sorted = [...values].sort((a, b) => a - b);
  return (sorted[(sorted.length - 1) >> 1] + sorted[sorted.length >> 1]) / 2;
}

async function compare(browser, builds, viewport, weather) {
  const checked = [];
  for (const { site } of builds) checked.push(await check(await open(browser, site, viewport, weather)));
  const { width, height, hashes } = checked[0];
  assert.equal(width, checked[1].width);
  assert.equal(height, checked[1].height);
  assert.equal(hashes.length, rounds * frames);
  assert.equal(new Set(hashes).size, hashes.length, 'animation froze');
  hashes.forEach((hash, i) => assert.equal(checked[1].hashes[i], hash, 'pixel difference at frame ' + i));

  // Share the native benchmark lock, releasing it between scenes. The flock
  // child and this process share the same open file description on Linux.
  const cache = process.env.KOI_BENCH_CACHE || path.join(os.userInfo().homedir, '.cache/koi-pond-bench');
  fs.mkdirSync(cache, { recursive: true });
  const lock = fs.openSync(path.join(cache, 'lock'), 'a');
  const ms = [[], []];
  try {
    execFileSync('flock', ['3'], { stdio: ['ignore', 'ignore', 'inherit', lock] });
    const pages = [];
    for (const { site } of builds) pages.push(await open(browser, site, viewport, weather));
    for (let r = 0; r < rounds; ++r) {
      for (const i of r % 2 ? [1, 0] : [0, 1]) {
        ms[i].push(await pages[i].evaluate(n => {
          const start = performance.now();
          for (let j = 0; j < n; ++j) window.step();
          return (performance.now() - start) / n;
        }, frames));
      }
    }
    for (const page of pages) await page.close();
  } finally {
    fs.closeSync(lock);
  }
  const change = ms[0].map((v, i) => ms[1][i] / v - 1);
  return {
    viewport, width, height, weather: ['clear', 'rain', 'snow', 'breeze'][weather],
    matchedFrames: hashes.length, sha256OfFrameHashes: sha256(hashes.join('')),
    copies: checked.map(({ callsPerFrame, areaShare }) => ({ callsPerFrame, areaShare })),
    msPerFrame: ms, medians: ms.map(median), pairedChange: median(change),
    range: [Math.min(...change), Math.max(...change)], fasterPairs: change.filter(v => v < 0).length
  };
}

async function main() {
  const refs = process.argv.slice(2);
  assert.equal(refs.length, 2, 'usage: node bench/web.cjs BASELINE CANDIDATE');
  const cache = process.env.XDG_CACHE_HOME || path.join(os.homedir(), '.cache');
  fs.mkdirSync(cache, { recursive: true });
  const dir = fs.mkdtempSync(path.join(cache, 'koi-web-bench-'));
  let browser;
  try {
    const builds = refs.map((ref, i) => build(ref, path.join(dir, String(i))));
    browser = await chromium.launch({ executablePath: process.env.CHROME });
    const report = {
      date: new Date().toISOString(), harness: sha256(fs.readFileSync(__filename)),
      builds: builds.map(({ commit, hashes }) => ({ commit, hashes })),
      chromium: browser.version(), playwright: require('playwright/package.json').version,
      node: process.version, platform: os.platform(), kernel: os.release(), cpu: os.cpus()[0].model,
      rounds, frames, warmup, loadBefore: os.loadavg(), results: []
    };
    for (const [width, height] of [[1920, 1080], [390, 844]]) {
      for (let weather = 0; weather < 4; ++weather) {
        const row = await compare(browser, builds, { width, height }, weather);
        console.error(row.width, row.height, row.weather, row.medians, row.pairedChange);
        report.results.push(row);
      }
    }
    report.loadAfter = os.loadavg();
    console.log(JSON.stringify(report, null, 2));
  } finally {
    if (browser) await browser.close();
    fs.rmSync(dir, { recursive: true, force: true });
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
