# Browser build

Run `web/build` from the repository root. Serve `build/site/` over HTTP with
`.wasm` served as `application/wasm`. All four files are local to the page.

On x86-64 Linux the script needs Python 3.11+, curl, tar and sha256sum. It
downloads and verifies WASI SDK 25 once. To use an existing SDK or another
host, set `WASI_SDK_PATH` to its extracted directory.

The page uses `Pond::compose`, `Interactions` and the bundled 7×12 glyphs.
It scales the canvas to fit the window. Original comes from `pond.toml`.
Lagoon and Bright are the alternate and same-water palettes in
`tests/golden.cpp`. Day keeps those colours unchanged. Dawn, Dusk and
Night are optional browser tints. Weather runs entirely in the simulation.

## Checks

Run `web/check` with a native Linux C++17 compiler and Node.js. It builds the
site, replays the same seeded input and clock through the shipped Wasm and
native CPU renderer, and compares every character and RGB value. It also
checks full pixel buffers against the native 7×12 atlas at selected frames.

For keyboard, touch, visibility, reduced motion and resize checks, run these
after building. Chromium runs headlessly with requests intercepted locally.

```sh
npm install --prefix build --no-save --ignore-scripts playwright@1.58.2
build/node_modules/.bin/playwright install --only-shell chromium
NODE_PATH="$PWD/build/node_modules" node web/browser.cjs
```

## Updating the canvas

The C++ renderer builds a bit mask of nonblank rows for each 7×12 glyph.
When a cell changes, it paints the new rows and clears any rows occupied only
by the old glyph. That erases a moving tail even if a smaller glyph replaces it.

While painting a row of cells, it groups changes separated by up to five
unchanged cells. This trades a few extra pixels for fewer Canvas calls.
It trims blank scanlines above and below each group using the combined row
mask, then passes the rectangles to JavaScript in WebAssembly memory.
A resize or change of water colour repaints the entire bitmap. If the browser
restores a lost canvas, the complete bitmap is available even when paused.

`web/check` also replays every rectangle onto a persistent image and compares
it with the full bitmap after every frame, including the padded edges.
See the [browser benchmark](../bench/README.md#browser-renderer) for the
cost of drawing each scene and submitting it to Canvas.
