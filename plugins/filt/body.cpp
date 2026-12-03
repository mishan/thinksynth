/*
 * Copyright (C) 2026 The thinksynth authors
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

/* The body of a bowed string instrument: what the bridge's force becomes
 * once the wood and the air inside it have radiated it.
 *
 * A bank of modes on modal.h's kernel, each a resonance at its own
 * frequency in Hz and its own Q, not a ratio of a note: a body is the same
 * at every note it plays, which is why one note on a violin is louder or
 * brighter than its neighbor. Each mode's gain is held so that a sine at
 * its frequency comes out at that gain, the modal kernel's resonance being
 * 1 / (2 (1 - r)) high.
 *
 * THE TABLES. The low, "signature" modes are where the literature puts
 * them, rounded: the air's A0, the corpus bending CBR, and the two plate
 * modes B1- and B1+ that carry most of a violin's low radiation (Bissinger,
 * "Structural acoustics of good and bad violins", JASA 124, 2008; Jansson,
 * "Acoustics for violin and guitar makers"; Woodhouse, "The acoustics of
 * the violin: a review", Rep. Prog. Phys. 77, 2014), and for the cello and
 * bass Bynum and Rossing's holograms of cello modes (1997) and Askenfelt's
 * double bass eigenmodes (STL-QPSR, 1982). The viola is between violin and
 * cello. Above them the modes crowd too thickly to list one by one; there
 * the tables are an envelope, fitted by scripts/fitbody.py to the
 * University of Iowa's anechoic recordings of each member, bowed on every
 * string at three dynamics -- a broad mode is a region of it, such as the
 * bridge hill, the bridge rocking on its feet, not one resonance -- and so
 * are the signature modes' gains, which the literature does not give.
 *
 * `size' scales a body: 1.1 is a body a tenth larger, its modes that much
 * lower, between a violin and a viola or a small cello and a large one.
 *
 * `maker' is which instrument of its member: 0 the table's, any other
 * whole number another one, the same each time it is asked for. Two
 * violins differ less in their signature modes than above them, where
 * the wood's grain and the carving move every mode: each signature mode
 * moves by up to BODY_MAKER_LOW of its frequency, each mode above by up
 * to BODY_MAKER_HIGH, and is up to BODY_MAKER_DB louder or softer, those
 * above together as loud as the table's, so no maker is louder. Four
 * players of one table are four copies of an instrument, whose upper
 * partials rise and fall together as they beat -- a flanger's sheen
 * that a section of different instruments does not have.
 *
 * `radiation' is the air: under its A0 a body moves little of it, so with
 * it on a violin's open G comes out with its fundamental weak and its
 * upper partials carrying -- two second-order high-passes at the member's
 * corner, since the modes themselves pass the lows a mass on a spring
 * does. Off, the plugin is its modes alone.
 */

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "think.h"

#include "modal.h"
#include "thSignal.h"

/* One mode: where it is, how sharp, and how loud a sine there comes out. */
struct Mode { double hz, q, gain; };

/* The four members' tables, lowest first. */
static const Mode violin[] = {
    { 275, 18, 0.82 },   { 405, 22, 0.87 },   { 470, 30, 1.7 },    { 540, 30, 1.4 },
    { 565, 4, 0.16 },    { 840, 4, 0.42 },    { 930, 40, 0.17 },   { 1500, 40, 0.55 },
    { 2150, 25, 1.5 },   { 2350, 40, 0.85 },  { 2450, 40, 0.63 },  { 2800, 40, 0.75 },
    { 3200, 4, 0.039 },  { 3850, 4, 1.5 },    { 7400, 4, 0.055 },
};
static const Mode viola[] = {
    { 230, 18, 2.1 },    { 340, 22, 0.8 },    { 395, 30, 1 },      { 460, 30, 0.95 },
    { 675, 4, 0.16 },    { 935, 40, 1.5 },    { 1260, 40, 0.18 },  { 1330, 6.6, 1.7 },
    { 1840, 4, 0.28 },   { 2750, 4, 0.3 },    { 4100, 4, 0.17 },   { 5200, 4, 0.17 },
    { 6800, 4, 0.28 },   { 8350, 4, 0.2 },    { 9300, 18, 0.12 },
};
static const Mode cello[] = {
    { 100, 16, 1.6 },    { 145, 20, 0.59 },   { 175, 28, 1 },      { 210, 28, 1.3 },
    { 320, 19, 0.23 },   { 495, 18, 0.8 },    { 510, 40, 1 },      { 600, 19, 0.29 },
    { 635, 6.1, 0.38 },  { 650, 4, 1 },       { 1090, 4, 0.32 },   { 1580, 4, 0.24 },
    { 2450, 4, 0.28 },   { 3650, 4, 0.14 },   { 5450, 4, 0.095 },  { 7550, 4, 0.078 },
};
static const Mode bass[] = {
    { 60, 15, 1.5 },    { 85, 18, 0.55 },   { 105, 25, 0.95 },  { 130, 25, 0.94 },
    { 225, 4, 0.28 },   { 390, 4, 1.4 },    { 415, 19, 0.66 },  { 580, 14, 0.32 },
    { 650, 40, 0.13 },  { 685, 20, 0.11 },  { 765, 40, 0.21 },  { 875, 11, 0.15 },
    { 1250, 4, 0.39 },  { 1830, 4, 0.26 },  { 2750, 4, 0.12 },  { 4150, 4, 0.12 },
};

/* Each member's table, and the corner of its radiation, in Hz: at its A0,
   but a bass radiates its lowest octave more weakly still. */
static const struct { const Mode *modes; int count; double radiationHz; } members[] = {
    { violin, (int)(sizeof violin / sizeof violin[0]), 275 },
    { viola, (int)(sizeof viola / sizeof viola[0]), 230 },
    { cello, (int)(sizeof cello / sizeof cello[0]), 100 },
    { bass, (int)(sizeof bass / sizeof bass[0]), 90 },
};
static const int MEMBERS = (int)(sizeof members / sizeof members[0]);
static const char *const memberNames[] = { "Violin", "Viola", "Cello", "Bass" };
static const char *const radiationNames[] = { "None", "The member's" };

#define BODY_SIZE_LO 0.5f
#define BODY_SIZE_HI 2.0f
#define BODY_SIGNATURE 4          /* the modes the literature places */
#define BODY_MAKER_LOW 0.04
#define BODY_MAKER_HIGH 0.12
#define BODY_MAKER_DB 6.0

enum { IN_ARG, IN_MEMBER, IN_SIZE, IN_RADIATION, IN_MAKER, OUT_ARG, INOUT_STATE };
enum { BODY_MEMBER = 2 * thkModal::MODES_MAX, BODY_HP, BODY_STATE = BODY_HP + 4 };


/* A second-order high-pass, Butterworth: coefficients in double, the two
   states in float as the state arg holds them. */
struct Radiation
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;

    void set (double hz, double rate)
    {
        const double w = 2 * M_PI * hz / rate;
        const double alpha = sin(w) / sqrt(2.0);
        const double a0 = 1 + alpha;

        b0 = (float)((1 + cos(w)) / 2 / a0);
        b1 = (float)(-(1 + cos(w)) / a0);
        b2 = b0;
        a1 = (float)(-2 * cos(w) / a0);
        a2 = (float)((1 - alpha) / a0);
    }

    float tick (float x, float &s1, float &s2) const
    {
        const float y = b0 * x + s1;

        s1 = thsFlush(b1 * x - a1 * y + s2);
        s2 = thsFlush(b2 * x - a2 * y);
        return y;
    }
};

std::atomic<int> args[INOUT_STATE + 1];

static const char desc[] = "Body (a violin's, viola's, cello's or bass's wood and air)";
thPlugin::State    mystate = thPlugin::ACTIVE;

void module_cleanup (thPlugin *plugin)
{
    (void)plugin;
}

int module_init (thPlugin *plugin)
{
    plugin->setDesc(desc);
    plugin->setState(mystate);

    args[IN_ARG] = plugin->regArg("in", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_ARG], "The force on the bridge: osc::bow's out");
    plugin->setArgRange(args[IN_ARG], TH_MIN, TH_MAX);
    plugin->setArgUnits(args[IN_ARG], "full scale");
    args[IN_MEMBER] = plugin->regArg("member", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_MEMBER], "Which instrument's body");
    plugin->setArgValues(args[IN_MEMBER], memberNames, MEMBERS);
    args[IN_SIZE] = plugin->regArg("size", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_SIZE], "The body's size against the member's: "
                       "larger is lower");
    plugin->setArgRange(args[IN_SIZE], BODY_SIZE_LO, BODY_SIZE_HI);
    plugin->setArgDefault(args[IN_SIZE], 1);
    /* Off unless asked: spliced onto anything else -- a bass line, as
       the breeders do -- the radiation of a violin's air would take the
       low end away. */
    args[IN_RADIATION] = plugin->regArg("radiation", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_RADIATION], "Whether the body radiates as "
                       "the instrument does, weakly under its air resonance, "
                       "or is its modes alone");
    plugin->setArgValues(args[IN_RADIATION], radiationNames, 2);
    args[IN_MAKER] = plugin->regArg("maker", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_MAKER], "Which instrument of the member: 0 "
                       "the table's, another whole number another one, its "
                       "modes a few percent apart and a few dB louder or "
                       "softer");

    args[OUT_ARG] = plugin->regArg("out", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_ARG], "What the body radiates");
    plugin->setArgUnits(args[OUT_ARG], "full scale");

    /* u and v of each mode, then the member they ring for. */
    args[INOUT_STATE] = plugin->regArg("state", thPlugin::ARG_STATE);

    return 0;
}

void module_prepare (thNode *node, thSynthTree *mod, unsigned int samples,
                     int voice)
{
    (void)samples;
    if (voice)
        mod->getArg(node, args[INOUT_STATE])->reserve(BODY_STATE);
}

/* A draw in [-1, 1) for mode `k' of instrument `maker', and `which' of
   the draws it has. */
static double makerDraw (int maker, int k, int which)
{
    uint32_t h = (uint32_t)maker * 2654435761u + (uint32_t)(k * 2 + which) * 40503u;

    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    h *= 3266489917u;
    h ^= h >> 16;
    return (double)(h >> 8) / (1u << 23) - 1;
}

/* The bank for `member' at `size', made by `maker': its radii from each
   Q at the scaled frequency, its gains to match, and the kernel's
   rotations. */
static void design (int member, float size, int maker, double rate,
                    thkModal::Ctl &c, Radiation &hp)
{
    const Mode *t = members[member].modes;
    const int n = members[member].count;
    double hz[thkModal::MODES_MAX], r[thkModal::MODES_MAX], g[thkModal::MODES_MAX];
    double gain[thkModal::MODES_MAX], table = 0, made = 0;

    for (int k = 0; k < n; k++)
    {
        double at = t[k].hz;

        gain[k] = t[k].gain;
        if (maker)
        {
            at *= 1 + (k < BODY_SIGNATURE ? BODY_MAKER_LOW : BODY_MAKER_HIGH) *
                      makerDraw(maker, k, 0);
            if (k >= BODY_SIGNATURE)
            {
                table += t[k].gain * t[k].gain;
                gain[k] *= pow(10, BODY_MAKER_DB * makerDraw(maker, k, 1) / 20);
                made += gain[k] * gain[k];
            }
        }
        hz[k] = at / size;
    }
    for (int k = 0; k < n; k++)
    {
        if (maker && k >= BODY_SIGNATURE)
            gain[k] *= sqrt(table / made);
        r[k] = exp(-M_PI * hz[k] / (t[k].q * rate));
        g[k] = 2 * (1 - r[k]) * gain[k];
    }

    const thkModal::Material m = { hz, n, n, 0, 0, 0, "" };

    thkModal::tune(m, n, 1, rate, r, g, c);
    hp.set(members[member].radiationHz / size, rate);
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    thArg *in_arg = mod->getArg(node, args[IN_ARG]);
    thArg *in_member = mod->getArg(node, args[IN_MEMBER]);
    thArg *in_size = mod->getArg(node, args[IN_SIZE]);
    thArg *in_radiation = mod->getArg(node, args[IN_RADIATION]);
    thArg *in_maker = mod->getArg(node, args[IN_MAKER]);
    thArg *inout_state = mod->getArg(node, args[INOUT_STATE]);
    float *out = mod->getArg(node, args[OUT_ARG])->allocate(windowlen);
    float st[BODY_STATE];

    /* A non-finite state would ring for good; the bank cannot make one,
       so this is about what arrived before. */
    for (int k = 0; k < BODY_STATE; k++)
    {
        st[k] = (*inout_state)[k];
        if (!thIsFinite(st[k]))
            st[k] = 0;
    }

    float *u = st, *v = st + thkModal::MODES_MAX;
    thkModal::Ctl c;
    Radiation hp;
    int was = (int)st[BODY_MEMBER] - 1, lastMember = -1, lastMaker = 0;
    float lastSize = 0;

    for (unsigned int i = 0; i < windowlen; i++)
    {
        const float x = (*in_arg)[i];
        const int member = (int)thClampArg(roundf((*in_member)[i]), 0, MEMBERS - 1);
        const float sz = (*in_size)[i];
        const float size = sz == 0 || !thIsFinite(sz) ? 1
                         : thClampArg(sz, BODY_SIZE_LO, BODY_SIZE_HI);
        const float mk = (*in_maker)[i];
        const int maker = thIsFinite(mk) ? (int)thClampArg(roundf(mk), -1e6f, 1e6f) : 0;

        if (member != lastMember || size != lastSize || maker != lastMaker)
        {
            /* Another member's modes are other modes: what the last left
               ringing would ring on at the wrong frequencies. */
            if (was >= 0 && member != was)
                memset(st, 0, sizeof st);
            was = member;
            design(member, size, maker, samples, c, hp);
            lastMember = member;
            lastSize = size;
            lastMaker = maker;
        }

        const float y = thkModal::tick(c, thIsFinite(x) ? x : 0, u, v);
        /* Run whether it is heard or not: held while off, it would come
           back with what it had then. */
        const float radiated = hp.tick(hp.tick(y, st[BODY_HP], st[BODY_HP + 1]),
                                       st[BODY_HP + 2], st[BODY_HP + 3]);

        out[i] = (*in_radiation)[i] >= 0.5f ? radiated : y;
    }

    st[BODY_MEMBER] = (float)(was + 1);

    float *last = inout_state->allocate(BODY_STATE);

    memcpy(last, st, sizeof st);

    return 0;
}
