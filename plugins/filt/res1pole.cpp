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

/* A resonant low-pass whose passband stays at unity whatever the resonance:
 * the resonance adds a peak near the corner and does nothing else.
 *
 * The node is called a one-pole and has been since before this file, but
 * what it is measured to do is two poles' worth -- a slope that approaches
 * 12 dB an octave -- and what is here is the two-pole that does it: the
 * trapezoidal state-variable filter filt::svf uses (Zavalishin's
 * topology-preserving transform), its low-pass output only, with two
 * mappings fitted to the measurements in docs/cleanroom/SPEC.md:
 *
 *   - Q = 0.54 / (1 - res). 0.54 at a res of 0 is a little over the 0.5
 *     of two coincident real poles -- no peak, a corner at 0.72 of the
 *     natural frequency -- and each halving of 1 - res after that doubles
 *     the peak, 34.6 dB at 0.99.
 *
 *   - the natural frequency, as a fraction of the rate,
 *     c (0.14525 + 0.08134 c - 0.10047 c^2 + 0.30868 c^3) for a `cutoff'
 *     of c: a least-squares cubic through the ten measured corners, read
 *     back through the response at Q = 0.54. It runs from 0.145 c at the
 *     bottom, the slope of the measured curve there, to 0.43 at a cutoff of
 *     1.
 *
 * How both were fitted is in docs/cleanroom/LOG.md. The transform's tan()
 * prewarp makes the natural frequency exact at every setting, and the
 * state stays bounded for any positive damping, so the only clamps are the
 * ones that keep the arithmetic defined.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "think.h"

#define CUTOFF_MAX 0.999f
#define RES_MAX    0.999f

/* Q at a res of 0, and so the damping 1/Q = (1 - res) / R1_Q0. */
#define R1_Q0 0.54

/* The natural frequency's ceiling, as a fraction of the rate; the fitted
   curve tops out under it. */
#define FREQ_CEIL 0.45

#define R1_FLUSH 1e-30f

enum {OUT_ARG, INOUT_BUFFER, IN_ARG, IN_CUTOFF, IN_RES, ARGS_LAST};
std::atomic<int> args[ARGS_LAST];

static const char desc[] = "Resonant 1-pole LPF";
thPlugin::State    mystate = thPlugin::ACTIVE;

void module_cleanup (thPlugin *plugin)
{
}

int module_init (thPlugin *plugin)
{
    plugin->setDesc (desc);
    plugin->setState (mystate);

    args[OUT_ARG] = plugin->regArg("out", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_ARG], "Filtered signal");
    plugin->setArgUnits(args[OUT_ARG], "full scale");

    args[INOUT_BUFFER] = plugin->regArg("buffer", thPlugin::ARG_STATE);

    args[IN_ARG] = plugin->regArg("in", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_ARG], "Signal in");
    plugin->setArgRange(args[IN_ARG], TH_MIN, TH_MAX);
    plugin->setArgUnits(args[IN_ARG], "full scale");

    args[IN_CUTOFF] = plugin->regArg("cutoff", thPlugin::ARG_IN);
    plugin->setArgSmooth(args[IN_CUTOFF], TH_SMOOTH_MS);
    plugin->setArgDesc(args[IN_CUTOFF],
                       "Cutoff, 0 to 1 -- a fraction of the sample rate, not "
                       "hertz");
    plugin->setArgRange(args[IN_CUTOFF], 0, CUTOFF_MAX);
    plugin->setArgUnits(args[IN_CUTOFF], "fraction of the rate");

    args[IN_RES] = plugin->regArg("res", thPlugin::ARG_IN);
    plugin->setArgSmooth(args[IN_RES], TH_SMOOTH_MS);
    plugin->setArgDesc(args[IN_RES],
                       "Resonance, 0 to 1; 1 is self-oscillation and is the "
                       "edge of the stable region, so it is clamped short");
    plugin->setArgRange(args[IN_RES], 0, RES_MAX);

    return 0;
}

/* The natural frequency for a `cutoff', as a fraction of the rate. */
static inline double naturalFrac (double c)
{
    const double f = c * (0.14525 + c * (0.08134 + c * (-0.10047 +
                                                        c * 0.30868)));

    return f > FREQ_CEIL ? FREQ_CEIL : f;
}

static void coefficients (float cut, float res, float *a1, float *a2,
                          float *a3)
{
    const double g = tan(M_PI * naturalFrac(thClampArg(cut, 0.0f,
                                                       CUTOFF_MAX)));
    const double kk = (1.0 - thClampArg(res, 0.0f, RES_MAX)) / R1_Q0;
    const double d = 1.0 / (1.0 + g * (g + kk));

    *a1 = (float)d;
    *a2 = (float)(g * d);
    *a3 = (float)(g * g * d);
}

static inline float clip (float x)
{
    return x > TH_MAX ? TH_MAX : (x < TH_MIN ? TH_MIN : x);
}

static inline float flush (float x)
{
    return fabsf(x) < R1_FLUSH ? 0.0f : x;
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    float *out = mod->getArg(node, args[OUT_ARG])->allocate(windowlen);
    thArg *inout_buffer = mod->getArg(node, args[INOUT_BUFFER]);
    thArg *in_arg = mod->getArg(node, args[IN_ARG]);
    thArg *in_cutoff = mod->getArg(node, args[IN_CUTOFF]);
    thArg *in_res = mod->getArg(node, args[IN_RES]);
    float *buffer;
    float ic1, ic2;
    float a1 = 0, a2 = 0, a3 = 0, lastCut = 0, lastRes = 0;
    bool have = false;
    unsigned int i;

    /* The two integrators' states. */
    ic1 = (*inout_buffer)[0];
    ic2 = (*inout_buffer)[1];
    buffer = inout_buffer->allocate(2);

    if (!thIsFinite(ic1) || !thIsFinite(ic2))
        ic1 = ic2 = 0;

    for (i = 0; i < windowlen; i++)
    {
        const float x = thClampMag((*in_arg)[i], TH_MAX);
        const float cut = (*in_cutoff)[i];
        const float res = (*in_res)[i];
        float v1, v2, v3;

        if (!have || cut != lastCut || res != lastRes)
        {
            coefficients(cut, res, &a1, &a2, &a3);
            lastCut = cut;
            lastRes = res;
            have = true;
        }

        v3 = x - ic2;
        v1 = a1 * ic1 + a2 * v3;
        v2 = ic2 + a2 * ic1 + a3 * v3;

        ic1 = flush(2.0f * v1 - ic1);
        ic2 = flush(2.0f * v2 - ic2);

        out[i] = clip(v2);
    }

    buffer[0] = ic1;
    buffer[1] = ic2;

    return 0;
}
