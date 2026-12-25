# Golden PNG References

These committed PNG images provide cross-compiler and cross-libm regression
checks for the CPU renderer. All scenes use the baked 7x12 glyph atlas
(`1920x1080`, `960x540`, and `540x960` with `fixed = {7, 12}`) so glyph
rasterisation does not depend on the host's Cairo or FreeType version.

`tests/golden.cpp` compares live output against these files with a small
tolerance for 1-ULP `libm` trig differences across GCC/glibc releases, while
comparing bit-for-bit against the frozen scalar reference in `tests/reference/`
on the same host.

## Regenerating

Only regenerate if an intentional visual change has been accepted:

```sh
make build/test-golden
./build/test-golden --update-golden
```

Optionally recompress the generated PNGs with `zlib` level 9 (keeping exact
RGB24 pixels) to keep the directory under 500 KB:

```sh
python3 -c '
import glob, struct, zlib
for path in sorted(glob.glob("tests/golden/*.png")):
    data = open(path, "rb").read()
    pos, idat, ihdr = 8, bytearray(), b""
    while pos + 12 <= len(data):
        clen = struct.unpack(">I", data[pos:pos+4])[0]
        ctype = data[pos+4:pos+8]
        cdata = data[pos+8:pos+8+clen]
        if ctype == b"IHDR": ihdr = cdata
        elif ctype == b"IDAT": idat += cdata
        pos += 12 + clen
    w, h = struct.unpack(">II", ihdr[:8])
    raw = zlib.decompress(bytes(idat))
    stride = w * 3
    none_rows = bytearray()
    for y in range(h):
        off = y * (stride + 1)
        row = bytearray(raw[off+1:off+1+stride])
        if raw[off] == 1:
            for i in range(3, stride):
                row[i] = (row[i] + row[i-3]) & 0xff
        none_rows.append(0)
        none_rows.extend(row)
    comp = zlib.compress(bytes(none_rows), 9)
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", comp) + chunk(b"IEND", b""))
'
```
