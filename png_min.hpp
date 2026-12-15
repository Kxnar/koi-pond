// Minimal zero-dependency streaming RGB24 PNG writer (fixed-Huffman RLE deflate).
// Renders pond rows directly without allocating a full 1920x1080 pixel buffer.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace pngmin {

inline uint32_t crc32_update(uint32_t crc, const uint8_t *buf, size_t len) {
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ (0xedb88320u & -(crc & 1u));
    }
    return ~crc;
}

inline void put_be32(uint8_t *p, uint32_t v) {
    p[0] = uint8_t(v >> 24);
    p[1] = uint8_t(v >> 16);
    p[2] = uint8_t(v >> 8);
    p[3] = uint8_t(v);
}

struct DeflateStream {
    std::vector<uint8_t> out;
    uint32_t bits = 0;
    int nbits = 0;
    uint32_t adler_a = 1, adler_b = 0;

    void begin() {
        out.clear();
        out.push_back(0x78); // CMF: deflate, 32K window
        out.push_back(0x01); // FLG: check bits valid (0x7801 % 31 == 0)
        bits = 0;
        nbits = 0;
        adler_a = 1;
        adler_b = 0;
        put_bits(1, 1); // BFINAL = 1
        put_bits(1, 2); // BTYPE = 01 (fixed Huffman)
    }

    inline void put_bits(uint32_t v, int n) {
        bits |= v << nbits;
        nbits += n;
        while (nbits >= 8) {
            out.push_back(uint8_t(bits & 0xffu));
            bits >>= 8;
            nbits -= 8;
        }
    }

    inline void put_huff(uint32_t code, int n) {
        uint32_t rev = 0;
        for (int i = 0; i < n; i++)
            rev = (rev << 1) | ((code >> i) & 1u);
        put_bits(rev, n);
    }

    inline void put_lit(uint8_t sym) {
        if (sym <= 143)
            put_huff(48u + sym, 8);
        else
            put_huff(400u + (sym - 144u), 9);
    }

    inline void put_rle_dist1(int len) {
        // RFC 1951 length code table (codes 257..285)
        static constexpr uint16_t kBase[29] = {
            3,  4,  5,  6,  7,  8,  9,  10, 11, 13, 15, 17, 19,  23, 27,
            31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr uint8_t kExtra[29] = {
            0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
            2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        while (len > 0) {
            if (len < 3) {
                for (int i = 0; i < len; i++)
                    put_lit(0); // unreachable when called with len >= 3
                return;
            }
            int chunk = std::min(len, 258);
            int idx = 28;
            if (chunk < 258) {
                idx = 0;
                while (idx < 27 && kBase[idx + 1] <= chunk)
                    idx++;
            }
            int code = 257 + idx;
            if (code <= 279)
                put_huff(uint32_t(code - 256), 7);
            else
                put_huff(uint32_t(192 + (code - 280)), 8);
            if (kExtra[idx])
                put_bits(uint32_t(chunk - kBase[idx]), kExtra[idx]);
            put_bits(0, 5); // distance code 0 -> distance 1
            len -= chunk;
        }
    }

    void write_filtered_row(const uint8_t *row, size_t len) {
        // Update Adler-32
        uint32_t a = adler_a, b = adler_b;
        for (size_t i = 0; i < len; i++) {
            a += row[i];
            if (a >= 65521u)
                a -= 65521u;
            b += a;
            if (b >= 65521u)
                b -= 65521u;
        }
        adler_a = a;
        adler_b = b;

        // Encode with distance-1 RLE matches (optimal for PNG Sub-filtered rows)
        size_t i = 0;
        while (i < len) {
            uint8_t c = row[i];
            size_t run = 1;
            while (i + run < len && row[i + run] == c)
                run++;
            put_lit(c);
            size_t rem = run - 1;
            while (rem >= 3) {
                int take = int(std::min<size_t>(rem, 258));
                put_rle_dist1(take);
                rem -= size_t(take);
            }
            while (rem--)
                put_lit(c);
            i += run;
        }
    }

    void finish() {
        put_huff(0, 7); // End-of-block symbol 256
        if (nbits > 0) {
            out.push_back(uint8_t(bits & 0xffu));
            bits = 0;
            nbits = 0;
        }
        uint8_t tr[4];
        put_be32(tr, (adler_b << 16) | adler_a);
        out.insert(out.end(), tr, tr + 4);
    }
};

inline bool write_all(int fd, const void *data, size_t len) {
    const uint8_t *p = static_cast<const uint8_t *>(data);
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        p += n;
        len -= size_t(n);
    }
    return true;
}

inline bool write_chunk(int fd, const char type[4], const uint8_t *data, size_t len) {
    uint8_t hdr[8];
    put_be32(hdr, uint32_t(len));
    std::memcpy(hdr + 4, type, 4);
    uint32_t crc = crc32_update(0, hdr + 4, 4);
    if (len)
        crc = crc32_update(crc, data, len);
    uint8_t crc_be[4];
    put_be32(crc_be, crc);
    return write_all(fd, hdr, 8) && (len == 0 || write_all(fd, data, len)) &&
           write_all(fd, crc_be, 4);
}

inline bool write_png_from_idat(const std::string &path, int w, int h,
                                const std::vector<uint8_t> &idat) {
    std::string tmp = path + ".tmp." + std::to_string(getpid());
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    static constexpr uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    uint8_t ihdr[13]{};
    put_be32(ihdr, uint32_t(w));
    put_be32(ihdr + 4, uint32_t(h));
    ihdr[8] = 8; // bit depth
    ihdr[9] = 2; // RGB24
    bool ok = write_all(fd, kSig, 8) && write_chunk(fd, "IHDR", ihdr, 13) &&
              write_chunk(fd, "IDAT", idat.data(), idat.size()) &&
              write_chunk(fd, "IEND", nullptr, 0);
    close(fd);
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

// Write a solid-colour RGB24 PNG atomically (e.g. 16x9 water background).
inline bool write_solid_png_atomic(const std::string &path, int w, int h, uint32_t rgb) {
    DeflateStream ds;
    ds.begin();
    std::vector<uint8_t> row(size_t(w) * 3 + 1, 0);
    row[0] = 1; // Sub filter (left delta)
    row[1] = uint8_t((rgb >> 16) & 255);
    row[2] = uint8_t((rgb >> 8) & 255);
    row[3] = uint8_t(rgb & 255);
    // Remaining bytes in Sub filter for solid RGB are all 0!
    for (int y = 0; y < h; y++)
        ds.write_filtered_row(row.data(), row.size());
    ds.finish();
    return write_png_from_idat(path, w, h, ds.out);
}

// Stream a composed Pond grid directly into an RGB24 PNG without an 8.3 MB framebuffer.
template <class PondT>
inline bool write_pond_png_atomic(const std::string &path, PondT &pond, double t,
                                  const uint32_t *colors) {
    pond.compose(t, colors, true);
    pond.prepareGlyphs();
    const int w = pond.w, h = pond.h, cw = pond.cw, ch = pond.ch, cols = pond.cols, rows = pond.rows;
    const uint32_t water_rgb = pond.pal[0];
    const uint8_t wr = uint8_t((water_rgb >> 16) & 255);
    const uint8_t wg = uint8_t((water_rgb >> 8) & 255);
    const uint8_t wb = uint8_t(water_rgb & 255);

    DeflateStream ds;
    ds.out.reserve(65536);
    ds.begin();
    std::vector<uint8_t> raw(size_t(w) * 3);
    std::vector<uint8_t> filt(size_t(w) * 3 + 1);
    filt[0] = 1; // PNG Sub filter (bpp = 3)

    for (int gy = 0; gy < rows; gy++) {
        int py0 = gy * ch;
        int max_j = std::min(ch, h - py0);
        const auto *grow = &pond.grid[size_t(gy) * size_t(cols)];
        for (int j = 0; j < max_j; j++) {
            for (int gx = 0; gx < cols; gx++) {
                int px = gx * cw;
                int end = std::min(cw, w - px);
                auto cell = grow[gx];
                uint8_t *dst = raw.data() + size_t(px) * 3;
                if (!cell.ch) {
                    for (int i = 0; i < end; i++) {
                        dst[0] = wr;
                        dst[1] = wg;
                        dst[2] = wb;
                        dst += 3;
                    }
                } else {
                    const uint8_t *mrow = pond.glyphRow(cell.ch, j);
                    uint32_t fg = cell.rgb;
                    uint32_t fr = (fg >> 16) & 255u;
                    uint32_t fg_c = (fg >> 8) & 255u;
                    uint32_t fb = fg & 255u;
                    for (int i = 0; i < end; i++) {
                        uint32_t a = mrow[i];
                        uint32_t t256 = a + (a >> 7);
                        uint32_t inv = 256u - t256;
                        dst[0] = uint8_t((wr * inv + fr * t256) >> 8);
                        dst[1] = uint8_t((wg * inv + fg_c * t256) >> 8);
                        dst[2] = uint8_t((wb * inv + fb * t256) >> 8);
                        dst += 3;
                    }
                }
            }
            // Sub filter: filt[1+k] = raw[k] - (k >= 3 ? raw[k-3] : 0)
            const size_t stride = size_t(w) * 3;
            filt[1] = raw[0];
            filt[2] = raw[1];
            filt[3] = raw[2];
            for (size_t k = 3; k < stride; k++)
                filt[1 + k] = uint8_t(raw[k] - raw[k - 3]);
            ds.write_filtered_row(filt.data(), stride + 1);
        }
    }
    ds.finish();
    return write_png_from_idat(path, w, h, ds.out);
}

} // namespace pngmin
