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

/* A first-order allpass: unity gain everywhere, the phase falling from 0 at
 * DC to -180 degrees at Nyquist.
 *
 *     H(z) = (a + z^-1) / (1 + a z^-1),   a = (w - 1) / (w + 1)
 *
 * which is the bilinear transform of (1 - s/wc) / (1 + s/wc) -- a phase of
 * -90 degrees where tan(pi f / rate) = w. With w = tan(pi freq / rate) that
 * would be at `freq' exactly. Here w is pi freq / rate, the prewarp left
 * out, because that is what the measurement asks for: the -90 degree point
 * sits at rate/pi * atan(pi freq / rate), at `freq' for low settings and
 * increasingly under it as `freq' rises (2958 Hz for 3000, 5671 for 6000,
 * at 44.1 kHz). See docs/cleanroom/LOG.md. filt::resonator uses the same
 * section and the same mapping.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "think.h"

#include "allpass.h"

/* How near Nyquist `freq' may be, thkFilterAllpass::FREQ_CEIL. a stays
   inside (-1, 1) for any w > 0, so this is a ceiling on what is meaningful
   rather than on what is stable. */

/* And how near 0 Hz, thkFilterAllpass::FREQ_FLOOR_HZ. At w = 0, a is -1
   and the recursion degenerates: it becomes y[n] + x[n] = y[n-1] + x[n-1],
   which forgets nothing, so whatever the state held when `freq' got there
   would stay as a DC offset for good. A hertz keeps the pole (at -a)
   inside the circle, with a time constant of a few thousand samples, and
   a single-precision a distinguishable from -1 (it rounds to -1 below
   about 0.002 Hz at 44.1 kHz). */

enum {IN_ARG, IN_FREQ, INOUT_LAST, OUT_ARG, ARGS_LAST};
std::atomic<int> args[ARGS_LAST];

static const char desc[] = "Allpass Filter";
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
    plugin->setArgDesc(args[IN_FREQ],
                       "Where the phase shift passes 90 degrees");
    plugin->setArgUnits(args[IN_FREQ], "Hz");

    args[INOUT_LAST] = plugin->regArg("last", thPlugin::ARG_STATE);

    args[OUT_ARG] = plugin->regArg("out", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_ARG], "The input, phase-shifted");
    plugin->setArgUnits(args[OUT_ARG], "full scale");

    return 0;
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    thArg *in_arg = mod->getArg(node, args[IN_ARG]);
    thArg *in_freq = mod->getArg(node, args[IN_FREQ]);
    thArg *inout_last = mod->getArg(node, args[INOUT_LAST]);
    float *out = mod->getArg(node, args[OUT_ARG])->allocate(windowlen);
    float *last;
    thkFilterAllpass ap;
    float a = 0, lastFreq = 0;
    bool have = false;
    unsigned int i;

    /* The previous input and output. */
    ap.x1 = (*inout_last)[0];
    ap.y1 = (*inout_last)[1];
    last = inout_last->allocate(2);

    if (!thIsFinite(ap.x1) || !thIsFinite(ap.y1))
        ap.x1 = ap.y1 = 0;

    for (i = 0; i < windowlen; i++)
    {
        const float freq = (*in_freq)[i];

        if (!have || freq != lastFreq)
        {
            /* A NaN never equals itself, so a moving one is redone each
               sample, where ctl's clamp answers for it. */
            a = thkFilterAllpass::ctl(freq, samples);
            lastFreq = freq;
            have = true;
        }

        out[i] = ap.tick(a, (*in_arg)[i]);
    }

    last[0] = ap.x1;
    last[1] = ap.y1;

    return 0;
}
