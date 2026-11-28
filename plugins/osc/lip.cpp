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


/* Lips buzzing into a bore: a trumpet, a trombone, a horn, a tuba.
 *
 * A digital waveguide after Cook's STK (its Brass), made free of scale.
 * The lips are a resonator at their own frequency, driven by the pressure
 * across them, their output squared to an opening that saturates toward
 * 1 -- smoothly: STK's hard clip at 1 sets the lips' envelope oscillating
 * at their bandwidth, a warble of a sixteenth of the note; the bore
 * is one loop, whose open end -- the bell -- sends back its lows and lets
 * its highs out:
 *
 *     mouth = 0.3 breath              back = 0.85 lowpass(loop.out)
 *     lips  = resonator(mouth - back) area = lips^2 / (1 + lips^2)
 *     loop <- dcblock(area mouth + (1 - area) back)
 *     out   = loop.out - back         what the bell radiates
 *
 * STK's constants are in samples and Hz: an unnormalized lip whose gain
 * goes as one over the square of its frequency, a fixed 42 Hz bandwidth, a
 * DC blocker at 35 Hz, a three-sample fudge. So a tuba and a trumpet, or
 * 44.1 and 96 kHz, played differently. Here the lips' static gain is held
 * to LIP_GAIN, their Q to LIP_Q, the blocker is at 2 Hz and the bell's
 * corner is ten times the bore's fundamental, so the loop is the same at every note,
 * instrument and rate, and its detuning a function of the partial alone.
 *
 * WHICH PARTIAL. `pedal' is the open instrument's lowest resonance. A note
 * is played as partial n of a bore n times its period: the smallest n with
 * freq / n under a quarter tone over the pedal -- a harmonic series is
 * just, so a tritone of valves' lowest note lies a few cents past a
 * tritone. The loop holds a periodic wave, so its steady pitch does not
 * depend on n; n sets the timbre and where `lip' slurs to. A note under
 * pedal / sqrt(2), under the instrument, is held there.
 *
 * THE LIP. `lip' moves the lips' frequency toward the next partial's,
 * (n + 1) / n times the note at +1 and (n - 1) / n at -1, in log between:
 * the ends slur to the neighbor, the middle bends. The pitch sits sharp of
 * the lips, as an outward-striking valve's does.
 *
 * TUNING. The loop is made longer than n periods by c(n) cents, the
 * detuning measured at each partial; partials 1 and 2 lock weakly, their
 * pitch following the lips, and are measured, not promised. When n
 * changes in a note -- a glide, a slide, a vibrato across a boundary --
 * the loop is continuous but c steps, so c is slewed over 20 ms and n
 * holds for ten cents past a boundary.
 */

#include <math.h>
#include <stdint.h>

#include "think.h"

static const char desc[] = "Lip (lips buzzing into a brass instrument's bore)";
thPlugin::State    mystate = thPlugin::ACTIVE;

enum { IN_FREQ, IN_PRESSURE, IN_LIP, IN_PEDAL, IN_NOISE, OUT_ARG, INOUT_STATE };

std::atomic<int> args[INOUT_STATE + 1];

#define LIP_GAIN 2.0f
#define LIP_Q 16.0f
#define LIP_DC 2.0f
#define LIP_BELL 10.0f          /* the bell's corner, in the bore's fundamentals */
#define LIP_REFLECT 0.85f
#define LIP_SLEW 0.02f          /* seconds */
#define LIP_PEDAL_LO 20.0f
#define LIP_PEDAL_HI 500.0f
#define LIP_MOST 32             /* partials */

/* The head of the state, before the loop. */
enum { S_WRITE, S_Y1, S_Y2, S_BELL, S_DCIN, S_DCOUT, S_NOISE, S_PARTIAL,
       S_CENTS, S_SIZE, S_HEAD };

/* c(n): how much longer than n periods the loop is made, in cents. The
   lips pull the pitch back toward their own frequency, so a lengthening
   shows in it only in part -- about a third at partial 1, four fifths at
   16 -- and c is what was measured to bring it to the note, on the
   trumpet's, trombone's, horn's and tuba's pedals at breath 0.75 and the
   lip on the note, its pitch read by its phase: a fit from partial 2 up,
   within 2.3 cents from partial 3, and partial 1's own. */
static float detune (int n)
{
    return n == 1 ? 261 : 181.04f / ((float)n - 0.60f) - 3.75f;
}

/* The loop at its longest: a false tone's, two periods of a bore half a
   quarter tone over the lowest pedal, lengthened by the most c is. */
static unsigned lineSize (unsigned int samples)
{
    return (unsigned)((float)samples / (LIP_PEDAL_LO / 2) * 1.2f) + 8;
}

void module_prepare (thNode *node, thSynthTree *mod, unsigned int samples,
                     int voice)
{
    if (voice)
        mod->getArg(node, args[INOUT_STATE])->reserve(S_HEAD + lineSize(samples));
}

void module_cleanup (thPlugin *plugin)
{
    (void)plugin;
}

int module_init (thPlugin *plugin)
{
    plugin->setDesc(desc);
    plugin->setState(mystate);

    args[IN_FREQ] = plugin->regArg("freq", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_FREQ], "The note");
    plugin->setArgUnits(args[IN_FREQ], "Hz");
    args[IN_PRESSURE] = plugin->regArg("pressure", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_PRESSURE],
                       "Breath: under about 0.25 it does not speak, more is "
                       "louder and brighter");
    plugin->setArgRange(args[IN_PRESSURE], 0, 1);
    args[IN_LIP] = plugin->regArg("lip", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_LIP],
                       "The lips' tension around the note: at -1 and +1 the "
                       "partial below and above, a bend between");
    plugin->setArgRange(args[IN_LIP], -1, 1);
    args[IN_PEDAL] = plugin->regArg("pedal", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_PEDAL],
                       "The open instrument's lowest resonance: trumpet 116.5, "
                       "trombone 58.3, horn 43.7, tuba 29.1");
    plugin->setArgRange(args[IN_PEDAL], LIP_PEDAL_LO, LIP_PEDAL_HI);
    plugin->setArgUnits(args[IN_PEDAL], "Hz");
    plugin->setArgDefault(args[IN_PEDAL], 116.5f);
    args[IN_NOISE] = plugin->regArg("noise", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_NOISE], "Breath noise in the pressure");
    plugin->setArgRange(args[IN_NOISE], 0, 1);

    args[OUT_ARG] = plugin->regArg("out", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_ARG], "What the bell radiates");
    plugin->setArgRange(args[OUT_ARG], TH_MIN, TH_MAX);
    plugin->setArgUnits(args[OUT_ARG], "full scale");

    /* The head (S_*), then the loop, S_SIZE long. */
    args[INOUT_STATE] = plugin->regArg("state", thPlugin::ARG_STATE);

    return 0;
}

static float clamp (float x, float lo, float hi)
{
    return x > lo ? (x < hi ? x : hi) : lo;     /* NaN to lo */
}

/* `line' read `delay' samples before `write', linearly between two. */
static float readLine (const float *line, unsigned size, unsigned write,
                       float delay)
{
    const float at = (float)write - delay;
    const float base = floorf(at);
    const float frac = at - base;
    const long i = (long)base;
    const unsigned a = (unsigned)(((i % (long)size) + (long)size) % (long)size);
    const unsigned b = a + 1 < size ? a + 1 : 0;

    return line[a] + (line[b] - line[a]) * frac;
}

/* The partial a note is: kept while the note is within ten cents of the
   one it was, else the smallest n with freq / n under a quarter tone over
   the pedal. */
static int partialOf (float f, float pedal, int was)
{
    const float top = pedal * 1.02930224f;      /* 2^(0.5/12) */
    const float slack = 1.00579294f;            /* 2^(10/1200) */

    if (was >= 1 && was <= LIP_MOST && f / (float)was <= top * slack &&
        (was == 1 || f / (float)(was - 1) > top / slack))
        return was;

    int n = (int)ceilf(f / top);

    return n < 1 ? 1 : n > LIP_MOST ? LIP_MOST : n;
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    thArg *in_freq = mod->getArg(node, args[IN_FREQ]);
    thArg *in_pressure = mod->getArg(node, args[IN_PRESSURE]);
    thArg *in_lip = mod->getArg(node, args[IN_LIP]);
    thArg *in_pedal = mod->getArg(node, args[IN_PEDAL]);
    thArg *in_noise = mod->getArg(node, args[IN_NOISE]);
    thArg *inout_state = mod->getArg(node, args[INOUT_STATE]);
    float *out = mod->getArg(node, args[OUT_ARG])->allocate(windowlen);

    const float rate = (float)samples;
    const unsigned size = lineSize(samples);
    const bool kept = inout_state->len() == S_HEAD + size &&
                      (unsigned)(*inout_state)[S_SIZE] == size;

    unsigned write = kept ? (unsigned)(*inout_state)[S_WRITE] : 0;
    float y1 = kept ? (*inout_state)[S_Y1] : 0;
    float y2 = kept ? (*inout_state)[S_Y2] : 0;
    float bell = kept ? (*inout_state)[S_BELL] : 0;
    float dcIn = kept ? (*inout_state)[S_DCIN] : 0;
    float dcOut = kept ? (*inout_state)[S_DCOUT] : 0;
    uint32_t dice = kept ? (uint32_t)(*inout_state)[S_NOISE] : 0x2545F4u;
    int partial = kept ? (int)(*inout_state)[S_PARTIAL] : 0;
    float cents = kept ? (*inout_state)[S_CENTS] : 0;

    float *state = inout_state->allocate(S_HEAD + size);
    float *line = state + S_HEAD;
    const float dcPole = expf(-2 * (float)M_PI * LIP_DC / rate);
    const float slew = 1 - expf(-1 / (LIP_SLEW * rate));

    /* The resonator's and the bell's coefficients, worked out again only
       when what they depend on moves. */
    float lastF = -1, lastLip = -2, lastPedal = -1;
    int lastN = -1;
    float bellPole = 0;
    /* In double: at a low note and a high rate cos(w) is so near 1 that
       float rounding moves the lips' pole by tens of cents. */
    double a1 = 0, a2 = 0, gain = 0;

    for (unsigned int i = 0; i < windowlen; i++)
    {
        const float hz = (*in_freq)[i];
        const float p = (*in_pressure)[i];
        const float lp = (*in_lip)[i];
        const float pd = (*in_pedal)[i];
        const float grain = (*in_noise)[i];

        if (!thIsFinite(hz) || !thIsFinite(p) || !thIsFinite(lp) ||
            !thIsFinite(pd) || !thIsFinite(grain))
        {
            out[i] = 0;
            continue;
        }

        const float pedal = clamp(pd, LIP_PEDAL_LO, LIP_PEDAL_HI);
        const float f = clamp(hz, pedal * 0.70710678f, rate / 8);

        partial = partialOf(f, pedal, partial);

        const int n = partial;
        const float lip = n == 1 && lp < 0 ? 0 : clamp(lp, -1, 1);

        if (f != lastF || lip != lastLip || pedal != lastPedal || n != lastN)
        {
            const float toward = lip >= 0 ? (float)(n + 1) / (float)n
                                          : (float)(n - 1) / (float)n;
            const float fl = f * powf(toward, fabsf(lip));
            const double r = exp(-M_PI * fl / LIP_Q / rate);

            a1 = -2 * r * cos(2 * M_PI * fl / rate);
            a2 = r * r;
            gain = LIP_GAIN * (1 + a1 + a2);
            bellPole = expf(-2 * (float)M_PI * LIP_BELL * f / (float)n / rate);
            lastF = f;
            lastLip = lip;
            lastPedal = pedal;
            lastN = n;
        }

        cents += (detune(n) - cents) * slew;

        float loop = (float)n * rate / f * exp2f(cents / 1200);

        loop = loop < (float)size - 2 ? loop : (float)size - 2;

        dice = (dice * 1103515245u + 12345u) & 0xFFFFFFu;

        const float white = (float)dice / (float)0x800000 - 1;
        const float breath = clamp(p, 0, 1) * (1 + clamp(grain, 0, 1) * white);
        const float mouth = 0.3f * breath;
        const float sound = readLine(line, size, write, loop);

        bell = (1 - bellPole) * sound + bellPole * bell;

        const float back = LIP_REFLECT * bell;
        /* Kept as float, as between windows, so a window's length does not
           change the arithmetic. */
        const float y = (float)(gain * (mouth - back) - a1 * y1 - a2 * y2);

        y2 = y1;
        y1 = y;

        const float open = y * y / (1 + y * y);
        const float into = open * mouth + (1 - open) * back;
        const float blocked = into - dcIn + dcPole * dcOut;

        dcIn = into;
        dcOut = blocked;
        line[write] = blocked;
        write = write + 1 < size ? write + 1 : 0;

        out[i] = TH_MAX * (sound - back);
    }

    state[S_WRITE] = (float)write;
    state[S_Y1] = y1;
    state[S_Y2] = y2;
    state[S_BELL] = bell;
    state[S_DCIN] = dcIn;
    state[S_DCOUT] = dcOut;
    state[S_NOISE] = (float)dice;
    state[S_PARTIAL] = (float)partial;
    state[S_CENTS] = cents;
    state[S_SIZE] = (float)size;

    return 0;
}
