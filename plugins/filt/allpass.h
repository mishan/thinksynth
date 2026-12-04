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

/* filt::allpass's kernel (libthink/thKernel.h): a first-order allpass,
 * out = a (in - out[-1]) + in[-1], whose coefficient follows the
 * frequency. See allpass.cpp. */

#include <math.h>

struct thkFilterAllpass
{
    float prevOut = 0, prevIn = 0;

    /* omega rounded to float before the ratio, as the plugin always has:
       a double omega is other bits. */
    static float ctl (float freq, double rate)
    {
        const float omega = M_PI * freq / rate;
        return -(1.0 - omega) / (1.0 + omega);
    }

    float tick (float a, float in)
    {
        prevOut = a * (in - prevOut) + prevIn;
        prevIn = in;
        return prevOut;
    }
};

#endif /* TH_KERNEL_FILT_ALLPASS_H */
