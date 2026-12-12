/* pss_demux.h: MPEG-2 program stream demuxer for the game's .PSS movies.
 * Video is stream 0xE0; audio is private stream 1 (0xBD) carrying Sony SS2
 * PCM (an "SShd"/"SSbd" header, then 16 bit samples interleaved in blocks).
 * Push file bytes in any chunk size; callbacks get the payloads. */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int codec;          /* SShd codec: 1 = 16 bit PCM */
    int rate, channels, interleave;
} PssAudioInfo;

typedef struct Pss Pss;
typedef void (*PssVideoFn)(void *user, const uint8_t *data, size_t n, double pts);
typedef void (*PssAudioFn)(void *user, const uint8_t *data, size_t n, double pts);

Pss *pss_create(PssVideoFn video, PssAudioFn audio, void *user);
void pss_destroy(Pss *p);
void pss_push(Pss *p, const uint8_t *data, size_t n);
/* the SS2 header, once seen (returns 0 until then) */
int pss_audio_info(const Pss *p, PssAudioInfo *out);
