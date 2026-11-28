/*
 * Copyright (C) 2004-2026 The thinksynth authors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General
 * Public License for more details.
 *
 * You should have received a copy of the GNU General
 * Public License along with this program; if not, write to the
 * Free Software Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#ifndef TH_SIGNAL_H
#define TH_SIGNAL_H 1

/* The small pieces of signal work plugins share: a delay line read
 * between samples, one-pole filters, a DC blocker, a resonator, a noise
 * source a float can hold.
 *
 * Not thKernel.h's: a kernel is what a compiled voice runs on a small
 * float FPU, and keeps that lean; these are free to use double where
 * precision needs it, and a kernel never includes them.
 *
 * Each is the statement its plugins wrote, one expression and in their
 * order, so a plugin moved onto it renders the same to the bit -- clang
 * on arm64 contracts a multiply and an add within one statement, so a
 * body split into temporaries could round otherwise there. Two that look
 * alike but round differently (thsLowpass, thsFollow) are kept apart and
 * named for their form.
 */

#include <stdint.h>

#include "thMath.h"

/* `line', `size' long, read `delay' samples before `write', linearly
   between the two samples either side; the ring wraps at both ends. */
static inline float thsReadLine (const float *line, unsigned size,
                                 unsigned write, float delay)
{
    const float at = (float)write - delay;
    const float base = floorf(at);
    const float frac = at - base;
    const long i = (long)base;
    const unsigned a = (unsigned)(((i % (long)size) + (long)size) % (long)size);
    const unsigned b = a + 1 < size ? a + 1 : 0;

    return line[a] + (line[b] - line[a]) * frac;
}

/* A one-pole's pole for a corner at `hz'. */
static inline float thsPole (float hz, float rate)
{
    return expf(-2 * (float)M_PI * hz / rate);
}

/* One step of a one-pole low-pass, from `y' toward `x', written with the
   pole: the next y. */
static inline float thsLowpass (float y, float x, float pole)
{
    return (1 - pole) * x + pole * y;
}

/* The same step written with its complement, k = 1 - pole: y moves the
   share `k' of the way to `x'. Rounds differently from thsLowpass, so a
   plugin keeps whichever it was written with. */
static inline float thsFollow (float y, float x, float k)
{
    return y + (x - y) * k;
}

/* A DC blocker: a zero at DC and a pole just inside it. */
struct thsDcBlock
{
    float in = 0, out = 0;

    float tick (float x, float pole)
    {
        out = x - in + pole * out;
        in = x;
        return out;
    }
};

/* The 24-bit LCG: its whole cycle of 2^24 states, each held exactly by a
   float, so a plugin keeps it in its float state between windows. */
struct thsLcg24
{
    uint32_t state = 0x2545F4u;

    /* Step, and the new state as white noise in [-1, 1). */
    float white ()
    {
        state = (state * 1103515245u + 12345u) & 0xFFFFFFu;
        return (float)state / (float)0x800000 - 1;
    }
};

/* A two-pole resonator at `fl', its static gain held to `g': its
   coefficients in double -- at a low note and a high rate cos(w) is so
   near 1 that float rounding moves the pole by tens of cents -- and its
   state in float, as a plugin keeps it between windows. */
struct thsResonator
{
    float y1 = 0, y2 = 0;
    double a1 = 0, a2 = 0, gain = 0;

    void set (float fl, float q, float g, float rate)
    {
        const double r = exp(-M_PI * fl / q / rate);

        a1 = -2 * r * cos(2 * M_PI * fl / rate);
        a2 = r * r;
        gain = g * (1 + a1 + a2);
    }

    float tick (float x)
    {
        const float y = (float)(gain * x - a1 * y1 - a2 * y2);

        y2 = y1;
        y1 = y;
        return y;
    }
};

#endif /* TH_SIGNAL_H */
