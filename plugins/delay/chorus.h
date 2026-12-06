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
#ifndef TH_KERNEL_DELAY_CHORUS_H
#define TH_KERNEL_DELAY_CHORUS_H 1

/* delay::chorus's kernel (libthink/thKernel.h). The line is the
 * caller's, but the kernel grows it, keeping its history, so `step' takes
 * what resizes it. */

#include "thKernel.h"
#include <algorithm>
#include <vector>

/* A chorus is a slow wobble on a short line: the rate is a fraction of a
   hertz to a few, the delay is a handful of milliseconds, and the depth
   is a fraction of the delay. Past those it is a vibrato, a doubler or a
   flanger -- all worth having and none of them this -- so the numbers
   are declared and not enforced. The line's own ceiling is, because
   `delay' and `depth' size an allocation. */
#define CHORUS_RATE_MAX   10.0f
#define CHORUS_TAPS_MAX   3

/* Where the feedback stops.
 *
 * The loop's gain at a comb peak is 1/(1 - |feedback|), so 1 is a comb that
 * does not converge: the ringing at the peaks grows until the window guard
 * catches it. 0.95 is a peak twenty times the input, which is already more
 * resonance than a flanger is usually asked for, and it is a number the
 * arithmetic can hold. */
#define CHORUS_FEEDBACK_MAX 0.95f

/* The LFO is exact once every CHORUS_STEP samples and a straight line
   between: a sine is half of what a tap costs, and at the top rate and
   44.1 kHz a line 16 samples long is off by under 1e-4 of the depth. The
   line is carried in `state' and not restarted each window, so the
   window's length cannot be heard. */
#define CHORUS_STEP 16

/* [0] the write head, [1] the LFO's phase in turns, [2] samples left on
   the line, [3] the taps it was drawn for, then each tap's sine and its
   step a sample. */
#define CHORUS_STATE (4 + 2 * CHORUS_TAPS_MAX)

struct thkChorus
{
    /* What CHORUS_STATE holds, in its order. */
    unsigned int at = 0;
    float phase = 0;
    int left = 0, drawn = 0;
    float lfo[CHORUS_TAPS_MAX] = {}, slope[CHORUS_TAPS_MAX] = {};

    /* One sample on `buffer', `len' long; resize(n) makes it n long,
       keeping what it held, and returns where it now is. */
    template<class Resize>
    float step (float *buffer, unsigned int len, Resize resize, float in,
                float rateIn, float depthIn, float delayIn, float mixIn,
                float tapsIn, float phaseIn, float feedbackIn, unsigned int samples)
    {
        const float rate = thkFinite(rateIn) ? rateIn : 0;
        const float mix = thkClamp(mixIn, 0, 1);
        const float depth = thkClamp(depthIn, 0, (float)samples / 4);
        const float delay = thkClamp(delayIn, 0, (float)samples / 4);
        const int taps = (int)thkClamp(tapsIn, 1, CHORUS_TAPS_MAX);
        const float offset = thkClamp(phaseIn, 0, 1);
        /* thkClampMag and not thkClamp: the inert end of a signed gain is
           the middle, not the bottom. thkClamp answers a non-finite with
           `lo', which here is -0.95 -- the loudest inverted comb the node
           has -- and the line is its own input, so one NaN on the arg would
           stay in it. delay::allpass clamps its `gain' the same way. */
        const float feedback = thkClampMag(feedbackIn, CHORUS_FEEDBACK_MAX);
        float wet = 0;

        /* The line has to hold the furthest any tap can reach, plus the
           sample the interpolation reads beyond it and the one being
           written. */
        const unsigned int want = (unsigned int)(delay + depth) + 3;

        /* Grown keeping what it held: the sample `k' back from the write
           head is still `k' back. A line of one is a prototype's
           placeholder and is not history. */
        if (want > len)
        {
            const unsigned int had = len > 1 ? len : 0;
            buffer = resize(want);
            if (had)
                std::rotate(buffer, buffer + at % had, buffer + had);
            memmove(buffer + (want - had), buffer, had * sizeof(float));
            memset(buffer, 0, (want - had) * sizeof(float));
            len = want;
            at = 0;
        }

        if (at >= len)
            at = 0;

        /* A change in the number of taps redraws at once, since a tap that
           was not running has no line to be on. */
        if (left <= 0 || taps != drawn)
        {
            const double ahead = (double)(rate / (float)samples) * CHORUS_STEP;

            for (int t = 0; t < taps; t++)
            {
                /* Across half the cycle -- see the head for why not all
                   of it. One tap is a doubler, two is the sound the name
                   is for, three is a section. */
                const double turn = (double)phase + (double)offset +
                                    (double)t / (2 * taps);

                lfo[t] = (float)thSinTurns(turn);
                slope[t] = (float)((thSinTurns(turn + ahead) - lfo[t]) /
                                   CHORUS_STEP);
            }

            left = CHORUS_STEP;
            drawn = taps;
        }

        /* A knob at zero is a graph paying for nothing. The line is
           still written and the LFO still turns -- so the knob can come
           up mid-note onto a line with something in it, rather than
           onto a fresh silence -- and only the reading is skipped.
           `feedback' needs the taps whatever `mix' says: what it writes
           into the line is what makes the next window's comb. */
        for (int t = 0; t < taps && (mix > 0 || feedback != 0); t++)
        {
            double back = delay + (double)(depth * lfo[t]);
            unsigned int whole;
            float frac, a, b;

            /* A tap at the write head reads what is being written and a
               tap past the end of the line reads what has not happened
               yet; both land on the nearest sample that has. */
            if (!(back >= 1.0))
                back = 1.0;

            if (back > (double)(len - 2))
                back = len - 2;

            whole = (unsigned int)back;
            frac = (float)(back - whole);

            /* `whole' is 1 to len - 2 and `at' under len, so a wrap is one
               compare where a division was two a tap a sample. */
            {
                const unsigned int ia = at >= whole ? at - whole
                                                    : at + len - whole;

                a = buffer[ia];
                b = buffer[ia == 0 ? len - 1 : ia - 1];
            }

            /* Between the two, which is the whole effect: the fraction
               is where the pitch shift lives. */
            wet += a + (b - a) * frac;
        }

        wet /= taps;

        /* Read first, then written: every tap is at least one sample back,
           so the order does not move a sample at `feedback = 0' -- and at
           anything else this is the loop, the taps' average added to what
           is coming in.

           Guarded, because the line is its own input from here: one sample
           that is not a number would otherwise circulate for as long as the
           note lasts. */
        {
            const float back = in + feedback * wet;

            buffer[at] = thkFinite(back) ? back : 0;
        }

        const float out = in + (wet - in) * mix;

        at = at + 1 == len ? 0 : at + 1;
        phase += rate / (float)samples;

        for (int t = 0; t < taps; t++)
            lfo[t] += slope[t];

        left--;

        if (phase >= 1.0f || phase < 0.0f)
            phase -= floorf(phase);

        return out;
    }

    /* A compiled voice's: its line a vector, which grows here, allocating,
       unless it was reserved. The voice's prime() reserves the longest line
       its rate allows; the engine calls it at bind, and a standalone voice's
       caller calls it after bind(), before rendering on a real-time thread. */
    float tick (std::vector<float> &line, float in, float rate, float depth,
                float delay, float mix, float taps, float offset, float feedback,
                unsigned int samples)
    {
        return step(line.data(), line.size(), [&](unsigned int n) {
            line.resize(n);
            return line.data();
        }, in, rate, depth, delay, mix, taps, offset, feedback, samples);
    }
};

#endif /* TH_KERNEL_DELAY_CHORUS_H */
