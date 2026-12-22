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

/* A memoryless, odd-symmetric waveshaper whose `gain' softens it.
 *
 * The curve is a fit to measurements (docs/cleanroom/SPEC.md, LOG.md), not
 * a derivation from anything older. For x = |in| and g = gain:
 *
 *     out = sign(in) * (x / (x + g) + 1.5 x) / (3.5 (1 + g))
 *
 * Two parts. x/(x+g) is a saturating knee whose width is g itself: at a
 * small g it is a step at zero (the measured 0.30 at an input of 0.05 when
 * g is 0.001), at a large one it is a straight line of slope 1/g. 1.5 x is
 * a linear part that keeps the curve rising after the knee has saturated.
 * Their sum is scaled by 1/(3.5 (1 + g)), so a larger g is quieter as well
 * as gentler. All of it fitted to the seventy measured points at once;
 * the worst is 0.9 percent off the curve, and the largest misses are the
 * smallest values, where the table's four decimals are most of the error.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "think.h"

/* The ends of `gain'. Zero would be the knee at zero width -- a sign()
   -- which the description rules out; eight is as far as anything was
   measured. */
#define GAIN_MIN 0.001f
#define GAIN_MAX 8.0f

/* The linear part's weight, and the scale, as fitted. */
#define WM_LINEAR 1.5f
#define WM_SCALE  3.5f

enum {IN_ARG, IN_GAIN, OUT_ARG, ARGS_LAST};
std::atomic<int> args[ARGS_LAST];

static const char desc[] = "Applies waveman's waveshaper";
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

    args[IN_GAIN] = plugin->regArg("gain", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_GAIN],
                       "How much the shaper is softened; larger is gentler, "
                       "and 0 is not allowed");
    plugin->setArgRange(args[IN_GAIN], GAIN_MIN, GAIN_MAX);

    args[OUT_ARG] = plugin->regArg("out", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_ARG], "The shaped signal");
    plugin->setArgUnits(args[OUT_ARG], "full scale");

    return 0;
}

static inline float shape (float in, float g)
{
    const float x = fabsf(in);
    const float y = (x / (x + g) + WM_LINEAR * x) / (WM_SCALE * (1.0f + g));

    return in < 0 ? -y : y;
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    thArg *in_arg = mod->getArg(node, args[IN_ARG]);
    thArg *in_gain = mod->getArg(node, args[IN_GAIN]);
    float *out = mod->getArg(node, args[OUT_ARG])->allocate(windowlen);
    unsigned int i;

    for (i = 0; i < windowlen; i++)
    {
        const float in = thClampMag((*in_arg)[i], TH_MAX);
        const float g = thClampArg((*in_gain)[i], GAIN_MIN, GAIN_MAX);

        out[i] = shape(in, g);
    }

    return 0;
}
