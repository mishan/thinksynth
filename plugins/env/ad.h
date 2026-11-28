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

#ifndef TH_KERNEL_AD_H
#define TH_KERNEL_AD_H 1

/* env::ad's kernel: one sample of the envelope, and whether the note still
 * sounds (libthink/thKernel.h). Times are samples; levels full scale. */

#include "thKernel.h"

struct thkAd
{
    enum { ATTACK, DECAY, DONE };

    /* The times and the peak, and a sample's share of each segment: worked
       out once while they hold still, since a division is the slowest
       thing a small FPU does. */
    struct Ctl
    {
        float a, d, peak;
        float perA, perD;       /* 1 / a, 1 / d, or 0 for none */
    };

    static Ctl ctl (float a, float d, float p)
    {
        return { a, d, p == 0 ? 1 : p, a > 0 ? 1 / a : 0, d > 0 ? 1 / d : 0 };
    }

    uint32_t position = 0;
    int   phase = ATTACK;

    float tick (const Ctl &c, float reset, float &play)
    {
        const float a = c.a, d = c.d, peak = c.peak;

        if (reset > 0)
        {
            position = 0;
            phase = a == 0 ? DECAY : ATTACK;
        }
        /* A segment of no samples completes at once rather than dividing
           by its own length. */
        if (phase == ATTACK && a <= 0)
        {
            phase = DECAY;
            position = 0;
        }
        if (phase == DECAY && d <= 0)
        {
            phase = DONE;
            position = 0;
        }

        /* Each half is half a sine: up from the trough, down from the
           crest. */
        float out = 0;

        play = phase != DONE;
        if (phase == ATTACK)
        {
            out = (thkSin2pi((position++ * c.perA - 0.5f) * 0.5f) + 1) * (peak * 0.5f);
            if (position >= a)
            {
                phase = DECAY;
                position = 0;
            }
        }
        else if (phase == DECAY)
        {
            out = (thkSin2pi((position++ * c.perD + 0.5f) * 0.5f) + 1) * (peak * 0.5f);
            if (position >= d)
                phase = DONE;
        }
        else if (reset > 0)
        {
            position = 0;
            phase = ATTACK;
        }
        return out;
    }

    /* tick() looping, which env::ad's `loop' asks for: at the end of the
       decay the attack again, at once, with `cycle' 1 for that last
       sample, and `play' never down; a loop raised after the envelope had
       finished starts it again. A time that is not a number has none, and
       times of none are held to a sample each, so a cycle is two samples
       at the least. Not what the voice compiler emits: it refuses a
       looping env::ad. */
    float tickLoop (Ctl c, float reset, float &play, float &cycle)
    {
        const float a = thkFinite(c.a) && c.a > 0 ? c.a : 0;
        const float d = thkFinite(c.d) && c.d > 0 ? c.d : 0;

        c = ctl(a, d, c.peak);

        if ((a > 0 ? ceilf(a) : 0) + (d > 0 ? ceilf(d) : 0) < 2)
            c = ctl(1, 1, c.peak);

        /* The attack again; tick() skips it on a sample whose own `a' is
           none. */
        if (phase == DONE)
        {
            phase = ATTACK;
            position = 0;
        }

        const float out = tick(c, reset, play);

        /* The cycle ends on its last sample: the decay's, or with no decay
           the attack's, not a silent sample after it. */
        cycle = phase == DONE || (phase == DECAY && position == 0 && c.d <= 0);
        /* A decay cut to none partway through ends in tick() as a one-shot
           does, play down; looping, the cycle just starts again. */
        play = 1;

        if (cycle > 0)
        {
            phase = ATTACK;
            position = 0;
        }

        return out;
    }

    /* `n' samples of tick() with the same reset, the same bits: each half
       a loop of its own arithmetic, silence once done, and tick() itself
       for a reset and times of none. */
    void run (const Ctl &c, float reset, int n, float *out, float *play)
    {
        for (int i = 0; i < n;)
        {
            if (reset > 0)
            {
                out[i] = tick(c, reset, play[i]);
                i++;
            }
            else if (phase == ATTACK && c.a > 0)
                for (; i < n && phase == ATTACK; i++)
                {
                    out[i] = (thkSin2pi((position++ * c.perA - 0.5f) * 0.5f) + 1) *
                             (c.peak * 0.5f);
                    play[i] = 1;
                    if (position >= c.a)
                    {
                        phase = DECAY;
                        position = 0;
                    }
                }
            else if (phase == DECAY && c.d > 0)
                for (; i < n && phase == DECAY; i++)
                {
                    out[i] = (thkSin2pi((position++ * c.perD + 0.5f) * 0.5f) + 1) *
                             (c.peak * 0.5f);
                    play[i] = 1;
                    if (position >= c.d)
                        phase = DONE;
                }
            else if (phase == DONE)
                for (; i < n; i++)
                {
                    out[i] = 0;
                    play[i] = 0;
                }
            else
            {
                out[i] = tick(c, reset, play[i]);
                i++;
            }
        }
    }
};

#endif /* TH_KERNEL_AD_H */
