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

#ifndef TH_KERNEL_FILT_ALLPASS_H
#define TH_KERNEL_FILT_ALLPASS_H 1

/* filt::allpass's kernel (libthink/thKernel.h), shared by the plugin and
 * the compiled units dspcompile writes. See allpass.cpp. */

#include <math.h>

#include "thKernel.h"

struct thkFilterAllpass
{
    /* How near Nyquist and how near 0 Hz `freq' may be; see allpass.cpp
       for why these. */
    static constexpr float FREQ_CEIL = 0.49f, FREQ_FLOOR_HZ = 1.0f;

    /* The input and the output are held to this only so that 3e38 cannot
       carry the state to infinity. An allpass overshoots its input, by up
       to 1 + 2 |a|, so full scale is no bound for it: a dozen in a row
       can turn a full-scale signal into 3^12, half of this. */
    static constexpr float HEADROOM = 1e6f;

    /* The previous input and output. */
    float x1 = 0, y1 = 0;

    /* The coefficient for `freq' Hz at `rate' samples a second. In double,
       as the plugin has always worked it out: once a control period, so
       the cost is nothing, and a float w would move every render. */
    static float ctl (float freq, double rate)
    {
        const float f = thkClamp(freq, FREQ_FLOOR_HZ, FREQ_CEIL * (float)rate);
        const double w = M_PI * f / rate;

        return (float)((w - 1.0) / (w + 1.0));
    }

    /* A state under this is no sound, and not a denormal to crawl through. */
    static float flush (float x) { return fabsf(x) < 1e-30f ? 0 : x; }

    /* One sample through, given the coefficient ctl() made. */
    float tick (float a, float in)
    {
        const float x = thkClampMag(in, HEADROOM);
        const float y = thkClampMag(a * x + x1 - a * y1, HEADROOM);

        x1 = x;
        y1 = flush(y);
        return y;
    }
};

#endif /* TH_KERNEL_FILT_ALLPASS_H */
