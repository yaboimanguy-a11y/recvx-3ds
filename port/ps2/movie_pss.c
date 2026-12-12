/* movie_pss.c: the game's movie player, replaced (the port's version of
 * ps2_sfd_mw.c's libmpeg / IPU / IOP-audio chain).
 *
 * The game talks to a player object through MWPLY's function table
 * (mwwrap.c: Create, StartFname, GetStat, Pause, SetOutVol, Stop, Destroy)
 * and calls mwPlyExecServer() once per frame.  Here:
 *   - the .PSS file is read from the user's disc image in 64 KB pieces
 *     (disc.c) and split by pss_demux.c;
 *   - the MPEG-2 video is decoded by mpeg2_dec.c, the frame due now is
 *     converted to RGBA and drawn through the GS emulation (gs_draw_picture)
 *     over the rectangle the game set with mwPlySetDispPos / SetDispSize;
 *   - the 48 kHz PCM audio (two channels in 512 byte blocks) goes to a
 *     platform sound stream, which is also the clock the video follows.
 * Movie status as the game expects: 1 preparing, 2 playing, 3 finished. */
#include "types.h"
#include "mwwrap.h"
#include "ps2_sfd_mw.h"
#include "ps2_MovieFunc.h"
#include "plat.h"
#include "disc.h"

#include "mpeg2_dec.h"
#include "pss_demux.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef __typeof__(*(MWPLY)0) MwPlyObj;
typedef __typeof__(*((MWPLY)0)->vtbl) MwPlyVtbl;

void gs_draw_picture(const uint32_t *rgba, int w, int h, float x0, float y0, float x1, float y1);

#define CHUNK_SECTORS 32u
#define SECTOR 2048u

typedef struct {
    int active;
    int stat;                       /* MWE_PLY_STAT as the game sees it */
    int paused;
    unsigned lsn, left;             /* disc position, sectors still to read */
    Pss *pss;
    Mpeg2Dec *dec;
    PssAudioInfo ai;
    int have_ai;
    /* audio: PCM bytes as demuxed (blocks of 2 * interleave bytes) */
    uint8_t *ar;
    size_t ar_len, ar_cap, ar_off;
    int stream;
    int stream_on;
    unsigned long long a_pushed;    /* frames given to the stream */
    float gain;
    /* video */
    double fps;
    unsigned long long decoded;     /* frames decoded so far */
    unsigned long long shown;       /* index of the frame in rgba, +1 (0 = none) */
    int eof, flushed, video_done;
    uint32_t *rgba;
    int w, h;
    /* clock */
    unsigned t_us, t_base_us;       /* wall clock while there is no audio clock */
    double t_acc;                   /* seconds played before the last (un)pause */
    int have_frame;
} Movie;

static Movie mv;
static MwPlyObj ply_obj;
static MwPlyVtbl ply_vtbl;

/* ---- demux callbacks -------------------------------------------------------- */
static void on_video(void *u, const uint8_t *d, size_t n, double pts)
{
    (void)u; (void)pts;
    mpeg2_feed(mv.dec, d, n);
}

static void on_audio(void *u, const uint8_t *d, size_t n, double pts)
{
    (void)u; (void)pts;
    if (mv.ar_off > (1u << 16) && mv.ar_off == mv.ar_len) {      /* all used: start over */
        mv.ar_off = mv.ar_len = 0;
    } else if (mv.ar_off > (1u << 20)) {
        memmove(mv.ar, mv.ar + mv.ar_off, mv.ar_len - mv.ar_off);
        mv.ar_len -= mv.ar_off;
        mv.ar_off = 0;
    }
    if (mv.ar_len + n > mv.ar_cap) {
        mv.ar_cap = (mv.ar_len + n) * 2;
        mv.ar = (uint8_t *)realloc(mv.ar, mv.ar_cap);
    }
    memcpy(mv.ar + mv.ar_len, d, n);
    mv.ar_len += n;
}

/* ---- disc ------------------------------------------------------------------- */
static void read_more(void)
{
    static uint8_t buf[CHUNK_SECTORS * SECTOR];
    unsigned n = mv.left < CHUNK_SECTORS ? mv.left : CHUNK_SECTORS;
    if (mv.eof)
        return;
    if (n == 0 || disc_read(mv.lsn, n, buf) != 0) {
        mv.eof = 1;
        return;
    }
    mv.lsn += n;
    mv.left -= n;
    pss_push(mv.pss, buf, (size_t)n * SECTOR);
    if (mv.left == 0)
        mv.eof = 1;
    if (!mv.have_ai && pss_audio_info(mv.pss, &mv.ai)) {
        mv.have_ai = 1;
        if (mv.stream >= 0 && mv.ai.codec == 1 && mv.ai.channels == 2 && mv.ai.interleave > 0 && mv.ai.interleave <= 4096) {
            plat_stream_format(mv.stream, 2, mv.ai.rate);
            plat_log("movie: audio %d Hz, %d channels, interleave %d\n", mv.ai.rate, mv.ai.channels, mv.ai.interleave);
        } else {
            plat_log("movie: audio format not handled (codec %d, %d ch)\n", mv.ai.codec, mv.ai.channels);
            mv.have_ai = -1;
        }
    }
}

/* audio seconds waiting in the demuxed buffer */
static double audio_ahead(void)
{
    if (mv.have_ai != 1)
        return 0.0;
    return (double)(mv.ar_len - mv.ar_off) / (double)(mv.ai.channels * 2 * mv.ai.rate);
}

/* demuxed PCM -> the sound stream, as far as it has room */
static void pump_audio(void)
{
    unsigned il, frames;
    if (mv.have_ai != 1 || mv.stream < 0)
        return;
    il = (unsigned)mv.ai.interleave;
    frames = il / 2;                    /* samples per channel in one block */
    while (mv.ar_len - mv.ar_off >= 2u * il && plat_stream_room(mv.stream) >= frames) {
        const short *l = (const short *)(mv.ar + mv.ar_off);
        const short *r = (const short *)(mv.ar + mv.ar_off + il);
        plat_stream_push(mv.stream, l, r, frames);
        mv.ar_off += 2u * il;
        mv.a_pushed += frames;
    }
}

/* ---- clock ------------------------------------------------------------------ */
static double now_s(void)
{
    if (mv.paused)
        return mv.t_acc;
    if (mv.stream_on && mv.have_ai == 1) {
        unsigned long long q = plat_stream_queued(mv.stream);
        return (double)(mv.a_pushed > q ? mv.a_pushed - q : 0) / (double)mv.ai.rate;
    }
    return mv.t_acc + (double)(plat_us() - mv.t_us) / 1e6;
}

static void freeze_clock(void)
{
    mv.t_acc = now_s();
}

/* ---- picture ---------------------------------------------------------------- */
static void to_rgba(const Mpeg2Frame *f)
{
    int x, y, w = f->width, h = f->height;
    if (!mv.rgba || mv.w != w || mv.h != h) {
        free(mv.rgba);
        mv.rgba = (uint32_t *)malloc((size_t)w * h * 4);
        mv.w = w;
        mv.h = h;
    }
    for (y = 0; y < h; y++) {
        const uint8_t *py = f->y + (size_t)y * f->stride_y;
        const uint8_t *pu = f->cb + (size_t)(y >> 1) * f->stride_c;
        const uint8_t *pv = f->cr + (size_t)(y >> 1) * f->stride_c;
        uint32_t *o = mv.rgba + (size_t)y * w;
        for (x = 0; x < w; x++) {
            int c = (py[x] - 16) * 298 + 128, d = pu[x >> 1] - 128, e = pv[x >> 1] - 128;
            int r = (c + 409 * e) >> 8, g = (c - 100 * d - 208 * e) >> 8, b = (c + 516 * d) >> 8;
            r = r < 0 ? 0 : (r > 255 ? 255 : r);
            g = g < 0 ? 0 : (g > 255 ? 255 : g);
            b = b < 0 ? 0 : (b > 255 ? 255 : b);
            o[x] = (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | 0x80000000u;
        }
    }
    mv.have_frame = 1;
}

static void draw_picture(void)
{
    if (!mv.have_frame)
        return;
    gs_draw_picture(mv.rgba, mv.w, mv.h, 0.0f, (float)mdSize.sDispY, (float)mdSize.sWidth,
                    (float)mdSize.sDispY + (float)mdSize.sHeight);
}

/* ---- the per-frame server ---------------------------------------------------- */
void port_movie_exec(void)
{
    double t;
    unsigned long long target;
    int guard;

    if (!mv.active || mv.stat == 3)
        return;

    /* keep the demuxed audio topped up */
    for (guard = 0; guard < 8 && !mv.eof && audio_ahead() < 1.0 && (mv.stat == 1 || mv.have_ai != 1 || audio_ahead() < 0.6); guard++)
        read_more();
    pump_audio();

    t = now_s();
    target = (unsigned long long)(t * mv.fps);
    if (mv.stat == 1)
        target = 0;                     /* preparing: just the first frame */

    /* decode up to the frame due now; show the last one */
    {
        const Mpeg2Frame *f = NULL;
        unsigned long long idx = 0;
        int got = 0;
        while (mv.decoded <= target && !mv.video_done) {
            f = mpeg2_next(mv.dec);
            if (!f) {
                if (!mv.eof) {
                    read_more();
                    pump_audio();
                    continue;
                }
                if (!mv.flushed) {
                    mpeg2_flush(mv.dec);
                    mv.flushed = 1;
                    continue;
                }
                mv.video_done = 1;
                break;
            }
            idx = mv.decoded++;
            got = 1;
            if (mv.fps <= 0.0)
                mv.fps = mpeg2_framerate(mv.dec) > 0.0 ? mpeg2_framerate(mv.dec) : 29.97;
            if (mv.decoded > target)
                break;                  /* the one due: convert below */
            got = 0;                    /* late: dropped without converting */
        }
        if (got && f) {
            to_rgba(f);
            mv.shown = idx + 1;
        }
    }

    if (mv.stat == 1 && mv.have_frame && (mv.have_ai != 1 || audio_ahead() > 0.2 || mv.eof)) {
        mv.stat = 2;                    /* ready: the game starts it (RestartMw) */
        pump_audio();
    }

    if (mv.stat == 2 && !mv.paused && !mv.stream_on && mv.stream >= 0) {
        mv.stream_on = 1;
        mv.t_us = plat_us();
        plat_stream_play(mv.stream, 1);
    }

    draw_picture();

    if (mv.video_done && (!mv.stream_on || mv.have_ai != 1 || plat_stream_queued(mv.stream) < 256)) {
        plat_log("movie: finished\n");
        mv.stat = 3;
    }
}

/* ---- the player object's methods --------------------------------------------- */
static void m_nop(void) {}

static void m_start(MWPLY ply, Sint8 *fname)
{
    (void)ply;
    /* the cancel button, as ps2mwPlyStartFname sets it */
    rmi.MVCancelButton = (fname && strcmp((const char *)fname, "MV_016.PSS") == 0) ? 0x800 : 0x100;
}

static void m_stop(MWPLY ply)
{
    (void)ply;
    if (mv.stream >= 0)
        plat_stream_play(mv.stream, 0);
    mv.stream_on = 0;
    if (mv.stat != 3)
        mv.stat = 3;
}

static void m_destroy(MWPLY ply)
{
    (void)ply;
    if (!mv.active)
        return;
    if (mv.stream >= 0)
        plat_stream_free(mv.stream);
    pss_destroy(mv.pss);
    mpeg2_destroy(mv.dec);
    free(mv.ar);
    free(mv.rgba);
    memset(&mv, 0, sizeof mv);
    mv.stream = -1;
}

static MWE_PLY_STAT m_stat(MWPLY ply)
{
    (void)ply;
    return (MWE_PLY_STAT)mv.stat;
}

static void m_time(MWPLY ply, Sint32 *ncount, Sint32 *tscale)
{
    (void)ply;
    /* the game's own player counted frames at 29 per "second" (ps2mwPlyGetTime) */
    *ncount = (Sint32)(now_s() * 29.0);
    *tscale = 29;
}

static void m_pause(MWPLY ply, Sint32 sw)
{
    (void)ply;
    if (!mv.active)
        return;
    if (sw && !mv.paused) {
        freeze_clock();
        mv.paused = 1;
        if (mv.stream >= 0 && mv.stream_on) {
            plat_stream_play(mv.stream, 0);
            mv.stream_on = 0;
            mv.a_pushed = 0;            /* the queue was dropped: the clock restarts from the frozen time */
        }
    } else if (!sw && mv.paused) {
        mv.paused = 0;
        mv.t_us = plat_us();
    }
}

static void m_vol(MWPLY ply, Sint32 vol)
{
    float g;
    (void)ply;
    /* 0.1 dB units, 0 .. -999 (silent), as ps2mwPlySetOutVol */
    g = vol <= -999 ? 0.0f : powf(10.0f, (float)vol / 200.0f);
    if (g > 1.0f)
        g = 1.0f;
    mv.gain = g;
    if (mv.stream >= 0)
        plat_stream_gain(mv.stream, g, g);
}

static Sint32 m_getvol(MWPLY ply)
{
    (void)ply;
    return 0;
}

MWPLY ps2mwPlyCreateSofdec(MWS_PLY_CPRM_SFD *cprm, char *fname)
{
    char path[64];
    unsigned lsn = 0, size = 0, i;
    void (**slot)(void) = (void (**)(void))&ply_vtbl;
    (void)cprm;

    m_destroy(NULL);
    memset(&mv, 0, sizeof mv);
    mv.stream = -1;

    for (i = 0; i < sizeof ply_vtbl / sizeof *slot; i++)
        slot[i] = m_nop;
    ply_vtbl.StartFname = m_start;
    ply_vtbl.Stop = m_stop;
    ply_vtbl.Destroy = m_destroy;
    ply_vtbl.GetStat = m_stat;
    ply_vtbl.GetTime = m_time;
    ply_vtbl.Pause = m_pause;
    ply_vtbl.SetOutVol = m_vol;
    ply_vtbl.GetOutVol = m_getvol;
    ply_obj.vtbl = &ply_vtbl;

    /* the game upper-cases the name and opens \MOVIE\NAME;1 */
    for (i = 0; fname && fname[i]; i++)
        if (fname[i] >= 'a' && fname[i] <= 'z')
            fname[i] -= ' ';
    snprintf(path, sizeof path, "\\MOVIE\\%s;1", fname ? fname : "");
    if (!disc_is_open() || disc_find(path, &lsn, &size) != 0) {
        plat_log("movie: %s not found on the disc: skipped\n", path);
        mv.active = 1;                  /* finishes at once, as the game expects after a movie */
        mv.stat = 3;
        mv.video_done = 1;
        return &ply_obj;
    }

    mv.dec = mpeg2_create();
    mv.pss = pss_create(on_video, on_audio, NULL);
    mv.stream = plat_stream_new();
    mv.lsn = lsn;
    mv.left = (size + SECTOR - 1) / SECTOR;
    mv.stat = 1;                        /* preparing */
    mv.gain = 1.0f;
    mv.paused = 0;
    mv.t_us = plat_us();
    mv.active = 1;
    plat_log("movie: %s (%u bytes)\n", path, size);
    return &ply_obj;
}
