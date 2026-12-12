/* wave_port.h: C versions of the two VU0 blocks in bhObj005 (objitm.c), the
 * water-surface wave effect (RECVX_PORT). Recovered from the MIPS asm and
 * vsm/ps2_vu0.vsm (VU0_WAVE_INIT / VU0_WAVE_CALC).
 *
 * The wave grid is wt_zp floats per row. Each model vertex (32 bytes: position
 * then normal) had its position x/z replaced by a pointer to its grid cell
 * (bhObj005, case 0); orig.y keeps the rest height.
 * Every frame updates half the vertices: with j = frame & 1,
 *   j == 0: vertex 0 y; then pairs (1,2) (3,4) ... as (normal, y)
 *   j == 1: pairs (0,1) (2,3) ... as (normal, y)
 * for nb/2 pairs (minus one when j == 0), exactly as the original loop counts. */
#pragma once

#include <math.h>

/* orig/out: first vertex of the wave model's copy (past the 0x40 header). */
static inline void wave_update_vertices(int nb, const unsigned char *orig, unsigned char *out,
                                        int j, int zp)
{
    int pairs = nb >> 1;
    int v = 0;

    if (j == 0) {
        const float *cell = *(float *const *)orig;
        *(float *)(out + 4) = *(const float *)(orig + 4) + *cell;
        v = 1;
        pairs--;
    }

    for (; pairs > 0; pairs--, v += 2) {
        const float *c = *(float *const *)(orig + v * 32);
        float dx = c[zp] - c[-zp];      /* neighbour in x (rows) */
        float dz = c[1] - c[-1];        /* neighbour in z (columns) */
        float *n = (float *)(out + v * 32 + 16);
        float q = 1.0f / (fabsf(dx) + 2.0f + fabsf(dz));

        n[0] = -dx * q;                 /* normal.w is left as copied */
        n[1] = -2.0f * q;
        n[2] = -dz * q;

        {
            const float *c1 = *(float *const *)(orig + (v + 1) * 32);
            *(float *)(out + (v + 1) * 32 + 4) = *(const float *)(orig + (v + 1) * 32 + 4) + *c1;
        }
    }
}

/* every grid cell sinks by 0.2 per frame, not below 0. The original only
 * processes whole groups of 16 cells (its tail loop exits at once). */
static inline void wave_decay_grid(float *grid, int nbpt)
{
    int n = (nbpt >> 4) << 4;
    int i;
    for (i = 0; i < n; i++) {
        float h = grid[i] - 0.2f;
        grid[i] = h > 0.0f ? h : 0.0f;
    }
}
