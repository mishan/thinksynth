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
#ifndef TH_KERNEL_MISC_DRIFT_H
#define TH_KERNEL_MISC_DRIFT_H 1

/* misc::drift's kernel (libthink/thKernel.h). Its state is the plugin's
 * state arg as it lays it out, so the plugin steps that in place. */

#include "thKernel.h"
#include "../dice.h"

/* A new target every millisecond is already a noise, and past that the
   runs are shorter than the cosine's own shape can be heard in. */
#define DRIFT_RATE_MAX 1000.0f

struct thkDrift
{
    /* Where each piece of the state lives. */
    enum { S_DICE0, S_DICE1, S_SEEDED, S_PHASE, S_FROM, S_TO, S_COUNT };
    float state[S_COUNT] = {};

    static float step (float *state, float rateIn, float depthIn, float centerIn,
                       float seedIn, float samples, uint32_t pieceSeed)
    {
        const float rate = thkClamp(rateIn, 0, DRIFT_RATE_MAX);
        const float depth = thkFinite(depthIn) ? depthIn : 0;
        const float center = thkFinite(centerIn) ? centerIn : 0;

        if (state[S_SEEDED] == 0)
        {
            thDiceSeed(&state[S_DICE0], seedIn, pieceSeed);
            state[S_FROM] = (float)(2 * thDiceNext(&state[S_DICE0]) - 1);
            state[S_TO] = (float)(2 * thDiceNext(&state[S_DICE0]) - 1);
            state[S_PHASE] = 0;
            state[S_SEEDED] = 1;
        }

        const float t = state[S_PHASE];
        const float bend = (float)(0.5 - 0.5 * cos(M_PI * t));
        const float path = state[S_FROM] +
                           (state[S_TO] - state[S_FROM]) * bend;

        const float out = center + depth * path;

        /* In float and stepped in float, for delay::chorus's reason: a
           window boundary is not an event. */
        state[S_PHASE] += rate / (float)samples;

        if (state[S_PHASE] >= 1.0f)
        {
            state[S_PHASE] -= floorf(state[S_PHASE]);
            state[S_FROM] = state[S_TO];
            state[S_TO] = (float)(2 * thDiceNext(&state[S_DICE0]) - 1);
        }

        return out;
    }

    float tick (float rate, float depth, float center, float seed,
                float samples, uint32_t pieceSeed)
    {
        return step(state, rate, depth, center, seed, samples, pieceSeed);
    }
};

#endif /* TH_KERNEL_MISC_DRIFT_H */
