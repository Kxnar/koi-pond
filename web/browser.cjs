// Serve only the four deployment files, under the same subpath as Pages.
const { chromium } = require('playwright');
const assert = require('node:assert/strict');
const root = 'https://pond.test/koi-pond/';
const sizes = [[1440, 900], [1920, 1080], [768, 1024], [390, 844], [360, 640]];

async function check(browser, width, height) {
  const page = await browser.newPage({ viewport: { width, height }, hasTouch: true, reducedMotion: 'reduce' });
  const errors = [];
  page.on('pageerror', error => errors.push(error.message));
  await page.route('**/*', route => {
    const url = route.request().url();
    if (!['', 'pond.js', 'pond.css', 'pond.wasm'].some(file => url === root + file)) {
      errors.push(url);
      return route.abort();
    }
    return route.fulfill({ path: 'build/site/' + (url.slice(root.length) || 'index.html') });
  });

  // Freeze the animation clock between inputs to distinguish the resulting
  // splash from unrelated movement in the rest of the scene.
  await page.clock.install({ time: new Date(2025, 0, 1) });
  await page.clock.pauseAt(new Date(2025, 0, 1, 0, 0, 1));
  await page.goto(root);
  await page.locator('#status').waitFor({ state: 'hidden', timeout: 5000 });
  const canvas = page.locator('canvas');
  const pixels = () => canvas.evaluate(c => {
    const data = c.getContext('2d').getImageData(0, 0, c.width, c.height).data;
    return new Uint32Array(data.buffer).reduce((hash, p) => Math.imul(hash ^ p, 16777619), 2166136261);
  });
  const first = await pixels();
  await page.clock.runFor(200);
  assert.equal(await pixels(), first);
  assert.equal(await page.locator('#toggle').getAttribute('aria-label'), 'Play');
  // A restored canvas starts blank. Repaint it without advancing the pond.
  await canvas.evaluate(c => c.getContext('2d').clearRect(0, 0, c.width, c.height));
  assert.notEqual(await pixels(), first);
  await canvas.evaluate(c => c.dispatchEvent(new Event('contextrestored')));
  assert.equal(await pixels(), first);
  assert.deepEqual(await canvas.boundingBox(), { x: 0, y: 0, width, height });
  for (const selector of ['footer', '#panel']) {
    if (selector === '#panel') await page.locator('#options').tap();
    const box = await page.locator(selector).boundingBox();
    assert(box.x >= 0 && box.y >= 0 && box.x + box.width <= width && box.y + box.height <= height);
  }
  for (const [id, label] of [['palette', 'Lagoon'], ['weather', 'Snow'], ['light', 'Dusk']]) {
    const before = await pixels();
    await page.locator('#' + id).selectOption({ label });
    assert.notEqual(await pixels(), before);
  }
  await page.locator('#chase').check();
  await page.keyboard.press('Escape');
  assert(await page.locator('#panel').isHidden());
  await canvas.focus();
  await page.keyboard.press('Space');
  for (const interact of [
    () => page.touchscreen.tap(width / 2, height / 2),
    () => page.mouse.click(width / 3, height / 3),
    async () => {
      await page.keyboard.press('ArrowRight');
      assert(await page.locator('#aim').isVisible());
      await page.keyboard.press('Enter');
    }
  ]) {
    const before = await pixels();
    await interact();
    const impact = await pixels();
    assert.notEqual(impact, before);
    await page.clock.runFor(150);
    assert.notEqual(await pixels(), impact);
  }

  const visible = value => page.evaluate(value => {
    Object.defineProperty(document, 'hidden', { configurable: true, value: !value });
    document.dispatchEvent(new Event('visibilitychange'));
  }, value);
  await visible(false);
  const frozen = await pixels();
  await page.clock.runFor(500);
  assert.equal(await pixels(), frozen);
  await visible(true);
  await page.clock.runFor(200);
  assert.notEqual(await pixels(), frozen);
  await page.keyboard.press('Space');
  const paused = await pixels();
  const [w, h] = await canvas.evaluate(c => [c.width, c.height]);
  await page.setViewportSize({ width: height, height: width });
  // Chromium delivers resize independently of the simulated clock. Rotation
  // preserves the scale, so wait for both backing dimensions to swap.
  await page.locator(`canvas[width="${h}"][height="${w}"]`).waitFor({ state: 'attached', timeout: 5000 });
  const rotated = await pixels();
  assert.notEqual(rotated, paused);
  await page.clock.runFor(500);
  assert.equal(await pixels(), rotated);
  assert.equal(await page.locator('#toggle').getAttribute('aria-label'), 'Play');
  assert.deepEqual(errors, []);
  await page.close();
  console.log(`Passed ${width}×${height}`);
}

(async () => {
  const browser = await chromium.launch({ executablePath: process.env.CHROME });
  try {
    for (const size of sizes) await check(browser, ...size);
  } finally {
    await browser.close();
  }
})();
