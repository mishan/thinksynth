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

/* A resonant low-pass with a pronounced peak, enormous at low cutoffs and
 * modest at high ones, falling 6 dB an octave above it.
 *
 * What is here is a transfer function fitted to the measurements in
 * docs/cleanroom/SPEC.md, realized as a trapezoidal state-variable filter
 * (Zavalishin's topology-preserving transform, as in filt::svf). In the
 * analog prototype, with c the cutoff and r the resonance,
 *
 *     H(s) = (b s + w^2) / (s^2 + a s + w^2)
 *
 *     w = 2 tan(wd / 2),   wd = c sqrt(r) (1 + 0.7606 c^2 + 1.1276 c^4)
 *     a = min(0.987 c^2 (1 - 0.2063 c^2) / r^0.4719, b)
 *     b = 0.5074 (1 + 0.5861 c^2)
 *
 * in radians a sample. At low settings wd is c sqrt(r): the square of the
 * cutoff and the resonance together are the spring constant, which is the
 * sense in which `cutoff' is "a fraction of the rate, squared". The damping
 * a goes as c^2 too, so the peak, about b/a, grows as 1/c^2 as the cutoff
 * falls; and the numerator's b s, a path straight through with no restoring
 * force in it, is the 6 dB an octave above the peak and the lift below it.
 * DC is unity everywhere. As res goes to 0, w goes to 0 and the filter
 * tends to b/(s + a): a one-pole at a, with a gain of b/a below it down to
 * a natural frequency that is itself going to zero, and unity only at DC.
 * The cap a <= b makes that flat for cutoffs above about 0.27, which is
 * the one res-0 setting measured -- at 0.3, a one-pole at about 3.6 kHz, no
 * peak. Below that cutoff it is a low shelf instead: +6 dB at 0.1, +18 at
 * 0.05, +34 at 0.02. Nothing in SPEC.md measures there, and nothing here
 * changes it.
 *
 * With w = 2g, g = tan(wd/2), it is the state-variable filter's low-pass
 * plus b/w times its band-pass, with damping k = a/w. That form, rather
 * than a direct-form biquad, because at a cutoff of 0.02 the poles are a
 * few parts in ten thousand from z = 1 and a direct form in single
 * precision would spend most of its bits on that.
 *
 * The transform keeps every pole inside the unit circle for any positive
 * a and w, so the clamps below are about the arithmetic staying defined
 * and the resonance staying finite, not about stability. How the
 * constants were fitted is in docs/cleanroom/LOG.md.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "think.h"

#define CUTOFF_MAX 0.999f
#define RES_MAX    0.999f

/* The floors. A cutoff of 0 would be the band-pass path alone -- an
   integrator -- and a res of 0 a natural frequency of 0, where b/w is a
   division by zero. Both are as near as the arithmetic is comfortable
   with: a cutoff of 0.002 is a peak some 100 dB up at ten hertz, and a res
   of 0.001 is already the one-pole the limit is. */
#define CUTOFF_MIN 0.002f
#define RES_MIN    0.001f

/* The fit. */
#define INK_B   0.5074
#define INK_B2  0.5861
#define INK_A   0.987
#define INK_A2  (-0.2063)
#define INK_AP  0.4719
#define INK_W2  0.7606
#define INK_W4  1.1276

/* The digital natural frequency's ceiling, short of Nyquist (pi). */
#define WD_MAX 3.0

#define INK_FLUSH 1e-30f

enum {IN_ARG, IN_CUTOFF, IN_RES, OUT_ARG, INOUT_BUFFER, ARGS_LAST};
std::atomic<int> args[ARGS_LAST];

static const char desc[] = "INK Filter ][";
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

    args[IN_CUTOFF] = plugin->regArg("cutoff", thPlugin::ARG_IN);
    plugin->setArgSmooth(args[IN_CUTOFF], TH_SMOOTH_MS);
    plugin->setArgDesc(args[IN_CUTOFF],
                       "Cutoff, 0 to 1 -- a fraction of the sample rate, "
                       "squared, not hertz");
    plugin->setArgRange(args[IN_CUTOFF], 0, CUTOFF_MAX);
    plugin->setArgUnits(args[IN_CUTOFF], "fraction of the rate");

    args[IN_RES] = plugin->regArg("res", thPlugin::ARG_IN);
    plugin->setArgSmooth(args[IN_RES], TH_SMOOTH_MS);
    plugin->setArgDesc(args[IN_RES],
                       "Resonance, 0 to 1; what is stable near 1 narrows as "
                       "the cutoff rises, and is clamped");
    plugin->setArgRange(args[IN_RES], 0, RES_MAX);

    args[OUT_ARG] = plugin->regArg("out", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_ARG], "Filtered signal");
    plugin->setArgUnits(args[OUT_ARG], "full scale");

    args[INOUT_BUFFER] = plugin->regArg("buffer", thPlugin::ARG_STATE);

    return 0;
}

/* The state-variable filter's coefficients, and the weight of its band
   output in the sum. */
static void coefficients (float cut, float res, float *a1, float *a2,
                          float *a3, float *bw)
{
    const double c = thClampArg(cut, CUTOFF_MIN, CUTOFF_MAX);
    const double r = thClampArg(res, RES_MIN, RES_MAX);
    const double c2 = c * c;
    double wd = c * sqrt(r) * (1.0 + INK_W2 * c2 + INK_W4 * c2 * c2);
    const double b = INK_B * (1.0 + INK_B2 * c2);
    double a = INK_A * c2 * (1.0 + INK_A2 * c2) / pow(r, INK_AP);

    if (wd > WD_MAX)
        wd = WD_MAX;

    if (a > b)
        a = b;

    const double g = tan(wd / 2.0);
    const double w = 2.0 * g;
    const double k = a / w;
    const double d = 1.0 / (1.0 + g * (g + k));

    *a1 = (float)d;
    *a2 = (float)(g * d);
    *a3 = (float)(g * g * d);
    *bw = (float)(b / w);
}

static inline float clip (float x)
{
    return x > TH_MAX ? TH_MAX : (x < TH_MIN ? TH_MIN : x);
}

static inline float flush (float x)
{
    return fabsf(x) < INK_FLUSH ? 0.0f : x;
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    thArg *in_arg = mod->getArg(node, args[IN_ARG]);
    thArg *in_cutoff = mod->getArg(node, args[IN_CUTOFF]);
    thArg *in_res = mod->getArg(node, args[IN_RES]);
    float *out = mod->getArg(node, args[OUT_ARG])->allocate(windowlen);
    thArg *inout_buffer = mod->getArg(node, args[INOUT_BUFFER]);
    float *buffer;
    float ic1, ic2;
    float a1 = 0, a2 = 0, a3 = 0, bw = 0, lastCut = 0, lastRes = 0;
    bool have = false;
    unsigned int i;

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
            coefficients(cut, res, &a1, &a2, &a3, &bw);
            lastCut = cut;
            lastRes = res;
            have = true;
        }

        v3 = x - ic2;
        v1 = a1 * ic1 + a2 * v3;
        v2 = ic2 + a2 * ic1 + a3 * v3;

        ic1 = flush(2.0f * v1 - ic1);
        ic2 = flush(2.0f * v2 - ic2);

        out[i] = clip(v2 + bw * v1);
    }

    if (!thIsFinite(ic1) || !thIsFinite(ic2))
        ic1 = ic2 = 0;

    buffer[0] = ic1;
    buffer[1] = ic2;

    return 0;
}
