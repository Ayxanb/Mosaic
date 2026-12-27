/*
 * bc_compress.h — minimal BC4 / BC5 / BC7 block compressor
 *
 * Public API (all functions are static, include this header once per TU):
 *
 *   bc4_encode_block(src[16],      dst[8])   — single-channel 4×4 block
 *   bc5_encode_block(src[16][2],   dst[16])  — dual-channel  4×4 block
 *   bc7_encode_block(src[16][4],   dst[16])  — RGBA          4×4 block (Mode 6)
 *
 *   bc4_compress_image(src, w, h, channel, stride, dst)
 *   bc5_compress_image(src, w, h, dst)        — uses channels [0] and [1]
 *   bc7_compress_image(src, w, h, dst)        — RGBA8 → BC7
 *
 *   bc_mip_rgba8(src, sw, sh, dst, dw, dh)   — 2×2 box-filter downscale
 *   bc_mip_bytes(w, h, fmt)                   — fmt: 4=BC4, 5=BC5, 7=BC7
 *   bc_image_bytes(w, h, fmt)
 *
 * No external dependencies.  C++11 or later.
 */
#pragma once

#include <cstdint>
#include <cstring>
#include <climits>
#include <algorithm>

namespace bc_compress {

/* ── Helpers ──────────────────────────────────────────────────────────────── */

static inline uint32_t bc_block_count(uint32_t w, uint32_t h)
{
    return ((w + 3u) / 4u) * ((h + 3u) / 4u);
}

/* bytes_per_block: 4=BC4(8), 5=BC5(16), 7=BC7(16) */
static inline uint32_t bc_image_bytes(uint32_t w, uint32_t h, int fmt)
{
    uint32_t bpb = (fmt == 4) ? 8u : 16u;
    return bc_block_count(w, h) * bpb;
}

/* ── BC4 ──────────────────────────────────────────────────────────────────── */

/*
 * BC4 block (8 bytes):
 *   [0]   ref0
 *   [1]   ref1
 *   [2-7] 48-bit packed 3-bit indices (16 pixels, LSB first)
 *
 * When ref0 > ref1: 8-step interpolation (6 intermediate + 2 endpoints).
 */
static void bc4_encode_block(const uint8_t src[16], uint8_t dst[8])
{
    uint8_t lo = src[0], hi = src[0];
    for (int i = 1; i < 16; ++i) {
        if (src[i] < lo) lo = src[i];
        if (src[i] > hi) hi = src[i];
    }

    dst[0] = hi;  /* ref0 = max  */
    dst[1] = lo;  /* ref1 = min  */

    /* Build 8 reference values (8-step mode: ref0 > ref1) */
    uint8_t refs[8];
    refs[0] = hi;
    refs[1] = lo;
    for (int i = 2; i < 8; ++i)
        refs[i] = (uint8_t)(((7 - i) * (int)hi + (i - 1) * (int)lo + 3) / 7);

    /* Encode 16 indices (3 bits each) into a 48-bit value */
    uint64_t bits = 0;
    for (int p = 0; p < 16; ++p) {
        int best = 0, best_err = INT_MAX;
        for (int r = 0; r < 8; ++r) {
            int d = (int)src[p] - (int)refs[r];
            int e = d * d;
            if (e < best_err) { best_err = e; best = r; }
        }
        bits |= (uint64_t)best << (p * 3);
    }

    dst[2] = (uint8_t)(bits);
    dst[3] = (uint8_t)(bits >> 8);
    dst[4] = (uint8_t)(bits >> 16);
    dst[5] = (uint8_t)(bits >> 24);
    dst[6] = (uint8_t)(bits >> 32);
    dst[7] = (uint8_t)(bits >> 40);
}

/* ── BC5 ──────────────────────────────────────────────────────────────────── */

/*
 * BC5 block (16 bytes): two independent BC4 blocks.
 * src[p][0] = R channel, src[p][1] = G channel, p in [0,15].
 */
static void bc5_encode_block(const uint8_t src[16][2], uint8_t dst[16])
{
    uint8_t ch0[16], ch1[16];
    for (int i = 0; i < 16; ++i) { ch0[i] = src[i][0]; ch1[i] = src[i][1]; }
    bc4_encode_block(ch0, dst);
    bc4_encode_block(ch1, dst + 8);
}

/* ── BC7 Mode 6 ───────────────────────────────────────────────────────────── */

/*
 * BC7 Mode 6 block (16 bytes / 128 bits):
 *   Bits [6:0]   mode indicator (bit 6 set = mode 6)
 *   Bits [34:7]  ep0 RGBA — 4×7 bits
 *   Bits [62:35] ep1 RGBA — 4×7 bits
 *   Bit  [63]    P-bit 0 (endpoint 0, always 0 here)
 *   Bit  [64]    P-bit 1 (endpoint 1, always 0 here)
 *   Bits [67:65] index[0] — 3 bits (MSB forced 0 by anchor rule)
 *   Bits [71:68] index[1] — 4 bits
 *   …
 *   Bits [127:124] index[15] — 4 bits
 *
 * Interpolation: 16 steps, weights {0,4,9,13,17,21,26,30,34,38,43,47,51,55,60,64}/64
 */
static const int bc7_w4[16] = {0,4,9,13,17,21,26,30,34,38,43,47,51,55,60,64};

static void bc7_encode_block(const uint8_t src[16][4], uint8_t dst[16])
{
    memset(dst, 0, 16);

    /* Per-channel min/max across 16 pixels */
    uint8_t lo[4] = {255,255,255,255}, hi[4] = {0,0,0,0};
    for (int i = 0; i < 16; ++i)
        for (int c = 0; c < 4; ++c) {
            if (src[i][c] < lo[c]) lo[c] = src[i][c];
            if (src[i][c] > hi[c]) hi[c] = src[i][c];
        }

    /* 7-bit endpoints (P-bit = 0); reconstruct 8-bit as ep<<1 */
    uint8_t ep0[4], ep1[4], c0[4], c1[4];
    for (int c = 0; c < 4; ++c) {
        ep0[c] = lo[c] >> 1;
        ep1[c] = hi[c] >> 1;
        c0[c]  = (uint8_t)(ep0[c] << 1);
        c1[c]  = (uint8_t)(ep1[c] << 1);
    }

    /* Find best 4-bit index for each pixel */
    uint8_t idx[16];
    for (int p = 0; p < 16; ++p) {
        int best = 0, best_err = INT_MAX;
        for (int k = 0; k < 16; ++k) {
            int w = bc7_w4[k], iw = 64 - w;
            int err = 0;
            for (int c = 0; c < 4; ++c) {
                int v = ((int)c0[c] * iw + (int)c1[c] * w + 32) >> 6;
                int d = (int)src[p][c] - v;
                err += d * d;
            }
            if (err < best_err) { best_err = err; best = k; }
        }
        idx[p] = (uint8_t)best;
    }

    /* Anchor rule: index[0] MSB must be 0 (< 8) */
    if (idx[0] >= 8) {
        for (int c = 0; c < 4; ++c) {
            uint8_t t = ep0[c]; ep0[c] = ep1[c]; ep1[c] = t;
        }
        for (int p = 0; p < 16; ++p) idx[p] = (uint8_t)(15 - idx[p]);
    }

    /* Bit-stream writer (LSB first inside each byte) */
    auto write_bits = [&](int pos, uint32_t val, int n) {
        for (int i = 0; i < n; ++i, ++pos)
            if ((val >> i) & 1u)
                dst[pos >> 3] |= (uint8_t)(1u << (pos & 7));
    };

    /* Bit 6 = mode 6 */
    dst[0] = 0x40u;

    /* Endpoints: ep0 RGBA then ep1 RGBA, 7 bits each */
    int pos = 7;
    for (int c = 0; c < 4; ++c) { write_bits(pos, ep0[c], 7); pos += 7; }
    for (int c = 0; c < 4; ++c) { write_bits(pos, ep1[c], 7); pos += 7; }
    /* pos == 63; P0=P1=0 (bits 63,64 stay 0); advance to 65 */
    pos = 65;

    /* index[0]: 3 bits (MSB forced 0) */
    write_bits(pos, idx[0] & 0x7u, 3); pos += 3;
    /* indices 1-15: 4 bits each */
    for (int p = 1; p < 16; ++p) { write_bits(pos, idx[p], 4); pos += 4; }
}

/* ── Image-level compression ──────────────────────────────────────────────── */

/*
 * Extract a 4×4 RGBA pixel block from an image, clamping at edges.
 * src: w × h × 4 bytes (packed RGBA8)
 */
static inline void extract_block_rgba(const uint8_t *src, uint32_t w, uint32_t h,
                                       uint32_t bx, uint32_t by,
                                       uint8_t out[16][4])
{
    for (uint32_t py = 0; py < 4; ++py)
        for (uint32_t px = 0; px < 4; ++px) {
            uint32_t sx = bx * 4 + px < w ? bx * 4 + px : w - 1;
            uint32_t sy = by * 4 + py < h ? by * 4 + py : h - 1;
            const uint8_t *p = src + (sy * w + sx) * 4;
            out[py * 4 + px][0] = p[0];
            out[py * 4 + px][1] = p[1];
            out[py * 4 + px][2] = p[2];
            out[py * 4 + px][3] = p[3];
        }
}

/* BC7 compress: src = w×h RGBA8, dst must be bc_image_bytes(w,h,7) bytes */
inline void bc7_compress_image(const uint8_t *src, uint32_t w, uint32_t h, uint8_t *dst)
{
    uint32_t bw = (w + 3u) / 4u, bh = (h + 3u) / 4u;
    for (uint32_t by = 0; by < bh; ++by)
        for (uint32_t bx = 0; bx < bw; ++bx) {
            uint8_t blk[16][4];
            extract_block_rgba(src, w, h, bx, by, blk);
            bc7_encode_block(blk, dst);
            dst += 16;
        }
}

/* BC5 compress: src = w×h RGBA8, channels [0] and [1] compressed, dst must be bc_image_bytes(w,h,5) */
inline void bc5_compress_image(const uint8_t *src, uint32_t w, uint32_t h, uint8_t *dst)
{
    uint32_t bw = (w + 3u) / 4u, bh = (h + 3u) / 4u;
    for (uint32_t by = 0; by < bh; ++by)
        for (uint32_t bx = 0; bx < bw; ++bx) {
            uint8_t blk[16][4];
            extract_block_rgba(src, w, h, bx, by, blk);
            /* Pack into 2-channel layout expected by bc5_encode_block */
            uint8_t rg[16][2];
            for (int i = 0; i < 16; ++i) { rg[i][0] = blk[i][0]; rg[i][1] = blk[i][1]; }
            bc5_encode_block(rg, dst);
            dst += 16;
        }
}

/*
 * BC4 compress: src = w×h RGBA8, channel selects which byte to compress (0-3).
 * dst must be bc_image_bytes(w,h,4) bytes.
 */
inline void bc4_compress_image(const uint8_t *src, uint32_t w, uint32_t h,
                               uint32_t channel, uint8_t *dst)
{
    uint32_t bw = (w + 3u) / 4u, bh = (h + 3u) / 4u;
    for (uint32_t by = 0; by < bh; ++by)
        for (uint32_t bx = 0; bx < bw; ++bx) {
            uint8_t blk[16][4];
            extract_block_rgba(src, w, h, bx, by, blk);
            uint8_t ch[16];
            for (int i = 0; i < 16; ++i) ch[i] = blk[i][channel];
            bc4_encode_block(ch, dst);
            dst += 8;
        }
}

/* ── Mip generation ───────────────────────────────────────────────────────── */

/*
 * 2×2 box-filter downscale.  dst size = dw × dh × 4 bytes.
 */
inline void bc_mip_rgba8(const uint8_t *src, uint32_t sw, uint32_t sh,
                          uint8_t *dst,       uint32_t dw, uint32_t dh)
{
    for (uint32_t y = 0; y < dh; ++y)
        for (uint32_t x = 0; x < dw; ++x) {
            uint32_t x0 = x * 2, y0 = y * 2;
            uint32_t x1 = x0 + 1 < sw ? x0 + 1 : x0;
            uint32_t y1 = y0 + 1 < sh ? y0 + 1 : y0;
            for (int c = 0; c < 4; ++c) {
                uint32_t v = (uint32_t)src[(y0*sw+x0)*4+c]
                           + (uint32_t)src[(y0*sw+x1)*4+c]
                           + (uint32_t)src[(y1*sw+x0)*4+c]
                           + (uint32_t)src[(y1*sw+x1)*4+c];
                dst[(y*dw+x)*4+c] = (uint8_t)((v + 2u) / 4u);
            }
        }
}

} /* namespace bc_compress */
