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
#ifndef TH_KERNEL_MISC_SLEW_H
#define TH_KERNEL_MISC_SLEW_H 1

/* misc::slew's kernel (libthink/thKernel.h): a one-pole lag, `time'
 * samples to cover 63% of a step. */

#include "thKernel.h"

struct thkSlew
{
    /* The lagged value, and whether it means anything yet. */
    float y = 0;
    bool primed = false;

    /* What each sample moves toward the input. */
    static float ctl (float time)
    {
        return time >= 1 ? (float)(1.0 - exp(-1.0 / (double)time)) : 1.0f;
    }

    float tick (float k, float x)
    {
        /* The first sample of this voice, and the restart after a bad one:
           both are a lag with no history, and a lag with no history has
           caught up. Otherwise one non-finite sample would be read back for
           ever, since here the state is the output. */
        if (!primed || !thkFinite(y))
        {
            y = thkFinite(x) ? x : 0;
            primed = true;
        }
        else if (k == 1)
            y = x;
        else
            y += (x - y) * k;

        return y;
    }
};

#endif /* TH_KERNEL_MISC_SLEW_H */
