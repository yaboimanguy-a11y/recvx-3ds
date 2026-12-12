/* mpeg2_dec.c: MPEG-2 video decoder for the game's PSS movies (see
 * mpeg2_dec.h).  MP@ML, 4:2:0, frame pictures, I/P/B, linear or non-linear
 * quantiser, both intra VLC tables.  Not supported (and flagged through
 * mpeg2_unsupported): field pictures, alternate scan, field DCT, field/16x8/
 * dual-prime motion, scalability, concealment motion vectors.  The structure
 * (frame rotation, start-code walk, macroblock loop) follows pl_mpeg
 * (MIT, Dominic Szablewski). */
#include "mpeg2_dec.h"
#include "mpeg2_tables.h"

#include <stdlib.h>
#include <string.h>

#define PAD 16

/* ---- tables --------------------------------------------------------------- */
static const uint8_t zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};
static const uint8_t default_intra[64] = {
     8, 16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37,
    19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83
};
static const uint8_t nonlinear_q[32] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 18, 20, 22,
    24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 104, 112
};
static const double frame_rates[16] = {
    0, 24000.0 / 1001, 24, 25, 30000.0 / 1001, 30, 50, 60000.0 / 1001, 60, 0, 0, 0, 0, 0, 0, 0
};

/* small VLCs: direct lookup on 11 bits */
#define SBITS 11
typedef struct { int16_t val[1 << SBITS]; uint8_t len[1 << SBITS]; } SLut;
static SLut lut_inc, lut_mb[4], lut_cbp, lut_motion, lut_dc[2];
static uint32_t dct_lut[2][1 << 16];     /* len << 16 | run << 8 | level */
static int tables_ready;

static void build_small(SLut *l, const Mpeg2Vlc *t, size_t n)
{
    size_t i;
    memset(l, 0, sizeof *l);
    for (i = 0; i < n; i++) {
        unsigned base = (unsigned)t[i].code << (SBITS - t[i].len), k;
        for (k = 0; k < (1u << (SBITS - t[i].len)); k++) {
            l->val[base + k] = t[i].val;
            l->len[base + k] = t[i].len;
        }
    }
}

static void build_dct(int which, const Mpeg2Dct *t, size_t n)
{
    size_t i;
    memset(dct_lut[which], 0, sizeof dct_lut[which]);
    for (i = 0; i < n; i++) {
        unsigned base = (unsigned)t[i].code << (16 - t[i].len), k;
        for (k = 0; k < (1u << (16 - t[i].len)); k++)
            dct_lut[which][base + k] = ((uint32_t)t[i].len << 16) | ((uint32_t)t[i].run << 8) | t[i].level;
    }
}

#define N(a) (sizeof(a) / sizeof((a)[0]))
static void build_tables(void)
{
    if (tables_ready)
        return;
    build_small(&lut_inc, MPEG2_MACROBLOCK_ADDRESS_INCREMENT, N(MPEG2_MACROBLOCK_ADDRESS_INCREMENT));
    build_small(&lut_mb[1], MPEG2_MACROBLOCK_TYPE_INTRA, N(MPEG2_MACROBLOCK_TYPE_INTRA));
    build_small(&lut_mb[2], MPEG2_MACROBLOCK_TYPE_PREDICTIVE, N(MPEG2_MACROBLOCK_TYPE_PREDICTIVE));
    build_small(&lut_mb[3], MPEG2_MACROBLOCK_TYPE_B, N(MPEG2_MACROBLOCK_TYPE_B));
    build_small(&lut_cbp, MPEG2_CODE_BLOCK_PATTERN, N(MPEG2_CODE_BLOCK_PATTERN));
    build_small(&lut_motion, MPEG2_MOTION, N(MPEG2_MOTION));
    build_small(&lut_dc[0], MPEG2_DCT_SIZE_LUMINANCE, N(MPEG2_DCT_SIZE_LUMINANCE));
    build_small(&lut_dc[1], MPEG2_DCT_SIZE_CHROMINANCE, N(MPEG2_DCT_SIZE_CHROMINANCE));
    build_dct(0, MPEG2_DCT_B14, N(MPEG2_DCT_B14));
    build_dct(1, MPEG2_DCT_B15, N(MPEG2_DCT_B15));
    tables_ready = 1;
}

/* ---- decoder state -------------------------------------------------------- */
typedef struct {
    uint8_t *data;
    int w, h, wc, hc;       /* plane sizes (macroblock aligned) */
} Buf;

struct Mpeg2Dec {
    uint8_t *es;            /* elementary stream bytes */
    size_t es_len, es_cap, pos, scan;
    int flushing, flushed;

    int have_seq, width, height, mbw, mbh;
    double framerate;
    uint8_t intra_q[64], nonintra_q[64];   /* raster order */

    Mpeg2Frame frames[3];
    uint8_t *planes[3];
    int fwd, bwd, have_bwd;
    Mpeg2Frame out;

    /* picture */
    int ptype, f_code[2][2], dc_prec, pic_struct, fpfd, conceal, qscale_type, intra_vlc, alt_scan;
    int have_pic_ext;
    int cur;

    /* bit reader */
    const uint8_t *b;
    size_t bpos, bend;      /* in bits */

    /* slice / macroblock */
    int qscale, mb_addr, mb_row, mb_col, mb_type, slice_first;
    int dc_pred[3];
    int mv[2][2];           /* [dir][h,v] predictors, half-pel */
    int unsupported;
    int16_t blk[64];
};

static inline unsigned peek(Mpeg2Dec *d, int n)
{
    size_t byte = d->bpos >> 3;
    uint32_t v;
    if (byte + 4 > d->bend / 8 + PAD)
        return 0;
    v = ((uint32_t)d->b[byte] << 24) | (d->b[byte + 1] << 16) | (d->b[byte + 2] << 8) | d->b[byte + 3];
    v <<= d->bpos & 7;
    return v >> (32 - n);
}
static inline void skipb(Mpeg2Dec *d, int n) { d->bpos += n; }
static inline unsigned readb(Mpeg2Dec *d, int n)
{
    unsigned v;
    if (n == 0)
        return 0;
    v = peek(d, n);
    d->bpos += n;
    return v;
}
static inline int read_small(Mpeg2Dec *d, const SLut *l)
{
    unsigned v = peek(d, SBITS);
    int len = l->len[v];
    if (!len) {
        d->bpos += 1;
        return -1000;
    }
    d->bpos += len;
    return l->val[v];
}

/* ---- IDCT (Chen-Wang, as in the MPEG reference decoder) ----------------- */
#define W1 2841
#define W2 2676
#define W3 2408
#define W5 1609
#define W6 1108
#define W7 565

static void idct_row(int16_t *b)
{
    int x0, x1, x2, x3, x4, x5, x6, x7, x8;
    if (!((x1 = b[4] << 11) | (x2 = b[6]) | (x3 = b[2]) | (x4 = b[1]) | (x5 = b[7]) | (x6 = b[5]) | (x7 = b[3]))) {
        b[0] = b[1] = b[2] = b[3] = b[4] = b[5] = b[6] = b[7] = (int16_t)(b[0] << 3);
        return;
    }
    x0 = (b[0] << 11) + 128;
    x8 = W7 * (x4 + x5); x4 = x8 + (W1 - W7) * x4; x5 = x8 - (W1 + W7) * x5;
    x8 = W3 * (x6 + x7); x6 = x8 - (W3 - W5) * x6; x7 = x8 - (W3 + W5) * x7;
    x8 = x0 + x1; x0 -= x1;
    x1 = W6 * (x3 + x2); x2 = x1 - (W2 + W6) * x2; x3 = x1 + (W2 - W6) * x3;
    x1 = x4 + x6; x4 -= x6; x6 = x5 + x7; x5 -= x7;
    x7 = x8 + x3; x8 -= x3; x3 = x0 + x2; x0 -= x2;
    x2 = (181 * (x4 + x5) + 128) >> 8; x4 = (181 * (x4 - x5) + 128) >> 8;
    b[0] = (int16_t)((x7 + x1) >> 8); b[1] = (int16_t)((x3 + x2) >> 8);
    b[2] = (int16_t)((x0 + x4) >> 8); b[3] = (int16_t)((x8 + x6) >> 8);
    b[4] = (int16_t)((x8 - x6) >> 8); b[5] = (int16_t)((x0 - x4) >> 8);
    b[6] = (int16_t)((x3 - x2) >> 8); b[7] = (int16_t)((x7 - x1) >> 8);
}

static inline int clip_i(int v) { return v < -256 ? -256 : (v > 255 ? 255 : v); }

static void idct_col(int16_t *b)
{
    int x0, x1, x2, x3, x4, x5, x6, x7, x8;
    if (!((x1 = b[8 * 4] << 8) | (x2 = b[8 * 6]) | (x3 = b[8 * 2]) | (x4 = b[8 * 1]) | (x5 = b[8 * 7]) | (x6 = b[8 * 5]) | (x7 = b[8 * 3]))) {
        int v = clip_i((b[0] + 32) >> 6), i;
        for (i = 0; i < 8; i++)
            b[8 * i] = (int16_t)v;
        return;
    }
    x0 = (b[0] << 8) + 8192;
    x8 = W7 * (x4 + x5) + 4; x4 = (x8 + (W1 - W7) * x4) >> 3; x5 = (x8 - (W1 + W7) * x5) >> 3;
    x8 = W3 * (x6 + x7) + 4; x6 = (x8 - (W3 - W5) * x6) >> 3; x7 = (x8 - (W3 + W5) * x7) >> 3;
    x8 = x0 + x1; x0 -= x1;
    x1 = W6 * (x3 + x2) + 4; x2 = (x1 - (W2 + W6) * x2) >> 3; x3 = (x1 + (W2 - W6) * x3) >> 3;
    x1 = x4 + x6; x4 -= x6; x6 = x5 + x7; x5 -= x7;
    x7 = x8 + x3; x8 -= x3; x3 = x0 + x2; x0 -= x2;
    x2 = (181 * (x4 + x5) + 128) >> 8; x4 = (181 * (x4 - x5) + 128) >> 8;
    b[8 * 0] = (int16_t)clip_i((x7 + x1) >> 14); b[8 * 1] = (int16_t)clip_i((x3 + x2) >> 14);
    b[8 * 2] = (int16_t)clip_i((x0 + x4) >> 14); b[8 * 3] = (int16_t)clip_i((x8 + x6) >> 14);
    b[8 * 4] = (int16_t)clip_i((x8 - x6) >> 14); b[8 * 5] = (int16_t)clip_i((x0 - x4) >> 14);
    b[8 * 6] = (int16_t)clip_i((x3 - x2) >> 14); b[8 * 7] = (int16_t)clip_i((x7 - x1) >> 14);
}

static void idct(int16_t *b)
{
    int i;
    for (i = 0; i < 8; i++)
        idct_row(b + 8 * i);
    for (i = 0; i < 8; i++)
        idct_col(b + i);
}

static inline uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)); }

/* ---- lifecycle ------------------------------------------------------------ */
Mpeg2Dec *mpeg2_create(void)
{
    Mpeg2Dec *d = (Mpeg2Dec *)calloc(1, sizeof *d);
    build_tables();
    return d;
}

void mpeg2_destroy(Mpeg2Dec *d)
{
    int i;
    if (!d)
        return;
    for (i = 0; i < 3; i++)
        free(d->planes[i]);
    free(d->es);
    free(d);
}

void mpeg2_feed(Mpeg2Dec *d, const uint8_t *data, size_t n)
{
    if (d->pos > (1u << 22)) {   /* compact consumed bytes */
        memmove(d->es, d->es + d->pos, d->es_len - d->pos);
        d->es_len -= d->pos;
        d->scan = d->scan > d->pos ? d->scan - d->pos : 0;
        d->pos = 0;
    }
    if (d->es_len + n + PAD > d->es_cap) {
        d->es_cap = (d->es_len + n + PAD) * 2;
        d->es = (uint8_t *)realloc(d->es, d->es_cap);
    }
    memcpy(d->es + d->es_len, data, n);
    d->es_len += n;
    memset(d->es + d->es_len, 0, PAD);
}

void mpeg2_flush(Mpeg2Dec *d) { d->flushing = 1; }
int mpeg2_width(const Mpeg2Dec *d) { return d->width; }
int mpeg2_height(const Mpeg2Dec *d) { return d->height; }
double mpeg2_framerate(const Mpeg2Dec *d) { return d->framerate; }
int mpeg2_unsupported(const Mpeg2Dec *d) { return d->unsupported; }

/* first start code at or after `from`: offset of the 00 00 01, or -1 */
static long find_sc(const Mpeg2Dec *d, size_t from)
{
    size_t i;
    for (i = from; i + 3 < d->es_len; i++)
        if (d->es[i + 2] > 1)
            i += 2;
        else if (d->es[i] == 0 && d->es[i + 1] == 0 && d->es[i + 2] == 1)
            return (long)i;
    return -1;
}

/* ---- headers -------------------------------------------------------------- */
static void alloc_frames(Mpeg2Dec *d)
{
    int i;
    size_t ysz = (size_t)d->mbw * 16 * d->mbh * 16, csz = (size_t)d->mbw * 8 * d->mbh * 8;
    for (i = 0; i < 3; i++) {
        free(d->planes[i]);
        d->planes[i] = (uint8_t *)calloc(1, ysz + 2 * csz);
        d->frames[i].width = d->width;
        d->frames[i].height = d->height;
        d->frames[i].stride_y = d->mbw * 16;
        d->frames[i].stride_c = d->mbw * 8;
        d->frames[i].y = d->planes[i];
        d->frames[i].cb = d->planes[i] + ysz;
        d->frames[i].cr = d->planes[i] + ysz + csz;
    }
    d->fwd = d->bwd = -1;
    d->have_bwd = 0;
}

static void parse_sequence_header(Mpeg2Dec *d)
{
    int w = (int)readb(d, 12), h = (int)readb(d, 12), i;
    skipb(d, 4);                                /* aspect */
    d->framerate = frame_rates[readb(d, 4)];
    skipb(d, 18 + 1 + 10 + 1);
    memcpy(d->intra_q, default_intra, 64);
    memset(d->nonintra_q, 16, 64);
    if (readb(d, 1))
        for (i = 0; i < 64; i++)
            d->intra_q[zigzag[i]] = (uint8_t)readb(d, 8);
    if (readb(d, 1))
        for (i = 0; i < 64; i++)
            d->nonintra_q[zigzag[i]] = (uint8_t)readb(d, 8);
    if (!d->have_seq || w != d->width || h != d->height) {
        d->width = w;
        d->height = h;
        d->mbw = (w + 15) >> 4;
        d->mbh = (h + 15) >> 4;
        alloc_frames(d);
    }
    d->have_seq = 1;
}

static void parse_extension(Mpeg2Dec *d, int in_picture)
{
    int id = (int)readb(d, 4), i;
    if (id == 1) {                              /* sequence extension */
        int chroma;
        skipb(d, 8 + 1);
        chroma = (int)readb(d, 2);
        if (chroma != 1)
            d->unsupported |= 1;
        skipb(d, 2 + 2 + 12 + 1 + 8 + 1 + 2 + 5);
    } else if (id == 3) {                       /* quant matrix extension */
        if (readb(d, 1))
            for (i = 0; i < 64; i++)
                d->intra_q[zigzag[i]] = (uint8_t)readb(d, 8);
        if (readb(d, 1))
            for (i = 0; i < 64; i++)
                d->nonintra_q[zigzag[i]] = (uint8_t)readb(d, 8);
    } else if (id == 8 && in_picture) {         /* picture coding extension */
        d->f_code[0][0] = (int)readb(d, 4);
        d->f_code[0][1] = (int)readb(d, 4);
        d->f_code[1][0] = (int)readb(d, 4);
        d->f_code[1][1] = (int)readb(d, 4);
        d->dc_prec = (int)readb(d, 2);
        d->pic_struct = (int)readb(d, 2);
        skipb(d, 1);                            /* top_field_first */
        d->fpfd = (int)readb(d, 1);
        d->conceal = (int)readb(d, 1);
        d->qscale_type = (int)readb(d, 1);
        d->intra_vlc = (int)readb(d, 1);
        d->alt_scan = (int)readb(d, 1);
        d->have_pic_ext = 1;
        if (d->pic_struct != 3 || d->alt_scan || d->conceal)
            d->unsupported |= 2;
    }
}

/* ---- motion compensation --------------------------------------------------- */
/* dst += / = prediction of a bs x bs block at (x, y) of a plane (pw x ph) from
 * src displaced by (mx, my) half-pels.  avg: average with what is there. */
static void mc_block(uint8_t *dst, const uint8_t *src, int stride, int pw, int ph, int x, int y, int mx, int my,
                     int bs, int avg)
{
    int sx = x + (mx >> 1), sy = y + (my >> 1), hx = mx & 1, hy = my & 1, i, j;
    uint8_t *dp = dst + (size_t)y * stride + x;
    if (sx >= 0 && sy >= 0 && sx + bs + hx <= pw && sy + bs + hy <= ph) {
        const uint8_t *sp = src + (size_t)sy * stride + sx;
        for (j = 0; j < bs; j++, sp += stride, dp += stride)
            for (i = 0; i < bs; i++) {
                int v;
                if (!hx && !hy)
                    v = sp[i];
                else if (hx && !hy)
                    v = (sp[i] + sp[i + 1] + 1) >> 1;
                else if (!hx && hy)
                    v = (sp[i] + sp[i + stride] + 1) >> 1;
                else
                    v = (sp[i] + sp[i + 1] + sp[i + stride] + sp[i + stride + 1] + 2) >> 2;
                dp[i] = (uint8_t)(avg ? (dp[i] + v + 1) >> 1 : v);
            }
    } else {                                    /* edge: clamp coordinates */
#define PX(xx, yy) src[(size_t)((yy) < 0 ? 0 : ((yy) >= ph ? ph - 1 : (yy))) * stride + ((xx) < 0 ? 0 : ((xx) >= pw ? pw - 1 : (xx)))]
        for (j = 0; j < bs; j++, dp += stride)
            for (i = 0; i < bs; i++) {
                int v, xx = sx + i, yy = sy + j;
                if (!hx && !hy)
                    v = PX(xx, yy);
                else if (hx && !hy)
                    v = (PX(xx, yy) + PX(xx + 1, yy) + 1) >> 1;
                else if (!hx && hy)
                    v = (PX(xx, yy) + PX(xx, yy + 1) + 1) >> 1;
                else
                    v = (PX(xx, yy) + PX(xx + 1, yy) + PX(xx, yy + 1) + PX(xx + 1, yy + 1) + 2) >> 2;
                dp[i] = (uint8_t)(avg ? (dp[i] + v + 1) >> 1 : v);
            }
#undef PX
    }
}

static void predict(Mpeg2Dec *d, const Mpeg2Frame *ref, int mx, int my, int avg)
{
    Mpeg2Frame *c = &d->frames[d->cur];
    int px = d->mb_col * 16, py = d->mb_row * 16;
    int cmx = mx / 2, cmy = my / 2;             /* chroma vector: C division, as MPEG-2 4:2:0 */
    mc_block(c->y, ref->y, c->stride_y, d->mbw * 16, d->mbh * 16, px, py, mx, my, 16, avg);
    mc_block(c->cb, ref->cb, c->stride_c, d->mbw * 8, d->mbh * 8, px / 2, py / 2, cmx, cmy, 8, avg);
    mc_block(c->cr, ref->cr, c->stride_c, d->mbw * 8, d->mbh * 8, px / 2, py / 2, cmx, cmy, 8, avg);
}

static void predict_mb(Mpeg2Dec *d, int fwd, int bwd)
{
    if (d->ptype == 3) {
        if (fwd) {
            predict(d, &d->frames[d->fwd], d->mv[0][0], d->mv[0][1], 0);
            if (bwd)
                predict(d, &d->frames[d->bwd], d->mv[1][0], d->mv[1][1], 1);
        } else {
            predict(d, &d->frames[d->bwd], d->mv[1][0], d->mv[1][1], 0);
        }
    } else {
        predict(d, &d->frames[d->fwd], d->mv[0][0], d->mv[0][1], 0);
    }
}

static int read_mv_comp(Mpeg2Dec *d, int f_code, int pred)
{
    int r_size = f_code - 1, fscale = 1 << r_size, code = read_small(d, &lut_motion), delta;
    if (code == -1000)
        return pred;
    if (code != 0 && fscale != 1) {
        int r = (int)readb(d, r_size);
        delta = ((code < 0 ? -code : code) - 1) * fscale + r + 1;
        if (code < 0)
            delta = -delta;
    } else {
        delta = code;
    }
    pred += delta;
    if (pred > (fscale << 4) - 1)
        pred -= fscale << 5;
    else if (pred < -(fscale << 4))
        pred += fscale << 5;
    return pred;
}

/* ---- blocks --------------------------------------------------------------- */
/* returns 0, or -1 on a corrupt stream */
static int decode_block(Mpeg2Dec *d, int block, int intra)
{
    int16_t *blk = d->blk;
    const uint8_t *W = intra ? d->intra_q : d->nonintra_q;
    int n = 0, sum = 0, q = d->qscale, tbl = intra && d->intra_vlc;
    Mpeg2Frame *c = &d->frames[d->cur];
    uint8_t *dst;
    int stride, i, j;

    memset(blk, 0, 64 * sizeof *blk);

    if (intra) {
        int plane = block < 4 ? 0 : block - 3, size, diff = 0, dc;
        size = read_small(d, &lut_dc[plane ? 1 : 0]);
        if (size < 0)
            return -1;
        if (size > 0) {
            diff = (int)readb(d, size);
            if (!(diff & (1 << (size - 1))))
                diff = diff - (1 << size) + 1;
        }
        dc = d->dc_pred[plane] + diff;
        d->dc_pred[plane] = dc;
        blk[0] = (int16_t)(dc * (8 >> d->dc_prec));
        sum = blk[0];
        n = 1;
    }

    for (;;) {
        int run, level;
        if (!intra && n == 0 && peek(d, 1)) {   /* first coefficient: '1s' = (0, 1) */
            skipb(d, 1);
            run = 0;
            level = readb(d, 1) ? -1 : 1;
        } else {
            uint32_t e = dct_lut[tbl][peek(d, 16)];
            if (!e)
                return -1;
            skipb(d, (int)(e >> 16));
            run = (e >> 8) & 255;
            level = e & 255;
            if (run == 254)
                break;                          /* end of block */
            if (run == 255) {                   /* escape: 6 bit run, 12 bit level */
                run = (int)readb(d, 6);
                level = (int)readb(d, 12);
                if (level >= 2048)
                    level -= 4096;
            } else if (readb(d, 1)) {
                level = -level;
            }
        }
        n += run;
        if (n > 63)
            return -1;
        {
            int pos = zigzag[n], v;
            n++;
            if (intra)
                v = (level * W[pos] * q) / 16;
            else
                v = ((level * 2 + (level < 0 ? -1 : 1)) * W[pos] * q) / 32;
            if (v > 2047)
                v = 2047;
            else if (v < -2048)
                v = -2048;
            blk[pos] = (int16_t)v;
            sum += v;
        }
    }
    if (!(sum & 1))
        blk[63] ^= 1;                           /* mismatch control */

    idct(blk);

    if (block < 4) {
        stride = c->stride_y;
        dst = c->y + (size_t)(d->mb_row * 16 + (block >> 1) * 8) * stride + d->mb_col * 16 + (block & 1) * 8;
    } else {
        stride = c->stride_c;
        dst = (block == 4 ? c->cb : c->cr) + (size_t)d->mb_row * 8 * stride + d->mb_col * 8;
    }
    for (j = 0; j < 8; j++, dst += stride)
        for (i = 0; i < 8; i++)
            dst[i] = intra ? clamp8(blk[j * 8 + i]) : clamp8(dst[i] + blk[j * 8 + i]);
    return 0;
}

static void reset_dc(Mpeg2Dec *d)
{
    d->dc_pred[0] = d->dc_pred[1] = d->dc_pred[2] = 128 << d->dc_prec;
}

/* ---- macroblocks and slices ---------------------------------------------- */
static void decode_macroblock(Mpeg2Dec *d)
{
    int inc = 0, t, intra, fwd, bwd, pattern, quant, cbp, block;

    for (;;) {
        t = read_small(d, &lut_inc);
        if (t == -1000) {
            d->mb_addr = d->mbw * d->mbh;       /* corrupt: end the slice */
            return;
        }
        if (t == 34)
            continue;                           /* stuffing */
        if (t == 35) {
            inc += 33;
            continue;                           /* escape */
        }
        inc += t;
        break;
    }

    if (d->slice_first) {
        d->slice_first = 0;
        d->mb_addr += inc;
    } else {
        if (d->mb_addr + inc >= d->mbw * d->mbh) {
            d->mb_addr = d->mbw * d->mbh;
            return;
        }
        if (inc > 1) {                          /* skipped macroblocks */
            reset_dc(d);
            if (d->ptype == 2)
                d->mv[0][0] = d->mv[0][1] = 0;
            while (inc > 1) {
                d->mb_addr++;
                d->mb_row = d->mb_addr / d->mbw;
                d->mb_col = d->mb_addr % d->mbw;
                if (d->ptype == 2)
                    predict_mb(d, 1, 0);
                else
                    predict_mb(d, d->mb_type & 8, d->mb_type & 4);
                inc--;
            }
        }
        d->mb_addr++;
    }
    d->mb_row = d->mb_addr / d->mbw;
    d->mb_col = d->mb_addr % d->mbw;
    if (d->mb_row >= d->mbh) {
        d->mb_addr = d->mbw * d->mbh;
        return;
    }

    t = read_small(d, &lut_mb[d->ptype]);
    if (t < 0) {
        d->mb_addr = d->mbw * d->mbh;
        return;
    }
    d->mb_type = t;
    intra = t & 1;
    pattern = t & 2;
    bwd = t & 4;
    fwd = t & 8;
    quant = t & 16;

    if (!d->fpfd && (fwd || bwd))
        if (readb(d, 2) != 2)                   /* frame_motion_type: only frame prediction */
            d->unsupported |= 4;
    if (!d->fpfd && (intra || pattern))
        if (readb(d, 1))                        /* dct_type: only frame DCT */
            d->unsupported |= 8;
    if (quant) {
        int code = (int)readb(d, 5);
        d->qscale = d->qscale_type ? nonlinear_q[code] : code * 2;
    }

    if (intra) {
        d->mv[0][0] = d->mv[0][1] = d->mv[1][0] = d->mv[1][1] = 0;
    } else {
        reset_dc(d);
        if (fwd) {
            d->mv[0][0] = read_mv_comp(d, d->f_code[0][0], d->mv[0][0]);
            d->mv[0][1] = read_mv_comp(d, d->f_code[0][1], d->mv[0][1]);
        } else if (d->ptype == 2) {
            d->mv[0][0] = d->mv[0][1] = 0;
        }
        if (bwd) {
            d->mv[1][0] = read_mv_comp(d, d->f_code[1][0], d->mv[1][0]);
            d->mv[1][1] = read_mv_comp(d, d->f_code[1][1], d->mv[1][1]);
        }
        predict_mb(d, d->ptype == 2 ? 1 : fwd, bwd);
    }

    cbp = pattern ? read_small(d, &lut_cbp) : (intra ? 0x3f : 0);
    if (cbp < 0) {
        d->mb_addr = d->mbw * d->mbh;
        return;
    }
    for (block = 0; block < 6; block++)
        if (cbp & (0x20 >> block))
            if (decode_block(d, block, intra) < 0) {
                d->mb_addr = d->mbw * d->mbh;
                return;
            }
}

static void decode_slice(Mpeg2Dec *d, int row)
{
    int code;
    d->slice_first = 1;
    d->mb_addr = row * d->mbw - 1;
    d->mv[0][0] = d->mv[0][1] = d->mv[1][0] = d->mv[1][1] = 0;
    reset_dc(d);
    code = (int)readb(d, 5);
    d->qscale = d->qscale_type ? nonlinear_q[code] : code * 2;
    while (readb(d, 1))
        skipb(d, 8);                            /* slice extension / extra bits */
    do {
        decode_macroblock(d);
    } while (d->mb_addr < d->mbw * d->mbh - 1 && peek(d, 23) != 0);
}

/* ---- pictures -------------------------------------------------------------- */
/* decode the picture whose start code is at es[start]; bytes up to `end`. */
static void decode_picture(Mpeg2Dec *d, size_t start, size_t end)
{
    size_t p = start + 4;
    int free_buf;

    d->b = d->es;
    d->bend = end * 8;
    d->bpos = p * 8;
    skipb(d, 10);                               /* temporal reference */
    d->ptype = (int)readb(d, 3);
    skipb(d, 16);                               /* vbv delay */
    if (d->ptype == 2 || d->ptype == 3)
        skipb(d, 4);                            /* full_pel + f_code (MPEG-1 only; ignored) */
    if (d->ptype == 3)
        skipb(d, 4);
    d->have_pic_ext = 0;
    d->pic_struct = 3;
    d->fpfd = 1;
    d->qscale_type = 0;
    d->intra_vlc = 0;
    d->dc_prec = 0;
    d->conceal = d->alt_scan = 0;
    if (!d->have_seq || d->ptype < 1 || d->ptype > 3)
        return;

    if ((d->ptype == 1 || d->ptype == 2) && d->bwd >= 0)
        d->fwd = d->bwd;                        /* an I/P picture predicts from the last anchor */
    /* the buffer to decode into: one that is neither reference */
    for (free_buf = 0; free_buf < 3; free_buf++)
        if (free_buf != d->fwd && free_buf != d->bwd)
            break;
    d->cur = free_buf;

    /* extensions and slices */
    {
        long sc;
        size_t q = start + 4;
        while ((sc = find_sc(d, q)) >= 0 && (size_t)sc < end) {
            int code = d->es[sc + 3];
            size_t body = (size_t)sc + 4;
            if (code == 0xB5) {
                d->bpos = body * 8;
                parse_extension(d, 1);
            } else if (code >= 1 && code <= 0xAF) {
                if (d->bwd < 0 && d->ptype != 1)
                    return;                     /* nothing to predict from */
                if (d->ptype == 3 && d->fwd < 0)
                    return;
                if (code - 1 < d->mbh) {
                    d->bpos = body * 8;
                    decode_slice(d, code - 1);
                }
            }
            q = body;
        }
    }
}

static int decode_next_picture(Mpeg2Dec *d, const Mpeg2Frame **out)
{
    long sc, nx;
    size_t start, end;

    /* skip headers up to the next picture */
    for (;;) {
        sc = find_sc(d, d->pos);
        if (sc < 0)
            return 0;
        if (d->es[sc + 3] == 0x00)
            break;
        if (d->es[sc + 3] == 0xB3) {
            /* need the whole header (and its extensions) before parsing */
            if (!d->flushing && d->es_len < (size_t)sc + 4 + 140)
                return 0;
            d->b = d->es;
            d->bend = d->es_len * 8;
            d->bpos = ((size_t)sc + 4) * 8;
            parse_sequence_header(d);
        } else if (d->es[sc + 3] == 0xB5 && !d->have_seq) {
            /* stray extension */
        } else if (d->es[sc + 3] == 0xB5) {
            d->b = d->es;
            d->bend = d->es_len * 8;
            d->bpos = ((size_t)sc + 4) * 8;
            parse_extension(d, 0);
        }
        d->pos = (size_t)sc + 4;
    }
    start = (size_t)sc;

    /* the picture ends at the next picture / sequence / GOP header */
    nx = -1;
    {
        size_t q = d->scan > start + 4 ? d->scan : start + 4;
        long s2;
        while ((s2 = find_sc(d, q)) >= 0) {
            int code = d->es[s2 + 3];
            if (code == 0x00 || code == 0xB3 || code == 0xB7 || code == 0xB8) {
                nx = s2;
                break;
            }
            q = (size_t)s2 + 4;
        }
        d->scan = q;
    }
    if (nx < 0) {
        if (!d->flushing)
            return 0;
        end = d->es_len;
    } else {
        end = (size_t)nx;
    }

    decode_picture(d, start, end);
    d->pos = end;
    d->scan = end;

    if (d->ptype == 3) {
        *out = &d->frames[d->cur];
        return 1;
    }
    if (d->ptype == 1 || d->ptype == 2) {
        int old = d->bwd;
        d->fwd = d->bwd < 0 ? d->cur : d->bwd;
        d->bwd = d->cur;
        if (old >= 0) {
            *out = &d->frames[old];
            return 1;
        }
        d->have_bwd = 1;
    }
    return -1;                                  /* decoded, nothing to show yet */
}

const Mpeg2Frame *mpeg2_next(Mpeg2Dec *d)
{
    for (;;) {
        const Mpeg2Frame *f = NULL;
        int r = decode_next_picture(d, &f);
        if (r > 0)
            return f;
        if (r == 0) {
            if (d->flushing && !d->flushed && d->bwd >= 0) {   /* last reference */
                d->flushed = 1;
                return &d->frames[d->bwd];
            }
            return NULL;
        }
    }
}
