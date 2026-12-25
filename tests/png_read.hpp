// Minimal self-contained RGB24 PNG reader/writer for tests (RFC 1951 inflate + png_min).
#pragma once

#include "png_min.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace pngtest {

inline bool write_xrgb_png(const std::string &path, int w, int h, const uint32_t *pixels) {
    if (w <= 0 || h <= 0)
        return false;
    pngmin::DeflateStream ds;
    ds.out.reserve(65536);
    ds.begin();
    const size_t stride = size_t(w) * 3;
    std::vector<uint8_t> raw(stride);
    std::vector<uint8_t> filt(stride + 1);
    filt[0] = 1; // Sub filter
    for (int y = 0; y < h; y++) {
        const uint32_t *row = pixels + size_t(y) * size_t(w);
        for (int x = 0; x < w; x++) {
            uint32_t p = row[x];
            raw[size_t(x) * 3 + 0] = uint8_t((p >> 16) & 255u);
            raw[size_t(x) * 3 + 1] = uint8_t((p >> 8) & 255u);
            raw[size_t(x) * 3 + 2] = uint8_t(p & 255u);
        }
        filt[1] = raw[0];
        filt[2] = raw[1];
        filt[3] = raw[2];
        for (size_t k = 3; k < stride; k++)
            filt[1 + k] = uint8_t(raw[k] - raw[k - 3]);
        ds.write_filtered_row(filt.data(), stride + 1);
    }
    ds.finish();
    return pngmin::write_png_from_idat(path, w, h, ds.out);
}

struct BitReader {
    const uint8_t *data = nullptr;
    size_t len = 0;
    size_t pos = 0;
    uint32_t bits = 0;
    int nbits = 0;

    bool ensure(int n) {
        while (nbits < n) {
            if (pos >= len)
                return false;
            bits |= uint32_t(data[pos++]) << nbits;
            nbits += 8;
        }
        return true;
    }

    bool read(int n, uint32_t &out) {
        if (n == 0) {
            out = 0;
            return true;
        }
        if (!ensure(n))
            return false;
        out = bits & ((1u << n) - 1u);
        bits >>= n;
        nbits -= n;
        return true;
    }

    void align_byte() {
        int drop = nbits & 7;
        bits >>= drop;
        nbits -= drop;
    }

    bool read_bytes(uint8_t *dst, size_t n) {
        align_byte();
        for (size_t i = 0; i < n; i++) {
            uint32_t b = 0;
            if (!read(8, b))
                return false;
            dst[i] = uint8_t(b);
        }
        return true;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::array<int, kMaxBits + 1> first_code{};
    std::array<int, kMaxBits + 1> first_sym{};
    std::vector<uint16_t> symbols;

    bool build(const uint8_t *lens, int num_syms) {
        count.fill(0);
        for (int i = 0; i < num_syms; i++) {
            if (lens[i] > kMaxBits)
                return false;
            count[lens[i]]++;
        }
        count[0] = 0;
        int code = 0;
        int total = 0;
        for (int bits = 1; bits <= kMaxBits; bits++) {
            code = (code + count[bits - 1]) << 1;
            first_code[bits] = code;
            first_sym[bits] = total;
            total += count[bits];
        }
        symbols.assign(size_t(total), 0);
        std::array<int, kMaxBits + 1> offs = first_sym;
        for (int sym = 0; sym < num_syms; sym++) {
            int l = lens[sym];
            if (l != 0)
                symbols[size_t(offs[l]++)] = uint16_t(sym);
        }
        return true;
    }

    bool decode(BitReader &br, int &sym) const {
        int code = 0;
        for (int bits = 1; bits <= kMaxBits; bits++) {
            uint32_t b = 0;
            if (!br.read(1, b))
                return false;
            code = (code << 1) | int(b);
            int idx = code - first_code[bits];
            if (idx >= 0 && idx < count[bits]) {
                sym = symbols[size_t(first_sym[bits] + idx)];
                return true;
            }
        }
        return false;
    }
};

inline bool inflate_zlib(const uint8_t *src, size_t len, std::vector<uint8_t> &out) {
    if (len < 6)
        return false;
    uint8_t cmf = src[0], flg = src[1];
    if ((cmf & 0x0f) != 8 || (((uint32_t(cmf) << 8) | flg) % 31) != 0 || (flg & 0x20) != 0)
        return false;
    BitReader br{src + 2, len - 6, 0, 0, 0};
    out.clear();

    static constexpr uint16_t kLenBase[29] = {
        3,  4,  5,  6,  7,  8,  9,  10, 11, 13, 15, 17, 19,  23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr uint16_t kDistBase[30] = {
        1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    static constexpr uint8_t kClOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.read(1, bfinal) || !br.read(2, btype))
            return false;
        if (btype == 0) {
            uint8_t hdr[4];
            if (!br.read_bytes(hdr, 4))
                return false;
            uint16_t blen = uint16_t(hdr[0] | (uint16_t(hdr[1]) << 8));
            uint16_t nlen = uint16_t(hdr[2] | (uint16_t(hdr[3]) << 8));
            if (uint16_t(blen ^ 0xffffu) != nlen)
                return false;
            size_t base = out.size();
            out.resize(base + blen);
            if (!br.read_bytes(out.data() + base, blen))
                return false;
        } else if (btype == 1 || btype == 2) {
            HuffTable litlen, dist;
            if (btype == 1) {
                uint8_t ll[288], dl[32];
                for (int i = 0; i <= 143; i++) ll[i] = 8;
                for (int i = 144; i <= 255; i++) ll[i] = 9;
                for (int i = 256; i <= 279; i++) ll[i] = 7;
                for (int i = 280; i <= 287; i++) ll[i] = 8;
                for (int i = 0; i < 32; i++) dl[i] = 5;
                if (!litlen.build(ll, 288) || !dist.build(dl, 32))
                    return false;
            } else {
                uint32_t hlit = 0, hdist = 0, hclen = 0;
                if (!br.read(5, hlit) || !br.read(5, hdist) || !br.read(4, hclen))
                    return false;
                int nlit = int(hlit) + 257;
                int ndist = int(hdist) + 1;
                int ncl = int(hclen) + 4;
                if (nlit > 286 || ndist > 30)
                    return false;
                uint8_t cl_lens[19]{};
                for (int i = 0; i < ncl; i++) {
                    uint32_t v = 0;
                    if (!br.read(3, v))
                        return false;
                    cl_lens[kClOrder[i]] = uint8_t(v);
                }
                HuffTable cl_tab;
                if (!cl_tab.build(cl_lens, 19))
                    return false;
                std::vector<uint8_t> lens(size_t(nlit + ndist), 0);
                int idx = 0;
                while (idx < nlit + ndist) {
                    int sym = 0;
                    if (!cl_tab.decode(br, sym))
                        return false;
                    if (sym < 16) {
                        lens[size_t(idx++)] = uint8_t(sym);
                    } else if (sym == 16) {
                        uint32_t rep = 0;
                        if (idx == 0 || !br.read(2, rep))
                            return false;
                        uint8_t prev = lens[size_t(idx - 1)];
                        for (uint32_t r = 0; r < rep + 3 && idx < nlit + ndist; r++)
                            lens[size_t(idx++)] = prev;
                    } else if (sym == 17) {
                        uint32_t rep = 0;
                        if (!br.read(3, rep))
                            return false;
                        for (uint32_t r = 0; r < rep + 3 && idx < nlit + ndist; r++)
                            lens[size_t(idx++)] = 0;
                    } else if (sym == 18) {
                        uint32_t rep = 0;
                        if (!br.read(7, rep))
                            return false;
                        for (uint32_t r = 0; r < rep + 11 && idx < nlit + ndist; r++)
                            lens[size_t(idx++)] = 0;
                    } else {
                        return false;
                    }
                }
                if (!litlen.build(lens.data(), nlit) || !dist.build(lens.data() + nlit, ndist))
                    return false;
            }
            for (;;) {
                int sym = 0;
                if (!litlen.decode(br, sym))
                    return false;
                if (sym < 256) {
                    out.push_back(uint8_t(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    int li = sym - 257;
                    if (li < 0 || li >= 29)
                        return false;
                    uint32_t extra = 0;
                    if (!br.read(kLenExtra[li], extra))
                        return false;
                    size_t match_len = size_t(kLenBase[li]) + extra;
                    int dsym = 0;
                    if (!dist.decode(br, dsym) || dsym < 0 || dsym >= 30)
                        return false;
                    uint32_t dextra = 0;
                    if (!br.read(kDistExtra[dsym], dextra))
                        return false;
                    size_t match_dist = size_t(kDistBase[dsym]) + dextra;
                    if (match_dist == 0 || match_dist > out.size())
                        return false;
                    size_t base = out.size() - match_dist;
                    for (size_t k = 0; k < match_len; k++)
                        out.push_back(out[base + k]);
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);

    // Verify Adler-32 trailer
    uint32_t a = 1, b = 0;
    for (uint8_t byte : out) {
        a += byte;
        if (a >= 65521u) a -= 65521u;
        b += a;
        if (b >= 65521u) b -= 65521u;
    }
    uint32_t expected = (uint32_t(src[len - 4]) << 24) | (uint32_t(src[len - 3]) << 16) |
                        (uint32_t(src[len - 2]) << 8) | uint32_t(src[len - 1]);
    return ((b << 16) | a) == expected;
}

inline uint32_t get_be32(const uint8_t *p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

inline uint8_t paeth(uint8_t a, uint8_t b, uint8_t c) {
    int p = int(a) + int(b) - int(c);
    int pa = std::abs(p - int(a));
    int pb = std::abs(p - int(b));
    int pc = std::abs(p - int(c));
    return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
}

inline bool read_xrgb_png(const std::string &path, int &w, int &h, std::vector<uint32_t> &pixels) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    if (sz < 33) {
        std::fclose(f);
        return false;
    }
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> bytes(static_cast<size_t>(sz));
    if (std::fread(bytes.data(), 1, size_t(sz), f) != size_t(sz)) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);

    static constexpr uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (std::memcmp(bytes.data(), kSig, 8) != 0)
        return false;

    w = h = 0;
    std::vector<uint8_t> idat;
    size_t pos = 8;
    bool got_ihdr = false, got_iend = false;
    while (pos + 12 <= bytes.size()) {
        uint32_t clen = get_be32(bytes.data() + pos);
        const uint8_t *ctype = bytes.data() + pos + 4;
        if (pos + 12 + clen > bytes.size())
            return false;
        const uint8_t *cdata = bytes.data() + pos + 8;
        uint32_t crc = get_be32(cdata + clen);
        if (pngmin::crc32_update(0, ctype, 4 + clen) != crc)
            return false;
        if (std::memcmp(ctype, "IHDR", 4) == 0) {
            if (clen != 13 || cdata[8] != 8 || cdata[9] != 2 || cdata[10] != 0 || cdata[11] != 0 ||
                cdata[12] != 0)
                return false;
            w = int(get_be32(cdata));
            h = int(get_be32(cdata + 4));
            if (w <= 0 || h <= 0)
                return false;
            got_ihdr = true;
        } else if (std::memcmp(ctype, "IDAT", 4) == 0) {
            idat.insert(idat.end(), cdata, cdata + clen);
        } else if (std::memcmp(ctype, "IEND", 4) == 0) {
            got_iend = true;
            break;
        }
        pos += 12 + clen;
    }
    if (!got_ihdr || !got_iend || idat.empty())
        return false;

    std::vector<uint8_t> raw;
    if (!inflate_zlib(idat.data(), idat.size(), raw))
        return false;
    const size_t stride = size_t(w) * 3;
    if (raw.size() != size_t(h) * (stride + 1))
        return false;

    std::vector<uint8_t> prev(stride, 0), cur(stride, 0);
    pixels.resize(size_t(w) * size_t(h));
    for (int y = 0; y < h; y++) {
        const uint8_t *src = raw.data() + size_t(y) * (stride + 1);
        uint8_t filter = src[0];
        src++;
        for (size_t i = 0; i < stride; i++) {
            uint8_t a = i >= 3 ? cur[i - 3] : 0;
            uint8_t b = prev[i];
            uint8_t c = i >= 3 ? prev[i - 3] : 0;
            switch (filter) {
            case 0: cur[i] = src[i]; break;
            case 1: cur[i] = uint8_t(src[i] + a); break;
            case 2: cur[i] = uint8_t(src[i] + b); break;
            case 3: cur[i] = uint8_t(src[i] + ((int(a) + int(b)) >> 1)); break;
            case 4: cur[i] = uint8_t(src[i] + paeth(a, b, c)); break;
            default: return false;
            }
        }
        uint32_t *dst = pixels.data() + size_t(y) * size_t(w);
        for (int x = 0; x < w; x++) {
            dst[x] = (uint32_t(cur[size_t(x) * 3 + 0]) << 16) |
                     (uint32_t(cur[size_t(x) * 3 + 1]) << 8) |
                     uint32_t(cur[size_t(x) * 3 + 2]);
        }
        prev.swap(cur);
    }
    return true;
}

} // namespace pngtest
