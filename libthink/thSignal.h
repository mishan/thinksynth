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
 * source a float can hold, and a waveguide's tuned line and flush.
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

/* `x', or 0 if it is a NaN or under 1e-30: a loop's state otherwise
   spends its tail in subnormals, which cost a hundred times a normal
   multiply where nothing sets flush-to-zero (the browser), and holds a
   NaN for good. */
static inline float thsFlush (float x)
{
    return fabsf(x) > 1e-30f ? x : 0;
}

/* `line', `size' long, read `delay' samples before `write' through a
   first-order Thiran allpass, as delay::fdn reads its lines: the samples
   whole and whole + 1 back, whole = floor(delay - 0.5), so the fraction
   f = delay - whole stays in [0.5, 1.5) and the coefficient
   (1 - f) / (1 + f) in (-1/5, 1/3]: the pole stays well inside the unit
   circle, so what a glide leaves in the allpass dies in a few samples.
   With f in [0, 1) a whole delay is f = 0, a pole on the circle, and
   that remainder would ring at Nyquist for good. Unlike a linear read
   its gain is 1 at every frequency, so a loop decays the same at any
   fraction.

   Its delay is `delay' at low frequency; above, its phase delay drifts
   from that, which thsLoopDelay allows for. `delay' is held to
   [0.5, size - 1.5], a NaN to the bottom; a loop that reads before it
   writes slot `write' wants at least 1.5, or it reads that slot's old
   sample. */
struct thsThiran
{
    float last = 0;

    float read (const float *line, unsigned size, unsigned write, double delay)
    {
        if (!(delay >= 0.5))
            delay = 0.5;
        else if (delay > size - 1.5)
            delay = size - 1.5;

        const unsigned whole = (unsigned)floor(delay - 0.5);
        const float frac = (float)(delay - whole);
        const float eta = (1 - frac) / (1 + frac);
        const float a = line[(write + size - whole) % size];
        const float b = line[(write + size - whole - 1) % size];

        last = thsFlush(eta * a + b - eta * last);
        return last;
    }
};

/* The phase delay of thsLowpass with pole `pole' at `freqHz', in
   samples: what it adds to a loop that rings there. */
static inline double thsLowpassDelay (float pole, double freqHz, double rate)
{
    const double w = 2 * M_PI * freqHz / rate;

    return atan2(pole * sin(w), 1 - pole * cos(w)) / w;
}

/* The delay to read a thsThiran line at so that its loop rings at
   `freqHz', below a third of `rate': the period less `lagSamples', the
   phase delay of the rest of the loop there. The Thiran's own phase
   delay at w is p where f = tan(w p / 2) / tan(w / 2), so f is solved
   for exactly rather than taken as p, which is over a cent sharp near
   E7 at 44.1 kHz. A loss that falls steeply at the fundamental also
   pulls the loop flat by its damping, which this leaves to the caller.

   One section reaches phase delays short of a whole sample's span, so a
   narrow band either side of each half sample is out of reach -- at
   2 kHz and 44.1 kHz, 0.015 of a sample -- and a period in it gets the
   nearer edge. */
static inline double thsLoopDelay (double freqHz, double rate, double lagSamples)
{
    const double w = 2 * M_PI * freqHz / rate;
    const double t = tan(w / 2);
    const double want = rate / freqHz - lagSamples;
    const double whole = floor(want - 0.5);
    const double frac = tan(w * (want - whole) / 2) / t;

    if (frac >= 0.5 && frac < 1.5)
        return whole + frac;

    /* Between the top of the section below the half sample at k + 0.5
       and the bottom of the one above it. */
    const double k = frac < 0.5 ? whole : whole + 1;
    const double below = k - 1 + 2 * atan(1.5 * t) / w;
    const double above = k + 2 * atan(0.5 * t) / w;

    return want - below < above - want ? nextafter(k + 0.5, 0.0) : k + 0.5;
}

#endif /* TH_SIGNAL_H */
