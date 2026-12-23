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

/* A first-order allpass in a negative feedback loop, with one sample of
 * delay round it:
 *
 *     y[n] = x[n] - fb * w[n-1],    w = A(y),    out = w
 *
 * where A is filt::allpass's section with filt::allpass's mapping of
 * `freq' (see that file). So
 *
 *     H(z) = A(z) / (1 + fb z^-1 A(z))
 *
 * Its magnitude is 1/(1 - fb) wherever the loop's phase reaches -180
 * degrees -- the delay's -w plus the allpass's lag -- and 1/(1 + fb) at DC,
 * where the loop is in phase: 20 dB up and 5.6 down at an fb of 0.9, as
 * measured. The allpass's lag passes 90 degrees near `freq' and the delay
 * supplies the rest, so the peak sits well above `freq': 2.46 kHz for 440
 * at 44.1 kHz. The derivation of that, and the check of it against the
 * measured table, is in docs/cleanroom/LOG.md.
 *
 * The output is the allpass's rather than the loop's input y. The two have
 * the same magnitude everywhere (|A| is 1), but not the same phase, and at
 * an fb of 0 one is the input and the other the input phase-shifted; the
 * measurement can tell them apart, and it is the allpass's.
 *
 * Nothing is clipped: a resonance is 40 dB up at 0.99, and the description
 * of the node says it may exceed full scale.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "think.h"

#define FREQ_CEIL 0.49f

/* filt::allpass's floor, for its reason: at 0 Hz the allpass's a is -1 and
   it forgets nothing, so the state would stay as a DC offset, multiplied
   here by the loop's 1/(1 - fb). */
#define FREQ_FLOOR_HZ 1.0f

/* `fb' of 1 is a loop gain of exactly one at the peak: a sine there never
   decays, and noise there random-walks upward without bound. A hair short
   of it is a decay time of minutes, which is the same sound. */
#define FB_MAX 0.9999f

#define RS_FLUSH 1e-30f

enum {IN_ARG, IN_FREQ, IN_FB, INOUT_LAST, OUT_ARG, ARGS_LAST};
std::atomic<int> args[ARGS_LAST];

static const char desc[] = "Resonator filter";
thPlugin::State    mystate = thPlugin::ACTIVE;

void module_cleanup (thPlugin *plugin)
{
}

int module_init (thPlugin *plugin)
{
    plugin->setDesc (desc);
    plugin->setState (mystate);

    args[IN_ARG] = plugin->regArg("in", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_ARG], "Signal in");
    plugin->setArgRange(args[IN_ARG], TH_MIN, TH_MAX);
    plugin->setArgUnits(args[IN_ARG], "full scale");

    args[IN_FREQ] = plugin->regArg("freq", thPlugin::ARG_IN);
    plugin->setArgSmooth(args[IN_FREQ], TH_SMOOTH_MS);
    plugin->setArgDesc(args[IN_FREQ], "Where the resonance sits");
    plugin->setArgUnits(args[IN_FREQ], "Hz");

    args[IN_FB] = plugin->regArg("fb", thPlugin::ARG_IN);
    plugin->setArgSmooth(args[IN_FB], TH_SMOOTH_MS);
    plugin->setArgDesc(args[IN_FB], "Feedback round the allpass; 1 never "
                       "decays");
    plugin->setArgRange(args[IN_FB], 0, 1);

    args[INOUT_LAST] = plugin->regArg("last", thPlugin::ARG_STATE);

    args[OUT_ARG] = plugin->regArg("out", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_ARG], "Filtered signal");
    plugin->setArgUnits(args[OUT_ARG], "full scale");

    return 0;
}

/* filt::allpass's coefficient: the bilinear allpass with w = pi f / rate,
   unwarped, and its floor. */
static inline float coefficient (float freq, unsigned int samples)
{
    const float f = thClampArg(freq, FREQ_FLOOR_HZ, FREQ_CEIL * samples);
    const double w = M_PI * f / (double)samples;

    return (float)((w - 1.0) / (w + 1.0));
}

static inline float flush (float x)
{
    return fabsf(x) < RS_FLUSH ? 0.0f : x;
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    thArg *in_arg = mod->getArg(node, args[IN_ARG]);
    thArg *in_freq = mod->getArg(node, args[IN_FREQ]);
    thArg *in_fb = mod->getArg(node, args[IN_FB]);
    thArg *inout_last = mod->getArg(node, args[INOUT_LAST]);
    float *out = mod->getArg(node, args[OUT_ARG])->allocate(windowlen);
    float *last;
    float y1, w1, a = 0, lastFreq = 0;
    bool have = false;
    unsigned int i;

    /* The loop's previous y (the allpass's previous input) and the
       allpass's previous output. */
    y1 = (*inout_last)[0];
    w1 = (*inout_last)[1];
    last = inout_last->allocate(2);

    if (!thIsFinite(y1) || !thIsFinite(w1))
        y1 = w1 = 0;

    for (i = 0; i < windowlen; i++)
    {
        const float x = thClampMag((*in_arg)[i], TH_MAX);
        const float freq = (*in_freq)[i];
        const float fb = thClampArg((*in_fb)[i], 0.0f, FB_MAX);
        float y, w;

        if (!have || freq != lastFreq)
        {
            a = coefficient(freq, samples);
            lastFreq = freq;
            have = true;
        }

        y = x - fb * w1;
        w = a * y + y1 - a * w1;

        y1 = flush(y);
        w1 = flush(w);
        out[i] = w;
    }

    /* A loop gain under one cannot leave the finite region on its own; this
       is for what arrives. */
    if (!thIsFinite(y1) || !thIsFinite(w1))
        y1 = w1 = 0;

    last[0] = y1;
    last[1] = w1;

    return 0;
}
