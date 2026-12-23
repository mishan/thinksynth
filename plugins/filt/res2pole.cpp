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

/* Hal Chamberlin's digital state-variable filter (Musical Applications of
 * Microprocessors, 2nd ed., 1985, pp. 490-492): two integrators in a loop,
 * the low-pass output feeding back to the input and the band-pass output
 * damping it, all four responses off the same state.
 *
 *     low  += f * band
 *     high  = in - low - q * band
 *     band += f * high
 *     notch = high + low
 *
 * with f = 2 sin(pi fc / rate), which puts the resonance at fc, and q the
 * damping. `res' is read as q = 1 / (2 res): a res of 0.5 is a q of 1 (a
 * Q of 1 in the analog sense, a 1.2 dB bump at 0.7 of the cutoff), and
 * above that the peak at the cutoff is 2 res -- 12 dB at a res of 2, 24 at
 * 8 -- which is the measurement in docs/cleanroom/SPEC.md to a tenth of a
 * decibel.
 *
 * Stability. One step of the recursion is the matrix [[1, f], [-f, 1 - f^2
 * - f q]], whose determinant is 1 - f q and whose trace is 2 - f^2 - f q.
 * Both eigenvalues are inside the unit circle exactly when 0 < f q < 2 and
 * f^2 + 2 f q < 4, so for a given f the damping is bounded above by
 * q < 2/f - f/2. The cutoff is clamped to a sixth of the rate, where f is
 * 1: above it the sine mapping stops putting the peak where it is asked for
 * (the integrators' own delay pulls it about), and that bound tightens to
 * 1.5.
 *
 * Stable is not the same as well-behaved, though. The bound is where an
 * eigenvalue reaches -1, and near it the filter rings at Nyquist: the high
 * pass's gain there works out to 2 / (2 - f^2/2 - f q), which grows without
 * limit as q nears the bound (34 dB at 98% of it). So the damping is held
 * to where that gain is at most 4 (12 dB), q <= (1.5 - f^2/2) / f -- which
 * at the top cutoff is a q of 1, a res of 0.5, so every res from 0.5 up is
 * honest at every cutoff -- and to 2 (a res of 0.25, critical damping),
 * past which more damping only moves the low-pass corner down. A res too
 * small for either is clamped up to it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "think.h"

/* A sixth of the rate: f = 2 sin(pi / 6) = 1. */
#define CUTOFF_CEIL (1.0 / 6.0)

/* The bottom of the cutoff: a hertz in a rate of 44.1 kHz is f of 1.4e-4,
   integrators that move in a second rather than not at all. */
#define CUTOFF_FLOOR_HZ 1.0f

/* The least damping: a Q of 500, a decay of several seconds at a hundred
   hertz. A q of 0 is an oscillator whose noise only ever grows. */
#define Q_MIN 0.001f

/* The most damping: critical (a res of 0.25), and at most a fourfold gain
   at Nyquist on the high pass and notch, 2 / NYQ_DENOM_MIN (see above). */
#define Q_DAMPED 2.0
#define NYQ_DENOM_MIN 0.5

#define R2_FLUSH 1e-30f

enum {OUT_LOW, OUT_HIGH, OUT_BAND, OUT_NOTCH, INOUT_DELAY, IN_ARG, IN_CUTOFF,
      IN_RES, ARGS_LAST};
std::atomic<int> args[ARGS_LAST];

static const char desc[] = "Resonant 2-pole Chamberlin filter";
thPlugin::State    mystate = thPlugin::ACTIVE;

void module_cleanup (thPlugin *plugin)
{
}

int module_init (thPlugin *plugin)
{
    plugin->setDesc (desc);
    plugin->setState (mystate);

    args[OUT_LOW] = plugin->regArg("out", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_LOW], "Low pass");
    plugin->setArgUnits(args[OUT_LOW], "full scale");
    args[OUT_HIGH] = plugin->regArg("out_high", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_HIGH], "High pass");
    plugin->setArgUnits(args[OUT_HIGH], "full scale");
    args[OUT_BAND] = plugin->regArg("out_band", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_BAND], "Band pass");
    plugin->setArgUnits(args[OUT_BAND], "full scale");
    args[OUT_NOTCH] = plugin->regArg("out_notch", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_NOTCH], "Notch");
    plugin->setArgUnits(args[OUT_NOTCH], "full scale");

    args[INOUT_DELAY] = plugin->regArg("delay", thPlugin::ARG_STATE);

    args[IN_ARG] = plugin->regArg("in", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_ARG], "Signal in");
    plugin->setArgRange(args[IN_ARG], TH_MIN, TH_MAX);
    plugin->setArgUnits(args[IN_ARG], "full scale");

    args[IN_CUTOFF] = plugin->regArg("cutoff", thPlugin::ARG_IN);
    plugin->setArgSmooth(args[IN_CUTOFF], TH_SMOOTH_MS);
    plugin->setArgDesc(args[IN_CUTOFF],
                       "Cutoff in hertz; honest to about a sixth of the sample "
                       "rate, clamped above that");
    plugin->setArgUnits(args[IN_CUTOFF], "Hz");

    args[IN_RES] = plugin->regArg("res", thPlugin::ARG_IN);
    plugin->setArgSmooth(args[IN_RES], TH_SMOOTH_MS);
    plugin->setArgDesc(args[IN_RES],
                       "Resonance as Q: 0.5 is damped, higher rings. The "
                       "damping it can ask for is bounded by the cutoff");

    return 0;
}

static void coefficients (float cut, float res, unsigned int samples,
                          float *f, float *q)
{
    const double fc = thClampArg(cut, CUTOFF_FLOOR_HZ,
                                 (float)(CUTOFF_CEIL * samples));
    const double ff = 2.0 * sin(M_PI * fc / (double)samples);
    const double qnyq = (2.0 - NYQ_DENOM_MIN - ff * ff / 2.0) / ff;
    const double qmax = qnyq < Q_DAMPED ? qnyq : Q_DAMPED;
    double qq;

    /* q = 1/(2 res), so the res that would ask for more damping than that
       is the one under 1/(2 qmax). A non-finite or negative res is the most
       damping allowed. */
    if (!thIsFinite(res) || res <= 0)
        qq = qmax;
    else
        qq = 1.0 / (2.0 * (double)res);

    if (qq > qmax)
        qq = qmax;

    if (qq < Q_MIN)
        qq = Q_MIN;

    *f = (float)ff;
    *q = (float)qq;
}

static inline float clip (float x)
{
    return x > TH_MAX ? TH_MAX : (x < TH_MIN ? TH_MIN : x);
}

static inline float flush (float x)
{
    return fabsf(x) < R2_FLUSH ? 0.0f : x;
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    float *out_low = mod->getArg(node, args[OUT_LOW])->allocate(windowlen);
    float *out_high = mod->getArg(node, args[OUT_HIGH])->allocate(windowlen);
    float *out_band = mod->getArg(node, args[OUT_BAND])->allocate(windowlen);
    float *out_notch = mod->getArg(node, args[OUT_NOTCH])->allocate(windowlen);
    thArg *inout_delay = mod->getArg(node, args[INOUT_DELAY]);
    thArg *in_arg = mod->getArg(node, args[IN_ARG]);
    thArg *in_cutoff = mod->getArg(node, args[IN_CUTOFF]);
    thArg *in_res = mod->getArg(node, args[IN_RES]);
    float *delay;
    float low, band, f = 0, q = 1, lastCut = 0, lastRes = 0;
    bool have = false;
    unsigned int i;

    low = (*inout_delay)[0];
    band = (*inout_delay)[1];
    delay = inout_delay->allocate(2);

    if (!thIsFinite(low) || !thIsFinite(band))
        low = band = 0;

    for (i = 0; i < windowlen; i++)
    {
        const float x = thClampMag((*in_arg)[i], TH_MAX);
        const float cut = (*in_cutoff)[i];
        const float res = (*in_res)[i];
        float high;

        if (!have || cut != lastCut || res != lastRes)
        {
            coefficients(cut, res, samples, &f, &q);
            lastCut = cut;
            lastRes = res;
            have = true;
        }

        low = flush(low + f * band);
        high = x - low - q * band;
        band = flush(band + f * high);

        out_low[i] = clip(low);
        out_high[i] = clip(high);
        out_band[i] = clip(band);
        out_notch[i] = clip(high + low);
    }

    /* The recursion is clamped into its stable region, so this is for a
       signal driven past anything that region was derived for. */
    if (!thIsFinite(low) || !thIsFinite(band))
        low = band = 0;

    delay[0] = low;
    delay[1] = band;

    return 0;
}
