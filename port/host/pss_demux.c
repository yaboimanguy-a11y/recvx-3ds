/* pss_demux.c: see pss_demux.h. */
#include "pss_demux.h"

#include <stdlib.h>
#include <string.h>

struct Pss {
    PssVideoFn video;
    PssAudioFn audio;
    void *user;
    uint8_t *buf;
    size_t len, cap;
    int have_info;
    PssAudioInfo info;
    int ss_header_left;     /* bytes of SShd/SSbd headers still to drop */
    int ss_started;
};

Pss *pss_create(PssVideoFn video, PssAudioFn audio, void *user)
{
    Pss *p = (Pss *)calloc(1, sizeof *p);
    p->video = video;
    p->audio = audio;
    p->user = user;
    return p;
}

void pss_destroy(Pss *p)
{
    if (!p)
        return;
    free(p->buf);
    free(p);
}

int pss_audio_info(const Pss *p, PssAudioInfo *out)
{
    if (!p->have_info)
        return 0;
    *out = p->info;
    return 1;
}

static uint32_t le32(const uint8_t *b) { return b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24); }

static double read_pts(const uint8_t *b)
{
    uint64_t v = ((uint64_t)((b[0] >> 1) & 7) << 30) | ((uint64_t)b[1] << 22) | ((uint64_t)(b[2] >> 1) << 15) |
                 ((uint64_t)b[3] << 7) | (b[4] >> 1);
    return (double)v / 90000.0;
}

/* the audio payload: [ff a0 00 00] then SShd, SSbd, then samples */
static void audio_payload(Pss *p, const uint8_t *d, size_t n, double pts)
{
    if (n < 4)
        return;
    d += 4;
    n -= 4;
    if (!p->ss_started && n >= 8 && memcmp(d, "SShd", 4) == 0) {
        uint32_t hl = le32(d + 4);
        if (n >= 8 + hl && hl >= 16) {
            p->info.codec = (int)le32(d + 8);
            p->info.rate = (int)le32(d + 12);
            p->info.channels = (int)le32(d + 16);
            p->info.interleave = hl >= 20 ? (int)le32(d + 20) : 0;
            p->have_info = 1;
            d += 8 + hl;
            n -= 8 + hl;
            if (n >= 8 && memcmp(d, "SSbd", 4) == 0) {
                d += 8;
                n -= 8;
            }
        }
    }
    p->ss_started = 1;
    if (n && p->audio)
        p->audio(p->user, d, n, pts);
}

void pss_push(Pss *p, const uint8_t *data, size_t n)
{
    size_t pos = 0;
    if (p->len + n > p->cap) {
        p->cap = (p->len + n) * 2;
        p->buf = (uint8_t *)realloc(p->buf, p->cap);
    }
    memcpy(p->buf + p->len, data, n);
    p->len += n;

    for (;;) {
        const uint8_t *b = p->buf + pos;
        size_t avail = p->len - pos;
        if (avail < 4)
            break;
        if (b[0] != 0 || b[1] != 0 || b[2] != 1) {
            pos++;
            continue;
        }
        if (b[3] == 0xBA) {                         /* pack header */
            size_t sz;
            if (avail < 14)
                break;
            sz = 14 + (b[13] & 7);
            if (avail < sz)
                break;
            pos += sz;
        } else if (b[3] == 0xB9) {                  /* end code */
            pos += 4;
        } else if (b[3] >= 0xBB) {                  /* PES-style packet with a length */
            size_t len, hl;
            if (avail < 6)
                break;
            len = ((size_t)b[4] << 8) | b[5];
            if (avail < 6 + len)
                break;
            if (b[3] == 0xE0 || b[3] == 0xBD) {
                double pts = -1.0;
                if (len >= 3) {
                    hl = b[8];
                    if ((b[7] & 0x80) && hl >= 5 && len >= 3 + 5)
                        pts = read_pts(b + 9);
                    if (len >= 3 + hl) {
                        const uint8_t *pl = b + 9 + hl;
                        size_t pn = len - 3 - hl;
                        if (b[3] == 0xE0) {
                            if (p->video)
                                p->video(p->user, pl, pn, pts);
                        } else {
                            audio_payload(p, pl, pn, pts);
                        }
                    }
                }
            }
            pos += 6 + len;
        } else {
            pos += 4;
        }
    }
    if (pos) {
        memmove(p->buf, p->buf + pos, p->len - pos);
        p->len -= pos;
    }
}
