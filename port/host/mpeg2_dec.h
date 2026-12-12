/* mpeg2_dec.h: a small MPEG-2 video decoder for the game's movies (MP@ML,
 * 4:2:0, frame pictures; I/P/B).  Written for the port; the VLC tables come
 * from mpeg2_tables.h.  Feed it the video elementary stream, take frames in
 * display order. */
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int width, height;          /* display size */
    int stride_y, stride_c;     /* plane strides (macroblock-aligned width) */
    uint8_t *y, *cb, *cr;
} Mpeg2Frame;

typedef struct Mpeg2Dec Mpeg2Dec;

Mpeg2Dec *mpeg2_create(void);
void mpeg2_destroy(Mpeg2Dec *d);

/* append video elementary-stream bytes */
void mpeg2_feed(Mpeg2Dec *d, const uint8_t *data, size_t n);

/* the next frame in display order, or NULL when more data is needed.  The
 * frame stays valid until the next call.  After the last mpeg2_feed call
 * mpeg2_flush(); then keep calling until NULL. */
const Mpeg2Frame *mpeg2_next(Mpeg2Dec *d);
void mpeg2_flush(Mpeg2Dec *d);

/* sequence info (valid once a frame was returned or the header was seen) */
int mpeg2_width(const Mpeg2Dec *d);
int mpeg2_height(const Mpeg2Dec *d);
double mpeg2_framerate(const Mpeg2Dec *d);

/* non-zero if a stream used a feature this decoder does not implement
 * (field pictures, alternate scan, field DCT/prediction ...); 0 when clean */
int mpeg2_unsupported(const Mpeg2Dec *d);
