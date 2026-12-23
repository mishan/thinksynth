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

/* A four-pole resonant low-pass in the manner of the Moog transistor ladder:
 * four identical one-pole low-passes in series, the last one's output fed
 * back, inverted, to the first one's input.
 *
 * The digital form is the one Stilson and Smith analyze ("Analyzing the
 * Moog VCF with Considerations for Digital Implementation", ICMC 1996):
 * the loop cannot be closed within a sample without solving for the
 * output, so it is closed through one sample of delay,
 *
 *     u[n] = sat(x[n] - k y4[n-1]),   y1..y4 = G(u), G(y1), G(y2), G(y3)
 *
 * and the price of the delay is theirs too -- the loop's phase reaches
 * -180 degrees lower than the four stages alone would put it, so the
 * resonance sits below the four-pole's natural frequency and the gain that
 * starts it oscillating, which an analog ladder has at exactly 4, falls as
 * the cutoff rises. Each stage is the bilinear transform of a one-pole,
 * G(z) = g (1 + z^-1) / ((1 + g) - (1 - g) z^-1), run as the trapezoidal
 * integrator (Zavalishin's topology-preserving form), g = tan(pi fc / rate)
 * for a stage corner fc.
 *
 * What was fitted, and how, is in docs/cleanroom/LOG.md; in short:
 *
 *   - The corner. Four coincident one-poles are 3 dB down where each one is
 *     3/4 dB down, at tan(pi f / rate) = 0.43497 g (0.43497 is the square
 *     root of 2^(1/4) - 1), so `cutoffhz' sets g = tan(pi hz / rate) /
 *     0.43497 and is exact, up to HZ_FRAC_MAX of the rate. `cutoff' is the
 *     shipped instruments' own 0 to 1 scale, which the measurement in
 *     SPEC.md gives as corners at 44.1 kHz; as a fraction of the rate it is
 *     the least-squares quartic
 *     0.25521 c + 0.1837 c^2 + 1.2589 c^3 - 1.27665 c^4 through them, held
 *     at its maximum, 0.4592 of the rate, from c = 0.8847 where it turns
 *     over.
 *
 *   - The feedback. k = res * scale * kcrit, where kcrit is the loop gain
 *     at which this ladder starts to oscillate, worked out from the loop's
 *     phase (see kcritSolve) and tabulated at load. Scaling by kcrit is
 *     what keeps `res' meaning nearly the same thing at every cutoff. The
 *     scale is RES_TOP + RES_SPAN (1 - corner / FRAC_PEAK): 1.13 at a cutoff
 *     of 0.3 and 1.06 at 0.6, which is what the measured passband levels
 *     and resonance peaks ask for there, 1.02 at the top of `cutoff' and
 *     1.01 at the top of `cutoffhz'. Always over 1, so a res of 1
 *     oscillates at every cutoff -- but the onset, at 1/scale, is under it:
 *     about 0.88 at a cutoff of 0.3, 0.94 at 0.6 and 0.98 at the top of
 *     `cutoff'. SPEC.md's prose puts the onset at 1; its measured peaks at
 *     0.3 need it at about 0.88 in this ladder. LOG.md has the numbers.
 *
 *   - The passband falls as the resonance rises, as 1/(1 + k): the ladder's
 *     own behavior and nothing added.
 *
 *   - The saturation, on the loop's input, x / sqrt(1 + (x/SAT_LEVEL)^2):
 *     smooth, odd, and bounded by SAT_LEVEL, so an oscillating ladder
 *     settles at an amplitude rather than growing. SAT_LEVEL 2 is what the
 *     measured third harmonic asks for: -51 dB at full scale, -63 at half,
 *     -75 at a quarter, falling 12 dB a halving as a cubic's does.
 *
 *   - The other two outputs are taps on the same ladder, chosen by their
 *     measured levels: the high pass is the loop's input less the fourth
 *     stage, u - y4, and the band pass is 3 (y3 - y4).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "think.h"

#define CUTOFF_MAX 0.999f
#define RES_MAX    1.0f

/* The fitted corner curve: its turning point, and its value there. */
#define CUT_PEAK  0.8847378714
#define FRAC_PEAK 0.4592012162

/* The highest corner `cutoffhz' may ask for, as a fraction of the rate. At
   Nyquist g is infinite and a stage's pole is on the unit circle at -1.
   The nearer the ceiling is to it, the more a stage's state holds, and a
   cutoff falling fast from there lets that out: modulation that overshoots
   sits at the ceiling. At 0.49, filt::svf's ceiling too, the pole is at
   -0.973. */
#define HZ_FRAC_MAX 0.49

/* sqrt(2^(1/4) - 1): where four coincident one-poles are 3 dB down, as a
   fraction of one stage's own (prewarped) corner. */
#define CORNER_RATIO 0.4349655341

/* The table of kcrit against the corner's fraction of the rate: KCRIT_LEN
   steps up to FRAC_PEAK, and on in the same steps to KCRIT_TOP, the first
   past HZ_FRAC_MAX. */
#define KCRIT_LEN 1024
#define KCRIT_TOP 1093

#define MG_FLUSH 1e-30f

/* Fitted; see the head. */
#define RES_TOP   1.02
#define RES_SPAN  0.15
#define SAT_LEVEL 2.0f

enum {INOUT_BUFFER, IN_ARG, IN_CUTOFF, IN_CUTOFFHZ, IN_RES, OUT_LOW, OUT_HIGH,
      OUT_BAND, ARGS_LAST};
std::atomic<int> args[ARGS_LAST];

static const char desc[] = "Moog Filter";
thPlugin::State    mystate = thPlugin::ACTIVE;

static float kcritTable[KCRIT_TOP + 1];

/* The loop gain at which the ladder oscillates, for one stage coefficient.
 *
 * On the unit circle a stage is g / (g + j t), t = tan(w/2): a lag of
 * atan(t/g) and a magnitude of g / sqrt(g^2 + t^2). The loop -- the delay
 * and four stages -- reaches -180 degrees where w + 4 atan(t/g) = pi, which
 * has one root in (0, pi) since the left side rises from 0 to 3 pi; the
 * gain that makes the loop unity there is the reciprocal of four stages'
 * magnitude, (1 + t^2/g^2)^2. As g goes to 0 the root goes to t = g and
 * kcrit to 4, the analog ladder's figure. */
static double kcritSolve (double g)
{
    double lo = 0, hi = M_PI;

    if (g <= 0)
        return 4.0;

    for (int i = 0; i < 60; i++)
    {
        const double w = 0.5 * (lo + hi);

        if (w + 4.0 * atan(tan(0.5 * w) / g) > M_PI)
            hi = w;
        else
            lo = w;
    }

    const double t = tan(0.25 * (lo + hi));
    const double r = 1.0 + (t * t) / (g * g);

    return r * r;
}

static inline double stageG (double frac)
{
    return tan(M_PI * frac) / CORNER_RATIO;
}

void module_cleanup (thPlugin *plugin)
{
}

int module_init (thPlugin *plugin)
{
    plugin->setDesc (desc);
    plugin->setState (mystate);

    for (int i = 0; i <= KCRIT_TOP; i++)
        kcritTable[i] = (float)kcritSolve(stageG(FRAC_PEAK * i / KCRIT_LEN));

    args[INOUT_BUFFER] = plugin->regArg("buffer", thPlugin::ARG_STATE);

    args[IN_ARG] = plugin->regArg("in", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_ARG], "Signal in");
    plugin->setArgRange(args[IN_ARG], TH_MIN, TH_MAX);
    plugin->setArgUnits(args[IN_ARG], "full scale");

    args[IN_CUTOFF] = plugin->regArg("cutoff", thPlugin::ARG_IN);
    plugin->setArgSmooth(args[IN_CUTOFF], TH_SMOOTH_MS);
    plugin->setArgDesc(args[IN_CUTOFF],
                       "Cutoff, 0 to 1 -- the fit's own scale, not hertz and "
                       "not a fraction of the rate; see `cutoffhz'. Clamped: "
                       "the fit means nothing past 1");
    plugin->setArgRange(args[IN_CUTOFF], 0, CUTOFF_MAX);
    plugin->setArgUnits(args[IN_CUTOFF], "0..1");

    args[IN_CUTOFFHZ] = plugin->regArg("cutoffhz", thPlugin::ARG_IN);
    plugin->setArgSmooth(args[IN_CUTOFFHZ], TH_SMOOTH_MS);
    plugin->setArgDesc(args[IN_CUTOFFHZ],
                       "Cutoff in hertz. Overrides `cutoff' when above 0, "
                       "which is what it is unless a graph says otherwise");
    plugin->setArgUnits(args[IN_CUTOFFHZ], "Hz");

    args[IN_RES] = plugin->regArg("res", thPlugin::ARG_IN);
    plugin->setArgSmooth(args[IN_RES], TH_SMOOTH_MS);
    plugin->setArgDesc(args[IN_RES],
                       "Resonance, 0 to 1; 1 self-oscillates. Clamped for the "
                       "same reason the cutoff is");
    plugin->setArgRange(args[IN_RES], 0, RES_MAX);

    args[OUT_LOW] = plugin->regArg("out_low", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_LOW], "Low pass, the ladder's fourth stage");
    plugin->setArgUnits(args[OUT_LOW], "full scale");
    args[OUT_HIGH] = plugin->regArg("out_high", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_HIGH], "High pass");
    plugin->setArgUnits(args[OUT_HIGH], "full scale");
    args[OUT_BAND] = plugin->regArg("out_bandpass", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_BAND], "Band pass");
    plugin->setArgUnits(args[OUT_BAND], "full scale");

    return 0;
}

/* The corner, as a fraction of the rate, for a `cutoff' on the 0 to 1
   scale. */
static inline double cutoffFrac (double c)
{
    if (c > CUT_PEAK)
        return FRAC_PEAK;

    return c * (0.25521 + c * (0.1837 + c * (1.2589 - c * 1.27665)));
}

static inline double kcritAt (double frac)
{
    const double pos = frac / FRAC_PEAK * KCRIT_LEN;
    int i = (int)pos;

    if (i >= KCRIT_TOP)
        return kcritTable[KCRIT_TOP];

    if (i < 0)
        i = 0;

    const double t = pos - i;

    return kcritTable[i] + t * (kcritTable[i + 1] - kcritTable[i]);
}

static void coefficients (float cut, float hz, float res,
                          unsigned int samples, float *G, float *k)
{
    double frac;

    if (thIsFinite(hz) && hz > 0)
    {
        frac = (double)hz / (double)samples;

        if (frac > HZ_FRAC_MAX)
            frac = HZ_FRAC_MAX;
    }
    else
        frac = cutoffFrac(thClampArg(cut, 0.0f, CUTOFF_MAX));

    const double g = stageG(frac);

    *G = (float)(g / (1.0 + g));
    const double scale = RES_TOP + RES_SPAN * (1.0 - frac / FRAC_PEAK);

    *k = (float)(thClampArg(res, 0.0f, RES_MAX) * scale * kcritAt(frac));
}

static inline float sat (float x)
{
    const float y = x / SAT_LEVEL;

    return x / sqrtf(1.0f + y * y);
}

static inline float clip (float x)
{
    return x > TH_MAX ? TH_MAX : (x < TH_MIN ? TH_MIN : x);
}

static inline float flush (float x)
{
    return fabsf(x) < MG_FLUSH ? 0.0f : x;
}

/* One trapezoidal one-pole: returns the output, updates the state. */
static inline float stage (float in, float &s, float G)
{
    const float v = (in - s) * G;
    const float y = v + s;

    s = flush(y + v);

    return y;
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    thArg *inout_buffer = mod->getArg(node, args[INOUT_BUFFER]);
    thArg *in_arg = mod->getArg(node, args[IN_ARG]);
    thArg *in_cutoff = mod->getArg(node, args[IN_CUTOFF]);
    thArg *in_cutoffhz = mod->getArg(node, args[IN_CUTOFFHZ]);
    thArg *in_res = mod->getArg(node, args[IN_RES]);
    float *out_low = mod->getArg(node, args[OUT_LOW])->allocate(windowlen);
    float *out_high = mod->getArg(node, args[OUT_HIGH])->allocate(windowlen);
    float *out_band = mod->getArg(node, args[OUT_BAND])->allocate(windowlen);
    float *buffer;
    float s[4], y4;
    float G = 0, k = 0, lastCut = 0, lastHz = 0, lastRes = 0;
    bool have = false, ok = true;
    unsigned int i;

    /* The four stages' states, and the fourth stage's last output, which
       is what the loop feeds back. */
    for (i = 0; i < 4; i++)
        s[i] = (*inout_buffer)[i];

    y4 = (*inout_buffer)[4];
    buffer = inout_buffer->allocate(5);

    for (i = 0; i < 4; i++)
        ok = ok && thIsFinite(s[i]);

    if (!ok || !thIsFinite(y4))
        s[0] = s[1] = s[2] = s[3] = y4 = 0;

    for (i = 0; i < windowlen; i++)
    {
        const float x = thClampMag((*in_arg)[i], TH_MAX);
        const float cut = (*in_cutoff)[i];
        const float hz = (*in_cutoffhz)[i];
        const float res = (*in_res)[i];
        float u, y1, y2, y3;

        if (!have || cut != lastCut || hz != lastHz || res != lastRes)
        {
            coefficients(cut, hz, res, samples, &G, &k);
            lastCut = cut;
            lastHz = hz;
            lastRes = res;
            have = true;
        }

        u = sat(x - k * y4);
        y1 = stage(u, s[0], G);
        y2 = stage(y1, s[1], G);
        y3 = stage(y2, s[2], G);
        y4 = stage(y3, s[3], G);

        out_low[i] = clip(y4);
        out_high[i] = clip(u - y4);
        out_band[i] = clip(3.0f * (y3 - y4));
    }

    /* Bounded by the saturation whatever the feedback, so this is for what
       arrives rather than for what the ladder does. */
    ok = true;

    for (i = 0; i < 4; i++)
        ok = ok && thIsFinite(s[i]);

    if (!ok || !thIsFinite(y4))
        s[0] = s[1] = s[2] = s[3] = y4 = 0;

    for (i = 0; i < 4; i++)
        buffer[i] = s[i];

    buffer[4] = y4;

    return 0;
}
