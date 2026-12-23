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

/*
 * statecheck -- the three nodes an expression cannot be, measured.
 *
 * `misc::slew', `filt::svf' and `osc::noise' are what is left of the node
 * list once arithmetic over signals exists: each one carries state from one
 * sample to the next, which is precisely what a tree of math:: nodes cannot
 * do. State is also what makes them worth a harness. A plugin whose output
 * is a function of its inputs is checked by reading it; one that remembers
 * has a step response, a frequency response and a window boundary, and none
 * of those is visible in a render of the corpus.
 *
 * What is claimed here, in the order the plugins are checked:
 *
 *   misc::slew   reaches 63% of a step at `time' and 98% at four times it,
 *                which is what makes `time' a time constant rather than a
 *                duration; `time = 0' is a wire.
 *
 *   filt::svf    passes DC through its low output and stops it at its high
 *                one; its band output peaks at 1 at the cutoff whatever the
 *                resonance is; its three outputs sum to the input, which is
 *                the property that makes them mixable; and it stays finite
 *                at every corner of cutoff against resonance, which the
 *                other filters in the tree only manage because they are
 *                clamped into it.
 *
 *   osc::noise   is the same noise twice from two fresh synths, stays
 *                inside `amp', and gets darker from white to pink to brown
 *                -- measured as the size of the step between one sample and
 *                the next, which is a high-pass and so a spectral tilt with
 *                no FFT in it.
 *
 * And, for all three, that a window boundary is not an event: the same
 * samples come out cut into windows of one as into windows of five hundred.
 * That is hostcheck's property, which every stateful plugin has to have and
 * which nothing else would catch here -- a filter that kept its history in a
 * local would pass every other check on this list.
 *
 * Graphs are built in C++ rather than parsed, the way hostcheck does it: the
 * inputs wanted here are step functions and steady sines at named
 * frequencies, and none of them is a thing the corpus contains.
 *
 *     scripts/statecheck -p build/plugins/
 *
 * Exit status is the number of failures.
 */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <deque>
#include <string>
#include <system_error>
#include <vector>

#include "thUtil.h"

#include "think.h"
#include "../plugins/dist/fold.h"
#include "../plugins/osc/samplehits.h"
#include "../plugins/osc/wavetable.h"

using std::string;
using std::vector;

static int failed = 0;

static void ok (const string &what)
{
    printf("ok    %s\n", what.c_str());
}

static void fail (const string &what, const string &detail)
{
    printf("FAIL  %s%s%s\n", what.c_str(), detail.empty() ? "" : ": ",
           detail.c_str());
    failed++;
}

static void okOrFail (bool good, const string &what, const string &detail)
{
    if (good)
        ok(what);
    else
        fail(what, detail);
}

static string num (double v)
{
    char buf[64];

    snprintf(buf, sizeof(buf), "%.6g", v);

    return buf;
}

/* ---- building a graph without a .dsp ------------------------------------
 *
 * hostcheck's shape, and for its reason: these are inputs the corpus has no
 * way to hold.
 */

struct Wire   { const char *arg, *fromNode, *fromArg; };
struct Value  { const char *arg; float value; };
/* The one arg in the tree that is not a number: osc::sample's `file'. */
struct Text   { const char *arg; const char *value; };

struct NodeSpec
{
    const char *name;
    const char *spelling;              /* "filt/svf" */
    vector<Value> values;
    vector<Text>  texts;
    vector<Wire>  wires;
};

struct Watch { const char *node, *arg; };

static bool
buildGraph (thSynth &synth, thSynthTree &tree, const vector<NodeSpec> &spec,
            string &why)
{
    for (size_t i = 0; i < spec.size(); i++)
    {
        thPlugin *p =
            synth.getPluginManager()->getOrLoadPlugin(spec[i].spelling);

        if (p == NULL || p->state() == thPlugin::NOTLOADED)
        {
            why = string("could not load ") + spec[i].spelling;
            return false;
        }

        tree.newNode(new thNode(spec[i].name, p), true);
    }

    for (size_t i = 0; i < spec.size(); i++)
    {
        thNode *n = tree.findNode(spec[i].name);

        for (size_t v = 0; v < spec[i].values.size(); v++)
            n->setArg(spec[i].values[v].arg, spec[i].values[v].value);

        for (size_t t = 0; t < spec[i].texts.size(); t++)
            n->setTextArg(spec[i].texts[t].arg, spec[i].texts[t].value);

        for (size_t w = 0; w < spec[i].wires.size(); w++)
            n->setArg(spec[i].wires[w].arg, spec[i].wires[w].fromNode,
                      spec[i].wires[w].fromArg);
    }

    /* The synthetic io node thcNodeHost invents, for the same reason:
       process() fires what it can reach from there, and every node in these
       graphs is reachable from its first output. */
    thNode *io = new thNode("ionode", NULL);

    tree.newNode(io, true);

    for (size_t i = 0; i < spec.size(); i++)
    {
        thPlugin *p =
            synth.getPluginManager()->getOrLoadPlugin(spec[i].spelling);
        string outArg;

        for (int a = 0; p != NULL && a < p->argCount(); a++)
            if (p->getArgDir(a) == thPlugin::ARG_OUT)
            {
                outArg = p->getArgName(a);
                break;
            }

        if (!outArg.empty())
            io->setArg(spec[i].name, spec[i].name, outArg);
    }

    tree.setIONode("ionode");
    tree.buildArgMap();
    tree.setPointers();
    tree.buildSynthTree();

    return true;
}

/* `samples' samples of each watched arg, cut into windows of `windowlen'.
 *
 * A fresh synth per call: two renders that shared one would share every
 * plugin's per-synth state, and osc::noise's whole determinism claim is
 * about what a fresh one does. */
static bool
render (const string &pluginPath, const vector<NodeSpec> &spec,
        const vector<Watch> &watch, unsigned windowlen, unsigned samples,
        vector< vector<float> > &out, string &why,
        int rate = TH_DEFAULT_SAMPLES)
{
    thSynth synth(pluginPath, (int)windowlen, rate);
    thSynthTree tree("statecheck", &synth);

    if (!buildGraph(synth, tree, spec, why))
        return false;

    vector<thArg *> args;

    for (size_t w = 0; w < watch.size(); w++)
    {
        thNode *n = tree.findNode(watch[w].node);
        thArg *a = n ? n->getArg(watch[w].arg) : NULL;

        if (a == NULL)
        {
            why = string(watch[w].node) + " has no arg '" + watch[w].arg + "'";
            return false;
        }

        args.push_back(a);
    }

    out.assign(watch.size(), vector<float>());

    for (unsigned done = 0; done < samples; done += windowlen)
    {
        tree.setActiveNodes();
        tree.process(windowlen);

        for (unsigned i = 0; i < windowlen && done + i < samples; i++)
            for (size_t w = 0; w < args.size(); w++)
                out[w].push_back((*args[w])[i]);
    }

    return true;
}

/* One watched arg, which is what most of the checks below want. */
static bool
render1 (const string &pluginPath, const vector<NodeSpec> &spec,
         const char *node, const char *arg, unsigned windowlen,
         unsigned samples, vector<float> &out, string &why)
{
    vector<Watch> watch;
    vector< vector<float> > got;
    Watch w = { node, arg };

    watch.push_back(w);

    if (!render(pluginPath, spec, watch, windowlen, samples, got, why))
        return false;

    out = got[0];

    return true;
}

/* The same graph at two window lengths, bitwise. A stateful plugin that
   keeps anything in a local, or reads buf[i - 1] without remembering
   buf[len - 1], differs here and nowhere else. */
static void
windowsAgree (const string &pluginPath, const vector<NodeSpec> &spec,
              const char *node, const char *arg, const string &what,
              unsigned samples = 2000)
{
    vector<float> one, many;
    string why;

    if (!render1(pluginPath, spec, node, arg, 1, samples, one, why) ||
        !render1(pluginPath, spec, node, arg, 500, samples, many, why))
    {
        fail(what, why);
        return;
    }

    for (size_t i = 0; i < one.size() && i < many.size(); i++)
        if (memcmp(&one[i], &many[i], sizeof(float)) != 0)
        {
            fail(what, "sample " + num((double)i) + ": " + num(one[i]) +
                       " one at a time, " + num(many[i]) + " five hundred");
            return;
        }

    ok(what);
}

static double rms (const vector<float> &v, size_t from)
{
    double sum = 0;
    size_t n = 0;

    for (size_t i = from; i < v.size(); i++, n++)
        sum += (double)v[i] * v[i];

    return n ? sqrt(sum / n) : 0;
}

/* The largest excursion, which for a settled sine is its amplitude. */
static double peak (const vector<float> &v, size_t from)
{
    double top = 0;

    for (size_t i = from; i < v.size(); i++)
        if (fabs(v[i]) > top)
            top = fabs(v[i]);

    return top;
}

static bool allFinite (const vector<float> &v)
{
    for (size_t i = 0; i < v.size(); i++)
        if (!thIsFinite(v[i]))
            return false;

    return true;
}

/* ---- misc::slew --------------------------------------------------------- */

/* A square wave into the lag: one edge, of a known size, at a sample the
   harness finds rather than assumes. A constant would not do -- the lag
   starts where its input is, so a signal that never moves is a signal it
   never lags -- and that is itself one of the things checked below. */
static vector<NodeSpec> slewGraph (float time, float hz)
{
    vector<NodeSpec> spec;
    NodeSpec src, lag;

    src.name = "src";
    src.spelling = "osc/simple";

    Value f = { "freq", hz };
    Value a = { "amp", TH_MAX };
    Value w = { "waveform", 2 };           /* square */

    src.values.push_back(f);
    src.values.push_back(a);
    src.values.push_back(w);

    lag.name = "lag";
    lag.spelling = "misc/slew";

    Value t = { "time", time };
    Wire  in = { "in", "src", "out" };

    lag.values.push_back(t);
    lag.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(lag);

    return spec;
}

/* The first sample at which the square changed, which is the edge the
   response below is measured from. */
static size_t firstEdge (const vector<float> &v)
{
    for (size_t i = 1; i < v.size(); i++)
        if (v[i] != v[i - 1])
            return i;

    return 0;
}

static void checkSlew (const string &pluginPath)
{
    /* 1 - 1/e and 1 - 1/e^4. What `time' means. */
    static const double AT_ONE  = 0.6321205588;
    static const double AT_FOUR = 0.9816843611;

    static const float times[] = { 32, 441, 4410 };

    int checked = 0;
    bool bad = false;
    bool started = true;
    string startDetail;

    for (size_t c = 0; c < sizeof(times) / sizeof(times[0]); c++)
    {
        const float t = times[c];
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "src", "out" };
        Watch w1 = { "lag", "out" };

        watch.push_back(w0);
        watch.push_back(w1);

        /* One hertz: the edge lands halfway through, which leaves room for
           four of the longest time constant before the square flips back. */
        if (!render(pluginPath, slewGraph(t, 1), watch, 256, 40000, got, why))
        {
            fail("misc::slew renders", why);
            bad = true;
            break;
        }

        const size_t e = firstEdge(got[0]);

        if (e == 0)
        {
            fail("the square this is measured against has an edge in it", "");
            bad = true;
            break;
        }

        /* Before the edge the lag has nothing to lag: it started where its
           input was and the input has not moved. */
        for (size_t i = 0; i < e; i++)
            if (got[1][i] != got[0][i])
            {
                started = false;
                startDetail = "sample " + num((double)i) + ": input " +
                              num(got[0][i]) + ", lag " + num(got[1][i]);
                break;
            }

        const double from = got[0][e - 1], to = got[0][e];
        const double one = (got[1][e + (size_t)t - 1] - from) / (to - from);
        const double four =
            (got[1][e + (size_t)(t * 4) - 1] - from) / (to - from);

        /* A tenth of a percent: the discrete sum is the exponential exactly,
           so what is left is float rounding over four thousand steps. */
        if (fabs(one - AT_ONE) > 0.001 || fabs(four - AT_FOUR) > 0.001)
        {
            fail("a step reaches 63% at `time' and 98% at four of them",
                 "time " + num(t) + ": " + num(one) + " and " + num(four));
            bad = true;
            break;
        }

        checked++;
    }

    if (!bad)
    {
        ok("misc::slew: a step is 63% covered at `time', 98% at four of "
           "them (" + num(checked) + " time constants)");

        okOrFail(started, "misc::slew: a voice starts where its input is, "
                          "not at zero", startDetail);
    }

    /* A lag of less than a sample is a wire. `time = 0' is the one a graph
       writes; the negative and the fraction are what a knob or a node driving
       it can produce. */
    {
        static const float nothing[] = { 0, 0.5f, -100 };

        bool same = true;
        string detail;

        for (size_t c = 0; c < sizeof(nothing) / sizeof(nothing[0]); c++)
        {
            vector<Watch> watch;
            vector< vector<float> > got;
            string why;

            Watch w0 = { "src", "out" };
            Watch w1 = { "lag", "out" };

            watch.push_back(w0);
            watch.push_back(w1);

            if (!render(pluginPath, slewGraph(nothing[c], 400), watch, 64,
                        4096, got, why))
            {
                same = false;
                detail = why;
                break;
            }

            for (size_t i = 0; i < got[0].size(); i++)
                if (got[1][i] != got[0][i])
                {
                    same = false;
                    detail = "time " + num(nothing[c]) + ", sample " +
                             num((double)i) + ": input " + num(got[0][i]) +
                             ", lag " + num(got[1][i]);
                    break;
                }
        }

        okOrFail(same, "misc::slew: a `time' under one sample passes the "
                       "input straight through", detail);
    }

    windowsAgree(pluginPath, slewGraph(441, 40), "lag", "out",
                 "misc::slew: the same lag at one sample a window and at "
                 "five hundred");
}

/* ---- filt::svf ---------------------------------------------------------- */

/* A source into the filter. `freq' of 0 with a square wave is the closest
   thing to a constant the oscillators offer, so DC comes from osc::simple at
   a frequency the wavelength floor turns into one. */
static vector<NodeSpec> svfGraph (float freq, float amp, float cutoff,
                                  float res, int waveform)
{
    vector<NodeSpec> spec;
    NodeSpec src, filt;

    src.name = "src";
    src.spelling = "osc/simple";

    Value f = { "freq", freq };
    Value a = { "amp", amp };
    Value w = { "waveform", (float)waveform };

    src.values.push_back(f);
    src.values.push_back(a);
    src.values.push_back(w);

    filt.name = "filt";
    filt.spelling = "filt/svf";

    Value c = { "cutoff", cutoff };
    Value r = { "res", res };
    Wire  in = { "in", "src", "out" };

    filt.values.push_back(c);
    filt.values.push_back(r);
    filt.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(filt);

    return spec;
}

static void checkSvf (const string &pluginPath)
{
    /* ---- the three outputs sum to the input ---- */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        /* The source's output rather than the filter's `in': an arg that is
           a wire carries no samples of its own, so reading one from outside
           the callback gets the zero it was allocated with. Same buffer
           either way -- it is the one the callback dereferences. */
        Watch w0 = { "src", "out" };
        Watch w1 = { "filt", "out_low" };
        Watch w2 = { "filt", "out_band" };
        Watch w3 = { "filt", "out_high" };

        watch.push_back(w0);
        watch.push_back(w1);
        watch.push_back(w2);
        watch.push_back(w3);

        /* A sawtooth, so the sum has every frequency in it, and a quarter
           scale, so nothing reaches the output clip: the step at the end of
           each cycle arrives at out_high whole, on top of whatever the other
           two are carrying, which at half scale is enough to clip and the
           identity is then a statement about the clipper. */
        if (!render(pluginPath, svfGraph(300, 0.25f, 900, 0.7f, 1), watch, 256,
                    4096, got, why))
            fail("filt::svf renders", why);
        else
        {
            double worst = 0;

            for (size_t i = 0; i < got[0].size(); i++)
            {
                const double sum = (double)got[1][i] + got[2][i] + got[3][i];
                const double err = fabs(sum - got[0][i]);

                if (err > worst)
                    worst = err;
            }

            /* Single precision over a sum of three terms, each of order one:
               a few ulps. */
            okOrFail(worst < 1e-5,
                     "filt::svf: low + band + high is the input, sample for "
                     "sample", "worst error " + num(worst));
        }
    }

    /* ---- DC goes through the low output and not through the high one ---- */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "filt", "out_low" };
        Watch w1 = { "filt", "out_band" };
        Watch w2 = { "filt", "out_high" };

        watch.push_back(w0);
        watch.push_back(w1);
        watch.push_back(w2);

        /* A square at the wavelength floor is a constant for as long as this
           renders: half a cycle is eight million samples. */
        if (!render(pluginPath, svfGraph(0, 0.5f, 1000, 0.3f, 2), watch, 256,
                    8192, got, why))
            fail("filt::svf renders DC", why);
        else
        {
            /* Settled: four thousand samples is many time constants at a
               cutoff of a thousand hertz. */
            const double low = rms(got[0], 4096);
            const double band = rms(got[1], 4096);
            const double high = rms(got[2], 4096);
            const double in = 0.5;

            okOrFail(fabs(low - in) < 1e-3 && band < 1e-3 && high < 1e-3,
                     "filt::svf: a constant comes out of out_low unchanged "
                     "and out of the other two not at all",
                     "low " + num(low) + ", band " + num(band) + ", high " +
                     num(high));
        }
    }

    /* ---- the band output peaks at 1 at the cutoff, whatever the res ---- */
    {
        static const float resonances[] = { 0, 0.5f, 0.9f, 0.99f };
        static const float cutoffs[] = { 100, 1000, 5000 };

        double worst = 0;
        string detail;
        bool bad = false;

        for (size_t r = 0; r < sizeof(resonances) / sizeof(resonances[0]); r++)
            for (size_t c = 0; c < sizeof(cutoffs) / sizeof(cutoffs[0]); c++)
            {
                vector<float> out;
                string why;

                /* Long enough for the slowest of these to settle: a Q of 50
                   at a hundred hertz rings for about a second. */
                const unsigned samples = 200000;

                if (!render1(pluginPath,
                             svfGraph(cutoffs[c], 0.5f, cutoffs[c],
                                      resonances[r], 0),
                             "filt", "out_band", 512, samples, out, why))
                {
                    fail("filt::svf renders a sine at its cutoff", why);
                    bad = true;
                    break;
                }

                const double got = peak(out, samples * 3 / 4) / 0.5;

                if (fabs(got - 1.0) > worst)
                {
                    worst = fabs(got - 1.0);
                    detail = "cutoff " + num(cutoffs[c]) + ", res " +
                             num(resonances[r]) + ": " + num(got);
                }
            }

        if (!bad)
            /* One percent, and what is in it is the peak of a sampled sine
               falling between two samples rather than on one: the filter's
               own answer is exact. It was three percent when this filter
               oversampled by two, which is the measurement that stopped it
               oversampling -- see the head of plugins/filt/svf.cpp. */
            okOrFail(worst < 0.01,
                     "filt::svf: a sine at the cutoff leaves out_band at the "
                     "level it arrived, at every resonance", detail);
    }

    /* ---- resonance is resonance ---- */
    {
        double flat = 0, sharp = 0;
        vector<float> out;
        string why;

        /* A tenth of full scale: a Q of 5 on half of it is two and a half,
           and what would be measured then is the output clip. */
        if (!render1(pluginPath, svfGraph(1000, 0.1f, 1000, 0, 0), "filt",
                     "out_low", 512, 100000, out, why))
            fail("filt::svf renders", why);
        else
        {
            flat = peak(out, 75000);

            if (!render1(pluginPath, svfGraph(1000, 0.1f, 1000, 0.9f, 0),
                         "filt", "out_low", 512, 100000, out, why))
                fail("filt::svf renders", why);
            else
            {
                sharp = peak(out, 75000);

                /* res 0 is a damping of 2, so a Q of 0.5 and half the input
                   at the cutoff; res 0.9 is a Q of 5. */
                okOrFail(fabs(flat / 0.1 - 0.5) < 0.02 &&
                         fabs(sharp / 0.1 - 5.0) < 0.15,
                         "filt::svf: the low output at the cutoff is the Q, "
                         "and the Q is what `res' says",
                         "res 0: " + num(flat / 0.1) + ", res 0.9: " +
                         num(sharp / 0.1));
            }
        }
    }

    /* ---- and nothing anywhere in the plane goes non-finite ---- */
    {
        /* Past Nyquist and below zero on the cutoff, past the top and below
           the bottom on the resonance: the clamps are part of what is being
           checked, since a graph may drive either from a node. */
        static const float cutoffs[] = {
            -100, 0, 1, 20, 1000, 11025, 22050, 44100, 1e9f
        };
        static const float resonances[] = { -1, 0, 0.5f, 0.99f, 1, 4 };

        int cases = 0;
        bool bad = false;

        for (size_t c = 0; c < sizeof(cutoffs) / sizeof(cutoffs[0]) && !bad;
             c++)
            for (size_t r = 0;
                 r < sizeof(resonances) / sizeof(resonances[0]) && !bad; r++)
            {
                vector<Watch> watch;
                vector< vector<float> > got;
                string why;

                Watch w0 = { "filt", "out_low" };
                Watch w1 = { "filt", "out_band" };
                Watch w2 = { "filt", "out_high" };

                watch.push_back(w0);
                watch.push_back(w1);
                watch.push_back(w2);

                /* A full-scale saw at the cutoff is the worst case: every
                   harmonic, and the fundamental sitting on the resonance. */
                if (!render(pluginPath,
                            svfGraph(cutoffs[c] > 20 ? cutoffs[c] : 20,
                                     TH_MAX, cutoffs[c], resonances[r], 1),
                            watch, 512, 40000, got, why))
                {
                    fail("filt::svf renders at a corner", why);
                    bad = true;
                    break;
                }

                for (size_t w = 0; w < got.size(); w++)
                    if (!allFinite(got[w]))
                    {
                        fail("filt::svf stays finite at every corner",
                             "cutoff " + num(cutoffs[c]) + ", res " +
                             num(resonances[r]));
                        bad = true;
                        break;
                    }

                cases++;
            }

        if (!bad)
            ok("filt::svf: " + num(cases) + " corners of cutoff against "
               "resonance, every sample a number");
    }

    windowsAgree(pluginPath, svfGraph(300, 0.5f, 900, 0.9f, 1), "filt",
                 "out_low",
                 "filt::svf: the same filter at one sample a window and at "
                 "five hundred");
}

/* ---- osc::noise --------------------------------------------------------- */

static vector<NodeSpec> noiseGraph (float color, float amp)
{
    vector<NodeSpec> spec;
    NodeSpec n;

    n.name = "noise";
    n.spelling = "osc/noise";

    Value c = { "color", color };
    Value a = { "amp", amp };

    n.values.push_back(c);
    n.values.push_back(a);

    spec.push_back(n);

    return spec;
}

/* The average size of the step from one sample to the next, against the
   signal's own size. A first difference is a high-pass with a 6 dB an octave
   slope, so this is the spectral tilt with no FFT in it: white sits at
   sqrt(2), and every octave of darkening drops it. */
static double tilt (const vector<float> &v)
{
    vector<float> d;

    for (size_t i = 1; i < v.size(); i++)
        d.push_back(v[i] - v[i - 1]);

    const double level = rms(v, 0);

    return level > 0 ? rms(d, 0) / level : 0;
}

static void checkNoise (const string &pluginPath)
{
    static const char *const names[] = { "white", "pink", "brown" };

    vector<float> got[3];

    /* ---- two fresh synths, the same noise ---- */
    {
        bool same = true;
        string detail;

        for (int c = 0; c < 3 && same; c++)
        {
            vector<float> again;
            string why;

            if (!render1(pluginPath, noiseGraph((float)c, 0.5f), "noise",
                         "out", 256, 40000, got[c], why) ||
                !render1(pluginPath, noiseGraph((float)c, 0.5f), "noise",
                         "out", 256, 40000, again, why))
            {
                fail("osc::noise renders", why);
                return;
            }

            for (size_t i = 0; i < got[c].size(); i++)
                if (memcmp(&got[c][i], &again[i], sizeof(float)) != 0)
                {
                    same = false;
                    detail = string(names[c]) + " differs at sample " +
                             num((double)i);
                    break;
                }
        }

        okOrFail(same, "osc::noise: two fresh synths draw the same noise, "
                       "bit for bit, in all three colors", detail);
    }

    /* ---- and it stays inside `amp' ---- */
    {
        bool inside = true;
        string detail;

        for (int c = 0; c < 3; c++)
            if (peak(got[c], 0) > 0.5)
            {
                inside = false;
                detail = string(names[c]) + " reaches " +
                         num(peak(got[c], 0));
                break;
            }

        okOrFail(inside, "osc::noise: no color leaves `amp'", detail);
    }

    /* ---- white, then pink, then brown ---- */
    {
        const double w = tilt(got[0]), p = tilt(got[1]), b = tilt(got[2]);

        /* White's first difference is two independent draws, so its tilt is
           sqrt(2) exactly; the two filters take it down from there, and what
           is checked is the order and that each step is a real one rather
           than the exact figures, which are the coefficients' business. */
        okOrFail(fabs(w - sqrt(2.0)) < 0.01 && p < w * 0.75 && b < p * 0.25,
                 "osc::noise: white is flat, pink is darker, brown is darker "
                 "again", "white " + num(w) + ", pink " + num(p) +
                          ", brown " + num(b));
    }

    /* ---- and each color is at the level the plugin says ---- */
    {
        /* White is uniform over -amp..amp, so its RMS is amp/sqrt(3); pink
           and brown put five standard deviations at amp, so theirs is
           amp/5. Pinning these is what makes the scaling constants in the
           plugin a claim rather than a taste.
         *
           Two million samples, against forty thousand for everything else
           above: brown noise is mostly under fifty hertz, so a second of it
           holds a few dozen cycles of what it is made of and an RMS over
           that is several percent away from the true one on any given run.
           A minute of it settles to half of one. */
        const double want[3] = { 0.5 / sqrt(3.0), 0.5 / 5.0, 0.5 / 5.0 };

        bool good = true;
        string detail;

        for (int c = 0; c < 3; c++)
        {
            vector<float> run;
            string why;
            double level;

            if (!render1(pluginPath, noiseGraph((float)c, 0.5f), "noise",
                         "out", 1024, 2000000, run, why))
            {
                fail("osc::noise renders", why);
                return;
            }

            level = rms(run, 0);

            if (fabs(level - want[c]) > want[c] * 0.02)
            {
                good = false;
                detail = string(names[c]) + " is " + num(level) + ", not " +
                         num(want[c]);
                break;
            }
        }

        okOrFail(good, "osc::noise: white fills `amp' and pink and brown sit "
                       "five sigma inside it", detail);
    }

    /* ---- `color' is a selector, and `amp' of 0 is full scale ---- */
    {
        vector<float> pinkish, full;
        string why;

        if (!render1(pluginPath, noiseGraph(1.9f, 0.5f), "noise", "out", 256,
                     4000, pinkish, why) ||
            !render1(pluginPath, noiseGraph(0, 0), "noise", "out", 256, 4000,
                     full, why))
            fail("osc::noise renders", why);
        else
        {
            bool selector = true;

            for (size_t i = 0; i < pinkish.size(); i++)
                if (memcmp(&pinkish[i], &got[1][i], sizeof(float)) != 0)
                {
                    selector = false;
                    break;
                }

            okOrFail(selector && fabs(rms(full, 0) - TH_MAX / sqrt(3.0)) <
                                     TH_MAX * 0.02,
                     "osc::noise: 1.9 is pink, and an `amp' of 0 is full "
                     "scale", "");
        }
    }

    windowsAgree(pluginPath, noiseGraph(1, 0.5f), "noise", "out",
                 "osc::noise: the same noise at one sample a window and at "
                 "five hundred");
}

/* ---- misc::vibrato ------------------------------------------------------ */

/* A frequency that does not move, into the thing that moves it. That is
   every use of this node: `in' is what the note is and `out' is what the
   note does, and neither wants a source with a shape of its own. */
static vector<NodeSpec> vibratoGraph (float in, float rate, float depth,
                                      float delay, float rise)
{
    vector<NodeSpec> spec;
    NodeSpec vib;

    vib.name = "vib";
    vib.spelling = "misc/vibrato";

    Value i = { "in", in };
    Value r = { "rate", rate };
    Value d = { "depth", depth };
    Value l = { "delay", delay };
    Value g = { "rise", rise };

    vib.values.push_back(i);
    vib.values.push_back(r);
    vib.values.push_back(d);
    vib.values.push_back(l);
    vib.values.push_back(g);

    spec.push_back(vib);

    return spec;
}

/* The same bend, on the frequency of a sine, which is what a graph wires
   it to. What the oscillator does with it is the end-to-end claim: a
   wobble in `out' that no oscillator ever read would measure just as
   well and mean nothing. */
static vector<NodeSpec> vibratoSineGraph (float in, float rate, float depth)
{
    vector<NodeSpec> spec = vibratoGraph(in, rate, depth, 0, 0);
    NodeSpec osc;

    osc.name = "osc";
    osc.spelling = "osc/simple";

    Value a = { "amp", TH_MAX };
    Value w = { "waveform", 0 };            /* sine */
    Wire  f = { "freq", "vib", "out" };

    osc.values.push_back(a);
    osc.values.push_back(w);
    osc.wires.push_back(f);

    spec.push_back(osc);

    return spec;
}

/* Where a rising signal crosses zero, to a fraction of a sample. The
   spacing of these is an instantaneous frequency, which is the only way
   to ask an oscillator what note it is playing. */
static vector<double> upCrossings (const vector<float> &v)
{
    vector<double> out;

    for (size_t i = 1; i < v.size(); i++)
        if (v[i - 1] <= 0 && v[i] > 0)
            out.push_back((double)i - 1 +
                          (double)(-v[i - 1]) / (v[i] - v[i - 1]));

    return out;
}

static void checkVibrato (const string &pluginPath)
{
    const double rate = 5, depth = 100, carrier = 440;
    const double cycle = TH_DEFAULT_SAMPLES / rate;
    const double up = pow(2.0, depth / 1200.0);

    /* ---- the bend is `depth' cents, either way ---- */

    /* Four LFO cycles, so the extremes are reached whatever the phase
       does at the start. A cent is a thousandth of a semitone and the
       arithmetic is one exp2 in float: a thousandth of the bend is a
       loose tolerance for it and a tight one for anything else. */
    {
        vector<float> out;
        string why;

        if (!render1(pluginPath, vibratoGraph(carrier, rate, depth, 0, 0),
                     "vib", "out", 256, (unsigned)(cycle * 4), out, why))
            fail("misc::vibrato renders", why);
        else
        {
            double top = 0, bottom = out.empty() ? 0 : out[0];

            for (size_t i = 0; i < out.size(); i++)
            {
                if (out[i] > top)
                    top = out[i];

                if (out[i] < bottom)
                    bottom = out[i];
            }

            okOrFail(fabs(top / carrier - up) < 0.001 &&
                     fabs(bottom / carrier - 1 / up) < 0.001,
                     "misc::vibrato: the bend reaches `depth' cents either "
                     "way",
                     "wanted " + num(carrier * up) + " and " +
                     num(carrier / up) + ", got " + num(top) + " and " +
                     num(bottom));
        }
    }

    /* ---- and it goes round at `rate' ---- */

    {
        vector<float> out;
        string why;

        if (!render1(pluginPath, vibratoGraph(carrier, rate, depth, 0, 0),
                     "vib", "out", 256, (unsigned)(cycle * 6), out, why))
            fail("misc::vibrato renders", why);
        else
        {
            /* The bend either side of the note, whose crossings are the
               LFO's own -- `out' itself never reaches zero. */
            vector<float> bend;

            for (size_t i = 0; i < out.size(); i++)
                bend.push_back((float)(out[i] - carrier));

            const vector<double> at = upCrossings(bend);
            bool even = at.size() >= 5;
            string detail = "saw " + num((double)at.size()) + " cycles";

            for (size_t i = 1; i < at.size() && even; i++)
                if (fabs(at[i] - at[i - 1] - cycle) > 1)
                {
                    even = false;
                    detail = "cycle " + num((double)i) + " was " +
                             num(at[i] - at[i - 1]) + " samples, wanted " +
                             num(cycle);
                }

            okOrFail(even, "misc::vibrato: one cycle of the bend every "
                           "1/`rate' seconds", detail);
        }
    }

    /* ---- cents, not hertz ---- */

    /* The whole reason the arithmetic is an exponent. Two notes two
       octaves apart bend by the same *interval*, which means the two
       outputs divided by their own inputs are one signal. A vibrato in
       hertz passes every other check on this list and fails this one. */
    {
        vector<float> low, high;
        string why;

        if (!render1(pluginPath, vibratoGraph(110, rate, depth, 0, 0),
                     "vib", "out", 256, (unsigned)cycle, low, why) ||
            !render1(pluginPath, vibratoGraph(440, rate, depth, 0, 0),
                     "vib", "out", 256, (unsigned)cycle, high, why))
            fail("misc::vibrato renders", why);
        else
        {
            bool same = true;
            string detail;

            for (size_t i = 0; i < low.size() && i < high.size(); i++)
                if (fabs(low[i] / 110.0 - high[i] / 440.0) > 1e-6)
                {
                    same = false;
                    detail = "sample " + num((double)i) + ": " +
                             num(low[i] / 110.0) + " against " +
                             num(high[i] / 440.0);
                    break;
                }

            okOrFail(same, "misc::vibrato: the same interval at every "
                           "pitch, which is what cents buy", detail);
        }
    }

    /* ---- the note is held straight for `delay' ---- */

    {
        const double delay = TH_DEFAULT_SAMPLES / 2;
        vector<float> out;
        string why;

        if (!render1(pluginPath,
                     vibratoGraph(carrier, rate, depth, (float)delay, 0),
                     "vib", "out", 256,
                     (unsigned)(delay + cycle), out, why))
            fail("misc::vibrato renders", why);
        else
        {
            bool straight = true, moved = false;
            string detail;

            for (size_t i = 0; i < out.size(); i++)
            {
                if (i <= (size_t)delay && out[i] != (float)carrier)
                {
                    straight = false;
                    detail = "sample " + num((double)i) + " of " +
                             num(delay) + " was already " + num(out[i]);
                    break;
                }

                if (i > (size_t)delay && fabs(out[i] - carrier) > 1)
                    moved = true;
            }

            okOrFail(straight && moved,
                     "misc::vibrato: nothing bends until `delay' is up, and "
                     "then it does", detail);
        }
    }

    /* ---- and grows into it over `rise' ---- */

    /* Cycle by cycle: each one has to reach further than the one before
       it, and the ones after the ramp has finished have to reach the
       whole way. A ramp that jumped, or one that never arrived, is a
       different sequence of peaks from this one. */
    {
        const double rise = cycle * 2;               /* two LFO cycles */
        vector<float> out;
        string why;

        if (!render1(pluginPath,
                     vibratoGraph(carrier, rate, depth, 0, (float)rise),
                     "vib", "out", 256, (unsigned)(cycle * 8), out, why))
            fail("misc::vibrato renders", why);
        else
        {
            vector<double> reach;

            for (size_t c = 0; c * cycle < out.size(); c++)
            {
                double top = 0;

                for (size_t i = (size_t)(c * cycle);
                     i < out.size() && i < (size_t)((c + 1) * cycle); i++)
                    if (out[i] - carrier > top)
                        top = out[i] - carrier;

                reach.push_back(top);
            }

            bool growing = reach.size() >= 6;
            string detail;

            for (size_t c = 1; c < reach.size() && c < 3 && growing; c++)
                if (reach[c] <= reach[c - 1])
                {
                    growing = false;
                    detail = "cycle " + num((double)c) + " reached " +
                             num(reach[c]) + " after " + num(reach[c - 1]);
                }

            /* Two cycles of ramp, so by the fourth the bend is whole. */
            for (size_t c = 3; c < reach.size() && growing; c++)
                if (fabs(reach[c] - carrier * (up - 1)) > 0.5)
                {
                    growing = false;
                    detail = "cycle " + num((double)c) + " reached " +
                             num(reach[c]) + ", wanted " +
                             num(carrier * (up - 1));
                }

            okOrFail(growing, "misc::vibrato: the bend grows over `rise' "
                              "and stays there afterwards", detail);
        }
    }

    /* ---- on a sine, which is what a graph wires it to ---- */

    /* The end-to-end claim: an oscillator reading this plays a note whose
       own frequency is `depth' cents either way. Measured off the sine's
       zero crossings, which is how you would measure a real one. */
    {
        const double wide = 200;
        vector<float> out;
        string why;

        if (!render1(pluginPath, vibratoSineGraph(220, rate, (float)wide),
                     "osc", "out", 256, (unsigned)(cycle * 4), out, why))
            fail("misc::vibrato on a sine renders", why);
        else
        {
            const vector<double> at = upCrossings(out);
            double fastest = 0, slowest = 1e9;

            for (size_t i = 1; i < at.size(); i++)
            {
                const double hz = TH_DEFAULT_SAMPLES / (at[i] - at[i - 1]);

                if (hz > fastest)
                    fastest = hz;

                if (hz < slowest)
                    slowest = hz;
            }

            /* One period at a time, so the measurement is of the average
               over that period rather than of the peak of the bend -- the
               LFO moves under it. A percent of the interval is what that
               costs at these numbers. */
            const double want = pow(2.0, wide / 1200.0);

            okOrFail(at.size() > 100 &&
                     fabs(fastest / 220.0 - want) < 0.01 &&
                     fabs(slowest / 220.0 - 1 / want) < 0.01,
                     "misc::vibrato: a sine reading it plays `depth' cents "
                     "either side of its note",
                     "wanted " + num(220 * want) + " and " +
                     num(220 / want) + ", measured " + num(fastest) +
                     " and " + num(slowest));
        }
    }

    /* ---- `restart' holds it at the note's start ---- */

    /* Bending before it, straight while it is up and for `delay' after it
       falls, then bending again; as a slur wants. */
    vector<NodeSpec> restarted = vibratoGraph(carrier, rate, depth, TH_DEFAULT_SAMPLES / 4, 0);
    {
        const size_t half = TH_DEFAULT_SAMPLES / 2, delay = TH_DEFAULT_SAMPLES / 4;
        NodeSpec sq;

        /* Below 0 for `half', above it for `half', below again. */
        sq.name = "sq";
        sq.spelling = "osc/simple";
        sq.values.push_back(Value{ "freq", (float)TH_DEFAULT_SAMPLES / (2 * half) });
        sq.values.push_back(Value{ "amp", 1 });
        sq.values.push_back(Value{ "waveform", 2 });
        restarted[0].wires.push_back(Wire{ "restart", "sq", "out" });
        restarted.insert(restarted.begin(), sq);

        vector<float> out;
        string why;

        if (!render1(pluginPath, restarted, "vib", "out", 256,
                     (unsigned)(2 * half + delay + cycle), out, why))
            fail("misc::vibrato renders", why);
        else
        {
            auto swing = [&] (size_t from, size_t to)
            {
                double most = 0;

                for (size_t i = from; i < to; i++)
                    most = fmax(most, fabs(out[i] - carrier));
                return most;
            };
            const double before = swing(delay, half), held = swing(half, 2 * half + delay),
                         after = swing(2 * half + delay, out.size());

            okOrFail(before > 10 && held == 0 && after > 10,
                     "misc::vibrato: `restart' holds the note straight, and "
                     "for `delay' after it falls",
                     "swings of " + num(before) + ", " + num(held) + " and " +
                     num(after) + " Hz");
        }
    }

    windowsAgree(pluginPath, restarted, "vib", "out",
                 "misc::vibrato: a restart at one sample a window and at five "
                 "hundred", (unsigned)(TH_DEFAULT_SAMPLES * 3 / 2));

    windowsAgree(pluginPath, vibratoGraph(carrier, rate, depth, 1000, 1000),
                 "vib", "out",
                 "misc::vibrato: the same bend at one sample a window and "
                 "at five hundred");
}

/* ---- delay::allpass ----------------------------------------------------- */

/* A steady sine into the line, which is how you ask a filter what it
   does to a frequency. */
static vector<NodeSpec> allpassSineGraph (float hz, float delay, float gain)
{
    vector<NodeSpec> spec;
    NodeSpec src, ap;

    src.name = "src";
    src.spelling = "osc/simple";

    Value f = { "freq", hz };
    Value a = { "amp", TH_MAX };
    Value w = { "waveform", 0 };            /* sine */

    src.values.push_back(f);
    src.values.push_back(a);
    src.values.push_back(w);

    ap.name = "ap";
    ap.spelling = "delay/allpass";

    Value d = { "delay", delay };
    Value g = { "gain", gain };
    Wire  in = { "in", "src", "out" };

    ap.values.push_back(d);
    ap.values.push_back(g);
    ap.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(ap);

    return spec;
}

/* And a burst into it, which is how you ask what it does to a room. An
   env::ad with no attack fires once at the top of the voice and is over
   in `d' samples, so what follows is the line's own answer. */
static vector<NodeSpec> allpassBurstGraph (float delay, float gain)
{
    vector<NodeSpec> spec = allpassSineGraph(0, delay, gain);

    spec[0].spelling = "env/ad";
    spec[0].values.clear();

    Value a = { "a", 0 };
    Value d = { "d", 64 };
    Value p = { "p", TH_MAX };

    spec[0].values.push_back(a);
    spec[0].values.push_back(d);
    spec[0].values.push_back(p);

    return spec;
}

static double energy (const vector<float> &v, size_t from)
{
    double sum = 0;

    for (size_t i = from; i < v.size(); i++)
        sum += (double)v[i] * v[i];

    return sum;
}

static void checkAllpass (const string &pluginPath)
{
    const float delay = 137, gain = 0.7f;

    /* ---- every frequency comes out at the level it went in ---- */

    /* Which is the whole name of the thing. RMS rather than peak,
       because the two signals are the same sine at different phases and
       a sampled peak depends on where the samples fall in the cycle --
       a quarter of a percent at these frequencies, which is the size of
       the answer. Over a settled second, whole cycles either way. */
    {
        static const float hz[] = { 110, 440, 1000, 5000, 11025 };

        bool flat = true;
        string detail;

        for (size_t c = 0; c < sizeof(hz) / sizeof(hz[0]) && flat; c++)
        {
            vector<Watch> watch;
            vector< vector<float> > got;
            string why;

            Watch w0 = { "src", "out" };
            Watch w1 = { "ap", "out" };

            watch.push_back(w0);
            watch.push_back(w1);

            if (!render(pluginPath, allpassSineGraph(hz[c], delay, gain),
                        watch, 256, 44100, got, why))
            {
                fail("delay::allpass renders", why);
                return;
            }

            const double in = rms(got[0], 4410), out = rms(got[1], 4410);

            if (fabs(out / in - 1) > 0.01)
            {
                flat = false;
                detail = num(hz[c]) + " Hz came out at " +
                         num(out / in) + " of the level it went in at";
            }
        }

        okOrFail(flat, "delay::allpass: every frequency comes out at the "
                       "level it went in at", detail);
    }

    /* ---- and it is not a wire ---- */

    /* Flat on its own would be satisfied by a plugin that returned its
       input. What an allpass does is move it in time, so the output has
       to be a different signal with the same amplitude -- and with a
       delay of a third of a cycle, a very different one. */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "src", "out" };
        Watch w1 = { "ap", "out" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath, allpassSineGraph(110, delay, gain), watch,
                    256, 20000, got, why))
            fail("delay::allpass renders", why);
        else
        {
            double apart = 0;

            for (size_t i = 4410; i < got[0].size(); i++)
                if (fabs(got[0][i] - got[1][i]) > apart)
                    apart = fabs(got[0][i] - got[1][i]);

            okOrFail(apart > TH_MAX * 0.5,
                     "delay::allpass: the output is the input moved in "
                     "time, not the input",
                     "furthest apart they got was " + num(apart));
        }
    }

    /* ---- a burst comes out with the energy it went in with ---- */

    /* Parseval, in the time domain and on the tape: a filter with a flat
       magnitude response neither adds energy nor loses it, so summing
       the squares either side is a check on the arithmetic that needs no
       spectrum. The tail has to have run out first -- 0.7 to the
       hundredth is nothing -- or this measures the render length. */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "src", "out" };
        Watch w1 = { "ap", "out" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath, allpassBurstGraph(delay, gain), watch, 256,
                    40000, got, why))
            fail("delay::allpass renders", why);
        else
        {
            const double in = energy(got[0], 0), out = energy(got[1], 0);

            okOrFail(in > 0 && fabs(out / in - 1) < 0.001,
                     "delay::allpass: a burst comes out with the energy it "
                     "went in with",
                     "energy out over energy in was " + num(out / in));

            /* And it comes out as a run of echoes a `delay' apart, each
               quieter than the last. The first block holds the input's
               own inverted copy, so the comparison starts at the
               second. */
            vector<double> block;

            for (size_t b = 0; (b + 1) * (size_t)delay < got[1].size(); b++)
                block.push_back(peak(vector<float>(
                    got[1].begin() + (size_t)(b * delay),
                    got[1].begin() + (size_t)((b + 1) * delay)), 0));

            bool decays = block.size() > 20;
            string detail = "saw " + num((double)block.size()) + " blocks";

            for (size_t b = 2; b < 20 && b < block.size() && decays; b++)
                if (!(block[b] < block[b - 1]))
                {
                    decays = false;
                    detail = "echo " + num((double)b) + " was " +
                             num(block[b]) + " after " + num(block[b - 1]);
                }

            okOrFail(decays, "delay::allpass: the echoes are `delay' apart "
                             "and each is quieter than the last", detail);
        }
    }

    /* ---- and `gain = 0' is a plain delay ---- */

    /* The identity a graph reaches for when it wants the line and not the
       allpass, and the one case where the output can be named exactly:
       the input, `delay' samples ago, to the bit. */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "src", "out" };
        Watch w1 = { "ap", "out" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath, allpassSineGraph(440, delay, 0), watch, 256,
                    20000, got, why))
            fail("delay::allpass renders", why);
        else
        {
            bool same = true;
            string detail;

            for (size_t i = (size_t)delay; i < got[0].size() && same; i++)
                if (memcmp(&got[1][i], &got[0][i - (size_t)delay],
                           sizeof(float)) != 0)
                {
                    same = false;
                    detail = "sample " + num((double)i) + ": " +
                             num(got[1][i]) + " against " +
                             num(got[0][i - (size_t)delay]);
                }

            okOrFail(same, "delay::allpass: `gain = 0' is a plain delay of "
                           "`delay' samples", detail);
        }
    }

    windowsAgree(pluginPath, allpassSineGraph(440, delay, gain), "ap", "out",
                 "delay::allpass: the same tail at one sample a window and "
                 "at five hundred");
}

/* ---- delay::chorus ------------------------------------------------------ */

static vector<NodeSpec> chorusGraph (float hz, float rate, float depth,
                                     float delay, float mix, float taps)
{
    vector<NodeSpec> spec;
    NodeSpec src, ch;

    src.name = "src";
    src.spelling = "osc/simple";

    Value f = { "freq", hz };
    Value a = { "amp", TH_MAX };
    Value w = { "waveform", 0 };            /* sine */

    src.values.push_back(f);
    src.values.push_back(a);
    src.values.push_back(w);

    ch.name = "ch";
    ch.spelling = "delay/chorus";

    Value r = { "rate", rate };
    Value dp = { "depth", depth };
    Value dl = { "delay", delay };
    Value mx = { "mix", mix };
    Value tp = { "taps", taps };
    Wire  in = { "in", "src", "out" };

    ch.values.push_back(r);
    ch.values.push_back(dp);
    ch.values.push_back(dl);
    ch.values.push_back(mx);
    ch.values.push_back(tp);
    ch.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(ch);

    return spec;
}

/* A click into one tap that does not move: the comb, with nothing else in
 * it. `mix = 1' so the output is the tap alone, `rate' and `depth' zero so
 * the tap sits exactly `delay' samples back, and one tap so the loop gain is
 * the knob rather than the knob over the number of readers.
 *
 * env::ad with no attack is the burst delay::allpass uses for the same job.
 */
static vector<NodeSpec> chorusClickGraph (float delay, float feedback)
{
    vector<NodeSpec> spec;
    NodeSpec src, ch;

    src.name = "src";
    src.spelling = "env/ad";

    Value a = { "a", 0 };
    Value d = { "d", 32 };
    Value p = { "p", TH_MAX };

    src.values.push_back(a);
    src.values.push_back(d);
    src.values.push_back(p);

    ch.name = "ch";
    ch.spelling = "delay/chorus";

    Value r = { "rate", 0 };
    Value dp = { "depth", 0 };
    Value dl = { "delay", delay };
    Value mx = { "mix", 1 };
    Value tp = { "taps", 1 };
    Value fb = { "feedback", feedback };
    Wire  in = { "in", "src", "out" };

    ch.values.push_back(r);
    ch.values.push_back(dp);
    ch.values.push_back(dl);
    ch.values.push_back(mx);
    ch.values.push_back(tp);
    ch.values.push_back(fb);
    ch.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(ch);

    return spec;
}

/* One bin of a DFT, by hand: the amplitude of the component at `hz' over
 * `n' samples. An FFT would want a window, a table and a power of two;
 * a single bin is two sums, and over a whole number of cycles of every
 * frequency asked about there is no leakage to window away. */
static double bin (const vector<float> &v, size_t from, size_t n, double hz)
{
    double re = 0, im = 0;

    for (size_t i = 0; i < n && from + i < v.size(); i++)
    {
        const double w = 2.0 * M_PI * hz * (double)i / TH_DEFAULT_SAMPLES;

        re += (double)v[from + i] * cos(w);
        im -= (double)v[from + i] * sin(w);
    }

    return 2.0 * sqrt(re * re + im * im) / (double)n;
}

static double dB (double linear);
static double meanOf (const vector<float> &v, size_t from);
static double hannBin (const vector<float> &v, size_t from, size_t n,
                       double hz);

/* The pitch of `v' from `from' for `n' samples: the autocorrelation's
   peak between a period of `lo' and of `hi' Hz, normalized so a longer
   lag is not favoured, and the peak placed between samples by a parabola. */
static double pitchOf (const vector<float> &v, size_t from, size_t n,
                       double lo, double hi, int R = TH_DEFAULT_SAMPLES)
{
    const size_t most = (size_t)(R / lo) + 2, least = (size_t)(R / hi);
    vector<double> ac(most + 2, 0);

    if (from + n + most + 2 > v.size())
        return 0;

    for (size_t lag = least > 1 ? least - 1 : 1; lag <= most + 1; lag++)
    {
        double sum = 0, e0 = 0, e1 = 0;

        for (size_t i = 0; i < n; i++)
        {
            sum += (double)v[from + i] * v[from + i + lag];
            e0 += (double)v[from + i] * v[from + i];
            e1 += (double)v[from + i + lag] * v[from + i + lag];
        }

        ac[lag] = e0 > 0 && e1 > 0 ? sum / sqrt(e0 * e1) : 0;
    }

    /* The first lag within 1% of the best, so a period's double is not
       taken for it. */
    double best = 0;

    for (size_t lag = least; lag <= most; lag++)
        best = fmax(best, ac[lag]);

    size_t k = least;

    for (size_t lag = least; lag <= most; lag++)
        if (ac[lag] >= best * 0.99 && ac[lag] >= ac[lag - 1] &&
            ac[lag] >= ac[lag + 1])
        {
            k = lag;
            break;
        }

    const double a = ac[k - 1], b = ac[k], c = ac[k + 1];
    const double d = a - 2 * b + c;

    return R / ((double)k + (d != 0 ? 0.5 * (a - c) / d : 0));
}

/* `hz' made exact: the phase of the component near it, Hann-windowed over
   `n' samples at `from' and again `n' later, advances 2 pi hz' n / R. A
   pitch read from where an autocorrelation peaks is off by as much as a
   few cents on a bright tone, whose peak a parabola does not fit; the
   phase does not care about the shape. `hz' must be within half a bin,
   R / 2n, of the truth; `n' is cut to what `v' holds after `from'. */
static double refinePitch (const vector<float> &v, size_t from, size_t n,
                           double hz, int R = TH_DEFAULT_SAMPLES)
{
    if (from + 2 * n > v.size())
        n = from < v.size() ? (v.size() - from) / 2 : 0;

    if (hz <= 0 || n < 64)
        return hz;

    auto phase = [&] (size_t at)
    {
        double re = 0, im = 0;

        for (size_t i = 0; i < n; i++)
        {
            const double w = 2.0 * M_PI * hz * (double)(at + i) / R;
            const double hann = 0.5 - 0.5 * cos(2.0 * M_PI * i / n);

            re += hann * v[at + i] * cos(w);
            im -= hann * v[at + i] * sin(w);
        }

        return atan2(im, re);
    };

    /* Measured against hz's own advance, so what is left is the error. */
    double d = phase(from + n) - phase(from);

    d -= 2 * M_PI * floor((d + M_PI) / (2 * M_PI));

    return hz + d * R / (2 * M_PI * (double)n);
}

/* osc::reed at `freq', `pressure' and `position', breath noise 0. */
static vector<NodeSpec> reedGraph (float freq, float pressure, float position,
                                   float stiffness = 0.5f, float noise = 0)
{
    NodeSpec reed;

    reed.name = "reed";
    reed.spelling = "osc/reed";
    reed.values.push_back(Value{ "freq", freq });
    reed.values.push_back(Value{ "pressure", pressure });
    reed.values.push_back(Value{ "position", position });
    reed.values.push_back(Value{ "stiffness", stiffness });
    reed.values.push_back(Value{ "noise", noise });

    return { reed };
}

static void checkReed (const string &pluginPath)
{
    const int R = TH_DEFAULT_SAMPLES;
    auto play = [&] (const vector<NodeSpec> &spec, unsigned n,
                     vector<float> &got)
    {
        vector<Watch> watch = { Watch{ "reed", "out" } };
        vector< vector<float> > out;
        string why;

        if (!render(pluginPath, spec, watch, 256, n, out, why))
        {
            fail("osc::reed renders", why);
            return false;
        }

        got = out[0];
        return true;
    };
    const auto hz = [] (int note) { return 440 * pow(2.0, (note - 69) / 12.0); };

    /* In tune within 5 cents: a clarinet every fifth from C2 to G#6, and
       a saxophone at D3, A3, E4 and B4. */
    {
        double worst = 0;
        string said;

        for (int note = 36; note <= 96; note += 7)
            for (float pos : { 0.5f, 0.2f })
            {
                if (pos < 0.3f && (note < 46 || note > 76))
                    continue;

                vector<float> got;

                if (!play(reedGraph((float)hz(note), 0.6f, pos), R, got))
                    continue;

                const double rough = pitchOf(got, R * 2 / 5, R / 5, 20, 4000);
                const double f = rough > 0 ? refinePitch(got, R * 2 / 5,
                                                         (size_t)(20 * R / rough), rough)
                                           : 0;
                const double cents = f > 0 ? 1200 * log2(f / hz(note)) : 1e9;

                if (fabs(cents) > worst)
                {
                    worst = fabs(cents);
                    said = "note " + num(note) + " at position " + num(pos) +
                           ": " + num(cents) + " cents";
                }
            }

        okOrFail(worst < 5, "osc::reed: in tune within 5 cents", said);
    }

    /* It speaks, and it does not: under the threshold breath the loop dies
       away; at 0.6 it is sounding within 100 ms. */
    {
        vector<float> under, over;

        if (play(reedGraph(220, 0.3f, 0.5f), R * 2, under) &&
            play(reedGraph(220, 0.6f, 0.5f), R / 2, over))
        {
            const double quiet = rms(under, R);
            double early = 0;

            for (int i = R / 20; i < R / 10; i++)
                early += (double)over[i] * over[i];

            early = sqrt(early / (R / 20));
            okOrFail(quiet < 1e-3 && early > 0.05,
                     "osc::reed: under its breath it does not speak; over it, "
                     "at once",
                     "under " + num(quiet) + ", over " + num(early));
        }
    }

    /* From silence, and no noise to start it, every stiffness speaks
       somewhere in its window of breath -- under 0.25, held there -- and a
       soft reed blown hard chokes, as a real one does. */
    {
        string mute;

        for (float stiff : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f })
            for (float pos : { 0.5f, 0.4f })
            {
                bool spoke = false;

                for (float p : { 0.6f, 0.7f, 0.8f })
                {
                    vector<float> got;

                    spoke = spoke || (play(reedGraph(220, p, pos, stiff), R, got) &&
                                      rms(got, R / 2) > 0.05);
                }

                if (!spoke)
                    mute += " stiffness " + num(stiff) + " position " + num(pos) + ";";
            }

        vector<float> choked;

        okOrFail(mute.empty() && play(reedGraph(220, 1, 0.5f, 0.25f), R, choked) &&
                 rms(choked, R / 2) < 1e-3,
                 "osc::reed: from silence every stiffness speaks in its window, and a "
                 "soft reed blown hard chokes", mute);
    }

    /* A cylinder's odd harmonics, a cone's every one. */
    {
        vector<float> clarinet, sax;

        if (play(reedGraph(147, 0.6f, 0.5f), R, clarinet) &&
            play(reedGraph(147, 0.6f, 0.2f), R, sax))
        {
            const double f = pitchOf(clarinet, R / 2, R / 5, 50, 500);
            const double c1 = hannBin(clarinet, R / 2, R / 4, f);
            const double c2 = hannBin(clarinet, R / 2, R / 4, 2 * f);
            const double c3 = hannBin(clarinet, R / 2, R / 4, 3 * f);
            const double g = pitchOf(sax, R / 2, R / 5, 50, 500);
            const double s1 = hannBin(sax, R / 2, R / 4, g);
            const double s2 = hannBin(sax, R / 2, R / 4, 2 * g);

            okOrFail(dB(c3 / c2) > 10 && dB(c1 / c2) > 10 && dB(s2 / s1) > -10,
                     "osc::reed: a clarinet's odd harmonics, a saxophone's "
                     "every one",
                     "clarinet 3rd over 2nd " + num(dB(c3 / c2)) +
                     " dB, sax 2nd under 1st " + num(dB(s2 / s1)) + " dB");
        }
    }

    /* No DC: the breath is a steady push, and none of it comes out as an
       offset. */
    {
        vector<float> clarinet, sax;

        if (play(reedGraph(220, 0.7f, 0.5f), R, clarinet) &&
            play(reedGraph(220, 0.7f, 0.2f), R, sax))
            okOrFail(fabs(meanOf(clarinet, R / 2)) < 1e-3 &&
                     fabs(meanOf(sax, R / 2)) < 1e-3,
                     "osc::reed: no DC", num(meanOf(clarinet, R / 2)) +
                     " and " + num(meanOf(sax, R / 2)));
    }

    /* Whatever it is asked: finite, and bounded. */
    {
        uint32_t lcg = 5;
        auto any = [&lcg] ()
        {
            lcg = lcg * 1664525u + 1013904223u;
            return (float)(lcg >> 8) / (float)(1u << 24);
        };
        double worst = 0;
        bool finite = true;

        for (int k = 0; k < 60; k++)
        {
            vector<float> got;
            float d[6];

            for (float &v : d)
                v = any();
            if (!play(reedGraph(30 + 3000 * d[0] * d[1], d[2], 0.2f + 0.3f * d[3], d[4], d[5]),
                      R / 4, got))
                continue;

            finite = finite && allFinite(got);
            worst = fmax(worst, peak(got, 0));
        }

        okOrFail(finite && worst < 1.2, "osc::reed: any breath, reed and note "
                                        "finite and bounded",
                 "peak " + num(worst));
    }

    /* Nothing that is not a number gets out. */
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        bool fine = true;

        for (int which = 0; which < 5; which++)
        {
            vector<NodeSpec> spec = reedGraph(220, 0.6f, 0.5f);
            vector<float> got;

            spec[0].values[which].value = nan;
            fine = fine && play(spec, R / 4, got) && allFinite(got) &&
                   peak(got, 0) == 0;
        }

        okOrFail(fine, "osc::reed: a NaN in any input, silence", "");
    }

    /* Breath noise is heard between the harmonics. */
    {
        vector<float> clean, noisy;

        if (play(reedGraph(220, 0.6f, 0.5f), R, clean) &&
            play(reedGraph(220, 0.6f, 0.5f, 0.5f, 0.5f), R, noisy))
        {
            const double gain = dB(hannBin(noisy, R / 2, R / 4, 330) /
                                   hannBin(clean, R / 2, R / 4, 330));

            okOrFail(gain > 10, "osc::reed: breath noise between the "
                                "harmonics", num(gain) + " dB");
        }
    }

    windowsAgree(pluginPath, reedGraph(220, 0.6f, 0.3f, 0.5f, 0.3f), "reed",
                 "out", "osc::reed: one sample at a time and five hundred "
                 "agree", 6000);
}

/* osc::jet at `freq', `pressure' and `jet'. */
static vector<NodeSpec> jetGraph (float freq, float pressure, float jet,
                                  float noise = 0)
{
    NodeSpec flute;

    flute.name = "jet";
    flute.spelling = "osc/jet";
    flute.values.push_back(Value{ "freq", freq });
    flute.values.push_back(Value{ "pressure", pressure });
    flute.values.push_back(Value{ "jet", jet });
    flute.values.push_back(Value{ "noise", noise });

    return { flute };
}

static void checkJet (const string &pluginPath)
{
    const int R = TH_DEFAULT_SAMPLES;
    auto play = [&] (const vector<NodeSpec> &spec, unsigned n,
                     vector<float> &got)
    {
        vector<Watch> watch = { Watch{ "jet", "out" } };
        vector< vector<float> > out;
        string why;

        if (!render(pluginPath, spec, watch, 256, n, out, why))
        {
            fail("osc::jet renders", why);
            return false;
        }

        got = out[0];
        return true;
    };
    const auto hz = [] (int note) { return 440 * pow(2.0, (note - 69) / 12.0); };

    /* In tune from C2 to G#6, every fifth, at each end of `jet' and in the
       middle; past either end of `jet' and under C2, held there. */
    {
        double worst = 0;
        string said;

        for (int note = 15; note <= 96; note += note < 36 ? 21 : 7)
            for (float jet : { 0.2f, 0.28f, 0.32f, 0.42f, 0.6f })
            {
                const double want = hz(note < 36 ? 36 : note);
                vector<float> got;

                if (!play(jetGraph(note < 36 ? 20.0f : (float)want, 0.85f,
                                   jet), R, got))
                    continue;

                const double rough = pitchOf(got, R * 2 / 5, R / 5, want / 2,
                                             want * 2);
                const double f = rough > 0 ? refinePitch(got, R * 2 / 5,
                                                         (size_t)(20 * R / rough), rough)
                                           : 0;
                const double cents = f > 0 ? 1200 * log2(f / want) : 1e9;

                if (fabs(cents) > worst)
                {
                    worst = fabs(cents);
                    said = "note " + num(note) + " at jet " + num(jet) +
                           ": " + num(cents) + " cents";
                }
            }

        okOrFail(worst < 5, "osc::jet: in tune within 5 cents", said);
    }

    /* It speaks, and it does not: under the threshold breath the loop dies
       away; over it, it is sounding within 100 ms; and pressure is held to
       1, so 3 speaks where a breath of 1.5 times the cubic's scale would
       not. */
    {
        vector<float> under, held, over;

        if (play(jetGraph(440, 0.4f, 0.32f), R * 2, under) &&
            play(jetGraph(440, 3, 0.32f), R * 2, held) &&
            play(jetGraph(440, 0.85f, 0.32f), R / 2, over))
        {
            const double quiet = rms(under, R);
            double early = 0;

            for (int i = R / 20; i < R / 10; i++)
                early += (double)over[i] * over[i];

            early = sqrt(early / (R / 20));
            okOrFail(quiet < 1e-3 && rms(held, R) > 0.05 && early > 0.05,
                     "osc::jet: under its breath it does not speak; over it, "
                     "at once, and pressure is held to 1",
                     "under " + num(quiet) + ", held " + num(rms(held, R)) +
                     ", over " + num(early));
        }
    }

    /* A flute's even harmonics, and its odd ones growing with breath. */
    {
        vector<float> soft, full;

        if (play(jetGraph(440, 0.65f, 0.32f), R, soft) &&
            play(jetGraph(440, 0.85f, 0.32f), R, full))
        {
            auto over = [] (const vector<float> &v, double k)
            {
                return dB(hannBin(v, R / 2, R / 4, 440 * k) /
                          hannBin(v, R / 2, R / 4, 440));
            };

            okOrFail(over(soft, 2) > -32 && over(full, 2) > -32 &&
                     over(full, 5) > over(soft, 5) + 3,
                     "osc::jet: even harmonics, and odd ones growing with "
                     "breath",
                     "2nd " + num(over(soft, 2)) + " and " +
                     num(over(full, 2)) + " dB, 5th " + num(over(soft, 5)) +
                     " to " + num(over(full, 5)) + " dB");
        }
    }

    /* No DC: the jet's cubic makes some, and the blocker takes it out. */
    {
        vector<float> got;

        if (play(jetGraph(220, 0.85f, 0.32f), R * 2, got))
            okOrFail(fabs(meanOf(got, R)) < 1e-3, "osc::jet: no DC",
                     num(meanOf(got, R)));
    }

    /* Whatever it is asked: finite, and bounded. */
    {
        uint32_t lcg = 7;
        auto any = [&lcg] ()
        {
            lcg = lcg * 1664525u + 1013904223u;
            return (float)(lcg >> 8) / (float)(1u << 24);
        };
        double worst = 0;
        bool finite = true;

        for (int k = 0; k < 60; k++)
        {
            vector<float> got;
            float d[5];

            for (float &v : d)
                v = any();
            if (!play(jetGraph(20 + 6000 * d[0] * d[1], 1.5f * d[2], 0.1f + 0.5f * d[3], d[4]),
                      R / 4, got))
                continue;

            finite = finite && allFinite(got);
            worst = fmax(worst, peak(got, 0));
        }

        okOrFail(finite && worst < 1.2, "osc::jet: any breath, jet and note, "
                                        "in range or past it, finite and "
                                        "bounded",
                 "peak " + num(worst));
    }

    /* Nothing that is not a number gets out. */
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        bool fine = true;

        for (int which = 0; which < 4; which++)
        {
            vector<NodeSpec> spec = jetGraph(440, 0.85f, 0.32f);
            vector<float> got;

            spec[0].values[which].value = nan;
            fine = fine && play(spec, R / 4, got) && allFinite(got) &&
                   peak(got, 0) == 0;
        }

        okOrFail(fine, "osc::jet: a NaN in any input, silence", "");
    }

    /* Breath noise is heard between the harmonics. */
    {
        vector<float> clean, noisy;

        if (play(jetGraph(440, 0.85f, 0.32f), R, clean) &&
            play(jetGraph(440, 0.85f, 0.32f, 0.5f), R, noisy))
        {
            const double gain = dB(hannBin(noisy, R / 2, R / 4, 660) /
                                   hannBin(clean, R / 2, R / 4, 660));

            okOrFail(gain > 10, "osc::jet: breath noise between the "
                                "harmonics", num(gain) + " dB");
        }
    }

    /* The breath is turbulence, not hiss: what is not the note -- the
       note less itself a period later -- keeps under 7% of its energy
       through a one-pole high-pass at 8 kHz, where a white breath through
       the jet's cubic, which came out in bursts at the note's rate, keeps
       13%. */
    {
        vector<float> got;

        if (play(jetGraph(392, 0.85f, 0.32f, 0.5f), R, got))
        {
            const double rough = pitchOf(got, R / 2, R / 5, 300, 500);
            const double f = rough > 300 && rough < 500
                                 ? refinePitch(got, R / 2, (size_t)(20 * R / rough), rough)
                                 : 0;
            const double period = f > 300 && f < 500 ? R / f : R;
            double all = 0, high = 0, last = 0, lastHigh = 0;
            const float pole = expf(-2 * (float)M_PI * 8000 / R);

            for (size_t i = R / 2; period < R / 2 && i < (size_t)R; i++)
            {
                const double at = (double)i - period, frac = at - floor(at);
                const size_t k = (size_t)at;
                const double res = got[i] - (got[k] + (got[k + 1] - got[k]) * frac);

                /* One pole's high-pass at 8 kHz. */
                const double h = pole * (lastHigh + res - last);

                lastHigh = h;
                last = res;
                all += res * res;
                high += h * h;
            }

            okOrFail(all > 0 && high / all < 0.07, "osc::jet: its breath noise is "
                     "turbulence, under 7% of it through a high-pass at 8 kHz",
                     period < R / 2 ? num(100 * high / all) + "%" : "no pitch near 392 Hz");
        }
    }

    /* A glide: the loop's lengths follow the note within a window. */
    {
        vector<NodeSpec> spec = jetGraph(0, 0.85f, 0.32f);
        NodeSpec ramp;

        ramp.name = "ramp";
        ramp.spelling = "env/ad";
        ramp.values.push_back(Value{ "a", R });
        ramp.values.push_back(Value{ "d", 10 * R });
        ramp.values.push_back(Value{ "p", 440 });
        spec[0].values.erase(spec[0].values.begin());
        spec[0].wires.push_back(Wire{ "freq", "ramp", "out" });
        spec.insert(spec.begin(), ramp);
        windowsAgree(pluginPath, spec, "jet", "out", "osc::jet: a glide, one "
                     "sample at a time and five hundred agree", R);
    }

    windowsAgree(pluginPath, jetGraph(440, 0.85f, 0.35f, 0.3f), "jet", "out",
                 "osc::jet: one sample at a time and five hundred agree",
                 6000);
}

/* osc::lip at `freq' on an instrument whose open lowest resonance is
   `pedal', at `pressure' and `lip'. */
static vector<NodeSpec> lipGraph (float freq, float pressure, float pedal,
                                  float lip = 0, float noise = 0)
{
    NodeSpec lips;

    lips.name = "lip";
    lips.spelling = "osc/lip";
    lips.values.push_back(Value{ "freq", freq });
    lips.values.push_back(Value{ "pressure", pressure });
    lips.values.push_back(Value{ "lip", lip });
    lips.values.push_back(Value{ "pedal", pedal });
    lips.values.push_back(Value{ "noise", noise });

    return { lips };
}

static void checkLip (const string &pluginPath)
{
    const int R = TH_DEFAULT_SAMPLES;
    auto play = [&] (const vector<NodeSpec> &spec, unsigned n,
                     vector<float> &got, int rate = TH_DEFAULT_SAMPLES)
    {
        vector<Watch> watch = { Watch{ "lip", "out" } };
        vector< vector<float> > out;
        string why;

        if (!render(pluginPath, spec, watch, 256, n, out, why, rate))
        {
            fail("osc::lip renders", why);
            return false;
        }

        got = out[0];
        return true;
    };
    /* The trumpet's, the trombone's, the horn's and the tuba's open
       pedals, and the top of each one's range. */
    const struct { const char *name; float pedal, top; } brass[] = {
        { "trumpet", 116.54f, 1046.5f }, { "trombone", 58.27f, 698.5f },
        { "horn", 43.65f, 698.5f }, { "tuba", 29.14f, 349.2f },
    };
    /* A quarter tone over the pedal: where each partial's notes end. */
    const double over = pow(2.0, 0.5 / 12);
    auto cents = [&] (float freq, float pressure, float pedal, float lip,
                      int rate, double near)
    {
        vector<float> got;

        if (!play(lipGraph(freq, pressure, pedal, lip), (unsigned)rate, got, rate))
            return 1e9;

        const double rough = pitchOf(got, (size_t)rate * 2 / 5, (size_t)rate / 5,
                                     near / 2.2, near * 2.2, rate);
        const double f = rough > 0 ? refinePitch(got, (size_t)rate * 2 / 5,
                                                 (size_t)(20 * rate / rough), rough, rate)
                                   : 0;

        return f > 0 ? 1200 * log2(f / near) : 1e9;
    };

    /* In tune: each instrument from its 3rd partial to its top, every
       third semitone and each partial's lowest and highest note; at 96 and
       192 kHz too; and over the breath, within ten. */
    {
        double worst = 0, worstHi = 0, worstBreath = 0;
        string said, saidHi, saidBreath;

        for (const auto &b : brass)
        {
            vector<double> notes;

            for (double f = 2 * (double)b.pedal * over * 1.0001; f <= b.top; f *= pow(2.0, 3 / 12.0))
                notes.push_back(f);
            for (int n = 3; (n - 1) * (double)b.pedal * over * 1.0001 <= b.top; n++)
            {
                notes.push_back((n - 1) * (double)b.pedal * over * 1.0001);
                notes.push_back(fmin(n * (double)b.pedal * over, b.top));
            }

            for (double f : notes)
            {
                const double c = cents((float)f, 0.75f, b.pedal, 0, R, f);

                if (fabs(c) > worst)
                {
                    worst = fabs(c);
                    said = string(b.name) + " at " + num(f) + " Hz: " + num(c) + " cents";
                }
            }

            for (size_t k = 0; k < notes.size(); k += 4)
            {
                for (int rate : { 96000, 192000 })
                {
                    const double c = cents((float)notes[k], 0.75f, b.pedal, 0, rate, notes[k]);

                    if (fabs(c) > worstHi)
                    {
                        worstHi = fabs(c);
                        saidHi = string(b.name) + " at " + num(notes[k]) + " Hz, " + num(rate) +
                                 ": " + num(c);
                    }
                }

                for (float p : { 0.4f, 1.0f })
                {
                    const double d = cents((float)notes[k], p, b.pedal, 0, R, notes[k]);

                    if (fabs(d) > worstBreath)
                    {
                        worstBreath = fabs(d);
                        saidBreath = string(b.name) + " at " + num(notes[k]) +
                                     " Hz, breath " + num(p) + ": " + num(d);
                    }
                }
            }
        }

        okOrFail(worst < 5, "osc::lip: in tune within 5 cents from each "
                 "instrument's 3rd partial up", said);
        okOrFail(worstHi < 5, "osc::lip: and at 96 and 192 kHz", saidHi);
        okOrFail(worstBreath < 10, "osc::lip: and within 10 over the breath",
                 saidBreath);
    }

    /* A held note settles: from 300 ms its level, over two periods at a
       time, stays within 10% of where it holds, at each instrument, breath
       and partial. A DC blocker in the loop too slow for the bore makes
       the level wander for most of a second as it settles. */
    {
        string wobbly;

        for (const auto &b : brass)
            for (int n : { 2, 3, 6 })
                for (float p : { 0.6f, 1.0f })
                {
                    const float f = (float)(n * b.pedal * 0.95);
                    vector<float> got;

                    if (!play(lipGraph(f, p, b.pedal), R, got))
                        continue;

                    const size_t w = (size_t)(2 * R / f);
                    vector<double> level;
                    double sum = 0, held = 0;

                    for (size_t i = 0; i < (size_t)R; i++)
                    {
                        sum += fabs(got[i]) - (i >= w ? fabs(got[i - w]) : 0);
                        if (i >= w)
                            level.push_back(sum);
                    }

                    const size_t last = level.size() * 4 / 5;

                    for (size_t i = last; i < level.size(); i++)
                        held += level[i] / (double)(level.size() - last);

                    double off = 0;

                    if (w >= 0.3 * R)
                        off = 1;
                    for (size_t i = (size_t)(0.3 * R) - w; off < 1 && i < level.size(); i++)
                        off = fmax(off, fabs(level[i] / held - 1));
                    if (!(held > 0 && off < 0.1))
                        wobbly += string(" ") + b.name + " partial " + num(n) + " breath " +
                                  num(p) + ": " + num(100 * off) + "% off;";
                }

        okOrFail(wobbly.empty(), "osc::lip: a held note settles within 300 ms", wobbly);
    }

    /* The loop is the same at every rate, its lowest partials too, which
       the tuning above does not promise to 5 cents: a tuba's 1st and 2nd
       play alike at 44.1 and 192 kHz, each near its note -- silence reads
       as the same wrong pitch at both. */
    {
        string apart;

        for (float f : { 27.7f, 58.3f })
        {
            const double lo = cents(f, 0.75f, 29.14f, 0, R, f);
            const double hi = cents(f, 0.75f, 29.14f, 0, 192000, f);

            if (!(fabs(hi - lo) < 6 && fabs(lo) < 50 && fabs(hi) < 50))
                apart += " " + num(f) + " Hz: " + num(lo) + " and " + num(hi) + ";";
        }

        okOrFail(apart.empty(), "osc::lip: its lowest partials play alike at "
                 "44.1 and 192 kHz", apart);
    }

    /* It speaks, and it does not, at partials 2, 4 and 8: under its
       threshold breath the loop dies away; over it, at once; and pressure
       is held to 1. */
    {
        string wrong;

        for (int n : { 2, 4, 8 })
        {
            const float f = (float)(n * 116.54 * 0.95);
            vector<float> under, over1, held;

            if (!play(lipGraph(f, 0.1f, 116.54f), R, under) ||
                !play(lipGraph(f, 0.75f, 116.54f), R / 2, over1) ||
                !play(lipGraph(f, 3, 116.54f), R, held))
                continue;

            double early = 0;

            for (int i = R / 20; i < R / 10; i++)
                early += (double)over1[i] * over1[i];

            early = sqrt(early / (R / 20));

            if (!(rms(under, R / 2) < 1e-3 && early > 0.01 && rms(held, R / 2) > 0.01))
                wrong += " partial " + num(n) + ": under " + num(rms(under, R / 2)) +
                         ", over " + num(early) + ", held " + num(rms(held, R / 2)) + ";";
        }

        okOrFail(wrong.empty(), "osc::lip: under its breath it does not speak; "
                 "over it, at once, and at any breath past it", wrong);
    }

    /* A lip slur: lip +1 plays the partial above, -1 the one below. */
    {
        string wrong;

        for (float pedal : { 116.54f, 43.65f })
            for (int n : { 3, 6, 12 })
            {
                const float f = (float)(n * pedal * 0.97);

                for (int dir : { 1, -1 })
                {
                    const double want = f * (n + dir) / n;
                    const double c = cents(f, 0.75f, pedal, (float)dir, R, want);

                    if (fabs(c) > 30)
                        wrong += " pedal " + num(pedal) + " partial " + num(n) +
                                 " lip " + num(dir) + ": " + num(c) + " cents off;";
                }
            }

        okOrFail(wrong.empty(), "osc::lip: lip +1 slurs to the partial above, -1 "
                 "to the one below", wrong);
    }

    /* Every harmonic, a lip reed's, and brighter for more breath. */
    {
        vector<float> soft, loud;
        const float f = 4 * 116.54f * 0.95f;

        if (play(lipGraph(f, 0.4f, 116.54f), R, soft) &&
            play(lipGraph(f, 1, 116.54f), R, loud))
        {
            /* Each harmonic at its strongest within 1% of where it should
               be: breath moves the pitch a few cents, and the 5th harmonic
               of a note 4 cents off is two bins from it. */
            auto level = [&] (const vector<float> &v, double hz)
            {
                double best = 0;

                for (double h = hz * 0.99; h <= hz * 1.01; h += 0.5)
                    best = fmax(best, hannBin(v, R / 2, R / 4, h));

                return best;
            };
            auto over1 = [&] (const vector<float> &v, int k)
            {
                return dB(level(v, f * k) / level(v, f));
            };
            bool every = true;

            for (int k = 2; k <= 5; k++)
                every = every && over1(loud, k) > -30;

            okOrFail(every && over1(loud, 5) > over1(soft, 5) + 3,
                     "osc::lip: every harmonic, and brighter for more breath",
                     "2nd " + num(over1(loud, 2)) + " dB; 5th " + num(over1(soft, 5)) +
                     " to " + num(over1(loud, 5)) + " dB");
        }
    }

    /* Whatever it is asked, the lip moved at audio rate included: finite,
       and bounded. */
    {
        uint32_t lcg = 9;
        auto any = [&lcg] ()
        {
            lcg = lcg * 1664525u + 1013904223u;
            return (float)(lcg >> 8) / (float)(1u << 24);
        };
        double worst = 0;
        bool finite = true;

        for (int k = 0; k < 60; k++)
        {
            float d[6];

            for (float &v : d)
                v = any();

            vector<NodeSpec> spec = lipGraph(10 + 6000 * d[0] * d[1], 1.5f * d[2],
                                             10 + 600 * d[3], -1.5f + 3 * d[4], d[5]);

            if (k % 3 == 0)
            {
                NodeSpec lfo;

                lfo.name = "lfo";
                lfo.spelling = "osc/simple";
                lfo.values.push_back(Value{ "freq", 50 + 2000 * any() });
                spec[0].values.erase(spec[0].values.begin() + 2);
                spec[0].wires.push_back(Wire{ "lip", "lfo", "out" });
                spec.insert(spec.begin(), lfo);
            }

            vector<float> got;

            if (!play(spec, R / 4, got))
                continue;

            finite = finite && allFinite(got);
            worst = fmax(worst, peak(got, 0));
        }

        okOrFail(finite && worst < 2, "osc::lip: any breath, lip, pedal and note "
                 "finite and bounded", "peak " + num(worst));
    }

    /* Nothing that is not a number gets out. */
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        bool fine = true;

        for (int which = 0; which < 5; which++)
        {
            vector<NodeSpec> spec = lipGraph(440, 0.75f, 116.54f);
            vector<float> got;

            spec[0].values[which].value = nan;
            fine = fine && play(spec, R / 4, got) && allFinite(got) && peak(got, 0) == 0;
        }

        okOrFail(fine, "osc::lip: a NaN in any input, silence", "");
    }

    /* Breath noise is heard between the harmonics. */
    {
        vector<float> clean, noisy;
        const float f = 4 * 116.54f * 0.95f;

        if (play(lipGraph(f, 0.75f, 116.54f), R, clean) &&
            play(lipGraph(f, 0.75f, 116.54f, 0, 0.5f), R, noisy))
        {
            const double gain = dB(hannBin(noisy, R / 2, R / 4, f * 1.5) /
                                   hannBin(clean, R / 2, R / 4, f * 1.5));

            okOrFail(gain > 10, "osc::lip: breath noise between the harmonics",
                     num(gain) + " dB");
        }
    }

    /* A glide across the boundary from the 2nd partial to the 3rd: the
       loop changes length by a period there, and the correction slews, so
       the pitch rises without a step and the level holds, and the wave
       does not click; one sample at a time and five hundred agree. */
    {
        const float edge = (float)(2 * 116.54 * over);
        vector<NodeSpec> glide = lipGraph(0, 0.75f, 116.54f);
        NodeSpec ramp, base;

        ramp.name = "ramp";
        ramp.spelling = "env/ad";
        ramp.values.push_back(Value{ "a", R });
        ramp.values.push_back(Value{ "d", 10 * R });
        ramp.values.push_back(Value{ "p", edge * 0.2f });
        base.name = "base";
        base.spelling = "math/add";
        base.values.push_back(Value{ "in1", edge * 0.9f });
        base.wires.push_back(Wire{ "in0", "ramp", "out" });
        glide[0].values.erase(glide[0].values.begin());
        glide[0].wires.push_back(Wire{ "freq", "base", "out" });
        glide.insert(glide.begin(), { ramp, base });

        vector<float> got;

        if (play(glide, R + R / 4, got))
        {
            bool rising = true, level = true;
            double last = 0, first = 0;
            const size_t hop = R / 20;

            /* Each frame's rise against its neighbors', which the glide's
               own shape sets: a correction stepping at the boundary puts 20
               cents into one frame; slewed, it spreads over several. */
            vector<double> rise;

            for (size_t at = R / 10; at + hop * 2 < (size_t)R; at += hop)
            {
                const double rough = pitchOf(got, at, hop, edge * 0.5, edge * 2);
                const double f = rough > 0 ? refinePitch(got, at, hop / 2, rough) : 0;

                rising = rising && f > last - 0.5;

                if (last > 0)
                    rise.push_back(1200 * log2(f / last));
                else
                    first = f;

                last = f;

                double e = 0;

                for (size_t i = at; i < at + hop; i++)
                    e += (double)got[i] * got[i];

                level = level && sqrt(e / hop) > 0.5 * rms(got, R / 10);
            }

            for (size_t k = 1; k + 1 < rise.size(); k++)
                rising = rising && fabs(rise[k] - (rise[k - 1] + rise[k + 1]) / 2) < 10;

            double worst = 0;

            for (size_t k = 1; k + 1 < rise.size(); k++)
                worst = fmax(worst, fabs(rise[k] - (rise[k - 1] + rise[k + 1]) / 2));

            /* The glide is 0.9 to 1.1 of the boundary over a second. */
            const double across = first > 0 && last > 0 ? 1200 * log2(last / first) : 0;

            /* A click: the wave's curvature, its second difference, in each
               2 ms against the median 2 ms's. */
            vector<double> bend;
            const size_t block = R / 500;

            for (size_t at = R / 10; at + block < (size_t)R; at += block)
            {
                double most = 0;

                for (size_t i = at; i < at + block; i++)
                    most = fmax(most, fabs((double)got[i] - 2.0 * got[i - 1] + got[i - 2]));
                bend.push_back(most);
            }

            vector<double> sorted = bend;

            sort(sorted.begin(), sorted.end());

            const double median = sorted[sorted.size() / 2];
            const double click = median > 0 ? sorted.back() / median : 1e9;

            okOrFail(rising && level && across > 200 && click < 4,
                     "osc::lip: a glide across a partial boundary "
                     "rises without a step or a click, and the level holds",
                     string(level ? "" : "the level dips; ") + "a frame's rise " +
                     num(worst) + " cents off its neighbors'; " + num(across) +
                     " cents in all; the sharpest bend " + num(click) + " times the median");
        }

        windowsAgree(pluginPath, glide, "lip", "out", "osc::lip: a glide across a "
                     "partial boundary, one sample at a time and five hundred "
                     "agree", R);

    }

    /* Under the instrument, a note is held at its lowest, a tritone under
       the pedal; and pressure past 1 is 1. */
    {
        vector<float> low, held, one;
        const double floor_ = 116.54 / sqrt(2.0);

        if (play(lipGraph(30, 0.75f, 116.54f), R, low) &&
            play(lipGraph(440, 3, 116.54f), R, held) && play(lipGraph(440, 1, 116.54f), R, one))
        {
            const double rough = pitchOf(low, R * 2 / 5, R / 5, floor_ / 2, floor_ * 2);
            const double f = rough > 0 ? refinePitch(low, R * 2 / 5, (size_t)(20 * R / rough), rough) : 0;

            okOrFail(f > 0 && fabs(1200 * log2(f / floor_)) < 30 && held == one,
                     "osc::lip: under the instrument a note is held at its lowest, "
                     "and pressure past 1 is 1", "30 Hz plays " + num(f) + " Hz");
        }
    }

    /* A trumpet plays concert D5, 14 cents over its 5th partial, on that
       partial, flat: a slur up from it goes to the 6th, F5, not the 7th. */
    {
        const float d5 = 587.33f;
        const double c = cents(d5, 0.75f, 116.54f, 1, R, d5 * 6 / 5);

        okOrFail(fabs(c) < 30, "osc::lip: a note a little over a partial is "
                 "that partial, as a player takes it", num(c) + " cents off F5");
    }

    /* A small vibrato sitting on a partial boundary: n holds through it,
       so the pitch moves by the vibrato and no more; and a glide across one
       rises without a jump, its correction slewed. */
    {
        const float edge = (float)(2 * 116.54 * over);
        vector<NodeSpec> vib = lipGraph(0, 0.75f, 116.54f);
        NodeSpec lfo, around;

        lfo.name = "lfo";
        lfo.spelling = "osc/simple";
        lfo.values.push_back(Value{ "freq", 3 });
        lfo.values.push_back(Value{ "amp", edge * 0.003f });
        around.name = "around";
        around.spelling = "math/add";
        around.values.push_back(Value{ "in1", edge });
        around.wires.push_back(Wire{ "in0", "lfo", "out" });
        vib[0].values.erase(vib[0].values.begin());
        vib[0].wires.push_back(Wire{ "freq", "around", "out" });
        vib.insert(vib.begin(), { lfo, around });

        vector<float> got;
        double lo = 1e9, hi = -1e9;

        if (play(vib, 2 * R, got))
            for (size_t at = R / 2; at + R / 10 < got.size(); at += R / 40)
            {
                const double rough = pitchOf(got, at, R / 40, edge / 2, edge * 2);
                const double f = rough > 0 ? refinePitch(got, at, R / 80, rough) : 0;

                lo = fmin(lo, 1200 * log2(f / edge));
                hi = fmax(hi, 1200 * log2(f / edge));
            }

        okOrFail(hi - lo > 6 && hi - lo < 16, "osc::lip: a vibrato of 10 cents on a partial "
                 "boundary moves the pitch by it and no more",
                 num(hi - lo) + " cents from lowest to highest");
    }

    /* The same partial at each end of its range is the same timbre: the
       bell is the bore's, not the open instrument's. */
    {
        auto fifth = [&] (double f)
        {
            vector<float> got;
            double best = 0, one = 0;

            if (!play(lipGraph((float)f, 0.75f, 116.54f), R, got))
                return 0.0;

            for (double h = f * 0.99; h <= f * 1.01; h += 0.5)
                one = fmax(one, hannBin(got, R / 2, R / 4, h));
            for (double h = 5 * f * 0.99; h <= 5 * f * 1.01; h += 0.5)
                best = fmax(best, hannBin(got, R / 2, R / 4, h));

            return dB(best / one);
        };
        /* Partial 4's top, open, and its bottom, valves down: its bore a
           quarter lower against the same pedal. */
        const double open = fifth(4 * 116.54 * over * 0.99), valved = fifth(3 * 116.54 * over * 1.01);

        okOrFail(fabs(open - valved) < 0.7, "osc::lip: a partial's timbre is the "
                 "same open and with the valves down",
                 "5th harmonic " + num(open) + " and " + num(valved) + " dB");
    }

    windowsAgree(pluginPath, lipGraph(440, 0.75f, 116.54f, 0.3f, 0.3f), "lip",
                 "out", "osc::lip: one sample at a time and five hundred agree",
                 6000);
}

/* osc::bow at `freq', `force' and `position', its speed rising to `speed'
   over `attack' seconds as a player's bow does from the string. */
static vector<NodeSpec> bowGraph (float freq, float force, float speed,
                                  float position = 0, float noise = 0,
                                  float attack = 0.2f, int rate = TH_DEFAULT_SAMPLES)
{
    NodeSpec stroke, bow;

    stroke.name = "stroke";
    stroke.spelling = "env/ad";
    stroke.values.push_back(Value{ "a", attack * rate });
    stroke.values.push_back(Value{ "d", 100.0f * rate });
    stroke.values.push_back(Value{ "p", speed });
    bow.name = "bow";
    bow.spelling = "osc/bow";
    bow.values.push_back(Value{ "freq", freq });
    bow.values.push_back(Value{ "force", force });
    bow.values.push_back(Value{ "position", position });
    bow.values.push_back(Value{ "noise", noise });
    bow.wires.push_back(Wire{ "speed", "stroke", "out" });

    return { stroke, bow };
}

/* bowGraph whose note steps from `lo' up to `hi' at `at' samples and back
   down at twice that, a finger of `finger' samples stopping the string. */
static vector<NodeSpec> slurGraph (float lo, float hi, double at, float finger,
                                   float force, float speed, float attack = 0.2f)
{
    vector<NodeSpec> spec = bowGraph(0, force, speed, 0, 0, attack);
    NodeSpec sq, f;

    /* A square starts on its low half. */
    sq.name = "sq";
    sq.spelling = "osc/simple";
    sq.values.push_back(Value{ "freq", (float)(TH_DEFAULT_SAMPLES / (2 * at)) });
    sq.values.push_back(Value{ "amp", (hi - lo) / 2 });
    sq.values.push_back(Value{ "waveform", 2 });
    f.name = "f";
    f.spelling = "math/add";
    f.values.push_back(Value{ "in1", (lo + hi) / 2 });
    f.wires.push_back(Wire{ "in0", "sq", "out" });
    spec[1].values.erase(spec[1].values.begin());
    spec[1].values.push_back(Value{ "finger", finger });
    spec[1].wires.push_back(Wire{ "freq", "f", "out" });
    spec.insert(spec.begin(), { sq, f });

    return spec;
}

static void checkBow (const string &pluginPath)
{
    const int R = TH_DEFAULT_SAMPLES;
    const float force = 0.6f, speed = 0.5f;
    /* `against', if asked, is the string's velocity under the bow less
       the bow's: 0 while it sticks. */
    auto play = [&] (const vector<NodeSpec> &spec, unsigned n, vector<float> &got,
                     vector<float> *against = NULL, int rate = TH_DEFAULT_SAMPLES)
    {
        vector<Watch> watch = { Watch{ "bow", "out" }, Watch{ "bow", "velocity" },
                                Watch{ "stroke", "out" } };
        vector< vector<float> > out;
        string why;

        if (!render(pluginPath, spec, watch, 256, n, out, why, rate))
        {
            fail("osc::bow renders", why);
            return false;
        }

        got = out[0];
        if (against)
        {
            against->resize(n);
            for (size_t i = 0; i < n; i++)
                (*against)[i] = out[1][i] - out[2][i];
        }
        return true;
    };
    auto cents = [&] (float freq, int rate)
    {
        vector<float> got;

        if (!play(bowGraph(freq, force, speed, 0, 0, 0.2f, rate), (unsigned)rate,
                  got, NULL, rate))
            return 1e9;

        const double rough = pitchOf(got, (size_t)rate * 2 / 5, (size_t)rate / 5,
                                     freq / 1.4, freq * 1.4, rate);
        const double f = rough > 0 ? refinePitch(got, (size_t)rate * 2 / 5,
                                                 (size_t)(20 * rate / rough), rough, rate)
                                   : 0;

        return f > 0 ? 1200 * log2(f / freq) : 1e9;
    };

    /* In tune from a bass's E1 to a violin's E7, every quarter tone, at
       44.1 and 96 kHz. A release that fell on whole samples would lock
       the period to a whole number of them: in tune where it nearly is
       one, tens of cents off between, so a coarser grid can miss it. */
    for (int rate : { R, 96000 })
    {
        double worst = 0;
        string said;

        for (int quarter = 56; quarter <= 200; quarter++)
        {
            const float f = (float)(440 * pow(2.0, (quarter / 2.0 - 69) / 12.0));
            const double c = cents(f, rate);

            if (fabs(c) > worst)
            {
                worst = fabs(c);
                said = num(f) + " Hz: " + num(c) + " cents";
            }
        }

        okOrFail(worst < 5, "osc::bow: in tune within 5 cents at " + num(rate) +
                 " Hz", said);
    }

    /* Helmholtz motion: from 20 periods after the stroke is up to speed --
       over 0.2 s or 40 periods, a low string wanting a slower stroke --
       the string under the bow slips once in at least nine periods of ten,
       a slip being a run of two samples moving against the bow by a fifth
       of its speed, and sticks for 1 - position of the time within a
       tenth; and the bridge has a sawtooth's harmonics, 2 to 5 within
       3 dB of 1 / n. */
    {
        string wrong;

        for (float f : { 41.2f, 98.0f, 220.0f, 440.0f, 1319.0f })
            for (float pos : { 0.08f, 0.12f, 0.2f })
            {
                vector<float> got, against;
                const float attack = fmaxf(0.2f, 40 / f);
                const unsigned n = (unsigned)(R * (attack + fmaxf(0.8f, 60 / f)));

                if (!play(bowGraph(f, force, speed, pos, 0, attack), n, got, &against))
                    continue;

                const double period = R / f;
                const size_t from = (size_t)(attack * R + 20 * period);
                double once = 0, periods = 0, stuck = 0, counted = 0;

                for (int k = 0; from + (k + 1) * period < (double)n; k++)
                {
                    int slips = 0;
                    size_t run = 0;

                    for (size_t i = from + (size_t)(k * period); i < from + (size_t)((k + 1) * period); i++)
                    {
                        const bool sticks = fabs(against[i]) < 0.2f * speed;

                        slips += sticks && run >= 2;
                        run = sticks ? 0 : run + 1;
                        stuck += sticks;
                        counted++;
                    }

                    once += slips == 1;
                    periods++;
                }

                const double share = counted > 0 ? stuck / counted / (1 - pos) : 0;

                if (!(once >= 0.9 * periods && fabs(share - 1) < 0.1))
                    wrong += " " + num(f) + " Hz at " + num(pos) + ": once in " +
                             num(once) + " of " + num(periods) + " periods, sticking " +
                             num(share) + " of 1 - position;";
            }

        okOrFail(wrong.empty(), "osc::bow: the string sticks and slips once a "
                 "period, sticking 1 - position of it", wrong);

        vector<float> got;

        if (play(bowGraph(220, force, speed), R, got))
        {
            string off;

            for (int n = 2; n <= 5; n++)
            {
                const double d = dB(hannBin(got, R / 2, R / 4, 220.0 * n) /
                                    hannBin(got, R / 2, R / 4, 220)) + dB(n);

                if (fabs(d) > 3)
                    off += " harmonic " + num(n) + " " + num(d) + " dB;";
            }

            okOrFail(off.empty(), "osc::bow: a sawtooth on the bridge, harmonics 2 "
                     "to 5 within 3 dB of 1 / n", off);
        }
    }

    /* Under its least force the bow slides and the string is silent; over
       it, it sounds; at each position. */
    {
        string wrong;

        for (float pos : { 0.05f, 0.12f, 0.25f })
        {
            vector<float> under, over;

            if (!play(bowGraph(220, 0.005f, speed, pos), R, under) ||
                !play(bowGraph(220, force, speed, pos), R, over))
                continue;

            if (!(rms(under, R / 2) < 1e-4 && rms(over, R / 2) > 0.05))
                wrong += " position " + num(pos) + ": under " + num(rms(under, R / 2)) +
                         ", over " + num(rms(over, R / 2)) + ";";
        }

        okOrFail(wrong.empty(), "osc::bow: silent under its least force, sounding "
                 "over it", wrong);
    }

    /* Whatever it is asked -- force to ten times its range, the position and
       speed past their ends, either way, a stroke or a bow that starts at
       speed, the force, position or note moved at audio rate, a finger of
       up to 30 ms on every jump of the note -- finite and bounded, over 200
       seeded settings. */
    {
        uint32_t lcg = 11;
        auto any = [&lcg] ()
        {
            lcg = lcg * 1664525u + 1013904223u;
            return (float)(lcg >> 8) / (float)(1u << 24);
        };
        double worst = 0;
        bool finite = true;
        string said;

        for (int k = 0; k < 200; k++)
        {
            float d[7];

            for (float &v : d)
                v = any();

            vector<NodeSpec> spec = bowGraph(10 * powf(600, d[0]), 10 * d[1] * d[1],
                                             -1.2f + 2.4f * d[2], -0.1f + 0.7f * d[3],
                                             1.2f * d[4], 0.3f * d[5]);

            spec[1].values.push_back(Value{ "finger", 0.03f * R * d[6] });

            if (k % 3 == 1)
            {
                spec[1].wires.clear();
                spec[1].values.push_back(Value{ "speed", -1.2f + 2.4f * d[2] });
            }
            else
                spec[0].values[2].value = fabsf(spec[0].values[2].value);
            if (k % 3 == 0)
            {
                const Value moved[] = { { "force", 2 }, { "position", 0.3f }, { "freq", 300 } };
                const Value &m = moved[k / 3 % 3];
                NodeSpec lfo;

                lfo.name = "lfo";
                lfo.spelling = "osc/simple";
                lfo.values.push_back(Value{ "freq", 20 + 2000 * any() });
                lfo.values.push_back(Value{ "amp", m.value });
                for (size_t v = 0; v < spec[1].values.size(); v++)
                    if (!strcmp(spec[1].values[v].arg, m.arg))
                        spec[1].values.erase(spec[1].values.begin() + v);
                spec[1].wires.push_back(Wire{ m.arg, "lfo", "out" });
                spec.insert(spec.begin(), lfo);
            }

            vector<float> got;

            if (!play(spec, R / 4, got))
                continue;

            finite = finite && allFinite(got);
            if (peak(got, 0) > worst)
            {
                worst = peak(got, 0);
                said = "setting " + num(k);
            }
        }

        okOrFail(finite && worst < 4, "osc::bow: any force, speed, position, finger and "
                 "note finite and bounded", "peak " + num(worst) + " at " + said);
    }

    /* Nothing that is not a number gets out. */
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        bool fine = true;

        for (int which = 0; which < 5; which++)
        {
            vector<NodeSpec> spec = bowGraph(440, force, speed);
            vector<float> got;

            spec[1].values.push_back(Value{ "finger", 0.006f * R });
            spec[1].values[which].value = nan;
            fine = fine && play(spec, R / 4, got) && allFinite(got) && peak(got, 0) == 0;
        }

        vector<NodeSpec> spec = bowGraph(440, force, speed);
        vector<float> got;

        spec[0].values[2].value = nan;
        fine = fine && play(spec, R / 4, got) && allFinite(got) && peak(got, 0) == 0;

        okOrFail(fine, "osc::bow: a NaN in any input, silence", "");
    }

    /* A slide up an octave over a second and a half: the pitch rises every
       25 ms frame, each frame's rise within 3 cents of its neighbors' -- a
       read that moved in whole samples steps it by several -- and the level
       holds. A bound on the step from sample to sample says nothing here:
       the largest is the sawtooth's own, and a click half its size hides
       under it. */
    {
        vector<NodeSpec> slide = bowGraph(0, force, speed);
        NodeSpec ramp, base;

        ramp.name = "ramp";
        ramp.spelling = "env/ad";
        ramp.values.push_back(Value{ "a", 1.5f * R });
        ramp.values.push_back(Value{ "d", 10.0f * R });
        ramp.values.push_back(Value{ "p", 1 });
        base.name = "base";
        base.spelling = "math/add";
        base.values.push_back(Value{ "in1", 1 });
        base.wires.push_back(Wire{ "in0", "ramp", "out" });

        NodeSpec hz;

        hz.name = "hz";
        hz.spelling = "math/mul";
        hz.values.push_back(Value{ "in1", 220 });
        hz.wires.push_back(Wire{ "in0", "base", "out" });
        slide[1].values.erase(slide[1].values.begin());
        slide[1].wires.push_back(Wire{ "freq", "hz", "out" });
        slide.insert(slide.begin(), { ramp, base, hz });

        vector<float> got;

        if (play(slide, R * 3 / 2, got))
        {
            bool rising = true, level = true;
            double last = 0;
            const size_t hop = R / 40, from = R / 2;
            vector<double> rise;

            for (size_t at = from; at + hop * 2 < (size_t)(R * 3 / 2); at += hop)
            {
                const double near = 220 * (1 + (double)at / (1.5 * R));
                const double rough = pitchOf(got, at, hop, near / 1.4, near * 1.4);
                const double f = rough > 0 ? refinePitch(got, at, hop / 2, rough) : 0;

                rising = rising && f > last;
                if (last > 0)
                    rise.push_back(1200 * log2(f / last));
                last = f;

                double e = 0;

                for (size_t i = at; i < at + hop; i++)
                    e += (double)got[i] * got[i];

                level = level && sqrt(e / hop) > 0.5 * rms(got, from);
            }

            double jerk = 0;

            for (size_t k = 1; k + 1 < rise.size(); k++)
                jerk = fmax(jerk, fabs(rise[k] - (rise[k - 1] + rise[k + 1]) / 2));

            okOrFail(rising && level && jerk < 3, "osc::bow: a slide rises "
                     "smoothly and the level holds",
                     string(rising ? "" : "the pitch falls; ") +
                     (level ? "" : "the level dips; ") + "a frame's rise " + num(jerk) +
                     " cents off its neighbors'");
        }

        windowsAgree(pluginPath, slide, "bow", "out", "osc::bow: a slide, one "
                     "sample at a time and five hundred agree", R);
    }

    /* Slurs: the note steps up a whole tone, a third, a fourth or a
       semitone and back down, a finger of 6 ms stopping the string. The
       bow is knocked out of slipping once a period -- by many more
       periods than taking the new length at once knocks it -- and slips
       once a period again within 20 of them, in tune within 5 cents. */
    {
        struct SlurRow { const char *name; float lo, hi; };
        const SlurRow rows[] = {
            { "a violin's whole tone", 440, 493.88f },
            { "a viola's third", 196, 246.94f },
            { "a cello's fourth", 98, 130.81f },
            { "a bass's semitone", 55, 58.27f },
        };
        const int recapturePeriods = 20;
        int knocked = 0, instant = 0;
        string wrong;

        for (const SlurRow &row : rows)
        {
            const float attack = fmaxf(0.2f, 40 / row.lo);
            const double at = R * (attack + fmaxf(0.4f, 40 / row.lo));
            /* The periods out of turn after the two steps, and the latest
               one out of turn after either, counted from its step. */
            auto steps = [&] (float finger, int &odd, int &last, string &tune)
            {
                vector<float> got, against;

                if (!play(slurGraph(row.lo, row.hi, at, finger, force, speed, attack),
                          (unsigned)(3 * at), got, &against))
                    return false;

                odd = last = 0;
                for (int k = 0; k < 2; k++)
                {
                    const double f = k ? row.lo : row.hi, period = R / f;
                    const size_t from = (size_t)((k + 1) * at);

                    for (int p = 0; from + (p + 1) * period < (k + 2) * at; p++)
                    {
                        int slips = 0;
                        size_t run = 0;

                        for (size_t i = from + (size_t)(p * period); i < from + (size_t)((p + 1) * period); i++)
                        {
                            const bool sticks = fabs(against[i]) < 0.2f * speed;

                            slips += sticks && run >= 2;
                            run = sticks ? 0 : run + 1;
                        }
                        if (slips != 1)
                        {
                            odd++;
                            last = std::max(last, p + 1);
                        }
                    }

                    const size_t tail = (size_t)((k + 2) * at - 0.25 * R);
                    const double rough = pitchOf(got, tail, R / 5, f / 1.2, f * 1.2);
                    const double c = rough > 0 ? 1200 * log2(refinePitch(got, tail, R / 10, rough) / f) : 1e9;

                    if (fabs(c) > 5)
                        tune += " " + num(f) + " Hz " + num(c) + " cents;";
                }
                return true;
            };
            int odd, last, odd0, last0;
            string tune;

            if (!steps(0.006f * R, odd, last, tune) || !steps(0, odd0, last0, tune))
                continue;

            knocked += odd;
            instant += odd0;
            if (odd == 0 || last > recapturePeriods || !tune.empty())
                wrong += string(" ") + row.name + ": " + num(odd) +
                         " periods out of turn, the last " + num(last) + " on;" + tune;
        }

        okOrFail(wrong.empty() && knocked > 4 * instant, "osc::bow: a finger "
                 "at a slur knocks the bow loose, and it slips once a period "
                 "again within " + num(recapturePeriods) + " periods, in tune",
                 wrong + " " + num(knocked) + " periods out of turn, " +
                 num(instant) + " with no finger");

        windowsAgree(pluginPath, slurGraph(220, 246.94f, 0.5 * R, 0.006f * R, force, speed),
                     "bow", "out", "osc::bow: slurs, one sample at a time and five "
                     "hundred agree", (unsigned)(1.5 * R));
    }

    windowsAgree(pluginPath, bowGraph(330, force, speed, 0.1f, 0.3f), "bow", "out",
                 "osc::bow: one sample at a time and five hundred agree", 6000);
}

/* osc::bow with the bow off the string, plucked `pull' hard at
   `position' on its first sample and ringing for `decaySeconds'. */
static vector<NodeSpec> pluckGraph (float freq, float pull, float decaySeconds,
                                    float position = 0.2f,
                                    int rate = TH_DEFAULT_SAMPLES)
{
    NodeSpec bow;

    bow.name = "bow";
    bow.spelling = "osc/bow";
    bow.values.push_back(Value{ "freq", freq });
    bow.values.push_back(Value{ "force", 0 });
    bow.values.push_back(Value{ "speed", 0 });
    bow.values.push_back(Value{ "position", position });
    bow.values.push_back(Value{ "pluck", pull });
    bow.values.push_back(Value{ "decay", decaySeconds * rate });

    return { bow };
}

/* One string plucked, `pull' hard, ringing free for a second; then at
   `at' samples the bow comes down on it at Force 0.6, a stroke rising to
   0.5 over 0.2 s, and the string is left at the bow's own loss. */
static vector<NodeSpec> pluckThenBowGraph (float freq, float pull, double at)
{
    const int R = TH_DEFAULT_SAMPLES;
    vector<NodeSpec> spec;
    auto node = [&] (const char *name, const char *spelling, vector<Value> values,
                     vector<Wire> wires)
    {
        NodeSpec n;

        n.name = name;
        n.spelling = spelling;
        n.values = values;
        n.wires = wires;
        spec.push_back(n);
    };

    /* g is 0, then exactly 1 from `at': a ramp to 1 over `at', its last
       thousandth stretched past the whole step. */
    node("ramp", "env/adsr", { { "a", (float)at }, { "d", 0 }, { "s", 1 }, { "r", 0 },
                               { "trigger", 1 } }, {});
    node("edge", "math/add", { { "in1", -0.999f } }, { { "in0", "ramp", "out" } });
    node("steep", "math/mul", { { "in1", 2000 } }, { { "in0", "edge", "out" } });
    node("g", "math/clamp", { { "lo", 0 }, { "hi", 1 } }, { { "in", "steep", "out" } });
    node("force", "math/mul", { { "in1", 0.6f } }, { { "in0", "g", "out" } });
    node("off", "math/mul", { { "in1", (float)-R } }, { { "in0", "g", "out" } });
    node("decay", "math/add", { { "in1", (float)R } }, { { "in0", "off", "out" } });
    node("stroke", "env/adsr", { { "a", 0.2f * R }, { "d", 1 }, { "s", 0.5f }, { "p", 0.5f },
                                 { "r", 1 } }, { { "trigger", "g", "out" } });
    node("bow", "osc/bow", { { "freq", freq }, { "pluck", pull } },
         { { "force", "force", "out" }, { "decay", "decay", "out" },
           { "speed", "stroke", "out" } });

    return spec;
}

/* The time `v' takes to fall 60 dB, from a line fitted to its 10 ms
   frames' levels in dB between 6 and 30 dB under the loudest. */
static double ringTime (const vector<float> &v, int rate)
{
    const size_t frame = (size_t)rate / 100;
    vector<double> db;

    for (size_t at = 0; at + frame <= v.size(); at += frame)
    {
        double e = 0;

        for (size_t i = at; i < at + frame; i++)
            e += (double)v[i] * v[i];
        db.push_back(10 * log10(e / frame + 1e-30));
    }

    const size_t top = std::max_element(db.begin(), db.end()) - db.begin();
    double n = 0, st = 0, sd = 0, stt = 0, std_ = 0;

    for (size_t k = top; k < db.size(); k++)
    {
        const double d = db[k] - db[top];

        if (d < -30)
            break;
        if (d > -6)
            continue;

        const double t = (double)k * frame / rate;

        n++;
        st += t;
        sd += d;
        stt += t * t;
        std_ += t * d;
    }

    const double slope = n > 2 ? (n * std_ - st * sd) / (n * stt - st * st) : 0;

    return slope < 0 ? -60 / slope : 1e9;
}

static void checkPluck (const string &pluginPath)
{
    const int R = TH_DEFAULT_SAMPLES;
    auto play = [&] (const vector<NodeSpec> &spec, unsigned n, vector<float> &got,
                     int rate = TH_DEFAULT_SAMPLES)
    {
        vector< vector<float> > out;
        string why;

        if (!render(pluginPath, spec, { Watch{ "bow", "out" } }, 256, n, out, why, rate))
        {
            fail("osc::bow plucked renders", why);
            return false;
        }
        got = out[0];
        return true;
    };

    /* A bass's E1 to a violin's E7, at 44.1 and 96 kHz, each plucked and
       let ring for 0.5 and 2 s: in tune within 5 cents; at its loudest
       within the first period, or 3 ms on a high string, the corner
       reaching the bridge; and falling 60 dB in its decay, within 15%. */
    {
        string wrong;
        int rows = 0;

        for (int rate : { R, 96000 })
            for (float f : { 41.2f, 98.0f, 196.0f, 440.0f, 1318.5f, 2637.0f })
                for (float decay : { 0.5f, 2.0f })
                {
                    vector<float> got;
                    const unsigned n = (unsigned)(rate * (decay * 0.6f + 0.3f));

                    if (!play(pluckGraph(f, 1, decay, 0.2f, rate), n, got, rate))
                        continue;
                    rows++;

                    const size_t from = (size_t)rate / 20, span = (size_t)rate / 10;
                    const double rough = pitchOf(got, from, span, f / 1.4, f * 1.4, rate);
                    const double hz = rough > 0 ? refinePitch(got, from, (size_t)(20 * rate / rough), rough, rate) : 0;
                    const double cents = hz > 0 ? 1200 * log2(hz / f) : 1e9;

                    const size_t ms = (size_t)rate / 1000;
                    double loudest = 0;
                    size_t when = 0;

                    for (size_t at = 0; at + ms < got.size() && at < (size_t)rate / 10; at++)
                    {
                        double e = 0;

                        for (size_t i = at; i < at + ms; i++)
                            e += (double)got[i] * got[i];
                        if (e > loudest)
                        {
                            loudest = e;
                            when = at + ms;
                        }
                    }

                    const double lateMs = fmax(3, 1000 / f);
                    const double t60 = ringTime(got, rate);

                    if (!(fabs(cents) < 5 && when * 1000.0 / rate <= lateMs &&
                          fabs(t60 / decay - 1) < 0.15))
                        wrong += " " + num(f) + " Hz at " + num(rate) + ", " + num(decay) +
                                 " s: " + num(cents) + " cents, loudest at " +
                                 num(when * 1000.0 / rate) + " ms, 60 dB in " + num(t60) + " s;";
                }

        okOrFail(rows == 24 && wrong.empty(), "osc::bow: a plucked string is in "
                 "tune, loudest within its first period and rings for its decay", wrong);
    }

    /* Plucked at `position', the bridge's nth harmonic goes as
       sin(n pi position) / n: within 2 dB of it against the first for n
       2 to 4, at a tenth and a fifth -- and plucked at the middle, the
       even harmonics vanish. Over the first 40 ms, before the upper ones
       have decayed much faster than the note. */
    {
        string wrong;

        for (float pos : { 0.1f, 0.2f, 0.5f })
        {
            vector<float> got;

            if (!play(pluckGraph(220, 1, 2, pos), R / 2, got))
                continue;

            const size_t from = R / 500, n = R / 25;
            const double one = hannBin(got, from, n, 220);

            for (int h = 2; h <= 4; h++)
            {
                const double d = dB(hannBin(got, from, n, 220.0 * h) / one);
                const double want = sin(h * M_PI * pos) / (h * sin(M_PI * pos));

                if (pos == 0.5f ? (h % 2 == 0 && d > -30)
                                : fabs(d - dB(fabs(want))) > 2)
                    wrong += " at " + num(pos) + " harmonic " + num(h) + " " + num(d) +
                             " dB, " + (pos == 0.5f && h % 2 == 0 ? string("not under -30")
                                                                  : "wanted " + num(dB(fabs(want)))) + ";";
            }
        }

        okOrFail(wrong.empty(), "osc::bow: a pluck's harmonics go as "
                 "sin(n pi position) / n", wrong);
    }

    /* A string plucked and ringing, then bowed on the same voice at the
       bow's own loss: the bowed note is the one a string never plucked
       plays, in tune with it within a cent and as loud within 5%, by
       half a second into the stroke. */
    {
        string wrong;

        for (float f : { 55.0f, 196.0f, 660.0f })
        {
            const double at = 0.6 * R;
            vector<float> plucked, fresh;

            if (!play(pluckThenBowGraph(f, 1, at), (unsigned)(at + 1.2 * R), plucked) ||
                !play(pluckThenBowGraph(f, 0, at), (unsigned)(at + 1.2 * R), fresh))
                continue;

            const size_t from = (size_t)(at + 0.6 * R), n = R / 5;
            auto pitch = [&] (const vector<float> &v)
            {
                const double rough = pitchOf(v, from, n, f / 1.4, f * 1.4);
                const double near = rough > 0 ? refinePitch(v, from, (size_t)(20 * R / rough), rough) : 0;

                return refinePitch(v, from, n, near);
            };
            const double cents = 1200 * log2(pitch(plucked) / pitch(fresh));
            const double level = rms(plucked, from) / rms(fresh, from);

            if (!(fabs(cents) < 1 && fabs(level - 1) < 0.05 && rms(fresh, from) > 0.05))
                wrong += " " + num(f) + " Hz: " + num(cents) + " cents, " + num(level) +
                         " as loud;";
        }

        okOrFail(wrong.empty(), "osc::bow: a pluck leaves the string as it was "
                 "for the bow", wrong);
    }

    /* Whatever it is asked -- plucks of any pull, again and again at
       audio rate, any decay, moved at audio rate, a bow on the string or
       off it, any position and note -- finite and bounded, over 200
       seeded settings. */
    {
        uint32_t lcg = 23;
        auto any = [&lcg] ()
        {
            lcg = lcg * 1664525u + 1013904223u;
            return (float)(lcg >> 8) / (float)(1u << 24);
        };
        double worst = 0;
        bool finite = true;
        string said;

        for (int k = 0; k < 200; k++)
        {
            vector<NodeSpec> spec = pluckGraph(10 * powf(600, any()), -1 + 4 * any(),
                                               -1 + 21 * any(), -0.1f + 0.7f * any());
            NodeSpec &bow = spec[0];

            if (k % 2)
            {
                bow.values[1].value = 2 * any();
                bow.values[2].value = -1.2f + 2.4f * any();
            }
            if (k % 3 != 2)
            {
                const char *moved = k % 3 ? "pluck" : "decay";
                NodeSpec lfo;

                lfo.name = "lfo";
                lfo.spelling = "osc/simple";
                lfo.values = { { "freq", 5 + 2000 * any() },
                               { "amp", k % 3 ? 2.0f : 5.0f * R },
                               { "waveform", 2 } };
                for (size_t v = 0; v < bow.values.size(); v++)
                    if (!strcmp(bow.values[v].arg, moved))
                        bow.values.erase(bow.values.begin() + v);
                bow.wires.push_back(Wire{ moved, "lfo", "out" });
                spec.insert(spec.begin(), lfo);
            }

            vector<float> got;

            if (!play(spec, R / 4, got))
                continue;

            finite = finite && allFinite(got);
            if (peak(got, 0) > worst)
            {
                worst = peak(got, 0);
                said = "setting " + num(k);
            }
        }

        okOrFail(finite && worst < 4, "osc::bow: any pluck and decay finite and "
                 "bounded", "peak " + num(worst) + " at " + said);
    }

    /* Nothing that is not a number gets out. */
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        bool fine = true;

        for (const char *arg : { "pluck", "decay" })
        {
            vector<NodeSpec> spec = pluckGraph(440, 1, 1);
            vector<float> got;

            for (Value &v : spec[0].values)
                if (!strcmp(v.arg, arg))
                    v.value = nan;
            fine = fine && play(spec, R / 4, got) && allFinite(got) && peak(got, 0) == 0;
        }

        okOrFail(fine, "osc::bow: a NaN pluck or decay, silence", "");
    }

    /* Plucked again and again, four times a second, the decay moving. */
    {
        vector<NodeSpec> spec = pluckGraph(330, 1, 0.5f);
        NodeSpec sq;

        sq.name = "sq";
        sq.spelling = "osc/simple";
        sq.values = { { "freq", 4 }, { "amp", 1 }, { "waveform", 2 } };
        spec[0].values.erase(spec[0].values.begin() + 4);
        spec[0].wires.push_back(Wire{ "pluck", "sq", "out" });
        spec.insert(spec.begin(), sq);
        windowsAgree(pluginPath, spec, "bow", "out", "osc::bow: plucks, one "
                     "sample at a time and five hundred agree", R);
    }
    windowsAgree(pluginPath, pluckThenBowGraph(220, 1, 0.25 * R), "bow", "out",
                 "osc::bow: a pluck, then the bow, one sample at a time and five "
                 "hundred agree", R / 2);

    /* A plucked string's note stepping under a finger of 480 samples: the
       finger's fade from the old note is read through the free string's
       low-passes whether the step lands at the start of a window or in
       one. */
    {
        vector<NodeSpec> spec = slurGraph(220, 330, 0.5 * R, 480, 0, 0);

        spec.back().values.push_back(Value{ "pluck", 1 });
        spec.back().values.push_back(Value{ "decay", (float)R });
        windowsAgree(pluginPath, spec, "bow", "out", "osc::bow: a plucked note "
                     "stepping under a finger, one sample at a time and five "
                     "hundred agree", R);
    }
}

/* filt::body radiating as its member does, after `src': a one-sample
   click (env::ad with no attack and a decay of one sample), or what a
   caller wires in its place. */
static vector<NodeSpec> bodyGraph (float member, float size)
{
    NodeSpec src, body;

    src.name = "src";
    src.spelling = "env/ad";
    src.values.push_back(Value{ "a", 0 });
    src.values.push_back(Value{ "d", 1 });
    src.values.push_back(Value{ "p", TH_MAX });
    body.name = "body";
    body.spelling = "filt/body";
    body.values.push_back(Value{ "member", member });
    body.values.push_back(Value{ "size", size });
    body.values.push_back(Value{ "radiation", 1 });
    body.wires.push_back(Wire{ "in", "src", "out" });

    return { src, body };
}

static void checkBody (const string &pluginPath)
{
    const int R = TH_DEFAULT_SAMPLES;
    auto play = [&] (const vector<NodeSpec> &spec, unsigned n, vector<float> &got)
    {
        string why;

        if (!render1(pluginPath, spec, "body", "out", 256, n, got, why))
        {
            fail("filt::body renders", why);
            return false;
        }

        return true;
    };

    /* Each member's signature modes -- A0, the corpus bend, B1- and B1+,
       from the literature and not from the plugin -- at 1 and 1.2 times
       the size. A sine at each for a second, then cut: the body rings on
       at the mode's own frequency, within 1%, and falls 60 dB in
       ln(1000) Q / (pi f) seconds within 20% -- a Q too low dies early,
       too high rings on. The neighbors ring too, off their resonance,
       and beat with it a little. */
    {
        const struct { const char *name; double hz[4], q[4]; } signature[] = {
            { "violin", { 275, 405, 470, 540 }, { 18, 22, 30, 30 } },
            { "viola", { 230, 340, 395, 460 }, { 18, 22, 30, 30 } },
            { "cello", { 100, 145, 175, 210 }, { 16, 20, 28, 28 } },
            { "bass", { 60, 85, 105, 130 }, { 15, 18, 25, 25 } },
        };
        string wrong;
        double worstHz = 0, worstT = 0;

        for (int m = 0; m < 4; m++)
            for (float size : { 1.0f, 1.2f })
                for (int k = 0; k < 4; k++)
                {
                    const double want = signature[m].hz[k] / size;
                    const double t60 = log(1000.0) * signature[m].q[k] / (M_PI * want);
                    vector<NodeSpec> spec = bodyGraph((float)m, size);
                    NodeSpec sine, ramp, shift, steep, gate, drive;

                    sine.name = "sine";
                    sine.spelling = "osc/simple";
                    sine.values.push_back(Value{ "freq", (float)want });
                    sine.values.push_back(Value{ "amp", 0.1f });
                    /* 1 falling to 0 over two seconds, made a gate that
                       shuts at one. */
                    ramp.name = "ramp";
                    ramp.spelling = "env/ad";
                    ramp.values.push_back(Value{ "a", 0 });
                    ramp.values.push_back(Value{ "d", 2.0f * R });
                    ramp.values.push_back(Value{ "p", 1 });
                    shift.name = "shift";
                    shift.spelling = "math/sub";
                    shift.wires.push_back(Wire{ "in0", "ramp", "out" });
                    shift.values.push_back(Value{ "in1", 0.5f });
                    steep.name = "steep";
                    steep.spelling = "math/mul";
                    steep.wires.push_back(Wire{ "in0", "shift", "out" });
                    steep.values.push_back(Value{ "in1", 1e6f });
                    gate.name = "gate";
                    gate.spelling = "math/clamp";
                    gate.wires.push_back(Wire{ "in", "steep", "out" });
                    gate.values.push_back(Value{ "lo", 0 });
                    gate.values.push_back(Value{ "hi", 1 });
                    drive.name = "drive";
                    drive.spelling = "math/mul";
                    drive.wires.push_back(Wire{ "in0", "sine", "out" });
                    drive.wires.push_back(Wire{ "in1", "gate", "out" });
                    spec[1].wires.clear();
                    spec[1].wires.push_back(Wire{ "in", "drive", "out" });
                    spec.erase(spec.begin());
                    spec.insert(spec.begin(), { sine, ramp, shift, steep, gate, drive });

                    vector<float> got;

                    if (!play(spec, (unsigned)(R * (1 + t60) + R / 10), got))
                        continue;

                    const size_t cut = R + 2;

                    const size_t span = (size_t)(t60 / 3 * R);
                    const double rough = pitchOf(got, cut, span / 2, want / 1.2, want * 1.2);
                    const double f = rough > 0 ? refinePitch(got, cut, span / 2, rough) : 0;
                    /* The fall: a line through the decibels of each
                       period's peak, so a beat averages out. */
                    const size_t period = (size_t)(R / want) + 1;
                    double sx = 0, sy = 0, sxx = 0, sxy = 0, n = 0;

                    for (size_t at = cut; at + period <= cut + span; at += period)
                    {
                        double top = 0;

                        for (size_t i = at; i < at + period; i++)
                            top = fmax(top, fabs((double)got[i]));

                        const double x = (double)(at - cut) / R, y = dB(top);

                        sx += x;
                        sy += y;
                        sxx += x * x;
                        sxy += x * y;
                        n++;
                    }

                    const double slope = (n * sxy - sx * sy) / (n * sxx - sx * sx);
                    const double t = slope < 0 ? -60 / slope : 0;
                    const double offHz = f > 0 ? fabs(f / want - 1) : 1;
                    const double offT = fabs(t / t60 - 1);

                    worstHz = fmax(worstHz, offHz);
                    worstT = fmax(worstT, offT);

                    if (!(offHz < 0.01 && offT < 0.2))
                        wrong += string(" ") + signature[m].name + " size " + num(size) +
                                 " mode " + num(want) + " Hz: rings at " + num(f) +
                                 ", T60 " + num(t) + " s against " + num(t60) + ";";
                }

        okOrFail(wrong.empty(), "filt::body: each member's A0, CBR, B1- and B1+ "
                 "ring where the literature puts them, and as long as their Q",
                 wrong);
    }

    /* Radiating, under its air resonance a body moves little air: an
       octave under A0 the response is at least 24 dB under B1+'s, at
       every member. */
    {
        const double a0[] = { 275, 230, 100, 60 }, b1[] = { 540, 460, 210, 130 };
        string loud;

        for (int m = 0; m < 4; m++)
        {
            vector<float> h;

            if (!play(bodyGraph((float)m, 1), 3 * R, h))
                continue;

            const double under = dB(bin(h, 0, h.size(), a0[m] / 2) /
                                    bin(h, 0, h.size(), b1[m]));

            if (!(under < -24))
                loud += " member " + num(m) + ": " + num(under) + " dB;";
        }

        okOrFail(loud.empty(), "filt::body: an octave under A0 it radiates "
                 "little", loud);
    }

    /* A full-scale square into it, every member and size, member and size
       moved at audio rate: finite and bounded. */
    {
        double worst = 0;
        bool finite = true;

        for (int k = 0; k < 24; k++)
        {
            vector<NodeSpec> spec = bodyGraph((float)(k % 4), 0.5f + 0.0625f * k);
            NodeSpec sq;

            sq.name = "sq";
            sq.spelling = "osc/simple";
            sq.values.push_back(Value{ "freq", 30.0f + 40.0f * k });
            sq.values.push_back(Value{ "waveform", 2 });
            spec[1].wires.clear();
            spec[1].wires.push_back(Wire{ "in", "sq", "out" });
            if (k % 3 == 0)
            {
                NodeSpec lfo;

                lfo.name = "lfo";
                lfo.spelling = "osc/simple";
                lfo.values.push_back(Value{ "freq", 50.0f + 100.0f * k });
                lfo.values.push_back(Value{ "amp", 3 });
                spec[1].values.erase(spec[1].values.begin() + (k % 2));
                spec[1].wires.push_back(Wire{ k % 2 ? "size" : "member", "lfo", "out" });
                spec.insert(spec.begin(), lfo);
            }
            spec.insert(spec.begin(), sq);

            vector<float> got;

            if (!play(spec, R / 2, got))
                continue;

            finite = finite && allFinite(got);
            worst = fmax(worst, peak(got, 0));
        }

        okOrFail(finite && worst < 8, "filt::body: a full-scale square, any member "
                 "and size, finite and bounded", "peak " + num(worst));
    }

    /* A NaN in, silence; a NaN member or size, the violin at its size. */
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        vector<NodeSpec> spec = bodyGraph(0, 1);
        vector<float> got, plain, odd;

        spec[0].values[2].value = nan;

        const bool silent = play(spec, R / 4, got) && allFinite(got) && peak(got, 0) == 0;
        bool same = play(bodyGraph(0, 1), R / 4, plain);

        for (int which = 0; which < 2; which++)
        {
            vector<NodeSpec> s = bodyGraph(0, 1);

            s[1].values[which].value = nan;
            same = same && play(s, R / 4, odd) && odd == plain;
        }

        okOrFail(silent && same, "filt::body: a NaN in is silence, a NaN member "
                 "or size the violin as it is", "");
    }

    /* The radiation follows what the modes play while it is off, so
       switching it back on brings no state from before: a saw through
       the body, the radiation on at the start, off, and on again, is from
       the middle of the gap on the same to the bit as one that was off
       until it came on. */
    {
        auto gate = [&] (const string &on)
        {
            /* `on': "early and late", or "late". Each gate is open while
               a ramp falling over a second is over a level. */
            vector<NodeSpec> spec = bodyGraph(0, 1);
            NodeSpec saw, ramp, early, late, steepE, steepL, openE, openL,
                     shut, both;

            saw.name = "saw";
            saw.spelling = "osc/simple";
            saw.values.push_back(Value{ "freq", 220 });
            saw.values.push_back(Value{ "waveform", 1 });
            saw.values.push_back(Value{ "amp", 0.1f });
            ramp.name = "ramp";
            ramp.spelling = "env/ad";
            ramp.values.push_back(Value{ "a", 0 });
            ramp.values.push_back(Value{ "d", (float)R });
            ramp.values.push_back(Value{ "p", 1 });
            early.name = "early";
            early.spelling = "math/sub";
            early.wires.push_back(Wire{ "in0", "ramp", "out" });
            early.values.push_back(Value{ "in1", 0.9f });
            late.name = "late";
            late.spelling = "math/sub";
            late.wires.push_back(Wire{ "in0", "ramp", "out" });
            late.values.push_back(Value{ "in1", 0.4f });
            steepE.name = "steepE";
            steepE.spelling = "math/mul";
            steepE.wires.push_back(Wire{ "in0", "early", "out" });
            steepE.values.push_back(Value{ "in1", 1e6f });
            steepL.name = "steepL";
            steepL.spelling = "math/mul";
            steepL.wires.push_back(Wire{ "in0", "late", "out" });
            steepL.values.push_back(Value{ "in1", 1e6f });
            openE.name = "openE";
            openE.spelling = "math/clamp";
            openE.wires.push_back(Wire{ "in", "steepE", "out" });
            openE.values.push_back(Value{ "lo", 0 });
            openE.values.push_back(Value{ "hi", 1 });
            openL.name = "openL";
            openL.spelling = "math/clamp";
            openL.wires.push_back(Wire{ "in", "steepL", "out" });
            openL.values.push_back(Value{ "lo", 0 });
            openL.values.push_back(Value{ "hi", 1 });
            /* 1 once the ramp is under 0.4. */
            shut.name = "shut";
            shut.spelling = "math/sub";
            shut.values.push_back(Value{ "in0", 1 });
            shut.wires.push_back(Wire{ "in1", "openL", "out" });
            both.name = "both";
            both.spelling = "math/add";
            both.wires.push_back(Wire{ "in0", "shut", "out" });
            if (on == "late")
                both.values.push_back(Value{ "in1", 0 });
            else
                both.wires.push_back(Wire{ "in1", "openE", "out" });
            spec[1].values.pop_back();
            spec[1].wires.clear();
            spec[1].wires.push_back(Wire{ "in", "saw", "out" });
            spec[1].wires.push_back(Wire{ "radiation", "both", "out" });
            spec.erase(spec.begin());
            spec.insert(spec.begin(), { saw, ramp, early, late, steepE, steepL,
                                        openE, openL, shut, both });

            return spec;
        };
        vector<float> twice, once;

        if (play(gate("early and late"), R, twice) && play(gate("late"), R, once))
        {
            /* Off in both by 0.3 s, and on again before the end. */
            const size_t from = (size_t)(0.3 * R);
            double most = 0;

            for (size_t i = from; i < twice.size(); i++)
                most = fmax(most, fabs((double)twice[i] - once[i]));

            okOrFail(most == 0 && rms(twice, from) > 0, "filt::body: the radiation "
                     "switched back on brings back no state from before",
                     "differs by up to " + num(most));
        }
    }

    /* One sample at a time and five hundred agree, the member changing
       mid-ring and the size moving. */
    {
        vector<NodeSpec> spec = bodyGraph(0, 1);
        NodeSpec lfo, which;

        lfo.name = "lfo";
        lfo.spelling = "osc/simple";
        lfo.values.push_back(Value{ "freq", 3 });
        lfo.values.push_back(Value{ "amp", 0.3f });
        which.name = "which";
        which.spelling = "osc/simple";
        which.values.push_back(Value{ "freq", 7 });
        which.values.push_back(Value{ "waveform", 2 });
        which.values.push_back(Value{ "amp", 2 });
        spec[1].values.erase(spec[1].values.begin(), spec[1].values.begin() + 2);
        spec[1].wires.push_back(Wire{ "size", "lfo", "out" });
        spec[1].wires.push_back(Wire{ "member", "which", "out" });
        spec.insert(spec.begin(), { lfo, which });
        windowsAgree(pluginPath, spec, "body", "out", "filt::body: one sample at "
                     "a time and five hundred agree", R / 2);
    }

    /* Other makers' violins: each a body of its own above the signature
       modes, where two instruments differ -- every pair, the table's
       among them, over 3 dB apart on average from 1 to 6 kHz -- and the
       same each time; maker 0 is the table to the bit, and one that is
       not a number is 0. A click's response, read at 40 points a third
       of a semitone and more apart. */
    {
        auto response = [&] (float maker, vector<float> &got)
        {
            vector<NodeSpec> spec = bodyGraph(0, 1);

            if (maker != 1e9f)
                spec[1].values.push_back(Value{ "maker", maker });
            return play(spec, R / 2, got);
        };
        vector< vector<double> > db;
        vector< vector<float> > bodies;
        vector<float> again, none, nan;

        for (float maker : { 0.0f, 1.0f, 2.0f, 3.0f, 4.0f })
        {
            vector<float> got;

            if (!response(maker, got))
                return;
            db.push_back({});
            for (int k = 0; k < 40; k++)
                db.back().push_back(dB(hannBin(got, 0, R / 2, 1000 * pow(6.0, k / 39.0))));
            bodies.push_back(got);
        }

        double least = 1e9;

        for (size_t i = 0; i < db.size(); i++)
            for (size_t j = i + 1; j < db.size(); j++)
            {
                double d = 0;

                for (int k = 0; k < 40; k++)
                    d += fabs(db[i][k] - db[j][k]) / 40;
                least = fmin(least, d);
            }

        if (!response(3, again) || !response(1e9f, none) ||
            !response(std::numeric_limits<float>::quiet_NaN(), nan))
            return;

        const bool same = again == bodies[3] && none == bodies[0] && nan == bodies[0];

        okOrFail(least > 3 && same, "filt::body: each maker a violin of its own "
                 "above its signature modes, the same each time",
                 "the nearest two " + num(least) + " dB apart" +
                 (same ? string("") : "; a maker is not the same each time, or 0 is not the table"));
    }
}

static double meanOf (const vector<float> &v, size_t from);

/* dist::fold after a sine: `drive', `symmetry', and the sine's `freq'
   and `amp'. */
static vector<NodeSpec> foldGraph (float freq, float amp, float drive,
                                   float symmetry)
{
    NodeSpec src, fold;

    src.name = "src";
    src.spelling = "osc/simple";
    src.values.push_back(Value{ "freq", freq });
    src.values.push_back(Value{ "amp", amp });
    src.values.push_back(Value{ "waveform", 0 });

    fold.name = "fold";
    fold.spelling = "dist/fold";
    fold.values.push_back(Value{ "drive", drive });
    fold.values.push_back(Value{ "symmetry", symmetry });
    fold.wires.push_back(Wire{ "in", "src", "out" });

    return { src, fold };
}

/* J_n(x), by its series: what sin(a sin t) is made of, 2 J_n(a) at each
   odd n. */
static double besselJ (int n, double x)
{
    double sum = 0, term = 1;

    for (int k = 1; k <= n; k++)
        term *= x / 2 / k;

    for (int m = 0; m < 40; m++)
    {
        sum += term;
        term *= -(x / 2) * (x / 2) / ((m + 1) * (double)(m + 1 + n));
    }

    return sum;
}

static void checkFold (const string &pluginPath)
{
    const int R = TH_DEFAULT_SAMPLES;
    auto play = [&] (const vector<NodeSpec> &spec, vector<float> &in,
                     vector<float> &out)
    {
        vector<Watch> watch = { Watch{ "src", "out" }, Watch{ "fold", "out" } };
        vector< vector<float> > got;
        string why;

        if (!render(pluginPath, spec, watch, 256, R + 2000, got, why))
        {
            fail("dist::fold renders", why);
            return false;
        }

        in.assign(got[0].begin() + 2000, got[0].end());
        out.assign(got[1].begin() + 2000, got[1].end());
        return true;
    };

    /* At drive 1, a full-scale sine is sin(pi/2 sin t): its odd harmonics
       2 J_n(pi/2), and no others. */
    {
        vector<float> in, out;

        if (play(foldGraph(441, 1, 1, 0), in, out))
        {
            const double h1 = bin(out, 0, R, 441), h3 = bin(out, 0, R, 1323);
            const double h2 = bin(out, 0, R, 882);
            const double w1 = 2 * besselJ(1, M_PI / 2);
            const double w3 = 2 * besselJ(3, M_PI / 2);

            okOrFail(fabs(h1 / w1 - 1) < 0.01 && fabs(h3 / w3 - 1) < 0.02 &&
                     h2 < 1e-4,
                     "dist::fold: drive 1 shapes a sine as sin(pi/2 sin t)",
                     num(h1) + " and " + num(h3) + ", not " + num(w1) +
                     " and " + num(w3) + "; second " + num(h2));
        }
    }

    /* Folded hard, a sine's harmonics run far past Nyquist and fold back
       between the ones under it, where they can be told apart (whole Hz,
       a whole second: no leakage): the second-order ADAA's images 17 dB
       under the same fold's without it at 2 kHz and drive 16, and 15 dB at
       5 kHz and drive 8 -- 19.7 and 17.2 measured; first order manages
       13.3 and 13.5, which these fail. */
    for (const auto &c : { std::make_pair(2000.0f, 16.0f),
                           std::make_pair(5000.0f, 8.0f) })
    {
        vector<float> in, out;

        if (!play(foldGraph(c.first, 1, c.second, 0), in, out))
            continue;

        vector<float> naive(in.size());

        for (size_t i = 0; i < in.size(); i++)
            naive[i] = (float)sin(c.second * (double)in[i] * M_PI / 2);

        double adaa = 0, plain = 0;

        for (int k = 1; k <= 400; k++)
        {
            double f = fmod((double)c.first * k, (double)R);

            if (f > R / 2.0)
                f = R - f;

            /* The harmonics themselves, and what lands on them, left out. */
            if (fabs(f - c.first * floor(f / c.first + 0.5)) < 1)
                continue;

            adaa += pow(bin(out, 0, R, f), 2);
            plain += pow(bin(naive, 0, R, f), 2);
        }

        const double db = 10 * log10(adaa / plain);
        const double want = c.first < 3000 ? -17 : -15;

        okOrFail(db < want, "dist::fold: folded hard at " + num(c.first) +
                            " Hz, drive " + num(c.second) + ", its images " +
                            num(-want) + " dB under a naive fold's",
                 num(db) + " dB");
    }

    /* Even harmonics only off centre; no DC either way. */
    {
        vector<float> in, centred, off;

        if (play(foldGraph(441, 1, 4, 0), in, centred) &&
            play(foldGraph(441, 1, 4, 0.3f), in, off))
        {
            const double even0 = bin(centred, 0, R, 882) + bin(centred, 0, R, 1764);
            const double even3 = bin(off, 0, R, 882) + bin(off, 0, R, 1764);

            okOrFail(even0 < 1e-4 && even3 > 0.01 &&
                     fabs(meanOf(centred, R / 4)) < 1e-3 &&
                     fabs(meanOf(off, R / 4)) < 1e-3,
                     "dist::fold: even harmonics only off centre, and no DC",
                     "even " + num(even0) + " and " + num(even3) + ", mean " +
                     num(meanOf(off, R / 4)));
        }
    }

    /* Swept: drive moved between 1 and 12, twenty times a second, steps no
       further from one sample to the next than a drive of 12 held does. */
    {
        vector<NodeSpec> held = foldGraph(441, 1, 12, 0);
        vector<NodeSpec> swept = foldGraph(441, 1, 0, 0);
        NodeSpec lfo, around;

        lfo.name = "lfo";
        lfo.spelling = "osc/simple";
        lfo.values.push_back(Value{ "freq", 20 });
        lfo.values.push_back(Value{ "amp", 5.5f });
        around.name = "around";
        around.spelling = "math/add";
        around.values.push_back(Value{ "in1", 6.5f });
        around.wires.push_back(Wire{ "in0", "lfo", "out" });
        swept.push_back(lfo);
        swept.push_back(around);
        swept[1].values.clear();
        swept[1].values.push_back(Value{ "symmetry", 0 });
        swept[1].wires.push_back(Wire{ "drive", "around", "out" });

        vector<float> in, a, b;

        if (play(held, in, a) && play(swept, in, b))
        {
            double stepA = 0, stepB = 0;

            for (size_t i = 1; i < a.size(); i++)
            {
                stepA = fmax(stepA, fabs(a[i] - a[i - 1]));
                stepB = fmax(stepB, fabs(b[i] - b[i - 1]));
            }

            okOrFail(stepB <= stepA * 1.1 && allFinite(b),
                     "dist::fold: drive swept at audio rate never steps",
                     "largest step " + num(stepB) + " swept, " + num(stepA) +
                     " held at 12");
        }
    }

    /* Nothing that is not a number gets out, or into what follows. */
    {
        vector<float> in, out;
        const float nan = std::numeric_limits<float>::quiet_NaN();

        if (play(foldGraph(441, 1, nan, 0), in, out))
            okOrFail(allFinite(out) && peak(out, 0) == 0,
                     "dist::fold: a NaN drive is silence, and finite", "");

        if (play(foldGraph(441, 1, 4, nan), in, out))
            okOrFail(allFinite(out) && peak(out, 0) == 0,
                     "dist::fold: a NaN symmetry is silence, and finite", "");
    }

    /* The ADAA is the mean of sin over the triangle three samples' u span:
       against its definition at random points, and at points a hair apart
       -- where the series takes over, and the definition has no digits
       left -- against the series' limit. */
    {
        /* Twice the second divided difference of -sin, in long double and
           straight from its definition: a reference with digits to spare
           wherever the points are not close, which is where it is asked. */
        auto mean = [] (double u0, double u1, double u2)
        {
            auto d1 = [] (long double a, long double b)
            {
                return -(sinl(a) - sinl(b)) / (a - b);
            };

            return (double)(2 * (d1(u0, u1) - d1(u1, u2)) /
                            ((long double)u0 - u2));
        };
        uint32_t lcg = 11;
        auto any = [&lcg] (double span)
        {
            lcg = lcg * 1664525u + 1013904223u;
            return span * ((double)(lcg >> 8) / (double)(1u << 23) - 1);
        };
        double worst = 0, hair = 0;

        for (int k = 0; k < 60; k++)
        {
            const double c = any(20), s = k < 30 ? 1.5 : 12;
            const double u0 = c + any(s);
            /* The last twenty: u0 and u2 close, where the series takes over
               however far u1 is, and the reference still has its digits. */
            const double u2 = k < 40 ? c + any(s) : u0 + 0.004 + any(0.002);

            if (fabs(u0 - c) < 0.05 || fabs(u2 - c) < 0.05 ||
                (k < 40 && fabs(u0 - u2) < 0.05))
                continue;

            const double e = fabs(foldAdaa(u0, c, u2) - mean(u0, c, u2));

            /* fmax would drop a NaN and keep the finite best. */
            worst = std::isfinite(e) ? fmax(worst, e) : INFINITY;
        }

        for (double d : { 1e-3, 1e-7, 1e-11 })
        {
            const double e = fabs(foldAdaa(1 + d, 1, 1 - d) -
                                  sin(1.0) * (1 - d * d / 12));

            hair = std::isfinite(e) ? fmax(hair, e) : INFINITY;
        }

        okOrFail(worst < 1e-9 && hair < 1e-12,
                 "dist::fold: the ADAA is the mean of sin over its triangle",
                 "off by " + num(worst) + ", near-equal by " + num(hair));
    }

    windowsAgree(pluginPath, foldGraph(441, 1, 5, 0.3f), "fold", "out",
                 "dist::fold: one sample at a time and five hundred agree");
}

/* filt::lpg after a source: a sine, a saw (waveform 1), or a constant
   (freq 0, the oscillator's DC through `amp' at its first sample: use
   `constant' for that instead). */
static vector<NodeSpec> lpgGraph (float freq, int waveform, float control,
                                  float strike, float mode,
                                  float open = 5, float close = 150)
{
    NodeSpec src, gate;

    src.name = "src";
    src.spelling = "osc/simple";
    src.values.push_back(Value{ "freq", freq });
    src.values.push_back(Value{ "amp", 0.5f });
    src.values.push_back(Value{ "waveform", (float)waveform });

    gate.name = "gate";
    gate.spelling = "filt/lpg";
    gate.values.push_back(Value{ "control", control });
    gate.values.push_back(Value{ "strike", strike });
    gate.values.push_back(Value{ "mode", mode });
    gate.values.push_back(Value{ "open", open });
    gate.values.push_back(Value{ "close", close });
    gate.wires.push_back(Wire{ "in", "src", "out" });

    return { src, gate };
}

static void checkLpg (const string &pluginPath)
{
    const int R = TH_DEFAULT_SAMPLES;
    auto play = [&] (const vector<NodeSpec> &spec, unsigned n,
                     vector< vector<float> > &got)
    {
        vector<Watch> watch = { Watch{ "src", "out" }, Watch{ "gate", "out" },
                                Watch{ "gate", "play" } };
        string why;

        if (!render(pluginPath, spec, watch, 256, n, got, why))
        {
            fail("filt::lpg renders", why);
            return false;
        }

        return true;
    };

    /* The vactrol, seen through the gain alone (mode 2) on a held level:
       v^2 is what comes out, so v is its root. A strike charges it to
       `level' however slow it is to open, it falls in about `close',
       slower near shut, and `play' ends once it has rung out. */
    {
        bool full = true;
        string said;

        for (float open : { 5.0f, 50.0f })
        {
            vector<NodeSpec> spec = lpgGraph(0, 0, 0, 1, 2, open, 150);
            NodeSpec dc;

            dc.name = "src";
            dc.spelling = "math/add";
            dc.values.push_back(Value{ "in0", 0.5f });
            dc.values.push_back(Value{ "in1", 0 });
            spec[0] = dc;

            vector< vector<float> > got;

            if (!play(spec, R * 6, got))
            {
                full = false;
                continue;
            }

            size_t top = 0;

            for (size_t i = 0; i < got[1].size(); i++)
                if (got[1][i] > got[1][top])
                    top = i;

            const double vTop = sqrt(got[1][top] / 0.5);
            auto when = [&] (double share)
            {
                for (size_t i = top; i < got[1].size(); i++)
                    if (sqrt(got[1][i] / 0.5) <= vTop * share)
                        return (double)(i - top) / R;

                return 1e9;
            };
            const double half = when(0.5), quarter = when(0.25) - half;
            size_t ended = got[2].size();

            for (size_t i = got[2].size(); i > 0; i--)
                if (got[2][i - 1] > 0)
                {
                    ended = i;
                    break;
                }

            full = full && vTop > 0.985 && half < quarter &&
                   half > 0.05 && half < 0.3 && ended < got[2].size() &&
                   got[2][got[2].size() - 1] == 0;
            said += "open " + num(open) + ": peak " + num(vTop) +
                    ", to half " + num(half) + " s, half to a quarter " +
                    num(quarter) + " s, rung out at " +
                    num((double)ended / R) + " s; ";
        }

        okOrFail(full, "filt::lpg: a strike charges it full, it falls slower "
                       "near shut, and `play' ends when it has rung out",
                 said);
    }

    /* The filter alone (mode 1) passes a held level at unity gain however
       shut the gate is, so it still sounds and `play' stays 1. */
    {
        vector<NodeSpec> spec = lpgGraph(0, 0, 0, 1, 1, 5, 150);
        NodeSpec dc;

        dc.name = "src";
        dc.spelling = "math/add";
        dc.values.push_back(Value{ "in0", 0.5f });
        dc.values.push_back(Value{ "in1", 0 });
        spec[0] = dc;

        vector< vector<float> > got;

        if (play(spec, R * 6, got))
        {
            const size_t last = got[1].size() - 1;

            okOrFail(fabsf(got[1][last]) > 0.4f && got[2][last] == 1,
                     "filt::lpg: the filter alone still sounding plays on",
                     "out " + num(got[1][last]) + ", play " + num(got[2][last]));
        }
    }

    /* Struck every `every' seconds, the first at `every', through the gain
       alone on a held level, across its times and levels: `play' is 1
       wherever the gain is above -120 dB, 0 once it has been closing under
       that for 10 ms, and the second strike opens it again within 2 s,
       whether `play' had ended or not. */
    {
        const double floorGain = 1e-6;
        const size_t settle = R / 100;
        string bad;
        int ended = 0, ringing = 0;

        for (float open : { 0.1f, 5.0f, 300.0f })
            for (float close : { 0.1f, 30.0f, 220.0f, 1500.0f })
                for (float level : { 0.05f, 0.4f, 1.0f })
                    for (float every : { 0.5f, 8.0f })
                    {
                        vector<NodeSpec> spec = lpgGraph(0, 0, 0, 0, 2, open,
                                                         close);
                        NodeSpec dc, pulse;

                        dc.name = "src";
                        dc.spelling = "math/add";
                        dc.values.push_back(Value{ "in0", 0.5f });
                        dc.values.push_back(Value{ "in1", 0 });
                        spec[0] = dc;
                        pulse.name = "pulse";
                        pulse.spelling = "osc/simple";
                        pulse.values.push_back(Value{ "freq", 1 / every });
                        spec.push_back(pulse);
                        spec[1].values.erase(spec[1].values.begin() + 1);
                        spec[1].values.push_back(Value{ "level", level });
                        spec[1].wires.push_back(Wire{ "strike", "pulse",
                                                      "sync" });

                        const size_t second = (size_t)(R * every * 2);
                        vector< vector<float> > got;

                        if (!play(spec, (unsigned)(second + R * 2), got))
                            return;

                        const vector<float> &out = got[1], &on = got[2];
                        size_t under = 0;
                        bool cut = false, stuck = false;
                        float after = 0;

                        for (size_t i = 0; i < out.size(); i++)
                        {
                            const bool audible = out[i] / 0.5 >= floorGain;
                            const bool opening = i > 0 && out[i] > out[i - 1];

                            under = audible || opening ? 0 : under + 1;
                            cut = cut || (audible && on[i] != 1);
                            stuck = stuck || (under > settle && on[i] != 0);
                            if (i >= second)
                                after = fmaxf(after, out[i] / 0.5f);
                        }

                        const bool again = after > level * level * 0.9f;

                        (on[second - 1] == 0 ? ended : ringing)++;
                        if (cut || stuck || !again)
                            bad += "open " + num(open) + " close " +
                                   num(close) + " level " + num(level) +
                                   " every " + num(every) +
                                   (cut ? ": cut while audible" : "") +
                                   (stuck ? ": plays on shut" : "") +
                                   (again ? "" : ": the next strike is lost") +
                                   "; ";
                    }

        okOrFail(bad.empty() && ended > 0 && ringing > 0,
                 "filt::lpg: `play' lasts while the gain is over -120 dB, "
                 "ends 10 ms under it, and a strike opens it again",
                 bad + "struck again " + num(ended) + " times after `play' "
                 "ended, " + num(ringing) + " before");
    }

    /* Struck in mode 0, a saw gets darker as it fades: the share of its
       energy above 2 kHz falls from the first 30 ms to 200 ms on. */
    {
        vector< vector<float> > got;

        if (play(lpgGraph(220, 1, 0, 1, 0), R, got))
        {
            auto bright = [&] (size_t from)
            {
                double hi = 0, all = 0;

                for (int h = 1; h <= 40; h++)
                {
                    const double e = pow(bin(got[1], from, 1323, 220.0 * h), 2);

                    all += e;
                    if (220.0 * h > 2000)
                        hi += e;
                }

                return hi / all;
            };
            const double early = bright(441), late = bright(R / 5);

            okOrFail(late < early * 0.5, "filt::lpg: a struck note darkens as "
                                         "it fades",
                     num(early) + " of it above 2 kHz early, " + num(late) +
                     " later");
        }
    }

    /* Each mode, held open: 0 and 1 a low pass at 20 kHz (a 200 Hz sine
       through at unity), 2 no filter at all (out is in, sample for sample);
       held shut, mode 0 and 2 silence, and mode 1 the filter alone at
       20 Hz, the sine dark but not gone. */
    {
        vector< vector<float> > a, b, c, shut0, shut1, shut2;
        const bool rendered =
            play(lpgGraph(200, 0, 1, 0, 0), R / 2, a) &&
            play(lpgGraph(200, 0, 1, 0, 1), R / 2, b) &&
            play(lpgGraph(200, 1, 1, 0, 2), R / 2, c) &&
            play(lpgGraph(200, 0, 0, 0, 0), R / 2, shut0) &&
            play(lpgGraph(200, 0, 0, 0, 1), R / 2, shut1) &&
            play(lpgGraph(200, 0, 0, 0, 2), R / 2, shut2);
        bool same = rendered;

        for (size_t i = R / 10; same && i < c[1].size(); i++)
            same = fabsf(c[1][i] - c[0][i]) < 1e-5f;

        okOrFail(rendered && same &&
                 fabs(bin(a[1], R / 10, 4410, 200) / 0.5 - 1) < 0.01 &&
                 fabs(bin(b[1], R / 10, 4410, 200) / 0.5 - 1) < 0.01 &&
                 peak(shut0[1], 0) == 0 && peak(shut2[1], 0) == 0 &&
                 bin(shut1[1], R / 10, 4410, 200) < 0.05 &&
                 bin(shut1[1], R / 10, 4410, 200) > 1e-4,
                 "filt::lpg: each mode open and shut",
                 rendered ? "open 0: " + num(bin(a[1], R / 10, 4410, 200)) +
                            ", open 1: " + num(bin(b[1], R / 10, 4410, 200)) +
                            ", shut 1: " +
                            num(bin(shut1[1], R / 10, 4410, 200))
                          : "");
    }

    /* Opened and shut a thousand times a second: finite and bounded. */
    {
        vector<NodeSpec> spec = lpgGraph(330, 1, 0, 0, 0, 0.1f, 0.1f);
        NodeSpec sq;

        sq.name = "sq";
        sq.spelling = "osc/simple";
        sq.values.push_back(Value{ "freq", 1000 });
        sq.values.push_back(Value{ "amp", 1 });
        sq.values.push_back(Value{ "waveform", 2 });
        spec.push_back(sq);
        spec[1].values.erase(spec[1].values.begin());
        spec[1].wires.push_back(Wire{ "control", "sq", "out" });

        vector< vector<float> > got;

        if (play(spec, R, got))
            okOrFail(allFinite(got[1]) && peak(got[1], 0) <= 1,
                     "filt::lpg: opened and shut at 1 kHz, finite and bounded",
                     num(peak(got[1], 0)));
    }

    /* Nothing that is not a number gets out. */
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        bool fine = true;

        for (int which = 0; which < 4; which++)
        {
            vector<NodeSpec> spec = lpgGraph(330, 1, 0.5f, 1, 0);

            if (which == 0)
                spec[1].values[0].value = nan;          /* control */
            else if (which == 1)
                spec[1].values.push_back(Value{ "level", nan });
            else if (which == 2)
                spec[1].values.push_back(Value{ "res", nan });
            else
                spec[0].values[1].value = nan;          /* the source */

            vector< vector<float> > got;

            fine = fine && play(spec, R / 4, got) && allFinite(got[1]);
        }

        okOrFail(fine, "filt::lpg: a NaN in any input, finite out", "");
    }

    windowsAgree(pluginPath, lpgGraph(330, 1, 0.2f, 1, 0), "gate", "out",
                 "filt::lpg: one sample at a time and five hundred agree");
}

/* env::ad with `a', `d' and `loop', the last a number, or wired from
   `gate': another env::ad, a = 0 and d = 1000, whose `play' is 1 for its
   first thousand samples -- `loop' up and then down -- or, through 1 -
   play, down and then up. */
static vector<NodeSpec> adLoopGraph (float a, float d, float loop,
                                     int wired = 0)
{
    NodeSpec env;

    env.name = "env";
    env.spelling = "env/ad";
    env.values.push_back(Value{ "a", a });
    env.values.push_back(Value{ "d", d });

    if (wired == 0)
    {
        env.values.push_back(Value{ "loop", loop });
        return { env };
    }

    NodeSpec gate, flip;

    gate.name = "gate";
    gate.spelling = "env/ad";
    gate.values.push_back(Value{ "a", 0 });
    gate.values.push_back(Value{ "d", 1000 });
    flip.name = "flip";
    flip.spelling = "math/sub";
    flip.values.push_back(Value{ "in0", 1 });
    flip.wires.push_back(Wire{ "in1", "gate", "play" });
    env.wires.push_back(wired > 0 ? Wire{ "loop", "gate", "play" }
                                  : Wire{ "loop", "flip", "out" });

    return { gate, flip, env };
}

static void checkAdLoop (const string &pluginPath)
{
    auto play = [&] (const vector<NodeSpec> &spec, unsigned n,
                     vector< vector<float> > &got)
    {
        vector<Watch> watch = { Watch{ "env", "out" }, Watch{ "env", "play" },
                                Watch{ "env", "cycle" } };
        string why;

        if (!render(pluginPath, spec, watch, 256, n, got, why))
        {
            fail("env::ad renders", why);
            return false;
        }

        return true;
    };
    auto cycles = [] (const vector<float> &c)
    {
        vector<size_t> at;

        for (size_t i = 0; i < c.size(); i++)
            if (c[i] > 0)
                at.push_back(i);

        return at;
    };

    /* `loop' 0 is the node as it was: no `loop' at all, sample for
       sample, and `cycle' never. */
    {
        vector< vector<float> > with, without;
        vector<NodeSpec> plain = adLoopGraph(100, 300, 0);

        plain[0].values.pop_back();

        const bool rendered = play(adLoopGraph(100, 300, 0), 2000, with) &&
                              play(plain, 2000, without);

        okOrFail(rendered && with[0] == without[0] && with[1] == without[1] &&
                 cycles(with[2]).empty(),
                 "env::ad: `loop' 0 is the envelope as it was", "");
    }

    /* Looping: a cycle of a + d samples, over and over, `cycle' on the last
       sample of each, and `play' never down. */
    {
        vector< vector<float> > got;

        if (play(adLoopGraph(100, 300, 1), 2000, got))
        {
            bool same = true;

            for (size_t i = 0; i + 400 < got[0].size() && same; i++)
                same = got[0][i] == got[0][i + 400];

            const vector<size_t> at = cycles(got[2]);

            okOrFail(same && at.size() == 5 && at[0] == 399 && at[4] == 1999 &&
                     peak(got[1], 0) == 1 &&
                     *std::min_element(got[1].begin(), got[1].end()) == 1,
                     "env::ad: looping, a cycle of a + d, `cycle' on its last "
                     "sample, `play' up throughout",
                     num((double)at.size()) + " cycles, the first at " +
                     (at.empty() ? string("none") : num((double)at[0])));
        }
    }

    /* Raised after it has finished, it starts again at once; taken down
       mid-cycle, that cycle finishes as a still-looping one does, and no
       more. */
    {
        vector< vector<float> > up, down, still;

        if (play(adLoopGraph(100, 300, 0, -1), 2000, up) &&
            play(adLoopGraph(100, 300, 0, 1), 2000, down) &&
            play(adLoopGraph(100, 300, 1), 1200, still))
        {
            bool finished = true;

            for (size_t i = 1000; i < 1200; i++)
                finished = finished && down[0][i] == still[0][i];

            const vector<size_t> atUp = cycles(up[2]), atDown = cycles(down[2]);
            double after = 0;

            for (size_t i = 1201; i < down[0].size(); i++)
                after = fmax(after, down[0][i]);

            okOrFail(up[0][1050] > 0 && !atUp.empty() && atUp[0] == 1399 &&
                     atDown.size() == 2 && atDown[1] == 799 && after == 0 &&
                     finished &&
                     down[1][down[1].size() - 1] == 0,
                     "env::ad: a loop raised after the end starts it again; "
                     "taken down, the cycle under way is the last",
                     "raised: first cycle at " +
                     (atUp.empty() ? string("none") : num((double)atUp[0])) +
                     "; down: " + num((double)atDown.size()) + " cycles");
        }
    }

    /* Looping, whatever the times: `play' up throughout, the output
       finite, and `cycle' on the last sample of every cycle and no other.
       A cycle is a's samples and d's, a time that is not a number or not
       above 0 having none, and two at the least. */
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const struct { float a, d; } times[] = {
            { 0, 0 }, { 0, 1 }, { 1, 0 }, { 0.5f, 0.5f }, { 0, 2 }, { 2, 0 },
            { 100, 0 }, { 0, 100 }, { 100, 300 }, { 3.5f, 2 }, { nan, 300 },
            { 100, nan }, { nan, nan }, { -5, 40 },
        };
        string wrong;

        for (const auto &t : times)
        {
            auto samples = [] (float x)
            {
                return x > 0 && std::isfinite(x) ? (size_t)ceil(x) : 0;
            };
            const size_t len = std::max<size_t>(2, samples(t.a) + samples(t.d));
            vector< vector<float> > got;

            if (!play(adLoopGraph(t.a, t.d, 1), 2000, got))
                continue;

            bool fine = allFinite(got[0]);

            for (size_t i = 0; i < got[0].size(); i++)
                fine = fine && got[1][i] == 1 &&
                       (got[2][i] > 0) == ((i + 1) % len == 0);

            if (!fine)
                wrong += " a " + num(t.a) + " d " + num(t.d) + ";";
        }

        okOrFail(wrong.empty(), "env::ad: looping at any times, `play' up "
                 "and `cycle' at the end of every cycle", wrong);
    }

    /* A decay cut to none partway through, looping: the cycle ends there,
       and `play' stays up through it. */
    {
        vector<NodeSpec> spec = adLoopGraph(100, 300, 1);
        NodeSpec gate, length;
        vector< vector<float> > got;

        gate.name = "gate";
        gate.spelling = "env/ad";
        gate.values.push_back(Value{ "a", 0 });
        gate.values.push_back(Value{ "d", 1000 });
        length.name = "length";
        length.spelling = "math/mul";
        length.values.push_back(Value{ "in1", 300 });
        length.wires.push_back(Wire{ "in0", "gate", "play" });
        spec[0].values.erase(spec[0].values.begin() + 1);
        spec[0].wires.push_back(Wire{ "d", "length", "out" });
        spec.insert(spec.begin(), { gate, length });

        if (play(spec, 2000, got))
            okOrFail(*std::min_element(got[1].begin(), got[1].end()) == 1,
                     "env::ad: looping, a decay cut to none mid-way keeps "
                     "`play' up", "");
    }

    windowsAgree(pluginPath, adLoopGraph(100, 300, 1), "env", "out",
                 "env::ad: looping, one sample at a time and five hundred "
                 "agree");
}

static void checkChorus (const string &pluginPath)
{
    /* A whole second of a 441 Hz sine and a 3 Hz sweep: both are a whole
       number of cycles in the window, so every bin below lands on a bin
       center and nothing leaks into its neighbors. A depth of eight
       samples puts the modulation index at about a half, where the first
       sidebands are a quarter of the carrier and the second ones are a
       thirtieth -- big enough to measure and small enough that "the
       sidebands are at `rate'" is a statement about the first pair. */
    const double f0 = 441, rate = 3;
    const float depth = 8, delay = 220;
    const unsigned window = TH_DEFAULT_SAMPLES;
    const size_t from = TH_DEFAULT_SAMPLES / 4;

    /* ---- a sine comes out with sidebands a `rate' either side ---- */

    {
        vector<float> out;
        string why;

        if (!render1(pluginPath,
                     chorusGraph((float)f0, (float)rate, depth, delay, 1, 1),
                     "ch", "out", 256, window + (unsigned)from, out, why))
            fail("delay::chorus renders", why);
        else
        {
            const double carrier = bin(out, from, window, f0);
            const double lower = bin(out, from, window, f0 - rate);
            const double upper = bin(out, from, window, f0 + rate);
            const double second = bin(out, from, window, f0 + 2 * rate);

            okOrFail(carrier > 0 && lower / carrier > 0.15 &&
                     upper / carrier > 0.15 &&
                     lower / carrier < 0.40 && upper / carrier < 0.40 &&
                     upper > second * 3,
                     "delay::chorus: a sine comes out with sidebands a "
                     "`rate' either side of it",
                     "carrier " + num(carrier) + ", sidebands " +
                     num(lower) + " and " + num(upper) + ", second pair " +
                     num(second));
        }
    }

    /* ---- and with none at all when nothing moves ---- */

    /* The control for the check above: the same graph with the tap held
       still is a plain delay, and a plain delay has no sidebands. Without
       this, a plugin that rang at 3 Hz for any reason would pass. */
    {
        vector<float> out;
        string why;

        if (!render1(pluginPath,
                     chorusGraph((float)f0, (float)rate, 0, delay, 1, 1),
                     "ch", "out", 256, window + (unsigned)from, out, why))
            fail("delay::chorus renders", why);
        else
        {
            const double carrier = bin(out, from, window, f0);
            const double upper = bin(out, from, window, f0 + rate);

            okOrFail(carrier > 0 && upper / carrier < 0.01,
                     "delay::chorus: `depth = 0' is a plain delay, with "
                     "nothing either side",
                     "sideband over carrier was " + num(upper / carrier));
        }
    }

    /* ---- two taps do not cancel each other ---- */

    /* The reason each tap sits `depth' further back than the last. Two
       mirrors of one center are as sharp as each other is flat at every
       instant, and summing them to one output takes the pitch shift
       away entirely -- a real effect with a real name, and not this one.
       Staggered, the second tap leaves the first one's sidebands
       standing. */
    {
        vector<float> one, more;
        string why;
        bool stands = true;
        string detail;

        if (!render1(pluginPath,
                     chorusGraph((float)f0, (float)rate, depth, delay, 1, 1),
                     "ch", "out", 256, window + (unsigned)from, one, why))
            fail("delay::chorus renders", why);
        else
        {
            const double alone = bin(one, from, window, f0 + rate) /
                                 bin(one, from, window, f0);

            for (int taps = 2; taps <= 3 && stands; taps++)
            {
                if (!render1(pluginPath,
                             chorusGraph((float)f0, (float)rate, depth,
                                         delay, 1, (float)taps),
                             "ch", "out", 256, window + (unsigned)from,
                             more, why))
                {
                    fail("delay::chorus renders", why);
                    return;
                }

                const double together = bin(more, from, window, f0 + rate) /
                                        bin(more, from, window, f0);

                if (!(together > alone * 0.5))
                {
                    stands = false;
                    detail = "one tap put " + num(alone) + " of the "
                             "carrier into the sideband, " +
                             num((double)taps) + " put " + num(together);
                }
            }

            okOrFail(stands, "delay::chorus: a second and a third tap add "
                             "to the first rather than cancelling it",
                     detail);
        }
    }

    /* ---- the two identities ---- */

    /* `mix = 0' is a wire: the dry signal is what a mix of nothing
       leaves, and a graph with the node in it and the knob down has to
       be the graph without it. */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "src", "out" };
        Watch w1 = { "ch", "out" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath,
                    chorusGraph((float)f0, (float)rate, depth, delay, 0, 3),
                    watch, 256, 20000, got, why))
            fail("delay::chorus renders", why);
        else
        {
            bool same = true;
            string detail;

            for (size_t i = 0; i < got[0].size() && same; i++)
                if (memcmp(&got[1][i], &got[0][i], sizeof(float)) != 0)
                {
                    same = false;
                    detail = "sample " + num((double)i) + ": " +
                             num(got[1][i]) + " against " + num(got[0][i]);
                }

            okOrFail(same, "delay::chorus: `mix = 0' is the dry signal, to "
                           "the bit", detail);
        }
    }

    /* And a still tap at full mix is the line and nothing else. */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "src", "out" };
        Watch w1 = { "ch", "out" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath,
                    chorusGraph((float)f0, 0, 0, delay, 1, 1), watch, 256,
                    20000, got, why))
            fail("delay::chorus renders", why);
        else
        {
            bool same = true;
            string detail;

            for (size_t i = (size_t)delay; i < got[0].size() && same; i++)
                if (fabs(got[1][i] - got[0][i - (size_t)delay]) >
                    TH_MAX * 1e-6)
                {
                    same = false;
                    detail = "sample " + num((double)i) + ": " +
                             num(got[1][i]) + " against " +
                             num(got[0][i - (size_t)delay]);
                }

            okOrFail(same, "delay::chorus: a tap that does not move is a "
                           "delay of `delay' samples", detail);
        }
    }

    /* ---- and `feedback' makes it a flanger ---- */

    /* The tap's output back into the line's write, which turns one
     * reflection into a resonance. With the LFO stopped it is a plain comb
     * and the claim can be read straight off the samples: a click comes back
     * every `delay' samples for as long as the loop holds it, each repeat
     * `feedback' times the one before.
     *
     * Peaks per block rather than single samples because env::ad's burst is
     * thirty-two samples wide; the block is the delay, so a block holds one
     * repeat.
     */
    {
        const float tap = 200, fb = 0.9f;
        vector<float> got;
        string why;

        if (!render1(pluginPath, chorusClickGraph(tap, fb), "ch", "out", 256,
                     (unsigned)(tap * 9), got, why))
            fail("delay::chorus renders", why);
        else
        {
            vector<double> repeat;

            /* From `tap', which is where the first one lands: the output is
               the tap alone at `mix = 1', so nothing is heard before it. */
            for (size_t b = 1; (b + 1) * (size_t)tap <= got.size(); b++)
                repeat.push_back(peak(vector<float>(
                    got.begin() + b * (size_t)tap,
                    got.begin() + (b + 1) * (size_t)tap), 0));

            bool rings = repeat.size() > 6 && repeat[0] > 0;
            string detail = "saw " + num((double)repeat.size()) + " repeats";

            for (size_t b = 1; b < repeat.size() && rings; b++)
                if (fabs(repeat[b] - repeat[b - 1] * fb) > repeat[0] * 0.01)
                {
                    rings = false;
                    detail = "repeat " + num((double)b) + " was " +
                             num(repeat[b]) + ", wanted " +
                             num(repeat[b - 1] * fb);
                }

            okOrFail(rings, "delay::chorus: `feedback' rings a click every "
                            "`delay' samples, each repeat `feedback' of the "
                            "last", detail);
        }
    }

    /* And the sign of it, which is the difference between the two flangers.
     * Negative feedback writes the inverse back, so every other repeat comes
     * out upside down -- the comb's peaks move to where its notches were,
     * which is the hollow one.
     */
    {
        const float tap = 200;
        vector<float> got;
        string why;

        if (!render1(pluginPath, chorusClickGraph(tap, -0.9f), "ch", "out",
                     256, (unsigned)(tap * 5), got, why))
            fail("delay::chorus renders", why);
        else
        {
            bool alternates = true;
            string detail;

            for (size_t b = 1; b < 4 && alternates; b++)
            {
                /* The extreme of the block, sign and all: the repeats are
                   the same shape and only their polarity is in question. */
                double top = 0;

                for (size_t i = b * (size_t)tap;
                     i < (b + 1) * (size_t)tap && i < got.size(); i++)
                    if (fabs(got[i]) > fabs(top))
                        top = got[i];

                /* The first repeat is the input read back once and has not
                   been through the feedback at all, so it is upright; each
                   trip after it carries the sign again. */
                if ((b % 2 == 1) ? !(top > 0) : !(top < 0))
                {
                    alternates = false;
                    detail = "repeat " + num((double)b) + " peaked at " +
                             num(top);
                }
            }

            okOrFail(alternates, "delay::chorus: negative `feedback' flips "
                                 "every other repeat", detail);
        }
    }

    /* ---- and a `feedback' that is not a number is no feedback ---- */

    /* The inert end of a signed gain is the middle. thClampArg answers a
     * non-finite with `lo', which for this arg is -0.95 -- so the reading
     * that let a NaN through the door would turn the loudest inverted comb
     * the node has on, and the line being its own input would keep it on.
     * Against `feedback = 0' sample for sample, because "inert" is not a
     * level here, it is the other render exactly.
     */
    {
        const float tap = 200;
        vector<float> off, nan;
        string why;

        if (!render1(pluginPath, chorusClickGraph(tap, 0), "ch", "out", 256,
                     (unsigned)(tap * 5), off, why) ||
            !render1(pluginPath,
                     chorusClickGraph(tap,
                                      std::numeric_limits<float>::quiet_NaN()),
                     "ch", "out", 256, (unsigned)(tap * 5), nan, why))
            fail("delay::chorus renders", why);
        else
        {
            double worst = 0;

            for (size_t i = 0; i < off.size() && i < nan.size(); i++)
                if (fabs(off[i] - nan[i]) > worst)
                    worst = fabs(off[i] - nan[i]);

            okOrFail(off.size() == nan.size() && peak(off, 0) > 0 &&
                     worst == 0,
                     "delay::chorus: a `feedback' that is not a number is "
                     "no feedback, and not the bottom of its range",
                     "off by " + num(worst) + " at worst");
        }
    }

    /* A `depth' that moves does not empty the line. Ramped from 0 to 400
       samples over a second under a sine with the taps held still, a
       line that was cleared when it grew would put out a gap a line long
       every few windows; one that keeps its history never drops. */
    {
        vector<NodeSpec> spec = chorusGraph(441, 0, 0, 200, 1, 1);
        NodeSpec ramp;
        vector<float> got;
        string why;

        ramp.name = "ramp";
        ramp.spelling = "env/ad";
        ramp.values.push_back(Value{ "a", TH_DEFAULT_SAMPLES });
        ramp.values.push_back(Value{ "d", 10 * TH_DEFAULT_SAMPLES });
        ramp.values.push_back(Value{ "p", 400 });
        spec.insert(spec.begin(), ramp);
        for (size_t k = 0; k < spec[2].values.size(); k++)
            if (strcmp(spec[2].values[k].arg, "depth") == 0)
                spec[2].values.erase(spec[2].values.begin() + k);
        spec[2].wires.push_back(Wire{ "depth", "ramp", "out" });

        if (!render1(pluginPath, spec, "ch", "out", 256, TH_DEFAULT_SAMPLES,
                     got, why))
            fail("delay::chorus renders", why);
        else
        {
            double quietest = 1;

            for (size_t w = 1024; w + 256 <= got.size(); w += 256)
                quietest = fmin(quietest,
                                peak(vector<float>(got.begin() + w,
                                                   got.begin() + w + 256), 0));

            okOrFail(quietest > 0.9,
                     "delay::chorus: a `depth' ramped under a sine never "
                     "empties the line",
                     "quietest window's peak " + num(quietest));
        }
    }

    /* ---- the tap is read between samples ---- */

    /* Which is what fx/flanger.dsp's through-zero copy rests on: its dry
     * copy is a second delay::chorus held still at `Delay', and it is the
     * same node as the sweeping one precisely so that the two agree on
     * where `Delay' is. `Delay' in milliseconds is a whole number of
     * samples only by accident -- 1.5 ms is 66.15 of them at 44100 -- so a
     * node that truncated would center the sweep somewhere the tap does
     * not turn around.
     *
     * Half a sample back is exactly half of each neighbour, because the
     * read is linear between the two. Exactly: the same two samples are
     * being averaged, so there is no rounding to allow for.
     */
    {
        const float tap = 200;
        vector<float> lo, mid, hi;
        string why;

        if (!render1(pluginPath, chorusClickGraph(tap, 0), "ch", "out", 256,
                     (unsigned)(tap * 3), lo, why) ||
            !render1(pluginPath, chorusClickGraph(tap + 0.5f, 0), "ch", "out",
                     256, (unsigned)(tap * 3), mid, why) ||
            !render1(pluginPath, chorusClickGraph(tap + 1, 0), "ch", "out",
                     256, (unsigned)(tap * 3), hi, why))
            fail("delay::chorus renders", why);
        else
        {
            double worst = 0;

            for (size_t i = 0; i < mid.size() && i < lo.size() &&
                               i < hi.size(); i++)
                if (fabs((double)mid[i] - ((double)lo[i] + hi[i]) / 2) > worst)
                    worst = fabs((double)mid[i] - ((double)lo[i] + hi[i]) / 2);

            okOrFail(peak(mid, 0) > 0 && worst < 1e-3,
                     "delay::chorus: a tap half a sample back is half of "
                     "each neighbour, so a fractional `delay' is one",
                     "off by " + num(worst) + " at worst");
        }
    }

    windowsAgree(pluginPath,
                 chorusGraph((float)f0, (float)rate, depth, delay, 0.5f, 3),
                 "ch", "out",
                 "delay::chorus: the same taps at one sample a window and "
                 "at five hundred");

    /* The line is its own input with feedback on it, so a window boundary
       has one more thing to get wrong. */
    windowsAgree(pluginPath, chorusClickGraph(delay, 0.8f), "ch", "out",
                 "delay::chorus: the same comb, fed back, at one sample a "
                 "window and at five hundred");
}

/* ---- filt::comb --------------------------------------------------------- */

/* What the node claims, and what each check is for:
 *
 *   - `damp = 0' is the node as it was: one sample in comes back out
 *     every `rate/freq' samples, `feedback' quieter each turn and
 *     nothing at all in between, which is the closed form a bare delay
 *     line with a gain in it has;
 *
 *   - `damp' up, the harmonics above the fundamental decay faster than
 *     it does -- the whole of the difference between a pipe and a
 *     string, measured as two band-pass sums at two times;
 *
 *   - the ring is at `freq' to within a cent from 40 Hz to 2 kHz,
 *     damped or not, which needs the read between samples and needs the
 *     damper's own delay taken off the line's;
 *
 *   - and a window boundary is not an event.
 */

/* env::ad with no attack and a decay of one sample is exactly one sample
   at full scale, which is the input whose output can be named. */
static vector<NodeSpec> combImpulseGraph (float freq, float feedback,
                                          float damp)
{
    vector<NodeSpec> spec;
    NodeSpec src, comb;

    src.name = "src";
    src.spelling = "env/ad";

    Value a = { "a", 0 };
    Value d = { "d", 1 };
    Value p = { "p", TH_MAX };

    src.values.push_back(a);
    src.values.push_back(d);
    src.values.push_back(p);

    comb.name = "comb";
    comb.spelling = "filt/comb";

    Value f = { "freq", freq };
    Value fb = { "feedback", feedback };
    Value dp = { "damp", damp };
    Value sz = { "size", (float)TH_DEFAULT_SAMPLES };
    Wire  in = { "in", "src", "out" };

    comb.values.push_back(f);
    comb.values.push_back(fb);
    comb.values.push_back(dp);
    comb.values.push_back(sz);
    comb.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(comb);

    return spec;
}

/* A few cycles of a sine at the comb's own frequency and then silence.
   The loop is linear, so a burst at the fundamental leaves the
   fundamental ringing and next to nothing on the harmonics above it: the
   tail is a decaying sine whose zero crossings are the loop's period and
   not some sum of partials. */
static vector<NodeSpec> combSineGraph (float freq, float feedback, float damp,
                                       float cycles)
{
    vector<NodeSpec> spec = combImpulseGraph(freq, feedback, damp);
    NodeSpec osc, gate;

    /* Half the burst is the attack and half is the decay, so the window is
       a bell and not a pair of steps: a burst switched on and off puts a
       click's worth of energy into every other mode of the loop, and a
       mode that decays at its own rate under the one being measured is a
       waveform whose shape keeps changing. */
    spec[0].name = "burst";
    spec[0].values[0].value = cycles * TH_DEFAULT_SAMPLES / (2 * freq);
    spec[0].values[1].value = cycles * TH_DEFAULT_SAMPLES / (2 * freq);

    osc.name = "osc";
    osc.spelling = "osc/simple";

    Value f = { "freq", freq };
    Value w = { "waveform", 0 };            /* sine */
    Value a = { "amp", TH_MAX };

    osc.values.push_back(f);
    osc.values.push_back(w);
    osc.values.push_back(a);

    /* A math::mul and not the oscillator's own `amp': an `amp' of zero is
       the one the callback reads as full scale, so an envelope on it is a
       burst that never ends. */
    gate.name = "src";
    gate.spelling = "math/mul";

    Wire g0 = { "in0", "osc", "out" };
    Wire g1 = { "in1", "burst", "out" };

    gate.wires.push_back(g0);
    gate.wires.push_back(g1);

    spec.push_back(osc);
    spec.push_back(gate);

    return spec;
}

/* And a noise burst, which puts energy on every partial the loop has, with
   a band-pass on the fundamental and another on the octave above it to
   watch them go. `res' high enough that neither band hears the other:
   at a Q of 25 an octave away is 30 dB down. */
static vector<NodeSpec> combNoiseGraph (float freq, float feedback, float damp)
{
    vector<NodeSpec> spec = combImpulseGraph(freq, feedback, damp);
    NodeSpec src, gate, band1, band2;

    spec[0].name = "burst";
    spec[0].values[1].value = 64;

    src.name = "noise";
    src.spelling = "osc/noise";

    Value color = { "color", 0 };           /* white */
    Value amp = { "amp", TH_MAX };

    src.values.push_back(color);
    src.values.push_back(amp);

    /* Gated the same way, and for the same reason. */
    gate.name = "src";
    gate.spelling = "math/mul";

    Wire g0 = { "in0", "noise", "out" };
    Wire g1 = { "in1", "burst", "out" };

    gate.wires.push_back(g0);
    gate.wires.push_back(g1);

    band1.name = "band1";
    band1.spelling = "filt/svf";

    Value c1 = { "cutoff", freq };
    Value r1 = { "res", 0.98f };
    Wire  i1 = { "in", "comb", "out" };

    band1.values.push_back(c1);
    band1.values.push_back(r1);
    band1.wires.push_back(i1);

    band2 = band1;
    band2.name = "band2";
    band2.values[0].value = 2 * freq;

    spec.push_back(src);
    spec.push_back(gate);
    spec.push_back(band1);
    spec.push_back(band2);

    return spec;
}

/* Every upward zero crossing after `from', at sub-sample resolution: where
   the line between the two samples either side of it cuts zero. The
   envelope does not move them -- a decaying sine crosses zero exactly
   where the sine does -- so the spacing is the period however far the
   ring has fallen. */
static vector<double> upCrossings (const vector<float> &v, size_t from,
                                   size_t to)
{
    vector<double> at;

    for (size_t i = from + 1; i < to && i < v.size(); i++)
        if (v[i - 1] <= 0 && v[i] > 0)
            at.push_back((double)(i - 1) +
                         (double)-v[i - 1] / ((double)v[i] - v[i - 1]));

    return at;
}

/* The signal with its own offset taken off it.
 *
 * The loop rings at every multiple of `freq' and at nothing at all as well:
 * DC goes round it with no damping whatever `damp' says, so under a decaying
 * tone there is an offset decaying more slowly, and an offset walks a zero
 * crossing. The mean of one period of a periodic signal is exactly its
 * offset, so a running mean one period long is what to take off -- and it is
 * symmetric about the sample it is taken from, so unlike a filter it moves
 * nothing in time and has no transient of its own to wait out.
 */
static vector<float> deOffset (const vector<float> &v, double period)
{
    const size_t len = (size_t)(period + 0.5);
    vector<double> sum(v.size() + 1, 0.0);
    vector<float> out(v.size(), 0.0f);

    for (size_t i = 0; i < v.size(); i++)
        sum[i + 1] = sum[i] + v[i];

    for (size_t i = len; i + len < v.size(); i++)
        out[i] = (float)(v[i] - (sum[i + len / 2 + 1] - sum[i - len / 2]) /
                                (len / 2 * 2 + 1));

    return out;
}

/* The pitch the loop settled at, in hertz, or 0 if the tail was not a tone
   with `want' cycles in it. */
static double ringPitch (const vector<float> &v, size_t from, size_t to,
                         unsigned want)
{
    const vector<double> at = upCrossings(v, from, to);

    if (at.size() < want)
        return 0;

    return (double)TH_DEFAULT_SAMPLES * (at.size() - 1) /
           (at[at.size() - 1] - at[0]);
}

static double cents (double got, double want)
{
    return 1200 * log(got / want) / log(2.0);
}

static void checkComb (const string &pluginPath)
{
    const double rate = TH_DEFAULT_SAMPLES;

    /* ---- `damp = 0' is a delay line with a gain in it ---- */

    /* A hundred samples and a half, so that the read lands on a sample and
       the answer is exact rather than nearly: the impulse comes back at
       every multiple of the period at `feedback' to the power of the turn,
       and every other sample is zero. Bit for bit, which is what makes this
       a check on the node an existing graph still has rather than on a
       tolerance. */
    {
        const unsigned period = 100;
        const float feedback = 0.5f;
        vector<float> out;
        string why;

        if (!render1(pluginPath,
                     combImpulseGraph((float)(rate / period), feedback, 0),
                     "comb", "out", 256, 2000, out, why))
            fail("filt::comb renders", why);
        else
        {
            bool exact = true;
            string detail;
            float want = 1;

            for (size_t i = 0; i < out.size() && exact; i++)
            {
                float expect;

                if (i % period == 0 && i)
                    want *= feedback;

                expect = (i % period) ? 0 : want;

                if (memcmp(&out[i], &expect, sizeof(float)) != 0)
                {
                    exact = false;
                    detail = "sample " + num((double)i) + ": " +
                             num(out[i]) + " for " + num(expect);
                }
            }

            okOrFail(exact, "filt::comb: at `damp = 0' an impulse comes back "
                            "every period, `feedback' quieter, and nothing "
                            "comes back in between", detail);
        }
    }

    /* ---- `damp' takes the harmonics first ---- */

    /* A noise burst puts the same energy on the fundamental and on the
       octave above it; what the two bands measure is which one is left
       later. With no damping the loop is a gain and they go together, and
       that is the control: the same graph, the same noise, one knob. */
    {
        static const float damps[] = { 0, 0.5f };

        const float freq = (float)(rate / 100);
        double fell[2] = { 0, 0 };
        bool bad = false;

        for (size_t c = 0; c < 2 && !bad; c++)
        {
            vector<Watch> watch;
            vector< vector<float> > got;
            string why;

            Watch w0 = { "band1", "out_band" };
            Watch w1 = { "band2", "out_band" };

            watch.push_back(w0);
            watch.push_back(w1);

            if (!render(pluginPath, combNoiseGraph(freq, 0.995f, damps[c]),
                        watch, 256, (unsigned)(rate / 2), got, why))
            {
                fail("filt::comb renders", why);
                bad = true;
                break;
            }

            /* Two fiftieths of a second each, an eighth of a second apart:
               eighty-eight turns of the loop between them. */
            for (size_t b = 0; b < 2; b++)
            {
                const vector<float> &v = got[b];
                vector<float> early(v.begin() + (size_t)(rate / 10),
                                    v.begin() + (size_t)(rate / 10 +
                                                         rate / 50));
                vector<float> late(v.begin() + (size_t)(rate / 4),
                                   v.begin() + (size_t)(rate / 4 + rate / 50));
                const double was = rms(early, 0);

                fell[b] = was > 0 ? rms(late, 0) / was : 0;
            }

            if (damps[c] == 0)
                okOrFail(fell[0] > 0 && fabs(fell[1] / fell[0] - 1) < 0.15,
                         "filt::comb: with no damping the octave decays with "
                         "the fundamental",
                         "the fundamental kept " + num(fell[0]) +
                         " of itself and the octave " + num(fell[1]));
            else
                okOrFail(fell[0] > 0 && fell[1] < fell[0] * 0.7,
                         "filt::comb: `damp' takes the octave faster than "
                         "the fundamental, which is what a string does",
                         "the fundamental kept " + num(fell[0]) +
                         " of itself and the octave " + num(fell[1]));
        }
    }

    /* ---- and it rings at `freq' ---- */

    /* Within a cent, across five and a half octaves, damped and not. A
       whole-sample read is a period rounded to a sample: at 2 kHz that is
       78 cents, and it is why a comb was a reverb and not an instrument.
       The damped pass is the second half of the same claim -- a filter in
       a loop is a delay too, and a string that goes flat as it is damped
       is a string that cannot play a scale. */
    {
        static const float hz[] = { 40, 110, 441, 1000, 2000 };
        static const float damps[] = { 0, 0.5f };

        for (size_t d = 0; d < 2; d++)
        {
            bool tuned = true;
            string detail;

            for (size_t c = 0; c < sizeof(hz) / sizeof(hz[0]) && tuned; c++)
            {
                const double period = rate / hz[c];
                /* The burst, and two more periods for the loop to settle
                   into its own tail, then forty turns of it. */
                const size_t settle = (size_t)(12 * period);
                const size_t last = settle + (size_t)(40 * period);
                vector<float> out;
                string why;
                double pitch;

                if (!render1(pluginPath,
                             combSineGraph(hz[c], 0.995f, damps[d], 10),
                             "comb", "out", 256, (unsigned)(last + period),
                             out, why))
                {
                    fail("filt::comb renders", why);
                    return;
                }

                pitch = ringPitch(deOffset(out, period), settle, last, 30);

                if (!(pitch > 0) || fabs(cents(pitch, hz[c])) > 1)
                {
                    tuned = false;
                    detail = num(hz[c]) + " Hz rang at " + num(pitch) +
                             " Hz, " + num(cents(pitch, hz[c])) + " cents "
                             "out";
                }
            }

            okOrFail(tuned, damps[d] == 0
                            ? "filt::comb: the ring is `freq' to within a "
                              "cent from 40 Hz to 2 kHz"
                            : "filt::comb: and it is still `freq' with the "
                              "damper in the loop",
                     detail);
        }
    }

    /* The line, the write head and the damper's own memory all cross a
       window boundary, and the line is its own input: three things to get
       wrong and one measurement that sees all of them. */
    windowsAgree(pluginPath, combNoiseGraph((float)(rate / 100), 0.995f, 0.5f),
                 "comb", "out",
                 "filt::comb: the same ring at one sample a window and at "
                 "five hundred");

    /* Changing size reallocates the delay line. Its one-pole memory must be
       cleared with it, or silence on the new line starts with an old tail. */
    {
        thSynth synth(pluginPath, 1, TH_DEFAULT_SAMPLES);
        thSynthTree tree("comb-resize", &synth);
        vector<NodeSpec> spec = combImpulseGraph((float)(rate / 4), 0.9f,
                                                  0.5f);
        string why;

        spec[1].values[3].value = 8;

        if (!buildGraph(synth, tree, spec, why))
            fail("filt::comb resize graph loads", why);
        else
        {
            thNode *comb = tree.findNode("comb");
            float before = 0;

            for (int i = 0; i < 13; i++)
            {
                tree.setActiveNodes();
                tree.process(1);
                before = (*comb->getArg("out"))[0];
            }

            comb->setArg("size", 16.0f);
            tree.setActiveNodes();
            tree.process(1);

            const float after = (*comb->getArg("out"))[0];

            okOrFail(before > 0 && after == 0,
                     "filt::comb: resizing clears the whole feedback state",
                     "before " + num(before) + ", after " + num(after));
        }
    }
}

/* ---- delay::pitchshift -------------------------------------------------- */

/* A power spectrum of `n' samples from `from', `n' a power of two, under
 * a Hann window: a radix-2 transform, since what is wanted here is every
 * bin and not the one or two that bin() is for. */
static vector<double> powerSpectrum (const vector<float> &v, size_t from,
                                     size_t n)
{
    vector<double> re(n), im(n, 0);

    for (size_t i = 0; i < n; i++)
        re[i] = (from + i < v.size() ? v[from + i] : 0) *
                (0.5 - 0.5 * cos(2.0 * M_PI * (double)i / (double)n));

    for (size_t i = 1, j = 0; i < n; i++)
    {
        size_t bit = n >> 1;

        for (; j & bit; bit >>= 1)
            j ^= bit;

        j ^= bit;

        if (i < j)
        {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }

    for (size_t len = 2; len <= n; len <<= 1)
    {
        const double step = -2.0 * M_PI / (double)len;

        for (size_t i = 0; i < n; i += len)
            for (size_t k = 0; k < len / 2; k++)
            {
                const double wr = cos(step * k), wi = sin(step * k);
                const size_t a = i + k, b = i + k + len / 2;
                const double tr = re[b] * wr - im[b] * wi;
                const double ti = re[b] * wi + im[b] * wr;

                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
            }
    }

    vector<double> power(n / 2);

    for (size_t k = 0; k < n / 2; k++)
        power[k] = re[k] * re[k] + im[k] * im[k];

    return power;
}

static vector<NodeSpec> shiftGraph (float hz, float ratio, float window,
                                    float mix)
{
    vector<NodeSpec> spec;
    NodeSpec src, ps;

    src.name = "src";
    src.spelling = "osc/simple";

    Value f = { "freq", hz };
    Value a = { "amp", TH_MAX };
    Value w = { "waveform", 0 };            /* sine */

    src.values.push_back(f);
    src.values.push_back(a);
    src.values.push_back(w);

    ps.name = "ps";
    ps.spelling = "delay/pitchshift";

    Value r = { "ratio", ratio };
    Value wn = { "window", window };
    Value mx = { "mix", mix };
    Wire  in = { "in", "src", "out" };

    ps.values.push_back(r);
    ps.values.push_back(wn);
    ps.values.push_back(mx);
    ps.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(ps);

    return spec;
}

/* The share of a spectrum's power within a semitone of `hz'. */
static double shareNear (const vector<double> &spectrum, size_t n, double hz)
{
    const double hzPerBin = (double)TH_DEFAULT_SAMPLES / (double)n;
    const double lo = hz * pow(2.0, -1.0 / 12), hi = hz * pow(2.0, 1.0 / 12);
    double near = 0, all = 0;

    for (size_t k = 1; k < spectrum.size(); k++)
    {
        all += spectrum[k];

        if (k * hzPerBin >= lo && k * hzPerBin <= hi)
            near += spectrum[k];
    }

    return all > 0 ? near / all : 0;
}

static void checkPitchshift (const string &pluginPath)
{
    /* Fifty milliseconds less a sample, which makes it even: half of it
       is then a whole number of samples, and `ratio = 1' can be checked
       to the bit. */
    const float window = 2204;

    /* ---- an octave up is an octave up ---- */

    /* A 440 Hz sine at `ratio = 2', wet only, over a settled second and a
       half: most of what comes out has to be within a semitone of 880 Hz,
       and what is left at 440 has to be under a tenth of it. The heads'
       crossfade puts sidebands twenty hertz either side of 880, which
       are inside the semitone and are the warble the effect is known for. */
    {
        static const struct { float ratio; double want; } cases[] = {
            { 2, 880 }, { 0.5f, 220 }, { 1.5f, 660 }
        };
        bool good = true;
        string detail;

        for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
        {
            vector<float> got;
            string why;

            if (!render1(pluginPath, shiftGraph(440, cases[c].ratio, window,
                                                1),
                         "ps", "out", 256, 2 * TH_DEFAULT_SAMPLES, got, why))
            {
                fail("delay::pitchshift renders", why);
                return;
            }

            const vector<double> spectrum =
                powerSpectrum(got, TH_DEFAULT_SAMPLES / 4, 65536);
            const double there = shareNear(spectrum, 65536, cases[c].want);
            const double left = shareNear(spectrum, 65536, 440);

            if (!(there > 0.8 && left < 0.1 * there))
            {
                good = false;
                detail = "at a ratio of " + num(cases[c].ratio) + ", " +
                         num(there) + " of the power was near " +
                         num(cases[c].want) + " Hz and " + num(left) +
                         " was left at 440";
            }
        }

        okOrFail(good, "delay::pitchshift: a sine comes out at `ratio' times "
                       "its frequency, with next to nothing left where it "
                       "was", detail);
    }

    /* ---- and `ratio = 1' is a delay of half the window ---- */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "src", "out" };
        Watch w1 = { "ps", "out" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath, shiftGraph(440, 1, window, 1), watch, 256,
                    20000, got, why))
            fail("delay::pitchshift renders", why);
        else
        {
            const size_t late = (size_t)window / 2;
            bool same = true;
            string detail;

            for (size_t i = late; i < got[0].size() && same; i++)
                if (memcmp(&got[1][i], &got[0][i - late],
                           sizeof(float)) != 0)
                {
                    same = false;
                    detail = "sample " + num((double)i) + ": " +
                             num(got[1][i]) + " against " +
                             num(got[0][i - late]);
                }

            okOrFail(same, "delay::pitchshift: `ratio = 1' is the input "
                           "half a window late, to the bit", detail);
        }
    }

    /* ---- `mix = 0' is the dry signal ---- */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "src", "out" };
        Watch w1 = { "ps", "out" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath, shiftGraph(440, 2, window, 0), watch, 256,
                    20000, got, why))
            fail("delay::pitchshift renders", why);
        else
            okOrFail(memcmp(&got[0][0], &got[1][0],
                            got[0].size() * sizeof(float)) == 0,
                     "delay::pitchshift: `mix = 0' is the dry signal, to the "
                     "bit", "");
    }

    /* ---- finite at every corner ---- */
    {
        static const float ratios[] = { -1, 0, 0.25f, 4, 100 };
        static const float windows[] = { -5, 0, 1, 882, 8820, 1e9f };
        bool finite = true;
        string detail;

        for (float r : ratios)
            for (float w : windows)
            {
                vector<float> got;
                string why;

                if (!render1(pluginPath, shiftGraph(440, r, w, 1), "ps",
                             "out", 256, TH_DEFAULT_SAMPLES / 2, got, why))
                {
                    fail("delay::pitchshift renders", why);
                    return;
                }

                if (finite && !(allFinite(got) && peak(got, 0) < 1.5))
                {
                    finite = false;
                    detail = "ratio " + num(r) + ", window " + num(w) +
                             ": peak " + num(peak(got, 0));
                }
            }

        okOrFail(finite, "delay::pitchshift: finite and in range at every "
                         "corner", detail);
    }

    windowsAgree(pluginPath, shiftGraph(440, 2, window, 0.5f), "ps", "out",
                 "delay::pitchshift: the same shift at one sample a window "
                 "and at five hundred");
}

/* ---- delay::fdn --------------------------------------------------------- */

/* One sample at full scale into the network, as the comb's impulse is:
   what comes out is the network's own answer and nothing else. */
static vector<NodeSpec> fdnGraph (float size, float decay, float damping,
                                  float mod, float rate, float diffuse,
                                  float shimmer = 0, float interval = 0)
{
    vector<NodeSpec> spec;
    NodeSpec src, fdn;

    src.name = "src";
    src.spelling = "env/ad";

    Value a = { "a", 0 };
    Value d = { "d", 1 };
    Value p = { "p", TH_MAX };

    src.values.push_back(a);
    src.values.push_back(d);
    src.values.push_back(p);

    fdn.name = "fdn";
    fdn.spelling = "delay/fdn";

    Value sz = { "size", size };
    Value dc = { "decay", decay };
    Value dm = { "damping", damping };
    Value md = { "mod", mod };
    Value rt = { "rate", rate };
    Value df = { "diffuse", diffuse };
    Value sh = { "shimmer", shimmer };
    Value iv = { "interval", interval };
    Wire  in = { "in", "src", "out" };

    fdn.values.push_back(sz);
    fdn.values.push_back(dc);
    fdn.values.push_back(dm);
    fdn.values.push_back(md);
    fdn.values.push_back(rt);
    fdn.values.push_back(df);
    fdn.values.push_back(sh);
    fdn.values.push_back(iv);
    fdn.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(fdn);

    return spec;
}

/* How long a response takes to fall sixty decibels, read off its slope.
 *
 * The energy in blocks of fifty milliseconds, in decibels, fitted with a
 * straight line from `from' to `to' seconds: one realization of a tail is
 * noise, and a block's energy wanders a decibel or two either side of the
 * curve, but a least-squares line through hundreds of them does not. */
static double decayTime (const vector<float> &v, double from, double to)
{
    const size_t block = TH_DEFAULT_SAMPLES / 20;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    int n = 0;

    for (size_t at = (size_t)(from * TH_DEFAULT_SAMPLES);
         at + block <= v.size() && at < (size_t)(to * TH_DEFAULT_SAMPLES);
         at += block)
    {
        double e = 0;

        for (size_t i = at; i < at + block; i++)
            e += (double)v[i] * v[i];

        const double x = (double)at / TH_DEFAULT_SAMPLES;
        const double y = 10.0 * log10(e + 1e-300);

        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
        n++;
    }

    const double slope = (n * sxy - sx * sy) / (n * sxx - sx * sx);

    return -60.0 / slope;
}

/* Sixteen bands a third of an octave wide, from 250 Hz to 10 kHz, each
 * the sum of every bin of the spectrum across it. What is returned is the
 * worst band's excess, in decibels, over the mean of its two neighbors.
 *
 * Sums and not bins, because the tail of any reverb, good or bad, is
 * noise, and the power in one bin of noise is exponentially distributed:
 * a bin six decibels over its neighbors is a one-in-fifty event in a
 * perfectly smooth tail. Summed over the hundred-odd bins of the
 * narrowest band, chance moves a band by half a decibel, so a band six
 * over its neighbors is a resonance. */
static double bandExcess (const vector<float> &v, size_t from, size_t n)
{
    const int bands = 16;
    const vector<double> spectrum = powerSpectrum(v, from, n);
    const double hzPerBin = (double)TH_DEFAULT_SAMPLES / (double)n;
    vector<double> power(bands, 0);

    for (int b = 0; b < bands; b++)
    {
        const double lo = 250.0 * pow(2.0, b / 3.0);
        const double hi = lo * pow(2.0, 1.0 / 3.0);

        for (size_t k = (size_t)ceil(lo / hzPerBin);
             k < spectrum.size() && k * hzPerBin < hi; k++)
            power[b] += spectrum[k];
    }

    double worst = -1e9;

    for (int b = 1; b + 1 < bands; b++)
    {
        const double around = (power[b - 1] + power[b + 1]) / 2;
        const double excess = 10.0 * log10(power[b] / around);

        if (excess > worst)
            worst = excess;
    }

    return worst;
}

/* How many samples stand clear of `floorAt'. */
static double echoes (const vector<float> &v, double floorAt)
{
    double n = 0;

    for (size_t i = 0; i < v.size(); i++)
        if (fabs(v[i]) > floorAt)
            n++;

    return n;
}

/* The 8 kHz third-octave band against the 250 Hz one, in decibels, over a
   second and a half from a second in: how dark the tail has gone. */
static double tilt3 (const vector<float> &v)
{
    const vector<double> spectrum =
        powerSpectrum(v, TH_DEFAULT_SAMPLES, 65536);
    const double hzPerBin = (double)TH_DEFAULT_SAMPLES / 65536;
    double lo = 0, hi = 0;

    for (size_t k = 0; k < spectrum.size(); k++)
    {
        const double hz = k * hzPerBin;

        if (hz >= 250 && hz < 250 * pow(2.0, 1.0 / 3.0))
            lo += spectrum[k];

        if (hz >= 8000 && hz < 8000 * pow(2.0, 1.0 / 3.0))
            hi += spectrum[k];
    }

    /* Per hertz, since the upper band is thirty-two times as wide. */
    return 10 * log10((hi / 32) / lo);
}

static void checkFdn (const string &pluginPath)
{
    /* ---- the tail falls sixty decibels in `decay' seconds ---- */

    /* With the damping off, so that every frequency is asked to fall at
       the rate the gains set and none is falling faster; the slope is
       read from a fifth of a second in, after the attack has built, to
       where it is thirty-six decibels down. */
    {
        static const float want[] = { 1, 4 };
        bool good = true;
        string detail;

        for (size_t c = 0; c < sizeof(want) / sizeof(want[0]); c++)
        {
            vector<float> got;
            string why;

            if (!render1(pluginPath, fdnGraph(1, want[c], 0, 0, 0, 0.7f),
                         "fdn", "out", 256,
                         (unsigned)(want[c] * TH_DEFAULT_SAMPLES), got, why))
            {
                fail("delay::fdn renders", why);
                return;
            }

            const double t = decayTime(got, 0.2, 0.2 + want[c] * 0.6);

            if (!(fabs(t / want[c] - 1) < 0.1))
            {
                good = false;
                detail = "a decay of " + num(want[c]) + " s fell sixty "
                         "decibels in " + num(t) + " s";
            }
        }

        okOrFail(good, "delay::fdn: the tail falls sixty decibels in "
                       "`decay' seconds", detail);
    }
    /* ---- and a minute is a minute ---- */

    /* An ambient tail of sixty seconds, which a comb bank cannot reach
       without ringing, and modulated, since that is how one would be run.
       Twenty seconds of it is twenty decibels, which is enough slope to
       read. */
    {
        vector<float> got;
        string why;

        if (!render1(pluginPath, fdnGraph(1, 60, 0, 12, 0.5f, 0.7f), "fdn",
                     "out", 256, 20 * TH_DEFAULT_SAMPLES, got, why))
            fail("delay::fdn renders", why);
        else
        {
            const double t = decayTime(got, 0.2, 20);

            okOrFail(allFinite(got) && fabs(t / 60 - 1) < 0.1,
                     "delay::fdn: a decay of sixty seconds is sixty seconds, "
                     "modulated",
                     "fell sixty decibels in " + num(t) + " s");
        }
    }

    /* ---- the first hundred milliseconds are dense ---- */

    /* An echo is a sample well clear of the floor, here a thousandth of
       the response's peak. Eight lines alone would put eight of them in
       the first pass; the diffusers have to turn each into a burst, so
       that most of the first tenth of a second is already sounding. The
       comparison with fx/hall.dsp is fxcheck's, which loads it. */
    {
        vector<float> smeared, bare;
        string why;

        if (!render1(pluginPath, fdnGraph(1, 2, 0, 0, 0, 0.7f), "fdn", "out",
                     256, TH_DEFAULT_SAMPLES / 10, smeared, why) ||
            !render1(pluginPath, fdnGraph(1, 2, 0, 0, 0, 0), "fdn", "out",
                     256, TH_DEFAULT_SAMPLES / 10, bare, why))
            fail("delay::fdn renders", why);
        else
        {
            const double a = echoes(smeared, peak(smeared, 0) / 1000);
            const double b = echoes(bare, peak(bare, 0) / 1000);

            okOrFail(a > 10 * b,
                     "delay::fdn: the diffusers put ten times the echoes "
                     "into the first hundred milliseconds",
                     num(a) + " echoes with them, " + num(b) + " without");
        }
    }

    /* ---- the tail has no resonance in it ---- */

    /* bandExcess over a second and a half of a thirty-second tail, taken
       from a second in so that it is the tail and not the attack. The
       control is a comb at 400 Hz, which is a reverb made of one line:
       its harmonics are wider apart than the low bands, so some bands
       hold a peak and some hold none, and it comes out tens of decibels
       over. */
    {
        vector<float> still, moving, comb;
        string why;

        if (!render1(pluginPath, fdnGraph(1, 30, 0, 0, 0, 0.7f), "fdn",
                     "out", 256, 3 * TH_DEFAULT_SAMPLES, still, why) ||
            !render1(pluginPath, fdnGraph(1, 30, 0, 12, 0.5f, 0.7f), "fdn",
                     "out", 256, 3 * TH_DEFAULT_SAMPLES, moving, why) ||
            !render1(pluginPath, combImpulseGraph(400, 0.999f, 0), "comb",
                     "out", 256, 3 * TH_DEFAULT_SAMPLES, comb, why))
            fail("delay::fdn renders", why);
        else
        {
            const double s0 = bandExcess(still, TH_DEFAULT_SAMPLES, 65536);
            const double s1 = bandExcess(moving, TH_DEFAULT_SAMPLES, 65536);
            const double c = bandExcess(comb, TH_DEFAULT_SAMPLES, 65536);

            okOrFail(c > 6, "delay::fdn: the resonance check sees a comb's",
                     "a 400 Hz comb's worst band was only " + num(c) +
                     " dB over its neighbors");
            okOrFail(s0 < 6 && s1 < 6,
                     "delay::fdn: no band of a thirty-second tail is six "
                     "decibels over its neighbors",
                     num(s0) + " dB still, " + num(s1) + " dB modulated");
        }

        /* And the modulation does not darken it: the top band against the
           bottom, moving against still. This is what linear interpolation
           in the loop failed, by thirty decibels. */
        if (!still.empty() && !moving.empty())
        {
            const double t0 = tilt3(still), t1 = tilt3(moving);

            okOrFail(fabs(t1 - t0) < 3,
                     "delay::fdn: modulation leaves the top of the tail "
                     "where it was",
                     "8 kHz against 250 Hz was " + num(t0) + " dB still and " +
                     num(t1) + " dB modulated");
        }
    }

    /* ---- damping takes the top faster ---- */
    {
        vector<float> open, damped;
        string why;

        if (!render1(pluginPath, fdnGraph(1, 4, 0, 0, 0, 0.7f), "fdn",
                     "out", 256, 3 * TH_DEFAULT_SAMPLES, open, why) ||
            !render1(pluginPath, fdnGraph(1, 4, 3000, 0, 0, 0.7f), "fdn",
                     "out", 256, 3 * TH_DEFAULT_SAMPLES, damped, why))
            fail("delay::fdn renders", why);
        else
        {
            const double t0 = tilt3(open), t1 = tilt3(damped);

            okOrFail(t1 < t0 - 20,
                     "delay::fdn: `damping' takes the top of the tail "
                     "faster than the bottom",
                     "8 kHz against 250 Hz was " + num(t0) + " dB open and " +
                     num(t1) + " dB damped");
        }
    }

    /* ---- the two sides are the same tail, uncorrelated ---- */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "fdn", "out" };
        Watch w1 = { "fdn", "out2" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath, fdnGraph(1, 4, 6000, 12, 0.5f, 0.7f), watch,
                    256, 2 * TH_DEFAULT_SAMPLES, got, why))
            fail("delay::fdn renders", why);
        else
        {
            double ll = 0, rr = 0, lr = 0;

            for (size_t i = TH_DEFAULT_SAMPLES / 5; i < got[0].size(); i++)
            {
                ll += (double)got[0][i] * got[0][i];
                rr += (double)got[1][i] * got[1][i];
                lr += (double)got[0][i] * got[1][i];
            }

            const double corr = lr / sqrt(ll * rr);
            const double level = 10 * log10(ll / rr);

            okOrFail(fabs(corr) < 0.1 && fabs(level) < 1,
                     "delay::fdn: `out' and `out2' are the same tail, "
                     "uncorrelated",
                     "correlation " + num(corr) + ", " + num(level) +
                     " dB apart");
        }
    }

    /* ---- the same network twice ---- */

    /* Nothing in it is random, so two fresh synths render the same
       samples -- still or modulated -- and holding the lines still is
       not the same network as moving them. */
    {
        vector<float> a, b, c, d;
        string why;

        if (!render1(pluginPath, fdnGraph(1, 4, 6000, 0, 0, 0.7f), "fdn",
                     "out", 256, TH_DEFAULT_SAMPLES, a, why) ||
            !render1(pluginPath, fdnGraph(1, 4, 6000, 0, 0, 0.7f), "fdn",
                     "out", 256, TH_DEFAULT_SAMPLES, b, why) ||
            !render1(pluginPath, fdnGraph(1, 4, 6000, 12, 0.5f, 0.7f), "fdn",
                     "out", 256, TH_DEFAULT_SAMPLES, c, why) ||
            !render1(pluginPath, fdnGraph(1, 4, 6000, 12, 0.5f, 0.7f), "fdn",
                     "out", 256, TH_DEFAULT_SAMPLES, d, why))
            fail("delay::fdn renders", why);
        else
        {
            okOrFail(a.size() == b.size() &&
                     memcmp(&a[0], &b[0], a.size() * sizeof(float)) == 0 &&
                     c.size() == d.size() &&
                     memcmp(&c[0], &d[0], c.size() * sizeof(float)) == 0,
                     "delay::fdn: two fresh networks render the same "
                     "samples", "");
            okOrFail(memcmp(&a[0], &c[0], a.size() * sizeof(float)) != 0,
                     "delay::fdn: and `mod' moves them", "");
        }
    }

    /* ---- the shimmer puts the tail up an interval ---- */

    /* A third of a second of a 440 Hz sine into a network, and the
       spectrum of its tail from a second to two and a half. A reverb is
       linear and cannot make a frequency it was not given, so without
       the shimmer there is next to nothing at 880; with it the octave has
       to stand at least twenty decibels higher than that, and at a ratio
       of 1.5 it is 660 that has to. */
    {
        static const struct { float interval; double want; } cases[] = {
            { 2, 880 }, { 1.5f, 660 }
        };
        bool good = true;
        string detail;

        for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
        {
            double near[2];

            for (int on = 0; on < 2; on++)
            {
                vector<NodeSpec> spec =
                    fdnGraph(1, 8, 0, 0, 0, 0.7f, on ? 0.6f : 0,
                             cases[c].interval);
                vector<NodeSpec> tone =
                    shiftGraph(440, 1, 2204, 0);
                vector<float> got;
                string why;

                /* The sine, gated to its first third of a second by an
                   env::ad with no attack, then silence. */
                NodeSpec gate;

                gate.name = "gate";
                gate.spelling = "env/ad";

                Value a = { "a", 0 };
                Value d = { "d", TH_DEFAULT_SAMPLES / 3 };
                Value p = { "p", TH_MAX };
                Wire  am = { "amp", "gate", "out" };

                gate.values.push_back(a);
                gate.values.push_back(d);
                gate.values.push_back(p);

                tone[0].values.erase(tone[0].values.begin() + 1);
                tone[0].wires.push_back(am);

                spec[0] = tone[0];
                spec.insert(spec.begin(), gate);

                if (!render1(pluginPath, spec, "fdn", "out", 256,
                             (unsigned)(2.5 * TH_DEFAULT_SAMPLES), got, why))
                {
                    fail("delay::fdn renders", why);
                    return;
                }

                const vector<double> spectrum =
                    powerSpectrum(got, TH_DEFAULT_SAMPLES, 65536);

                near[on] = shareNear(spectrum, 65536, cases[c].want) *
                           energy(got, TH_DEFAULT_SAMPLES);
            }

            const double rise = 10 * log10(near[1] / (near[0] + 1e-30));

            if (!(rise > 20))
            {
                good = false;
                detail = "at " + num(cases[c].want) + " Hz the shimmer "
                         "added only " + num(rise) + " dB";
            }
        }

        okOrFail(good, "delay::fdn: `shimmer' puts the tail up by "
                       "`interval', where a plain network has nothing",
                 detail);
    }

    /* ---- and the climb stops ---- */

    /* Two seconds of noise into a minute-long network shimmering at the
       ceiling with no damping, which is the worst case: nothing but the
       shimmer's own gain holds the loop down. The tail twenty seconds on
       has to be quieter than it was two seconds on, not louder. It
       measures a third; without the shimmer it is an eighth, and before
       the high-pass it grew by six orders of magnitude, at DC. */
    {
        vector<NodeSpec> spec = fdnGraph(1, 60, 0, 12, 0.5f, 0.7f, 0.9f, 2);
        vector<float> got;
        string why;

        NodeSpec gate;

        gate.name = "gate";
        gate.spelling = "env/ad";

        Value a = { "a", 0 };
        Value d = { "d", 2 * TH_DEFAULT_SAMPLES };
        Value p = { "p", TH_MAX };

        gate.values.push_back(a);
        gate.values.push_back(d);
        gate.values.push_back(p);

        /* Gated by a multiply and not through `amp', which osc::noise
           reads a zero on as its default of full scale. */
        NodeSpec vca;

        vca.name = "vca";
        vca.spelling = "mixer/mul";

        Wire  g0 = { "in0", "src", "out" };
        Wire  g1 = { "in1", "gate", "out" };
        Wire  fed = { "in", "vca", "out" };

        vca.wires.push_back(g0);
        vca.wires.push_back(g1);

        spec[0].spelling = "osc/noise";
        spec[0].values.clear();
        spec[1].wires.clear();
        spec[1].wires.push_back(fed);
        spec.insert(spec.begin(), vca);
        spec.insert(spec.begin(), gate);

        if (!render1(pluginPath, spec, "fdn", "out", 256,
                     22 * TH_DEFAULT_SAMPLES, got, why))
            fail("delay::fdn renders", why);
        else
        {
            const double early = rms(vector<float>(
                got.begin() + 2 * TH_DEFAULT_SAMPLES,
                got.begin() + 4 * TH_DEFAULT_SAMPLES), 0);
            const double late = rms(got, 20 * TH_DEFAULT_SAMPLES);

            okOrFail(allFinite(got) && late < early,
                     "delay::fdn: a shimmer at the ceiling dies away "
                     "rather than climbing for ever",
                     "RMS " + num(early) + " two seconds on and " +
                     num(late) + " twenty seconds on");
        }
    }

    /* ---- finite at every corner ---- */

    /* A full-scale square wave rather than an impulse, so that the lines
       are as full as they get, at every combination of the ends of the
       args that set lengths and gains -- and a minute of decay at the
       smallest size, which is the most passes a second the node makes. */
    {
        static const float sizes[] = { 0, 0.1f, 4, 50 };
        static const float decays[] = { 0, 0.01f, 60, 1e6f };
        static const float damps[] = { 0, 20, 30000 };
        static const float mods[] = { 0, 64, 1000 };
        bool finite = true;
        string detail;

        for (float sz : sizes)
            for (float dc : decays)
                for (float dm : damps)
                    for (float md : mods)
                    {
                        vector<NodeSpec> spec =
                            fdnGraph(sz, dc, dm, md, 20, 0.9f, 1,
                                     md == 1000 ? 100 : 0.25f);
                        vector<float> got;
                        string why;

                        spec[0].spelling = "osc/simple";
                        spec[0].values.clear();

                        Value f = { "freq", 110 };
                        Value a = { "amp", TH_MAX };
                        Value w = { "waveform", 2 };

                        spec[0].values.push_back(f);
                        spec[0].values.push_back(a);
                        spec[0].values.push_back(w);

                        if (!render1(pluginPath, spec, "fdn", "out", 256,
                                     TH_DEFAULT_SAMPLES / 2, got, why))
                        {
                            fail("delay::fdn renders", why);
                            return;
                        }

                        if (finite && !allFinite(got))
                        {
                            finite = false;
                            detail = "size " + num(sz) + ", decay " +
                                     num(dc) + ", damping " + num(dm) +
                                     ", mod " + num(md);
                        }
                    }

        okOrFail(finite, "delay::fdn: finite at every corner, shimmering at "
                         "the ceiling", detail);
    }

    windowsAgree(pluginPath, fdnGraph(1, 4, 6000, 12, 0.5f, 0.7f), "fdn",
                 "out", "delay::fdn: the same tail at one sample a window and "
                 "at five hundred");
}

/* ---- osc::fmop ---------------------------------------------------------- */

/* What the node claims, and why each one is here rather than left to a
   reading of the file:
 *
 *   - with `index' at zero it is a sine at `freq' times `ratio', which is
 *     the thing everything else is measured against;
 *   - a constant on `mod' moves the wave and not its pitch, which is the
 *     whole difference between this node and `osc::simple's `fm' and the
 *     reason a DX patch can be written on it at all;
 *   - two operators at 1:1 with an index of one put their partials where
 *     Bessel says, which is the claim that `index' is radians of phase
 *     and not a number of samples;
 *   - and the same index at two pitches is the same timbre, which
 *     follows from that and is what a patch is;
 *   - `feedback' at 1 leans the sine toward a sawtooth;
 *   - `reset' is a hard sync: the output repeats at the resetting rate
 *     and not at its own;
 *   - and a window boundary is not an event.
 */

/* One operator, free-running, with `mod' held at a constant. */
static vector<NodeSpec> fmopGraph (float hz, float ratio, float index,
                                   float mod, float feedback)
{
    vector<NodeSpec> spec;
    NodeSpec op;

    op.name = "op";
    op.spelling = "osc/fmop";

    Value f = { "freq", hz };
    Value r = { "ratio", ratio };
    Value x = { "index", index };
    Value m = { "mod", mod };
    Value b = { "feedback", feedback };

    op.values.push_back(f);
    op.values.push_back(r);
    op.values.push_back(x);
    op.values.push_back(m);
    op.values.push_back(b);

    spec.push_back(op);

    return spec;
}

/* Two of them, the modulator into the carrier: the whole of a two-op DX
   patch, and the smallest graph that is not a sine. */
static vector<NodeSpec> fmopPairGraph (float hz, float modRatio, float index)
{
    vector<NodeSpec> spec;
    NodeSpec m, c;

    m.name = "m";
    m.spelling = "osc/fmop";

    Value mf = { "freq", hz };
    Value mr = { "ratio", modRatio };

    m.values.push_back(mf);
    m.values.push_back(mr);

    c.name = "op";
    c.spelling = "osc/fmop";

    Value cf = { "freq", hz };
    Value cr = { "ratio", 1 };
    Value cx = { "index", index };
    Wire  cm = { "mod", "m", "out" };

    c.values.push_back(cf);
    c.values.push_back(cr);
    c.values.push_back(cx);
    c.wires.push_back(cm);

    spec.push_back(m);
    spec.push_back(c);

    return spec;
}

/* An operator whose `reset' is another oscillator's `sync': hard sync,
   where the master's rate is the one the ear hears and the slave's is
   the formant sitting on top of it. */
static vector<NodeSpec> fmopSyncGraph (float master, float hz)
{
    vector<NodeSpec> spec = fmopGraph(hz, 1, 0, 0, 0);
    NodeSpec src;

    src.name = "src";
    src.spelling = "osc/simple";

    Value f = { "freq", master };
    Value a = { "amp", TH_MAX };
    Value w = { "waveform", 0 };

    src.values.push_back(f);
    src.values.push_back(a);
    src.values.push_back(w);

    Wire reset = { "reset", "src", "sync" };

    spec[0].wires.push_back(reset);
    spec.insert(spec.begin(), src);

    return spec;
}

static void checkFmop (const string &pluginPath)
{
    /* 441 Hz over a window of exactly one second: every partial measured
       below is a whole number of cycles in the window, so each lands on a
       bin center and nothing leaks into its neighbors. A quarter of a
       second discarded in front, which is longer than anything here takes
       to settle. */
    const double f0 = 441;
    const unsigned window = TH_DEFAULT_SAMPLES;
    const size_t from = TH_DEFAULT_SAMPLES / 4;
    const unsigned len = window + (unsigned)from;

    /* ---- index 0 is a sine at freq * ratio ---- */

    {
        static const float ratios[] = { 0.5f, 1, 2, 3.5f };
        bool good = true;
        string detail;

        for (size_t c = 0; c < sizeof(ratios) / sizeof(ratios[0]) && good; c++)
        {
            vector<float> out;
            string why;

            if (!render1(pluginPath, fmopGraph((float)f0, ratios[c], 0, 0, 0),
                         "op", "out", 256, len, out, why))
            {
                fail("osc::fmop renders", why);
                return;
            }

            const double at = bin(out, from, window, f0 * ratios[c]);
            const double next = bin(out, from, window, 2 * f0 * ratios[c]);

            if (!(fabs(at - TH_MAX) < 0.01 && next < 0.01))
            {
                good = false;
                detail = "at ratio " + num(ratios[c]) + ": " + num(at) +
                         " at the fundamental, " + num(next) + " at twice it";
            }
        }

        okOrFail(good, "osc::fmop: `index = 0' is a full-scale sine at "
                       "`freq' times `ratio'", detail);
    }

    /* ---- a constant on `mod' does not detune it ---- */

    /* The node's reason for existing. `osc::simple's `fm' adds to the
       phase increment, so a modulator sitting at any DC at all is a
       permanent change of frequency; this adds to the phase, where a
       constant is a head start and nothing more. Measured at an index of
       three, which on the other reading would be a wild mistuning. */
    {
        vector<float> out;
        string why;

        if (!render1(pluginPath, fmopGraph((float)f0, 1, 3, TH_MAX, 0),
                     "op", "out", 256, len, out, why))
            fail("osc::fmop renders", why);
        else
        {
            const double at = bin(out, from, window, f0);
            const double next = bin(out, from, window, 2 * f0);

            okOrFail(fabs(at - TH_MAX) < 0.01 && next < 0.01,
                     "osc::fmop: a `mod' that does not move is a phase "
                     "offset, not a pitch",
                     num(at) + " at the fundamental, " + num(next) +
                     " at twice it");
        }
    }

    /* ---- a 1:1 pair at index 1 is where Bessel says ---- */

    /* sin(x + I sin x) is sum over k of J_k(I) sin((1+k)x), and the terms
       below the fundamental fold back on top of the ones above it, so the
       nth harmonic comes out at J_{n-1}(I) + (-1)^n J_{n+1}(I). At I = 1
       that is the four numbers below, and they are the statement that
       `index' is radians: a node that took a number of samples instead
       would put its sidebands somewhere else at every pitch but one. */
    {
        /* J_0(1) through J_5(1). */
        static const double J[] = { 0.7651977, 0.4400506, 0.1149035,
                                    0.0195634, 0.0024766, 0.0002498 };
        static const double want[] = { J[0] - J[2], J[1] + J[3],
                                       J[2] - J[4], J[3] + J[5] };

        vector<float> out;
        string why;

        if (!render1(pluginPath, fmopPairGraph((float)f0, 1, 1),
                     "op", "out", 256, len, out, why))
            fail("osc::fmop renders", why);
        else
        {
            bool good = true;
            string detail;

            for (int n = 1; n <= 4 && good; n++)
            {
                const double got = bin(out, from, window, f0 * n);

                if (fabs(got - want[n - 1]) > 0.005)
                {
                    good = false;
                    detail = "partial " + num(n) + " was " + num(got) +
                             ", Bessel says " + num(want[n - 1]);
                }
            }

            okOrFail(good, "osc::fmop: a 1:1 pair at `index = 1' has the "
                           "partials Bessel gives it", detail);
        }
    }

    /* ---- and the same index is the same timbre two octaves down ---- */

    /* What `index' being a ratio of the cycle buys: a patch is a patch
       and not a note. Two octaves is far enough that a deviation fixed
       in samples would be four times the index here and audibly a
       different instrument. 110.25 Hz is f0 / 4, so its partials still
       land on bin centers. */
    {
        vector<float> high, low;
        string why;

        if (!render1(pluginPath, fmopPairGraph((float)f0, 1, 1),
                     "op", "out", 256, len, high, why) ||
            !render1(pluginPath, fmopPairGraph((float)f0 / 4, 1, 1),
                     "op", "out", 256, len, low, why))
            fail("osc::fmop renders", why);
        else
        {
            bool good = true;
            string detail;

            for (int n = 2; n <= 4 && good; n++)
            {
                const double a = bin(high, from, window, f0 * n) /
                                 bin(high, from, window, f0);
                const double b = bin(low, from, window, f0 / 4 * n) /
                                 bin(low, from, window, f0 / 4);

                if (fabs(a - b) > 0.01)
                {
                    good = false;
                    detail = "partial " + num(n) + " is " + num(a) +
                             " of the fundamental at 441 Hz and " + num(b) +
                             " two octaves down";
                }
            }

            okOrFail(good, "osc::fmop: the same `index' is the same timbre "
                           "at every pitch", detail);
        }
    }

    /* ---- feedback leans the sine toward a saw ---- */

    /* y = sin(x + b*y) has harmonics 2*J_n(n*b)/(n*b), which at b = 1 is
       0.88, 0.353, 0.206, 0.141 -- a fundamental with a tail falling off
       a little faster than a sawtooth's 1, 1/2, 1/3, 1/4. The node runs
       that recurrence a sample late and through a two-sample average,
       which costs the tail a little of its height -- 0.861, 0.327, 0.177,
       0.111 as measured here -- so what is asserted is the shape rather
       than the four numbers: a fundamental, three partials under it in
       order, and the second one between a quarter and a half of the
       first. At `feedback = 0' there is
       nothing above the fundamental at all, which is the other half of
       the claim. */
    {
        vector<float> plain, fed;
        string why;

        if (!render1(pluginPath, fmopGraph((float)f0, 1, 0, 0, 0),
                     "op", "out", 256, len, plain, why) ||
            !render1(pluginPath, fmopGraph((float)f0, 1, 0, 0, 1),
                     "op", "out", 256, len, fed, why))
            fail("osc::fmop renders", why);
        else
        {
            const double h1 = bin(fed, from, window, f0);
            const double h2 = bin(fed, from, window, 2 * f0);
            const double h3 = bin(fed, from, window, 3 * f0);
            const double h4 = bin(fed, from, window, 4 * f0);

            okOrFail(bin(plain, from, window, 2 * f0) < 0.01 &&
                     h1 > h2 && h2 > h3 && h3 > h4 &&
                     h2 / h1 > 0.25 && h2 / h1 < 0.55 &&
                     h3 / h1 > 0.10 && h3 / h1 < 0.35,
                     "osc::fmop: `feedback = 1' leans the sine toward a "
                     "sawtooth",
                     "partials " + num(h1) + ", " + num(h2) + ", " +
                     num(h3) + ", " + num(h4));
        }
    }

    /* ---- `reset' is a hard sync ---- */

    /* Driven from another oscillator's `sync', the operator starts its
       cycle again on the master's period whatever its own frequency is,
       so what comes out repeats at the master's rate and not at its own.
       630 against 100 shares no factor worth the name, so a slave that
       ignored the reset would not repeat at 441 samples by accident. */
    {
        vector<float> out;
        string why;
        const unsigned period = TH_DEFAULT_SAMPLES / 100;

        if (!render1(pluginPath, fmopSyncGraph(100, 630), "op", "out", 256,
                     len, out, why))
            fail("osc::fmop renders", why);
        else
        {
            bool same = true;
            string detail;

            for (size_t i = from; i + period < out.size() && same; i++)
                if (fabs(out[i + period] - out[i]) > TH_MAX * 1e-6)
                {
                    same = false;
                    detail = "sample " + num((double)i) + ": " +
                             num(out[i]) + " against " + num(out[i + period]) +
                             " a master cycle later";
                }

            okOrFail(same, "osc::fmop: a `reset' from another oscillator's "
                           "`sync' makes the output repeat at the master's "
                           "rate", detail);
        }
    }

    /* ---- the declared range is the slider's and not a law ---- */

    /* `index' carries a range so that a knob knows how far to travel,
       and the tree's rule is that such a range is advice: a graph may
       write past it and gets what it asked for. Clamping at the top
       instead made every index above twenty the same sound, which is a
       patch quietly turned into a different patch -- and bought nothing,
       since `mod' is unbounded and the deviation is the product of the
       two.

       Measured as how far up the spectrum the sidebands get, rather
       than as "not equal": a 1:1 pair's reach past the carrier goes
       with its index, so a ceiling on the index is a ceiling on the
       reach, and a clamp shows up as the two spectra stopping in the
       same place. Which is exactly what it did: 26 partials either
       way. */
    {
        vector<float> at20, at60;
        string why;

        if (!render1(pluginPath, fmopPairGraph((float)f0, 1, 20),
                     "op", "out", 256, len, at20, why) ||
            !render1(pluginPath, fmopPairGraph((float)f0, 1, 60),
                     "op", "out", 256, len, at60, why))
            fail("osc::fmop renders", why);
        else
        {
            int reach20 = 0, reach60 = 0;

            for (int n = 1; n * f0 < 20000; n++)
            {
                if (bin(at20, from, window, f0 * n) > 0.01)
                    reach20 = n;

                if (bin(at60, from, window, f0 * n) > 0.01)
                    reach60 = n;
            }

            okOrFail(reach60 > reach20 + 10,
                     "osc::fmop: an `index' past the declared range is not "
                     "clamped to it",
                     "index 20 reaches partial " + num(reach20) +
                     " and index 60 reaches " + num(reach60));
        }
    }

    /* ---- a negative index is none, and a NaN is none ---- */

    /* The floor that is still enforced, and the only part of it that is:
       both have to land somewhere, and `no modulation' is the reading
       that leaves a sine rather than a surprise. */
    {
        static const float bad[] = { -4, std::numeric_limits<float>::quiet_NaN() };
        bool good = true;
        string detail;

        for (size_t c = 0; c < sizeof(bad) / sizeof(bad[0]) && good; c++)
        {
            vector<float> out;
            string why;

            if (!render1(pluginPath, fmopPairGraph((float)f0, 1, bad[c]),
                         "op", "out", 256, len, out, why))
            {
                fail("osc::fmop renders", why);
                return;
            }

            const double at = bin(out, from, window, f0);
            const double next = bin(out, from, window, 2 * f0);

            if (!(fabs(at - TH_MAX) < 0.01 && next < 0.01))
            {
                good = false;
                detail = "index " + num(bad[c]) + ": " + num(at) +
                         " at the fundamental, " + num(next) +
                         " at twice it";
            }
        }

        okOrFail(good, "osc::fmop: an `index' below zero, and one that is "
                       "not a number, are both no modulation", detail);
    }

    windowsAgree(pluginPath, fmopPairGraph((float)f0, 3.5f, 4), "op", "out",
                 "osc::fmop: the same pair at one sample a window and at "
                 "five hundred");

    /* And again with the feedback loop running, which is the only state
       this node carries besides the phase: `y1' and `y2' cross a window
       boundary the same way, and a pair that agreed without them would
       not have said so. */
    windowsAgree(pluginPath, fmopGraph((float)f0, 1, 0, 0, 0.9f), "op",
                 "out", "osc::fmop: the same operator, fed back, at one "
                 "sample a window and at five hundred");
}

/* ---- osc::simple -------------------------------------------------------- */

/* The phase counter, which is the state, and the one property of it that is
 * not visible in a render of the corpus: it has to stay inside the cycle
 * when the *cycle* is what moved.
 *
 * `position' advances by a sample at a time, so one subtraction is all a
 * wrap normally needs, and that is what the plugin did -- once, per sample.
 * The other way a phase leaves its range is `wavelength' shrinking under it,
 * and there are two of those. A note retuned upwards shortens the wavelength
 * by the interval, so a mono channel with no lag in its graph hands the
 * oscillator a phase several cycles long; and `fmamt' is a number of samples
 * the phase jumps per sample, so a large one carries it past a whole cycle
 * in one step. Either way `ratio' below arrived at ten or fifteen rather
 * than at one, and every waveform but the sine ran off its scale until the
 * subtractions caught up a cycle at a time -- roughly twenty-nine times full
 * scale for four samples on a bare saw retuned from C1 to C5, which the
 * output clamp turned into a click.
 *
 * Both are measured on the sawtooth. The sine is bounded by sin() whatever
 * the phase is, which is exactly why this could not be found by listening to
 * the node that is usually wired.
 */

/* A saw whose `freq' steps between two pitches, an octave and a half apart,
   forty times a second: a square through env::map, which is the smallest
   step generator these graphs can hold. */
static vector<NodeSpec> simpleStepGraph (float low, float high)
{
    vector<NodeSpec> spec;
    NodeSpec sq, map, osc;

    sq.name = "sq";
    sq.spelling = "osc/simple";

    Value sqf = { "freq", 40 };
    Value sqw = { "waveform", 2 };
    Value sqa = { "amp", 1 };

    sq.values.push_back(sqf);
    sq.values.push_back(sqw);
    sq.values.push_back(sqa);

    map.name = "map";
    map.spelling = "env/map";

    Value mi = { "inmin", -1 };
    Value ma = { "inmax", 1 };
    Value mo = { "outmin", low };
    Value mx = { "outmax", high };
    Wire  mw = { "in", "sq", "out" };

    map.values.push_back(mi);
    map.values.push_back(ma);
    map.values.push_back(mo);
    map.values.push_back(mx);
    map.wires.push_back(mw);

    osc.name = "osc";
    osc.spelling = "osc/simple";

    Value ow = { "waveform", 1 };
    Value oa = { "amp", 1 };
    Wire  of = { "freq", "map", "out" };

    osc.values.push_back(ow);
    osc.values.push_back(oa);
    osc.wires.push_back(of);

    spec.push_back(sq);
    spec.push_back(map);
    spec.push_back(osc);

    return spec;
}

/* The same saw, at one pitch, with `fmamt' samples of phase per sample
   coming from a sine -- the other way to carry the phase past a cycle. */
static vector<NodeSpec> simpleFmGraph (float hz, float fmamt)
{
    vector<NodeSpec> spec;
    NodeSpec mod, osc;

    mod.name = "mod";
    mod.spelling = "osc/simple";

    Value mf = { "freq", 3 };
    Value mw = { "waveform", 0 };
    Value mamp = { "amp", 1 };

    mod.values.push_back(mf);
    mod.values.push_back(mw);
    mod.values.push_back(mamp);

    osc.name = "osc";
    osc.spelling = "osc/simple";

    Value of = { "freq", hz };
    Value ow = { "waveform", 1 };
    Value oa = { "amp", 1 };
    Value ox = { "fmamt", fmamt };
    Wire  om = { "fm", "mod", "out" };

    osc.values.push_back(of);
    osc.values.push_back(ow);
    osc.values.push_back(oa);
    osc.values.push_back(ox);
    osc.wires.push_back(om);

    spec.push_back(mod);
    spec.push_back(osc);

    return spec;
}

static void checkSimple (const string &pluginPath)
{
    /* C1 and C5, which is the jump the bug report was made on. */
    const vector<NodeSpec> stepped = simpleStepGraph(32.7032f, 523.2511f);

    vector<float> got;
    string why;

    if (!render1(pluginPath, stepped, "osc", "out", 512, 44100, got, why))
    {
        fail("osc::simple: a saw whose pitch steps renders", why);
    }
    else
    {
        /* `amp' is 1, the arg declares its range as -1..1, and a sawtooth
           reaches both ends of it every cycle. Anything past that is phase
           that was not brought back inside the cycle. */
        okOrFail(allFinite(got) && peak(got, 0) <= 1.0001,
                 "osc::simple: a pitch that steps up an octave and a half "
                 "leaves the phase inside the cycle",
                 "peak " + num(peak(got, 0)));
    }

    /* Fifty cycles of phase in one sample at the pitch below, which is more
       than any number of single subtractions inside one sample can undo. */
    const vector<NodeSpec> modulated = simpleFmGraph(440, 5000);

    if (!render1(pluginPath, modulated, "osc", "out", 512, 44100, got, why))
    {
        fail("osc::simple: a saw under deep FM renders", why);
    }
    else
    {
        okOrFail(allFinite(got) && peak(got, 0) <= 1.0001,
                 "osc::simple: an `fm' input that carries the phase past a "
                 "whole cycle leaves it inside the cycle",
                 "peak " + num(peak(got, 0)));
    }

    windowsAgree(pluginPath, stepped, "osc", "out",
                 "osc::simple: the same stepping saw at one sample a window "
                 "and at five hundred");
}

/* ---- osc::blep ---------------------------------------------------------- */

static vector<NodeSpec> blepGraph (float freq, float wave, float pw,
                                   float phase)
{
    NodeSpec n;

    n.name = "osc";
    n.spelling = "osc/blep";
    n.values.push_back(Value{ "freq", freq });
    n.values.push_back(Value{ "waveform", wave });
    n.values.push_back(Value{ "pw", pw });
    n.values.push_back(Value{ "phase", phase });

    return vector<NodeSpec>(1, n);
}

static vector<NodeSpec> blepSyncGraph ()
{
    vector<NodeSpec> spec = blepGraph(1000, 0, 0.5f, 0);
    vector<NodeSpec> slave = blepGraph(2700, 1, 0.3f, 0);

    spec[0].name = "master";
    slave[0].wires.push_back(Wire{ "reset", "master", "edge" });
    spec.push_back(slave[0]);

    return spec;
}

static double meanOf (const vector<float> &v, size_t from)
{
    double sum = 0;

    for (size_t i = from; i < v.size(); i++)
        sum += v[i];

    return sum / (double)(v.size() - from);
}

/* ---- analysis::yin and misc::snap --------------------------------------
 *
 * YIN finds a saw's fundamental, where counting zero crossings would find
 * its harmonics, and says it is sure; noise it calls no pitch. Snap puts
 * a pitch on the nearest note of a key, a tie going down, and leaves no
 * pitch alone.
 */
static vector<NodeSpec> yinGraph (const char *src, float freq)
{
    vector<NodeSpec> spec;
    NodeSpec s, y;

    s.name = "src";
    s.spelling = src;
    s.values.push_back(Value{ "freq", freq });
    s.values.push_back(Value{ "waveform", 1 });
    spec.push_back(s);

    y.name = "y";
    y.spelling = "analysis/yin";
    y.wires.push_back(Wire{ "in", "src", "out" });
    spec.push_back(y);

    return spec;
}

static void checkYin (const string &pluginPath)
{
    const struct { const char *src; float freq; bool pitched; } cases[] = {
        { "osc/simple", 110, true },
        { "osc/simple", 220, true },
        { "osc/simple", 587.33f, true },
        { "osc/noise", 0, false },
    };

    for (const auto &c : cases)
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        watch.push_back(Watch{ "y", "out" });
        watch.push_back(Watch{ "y", "clarity" });

        if (!render(pluginPath, yinGraph(c.src, c.freq), watch, 256, 22050,
                    got, why))
        {
            fail("analysis::yin renders", why);
            continue;
        }

        const float f = got[0].back(), clarity = got[1].back();
        const string what = c.pitched
            ? "analysis::yin: a " + num(c.freq) + " Hz saw reads " +
              num(c.freq) + " Hz, clearly"
            : string("analysis::yin: noise reads no pitch");

        okOrFail(c.pitched ? fabsf(f / c.freq - 1) < 0.003f && clarity > 0.8f
                           : f == 0 && clarity < 0.6f,
                 what, num(f) + " Hz, clarity " + num(clarity));
    }

    windowsAgree(pluginPath, yinGraph("osc/simple", 196), "y", "out",
                 "analysis::yin: the same at one sample a window and at "
                 "five hundred");

    /* in, key, scale -> out. */
    const struct { float in; int key, scale; float out; } snaps[] = {
        { 450, 0, 1, 440 },              /* near A, in C major          */
        { 466.16f, 0, 1, 440 },          /* A#: A and B tie, down wins  */
        { 277.18f, 0, 7, 261.63f },      /* C#, C minor pentatonic: C   */
        { 300, 2, 6, 293.66f },          /* D major pentatonic: D       */
        { 0, 0, 1, 0 },                  /* no pitch                    */
    };

    for (const auto &s : snaps)
    {
        NodeSpec n;
        vector<float> out, ratio;
        string why;

        n.name = "s";
        n.spelling = "misc/snap";
        n.values.push_back(Value{ "in", s.in });
        n.values.push_back(Value{ "key", (float)s.key });
        n.values.push_back(Value{ "scale", (float)s.scale });

        const bool ok =
            render1(pluginPath, vector<NodeSpec>(1, n), "s", "out", 64, 64,
                    out, why) &&
            render1(pluginPath, vector<NodeSpec>(1, n), "s", "ratio", 64, 64,
                    ratio, why);
        const float want = s.out, wantRatio = s.in > 0 ? s.out / s.in : 1;

        okOrFail(ok && fabsf(out[0] - want) < 0.02f &&
                 fabsf(ratio[0] - wantRatio) < 1e-4f,
                 "misc::snap: " + num(s.in) + " Hz goes to " + num(s.out),
                 ok ? num(out[0]) + " Hz, ratio " + num(ratio[0]) : why);
    }
}

/* ---- osc::speak --------------------------------------------------------
 *
 * A held note that says nothing sings AA: the glide, the resonators, the
 * glottal phase and the noise are all state, and every one of them has to
 * come out the same whatever the window. What a note says is voicecheck's,
 * which plays real notes.
 */
static void checkSpeak (const string &pluginPath)
{
    NodeSpec n;

    n.name = "sp";
    n.spelling = "osc/speak";
    n.values.push_back(Value{ "freq", 110 });
    n.values.push_back(Value{ "trigger", 1 });
    n.values.push_back(Value{ "rate", 1 });
    n.values.push_back(Value{ "shift", 1 });
    n.values.push_back(Value{ "buzz", 0.3f });
    n.values.push_back(Value{ "breath", 0.2f });

    windowsAgree(pluginPath, vector<NodeSpec>(1, n), "sp", "out",
                 "osc::speak: the same voice at one sample a window and at "
                 "five hundred");

    /* A talk box: with `talk' at 1 the mouth shapes `source', a 250 Hz
       saw, and what comes out repeats at its period and not at the
       voice's own 110 Hz; at 0 it is the other way round. */
    NodeSpec src;

    src.name = "src";
    src.spelling = "osc/simple";
    src.values.push_back(Value{ "freq", 250 });
    src.values.push_back(Value{ "waveform", 1 });

    n.wires.push_back(Wire{ "source", "src", "out" });

    const double lagSource = TH_DEFAULT_SAMPLES / 250.0;
    const double lagVoice = TH_DEFAULT_SAMPLES / 110.0;
    auto corr = [](const vector<float> &v, size_t lag) {
        double xy = 0, xx = 0, yy = 0;

        for (size_t i = 8000; i + lag < v.size(); i++)
        {
            xy += (double)v[i] * v[i + lag];
            xx += (double)v[i] * v[i];
            yy += (double)v[i + lag] * v[i + lag];
        }

        return xx > 0 && yy > 0 ? xy / sqrt(xx * yy) : 0;
    };

    for (float talk : { 0.0f, 1.0f })
    {
        vector<NodeSpec> spec;
        vector<float> got;
        string why;
        NodeSpec t = n;

        t.values.push_back(Value{ "talk", talk });
        spec.push_back(src);
        spec.push_back(t);

        if (!render1(pluginPath, spec, "sp", "out", 256, 20000, got, why))
        {
            fail("osc::speak renders with a source", why);
            continue;
        }

        const double s = corr(got, (size_t)lrint(lagSource));
        const double v = corr(got, (size_t)lrint(lagVoice));

        okOrFail(talk > 0 ? s > 0.5 && s > v + 0.2 : v > 0.5 && v > s + 0.2,
                 talk > 0 ? "osc::speak: at `talk' 1 the mouth says the "
                            "source, at its pitch"
                          : "osc::speak: at `talk' 0 the source is not "
                            "heard",
                 "repeats at the source's period " + num(s) +
                 ", the voice's " + num(v));
    }
}

/* ---- osc::speak as a singer ---------------------------------------------
 *
 * A pitch of a 128-sample period, exact in float, so that with `jitter'
 * and `shimmer' at 0 every glottal cycle is the same length and the same
 * height and either one at all is visible in the peaks. `track' is read
 * through a talk box, a 100 Hz saw for the mouth to shape while `freq'
 * is a C5 above IY's F1: the loudest of its harmonics under 1 kHz is F1.
 * `tilt' and `ring' are harmonic levels of a 100 Hz voice.
 */
static void checkSinger (const string &pluginPath)
{
    const float period = 128;
    const double hz = TH_DEFAULT_SAMPLES / period;
    auto voice = [](float freq) {
        NodeSpec n;

        n.name = "sp";
        n.spelling = "osc/speak";
        n.values.push_back(Value{ "freq", freq });
        n.values.push_back(Value{ "trigger", 1 });
        return n;
    };
    auto render = [&](const NodeSpec &n, vector<float> &got,
                      const vector<NodeSpec> &with = vector<NodeSpec>()) {
        vector<NodeSpec> spec = with;
        string why;

        spec.push_back(n);
        if (render1(pluginPath, spec, "sp", "out", 256, 30000, got, why))
            return true;
        fail("osc::speak renders as a singer", why);
        return false;
    };
    /* Each cycle's peak from 8000 samples on: where and how high. */
    auto peaks = [&](const vector<float> &v, vector<double> &at,
                     vector<double> &height) {
        size_t from = 8000;

        for (size_t i = from; i < from + (size_t)period; i++)
            if (v[i] > v[from])
                from = i;
        for (size_t p = from; p + 2 * (size_t)period < v.size();)
        {
            at.push_back((double)p);
            height.push_back(v[p]);

            size_t next = p + (size_t)period / 2;

            for (size_t i = next; i < p + 3 * (size_t)period / 2; i++)
                if (v[i] > v[next])
                    next = i;
            p = next;
        }
    };
    auto harmonic = [](const vector<float> &v, double f) {
        double re = 0, im = 0;
        const size_t from = 8000;

        for (size_t i = from; i < v.size(); i++)
        {
            const double w = 2 * M_PI * f * (double)(i - from) /
                             TH_DEFAULT_SAMPLES;

            re += v[i] * cos(w);
            im -= v[i] * sin(w);
        }
        return sqrt(re * re + im * im);
    };

    for (float jitter : { 0.0f, 1.0f })
    {
        NodeSpec n = voice((float)hz);
        vector<float> got;
        vector<double> at, height;

        n.values.push_back(Value{ "jitter", jitter });
        if (!render(n, got))
            continue;
        peaks(got, at, height);

        double off = 0, step = 0;

        for (size_t k = 1; k < at.size(); k++)
            off = fmax(off, fabs(at[k] - at[k - 1] - period));
        for (size_t k = 2; k < at.size(); k++)
            step += fabs(at[k] - 2 * at[k - 1] + at[k - 2]);
        step /= at.size() > 2 ? at.size() - 2 : 1;

        okOrFail(jitter > 0 ? step > 0.4 && step < 1.3 : off == 0,
                 jitter > 0 ? "osc::speak: `jitter' 1 moves each cycle's "
                              "length by about two thirds of 1%"
                            : "osc::speak: at `jitter' 0 every cycle is "
                              "the same length",
                 "cycle-to-cycle " + num(step) + " samples of " +
                 num(period) + ", furthest " + num(off));
    }

    for (float shimmer : { 0.0f, 0.6f })
    {
        NodeSpec n = voice((float)hz);
        vector<float> got;
        vector<double> at, height;

        n.values.push_back(Value{ "shimmer", shimmer });
        if (!render(n, got))
            continue;
        peaks(got, at, height);

        double db = 0;

        for (size_t k = 1; k < height.size(); k++)
            db += fabs(20 * log10(height[k] / height[k - 1]));
        db /= height.size() > 1 ? height.size() - 1 : 1;

        okOrFail(shimmer > 0 ? db > 0.2 && db < 0.6 : db < 1e-3,
                 shimmer > 0 ? "osc::speak: `shimmer' 0.6 moves each "
                               "cycle's height by about 0.4 dB"
                             : "osc::speak: at `shimmer' 0 every cycle is "
                               "the same height",
                 "cycle-to-cycle " + num(db) + " dB");
    }

    NodeSpec saw;

    saw.name = "src";
    saw.spelling = "osc/simple";
    saw.values.push_back(Value{ "freq", 100 });
    saw.values.push_back(Value{ "waveform", 1 });

    for (float track : { 0.0f, 1.0f })
    {
        NodeSpec n = voice(523.25f);
        vector<float> got;

        n.values.push_back(Value{ "say", 11 });
        n.values.push_back(Value{ "talk", 1 });
        n.values.push_back(Value{ "track", track });
        n.wires.push_back(Wire{ "source", "src", "out" });
        if (!render(n, got, vector<NodeSpec>(1, saw)))
            continue;

        double f1 = 0, top = 0;

        for (int k = 2; k < 10; k++)
        {
            const double a = harmonic(got, 100 * k);

            if (a > top)
            {
                top = a;
                f1 = 100 * k;
            }
        }

        const double want = track > 0 ? 523.25 * 1.1 : 310;

        okOrFail(fabs(f1 - want) <= 50,
                 track > 0 ? "osc::speak: at `track' 1 IY's F1 rises over "
                             "a C5"
                           : "osc::speak: at `track' 0 IY's F1 stays under "
                             "a C5",
                 "loudest under 1 kHz at " + num(f1) + " Hz, want about " +
                 num(want));
    }

    /* Well above the shelf `tilt' 12 is 6 dB down at `effort' 0 and 6 up
       at 1, and a one-pole shelf at 1 kHz is most of the way at 2.8;
       `ring' 9 is 9 dB at its center, 2.8 kHz at `shift' 1 and 3.2 at
       1.23, and nothing at the fundamental. */
    auto levels = [&](const char *arg, float value, const char *arg2,
                      float value2, double at, double &low, double &high) {
        NodeSpec n = voice(100);
        vector<float> got;

        n.values.push_back(Value{ arg, value });
        n.values.push_back(Value{ arg2, value2 });
        if (!render(n, got))
            return false;
        low = harmonic(got, 100);
        high = harmonic(got, at);
        return true;
    };
    double softLow, softHigh, loudLow, loudHigh;

    if (levels("tilt", 12, "effort", 0, 2800, softLow, softHigh) &&
        levels("tilt", 12, "effort", 1, 2800, loudLow, loudHigh))
    {
        const double db = 20 * log10(loudHigh / softHigh) -
                          20 * log10(loudLow / softLow);

        okOrFail(db > 9 && db < 12,
                 "osc::speak: at `tilt' 12 a loud voice's 2.8 kHz is within "
                 "3 dB of 12 over a soft one's, against its fundamental",
                 num(db) + " dB");
    }

    for (float shift : { 1.0f, 1.23f })
    {
        const double at = shift > 1 ? 3200 : 2800;
        double plainLow, plainHigh, ringLow, ringHigh;

        if (!levels("ring", 0, "shift", shift, at, plainLow, plainHigh) ||
            !levels("ring", 9, "shift", shift, at, ringLow, ringHigh))
            continue;

        const double high = 20 * log10(ringHigh / plainHigh);
        const double low = 20 * log10(ringLow / plainLow);

        okOrFail(high > 8 && high < 10 && fabs(low) < 0.5,
                 "osc::speak: `ring' 9 at `shift' " + num(shift) + " lifts " +
                 num(at) + " Hz by 9 dB and leaves the fundamental",
                 num(at) + " Hz " + num(high) + " dB, 100 Hz " + num(low) +
                 " dB");
    }

    NodeSpec all = voice(220);

    for (const Value &v : { Value{ "jitter", 1 }, Value{ "shimmer", 0.6f },
                            Value{ "track", 1 }, Value{ "tilt", 12 },
                            Value{ "effort", 0.8f }, Value{ "ring", 6 } })
        all.values.push_back(v);
    windowsAgree(pluginPath, vector<NodeSpec>(1, all), "sp", "out",
                 "osc::speak: the same singer at one sample a window and "
                 "at five hundred");
}

/* ---- delay::echo's loop -----------------------------------------------
 *
 * A click into a ring a thousand samples long, so repeat k is the 200
 * samples from k * 1000. Brightness is the first difference's energy over
 * the signal's: a plain ring keeps it, `tone' takes it down repeat by
 * repeat and `low' takes it up, because each lap goes through the filter
 * again. And a loop with `boost' past 1 keeps sounding where a plain one
 * dies, held under full scale by `drive'.
 */
static vector<NodeSpec> echoGraph (float feedback, float tone, float low,
                                   float drive, float boost)
{
    vector<NodeSpec> spec;
    NodeSpec src, e;

    src.name = "src";
    src.spelling = "env/ad";
    src.values.push_back(Value{ "a", 0 });
    src.values.push_back(Value{ "d", 32 });
    src.values.push_back(Value{ "p", TH_MAX });
    spec.push_back(src);

    e.name = "e";
    e.spelling = "delay/echo";
    e.values.push_back(Value{ "size", 2000 });
    e.values.push_back(Value{ "delay", 1000 });
    e.values.push_back(Value{ "feedback", feedback });
    e.values.push_back(Value{ "dry", 0 });
    e.values.push_back(Value{ "tone", tone });
    e.values.push_back(Value{ "low", low });
    e.values.push_back(Value{ "drive", drive });
    e.values.push_back(Value{ "boost", boost });
    e.wires.push_back(Wire{ "in", "src", "out" });
    spec.push_back(e);

    return spec;
}

static void checkEcho (const string &pluginPath)
{
    auto bright = [](const vector<float> &v, size_t from) {
        double e = 0, d = 0;

        for (size_t i = from + 1; i < from + 200 && i < v.size(); i++)
        {
            e += (double)v[i] * v[i];
            d += pow((double)v[i] - v[i - 1], 2);
        }

        return e > 0 ? d / e : 0;
    };
    const struct { float tone, low; int sign; const char *what; } laps[] = {
        { 0, 0, 0, "a plain ring keeps each repeat's brightness" },
        { 2000, 0, -1, "`tone' makes each repeat darker than the last" },
        { 0, 1500, 1, "`low' makes each repeat thinner than the last" },
    };

    for (const auto &l : laps)
    {
        vector<float> got;
        string why;

        if (!render1(pluginPath, echoGraph(0.7f, l.tone, l.low, 0, 0), "e",
                     "out", 256, 6000, got, why))
        {
            fail("delay::echo renders", why);
            return;
        }

        const double b1 = bright(got, 2000), b2 = bright(got, 3000),
                     b3 = bright(got, 4000);
        const bool ok = l.sign == 0
            ? fabs(b2 / b1 - 1) < 0.01 && fabs(b3 / b2 - 1) < 0.01
            : l.sign < 0 ? b2 < b1 * 0.9 && b3 < b2 * 0.9
                         : b2 > b1 * 1.1 && b3 > b2 * 1.1;

        okOrFail(ok, string("delay::echo: ") + l.what,
                 "repeats 2-4: " + num(b1) + ", " + num(b2) + ", " +
                 num(b3));
    }

    {
        vector<float> plain, held;
        string why;

        const bool rendered =
            render1(pluginPath, echoGraph(0.9f, 0, 0, 0, 0), "e", "out", 256,
                    30000, plain, why) &&
            render1(pluginPath, echoGraph(0.9f, 3000, 0, 2, 0.5f), "e", "out",
                    256, 30000, held, why);
        auto lap = [](const vector<float> &v, size_t from) {
            float top = 0;

            for (size_t i = from; i < from + 1000 && i < v.size(); i++)
                top = fmaxf(top, fabsf(v[i]));

            return top;
        };

        okOrFail(rendered && lap(held, 28000) > lap(held, 2000) &&
                 lap(plain, 28000) < lap(plain, 2000) * 0.2f &&
                 peak(held, 0) <= 1.05,
                 "delay::echo: `boost' past 1 with `drive' builds a tail "
                 "that holds, under full scale, where a plain loop dies",
                 rendered ? "lap 28 against lap 2: held " +
                            num(lap(held, 28000) / lap(held, 2000)) +
                            ", plain " +
                            num(lap(plain, 28000) / lap(plain, 2000)) +
                            ", held peak " + num(peak(held, 0)) : why);
    }

    /* And with no drive asked for, a boosted loop is still held: the
       saturation is the loop's, not the knob's. */
    {
        vector<float> got;
        string why;
        const bool rendered = render1(pluginPath,
                                      echoGraph(0.95f, 0, 0, 0, 0.5f), "e",
                                      "out", 256, 30000, got, why);

        okOrFail(rendered && allFinite(got) && peak(got, 0) <= 1.05,
                 "delay::echo: `boost' with no `drive' stays under full "
                 "scale", rendered ? "peak " + num(peak(got, 0)) : why);
    }

    windowsAgree(pluginPath, echoGraph(0.8f, 2500, 200, 1.5f, 0.3f), "e",
                 "out",
                 "delay::echo: the same filtered, driven loop at one sample "
                 "a window and at five hundred");
}

/* ---- delay::varispeed ---------------------------------------------------
 *
 * An 880 Hz sine through it, the speed a square: 1 for half a second, 0.5
 * for the next, 1 again. At 1 it is a wire; at 0.5 the tone is an octave
 * down; and back at 1 it is the input again once the crossfade to now has
 * run, rather than half a second late for ever.
 */
static void checkVarispeed (const string &pluginPath)
{
    vector<NodeSpec> spec;
    NodeSpec src, sq, half, sp, vs;

    src.name = "src";
    src.spelling = "osc/simple";
    src.values.push_back(Value{ "freq", 880 });
    src.values.push_back(Value{ "waveform", 0 });
    spec.push_back(src);

    sq.name = "sq";
    sq.spelling = "osc/simple";
    sq.values.push_back(Value{ "freq", 1 });
    sq.values.push_back(Value{ "waveform", 2 });
    spec.push_back(sq);

    half.name = "half";
    half.spelling = "math/mul";
    half.values.push_back(Value{ "in1", 0.25f });
    half.wires.push_back(Wire{ "in0", "sq", "out" });
    spec.push_back(half);

    sp.name = "sp";
    sp.spelling = "math/add";
    sp.values.push_back(Value{ "in1", 0.75f });
    sp.wires.push_back(Wire{ "in0", "half", "out" });
    spec.push_back(sp);

    vs.name = "vs";
    vs.spelling = "delay/varispeed";
    vs.wires.push_back(Wire{ "in", "src", "out" });
    vs.wires.push_back(Wire{ "speed", "sp", "out" });
    spec.push_back(vs);

    vector<Watch> watch;
    vector< vector<float> > got;
    string why;
    const unsigned sr = TH_DEFAULT_SAMPLES;

    watch.push_back(Watch{ "vs", "out" });
    watch.push_back(Watch{ "src", "out" });
    watch.push_back(Watch{ "sp", "out" });

    if (!render(pluginPath, spec, watch, 256, 3 * sr / 2, got, why))
    {
        fail("delay::varispeed renders", why);
        return;
    }

    /* Where the speed is 1 and has been for 20 ms, the output is the
       input; and where it is 0.5, past the first 0.1 s of it, it is not. */
    double worst = 0;
    size_t slow = 0;

    for (size_t i = sr / 25; i < got[0].size(); i++)
    {
        bool steady = true;

        for (size_t k = i - sr / 50; k <= i && steady; k += 64)
            steady = got[2][k] > 0.999f;

        /* And twenty more for the wait at 1 and the crossfade. */
        for (size_t k = i >= sr / 25 ? i - sr / 25 : 0; k <= i && steady;
             k += 64)
            steady = got[2][k] > 0.999f;

        if (steady && got[2][i] > 0.999f)
            worst = fmax(worst, fabs(got[0][i] - got[1][i]));
        else if (slow == 0 && got[2][i] < 0.6f)
            slow = i;
    }

    okOrFail(worst < 1e-6,
             "delay::varispeed: at speed 1 it is the input, before the slow "
             "half second and once it has crossfaded back after it",
             "off by " + num(worst));

    const double down = bin(got[0], slow + sr / 10, sr / 4, 440);
    const double up = bin(got[0], slow + sr / 10, sr / 4, 880);

    okOrFail(slow > 0 && down > up * 10,
             "delay::varispeed: at half speed an 880 Hz tone is at 440",
             "440 " + num(down) + ", 880 " + num(up));

    /* A head held all but stopped for twelve seconds is silent, rather
       than the input from ten seconds ago played at full speed once the
       ring has run out. */
    {
        vector<NodeSpec> held = spec;

        held.resize(1);
        NodeSpec v = spec.back();

        v.wires.pop_back();
        v.values.push_back(Value{ "speed", 0.05f });
        held.push_back(v);

        vector<float> out;
        string why2;
        const bool rendered = render1(pluginPath, held, "vs", "out", 256,
                                      12 * sr, out, why2);
        const double tail = rendered
            ? peak(vector<float>(out.end() - sr, out.end()), 0) : 1;

        okOrFail(rendered && tail < 1e-6,
                 "delay::varispeed: a head more than ten seconds behind is "
                 "silent", rendered ? "last second's peak " + num(tail)
                                    : why2);
    }

    windowsAgree(pluginPath, spec, "vs", "out",
                 "delay::varispeed: the same at one sample a window and at "
                 "five hundred");
}

/* ---- dist::crush ----------------------------------------------------------
 *
 * A 6 kHz sine through it. With neither knob written it is a wire. At 4 bits
 * every sample sits on a grid of eighths, within half a step of the input.
 * Caught at 8 kHz with nothing filtered first, the tone folds down to 2 kHz
 * and is louder there than at 6.
 */
static vector<NodeSpec> crushGraph (float bits, float rate)
{
    vector<NodeSpec> spec;
    NodeSpec src, c;

    src.name = "src";
    src.spelling = "osc/simple";
    src.values.push_back(Value{ "freq", 6000 });
    src.values.push_back(Value{ "waveform", 0 });
    spec.push_back(src);

    c.name = "c";
    c.spelling = "dist/crush";
    c.values.push_back(Value{ "bits", bits });
    c.values.push_back(Value{ "rate", rate });
    c.wires.push_back(Wire{ "in", "src", "out" });
    spec.push_back(c);

    return spec;
}

static void checkCrush (const string &pluginPath)
{
    const unsigned n = TH_DEFAULT_SAMPLES / 4;
    vector<Watch> watch;
    vector< vector<float> > wire, grid, held;
    string why;

    watch.push_back(Watch{ "c", "out" });
    watch.push_back(Watch{ "src", "out" });

    if (!render(pluginPath, crushGraph(0, 0), watch, 256, n, wire, why) ||
        !render(pluginPath, crushGraph(4, 0), watch, 256, n, grid, why) ||
        !render(pluginPath, crushGraph(0, 8000), watch, 256, n, held, why))
    {
        fail("dist::crush renders", why);
        return;
    }

    double off = 0, offGrid = 0, err = 0;

    for (size_t i = 0; i < wire[0].size(); i++)
    {
        off = fmax(off, fabs(wire[0][i] - wire[1][i]));
        offGrid = fmax(offGrid, fabs(grid[0][i] * 8 - roundf(grid[0][i] * 8)));
        err = fmax(err, fabs(grid[0][i] - grid[1][i]));
    }

    okOrFail(off == 0, "dist::crush: with nothing written it is a wire",
             "off by " + num(off));
    okOrFail(offGrid < 1e-5 && err <= 1.0 / 16 + 1e-6,
             "dist::crush: at 4 bits every sample is an eighth, within half "
             "a step of the input",
             "off the grid by " + num(offGrid) + ", from the input by " +
             num(err));

    const double folded = bin(held[0], 0, n, 2000);
    const double kept = bin(held[0], 0, n, 6000);

    okOrFail(folded > 0.5 && folded > kept * 2,
             "dist::crush: caught at 8 kHz, a 6 kHz tone folds down to 2",
             "2 kHz " + num(folded) + ", 6 kHz " + num(kept));

    windowsAgree(pluginPath, crushGraph(6, 8000), "c", "out",
                 "dist::crush: the same at one sample a window and at five "
                 "hundred");
}

/* ---- delay::reverse and delay::stutter -----------------------------------
 *
 * Reverse: a constant comes through at its own level once the heads are
 * full, which is the two sin^2 windows adding to one; and a saw that rises
 * comes out falling, chunk by chunk. Stutter: held, the output repeats
 * with the period it caught, exactly; let go, it is the input again.
 */
static vector<NodeSpec> bufferGraph (const char *spelling, const char *src,
                                     float freq, const vector<Value> &vals)
{
    vector<NodeSpec> spec;
    NodeSpec in, b;

    in.name = "src";
    in.spelling = src;
    in.values.push_back(Value{ "freq", freq });
    in.values.push_back(Value{ "waveform", 1 });
    spec.push_back(in);

    b.name = "b";
    b.spelling = spelling;
    b.values = vals;
    b.wires.push_back(Wire{ "in", "src", "out" });
    spec.push_back(b);

    return spec;
}

static void checkBuffers (const string &pluginPath)
{
    vector<Watch> watch;
    vector< vector<float> > got;
    string why;

    watch.push_back(Watch{ "b", "out" });
    watch.push_back(Watch{ "src", "out" });

    {
        vector<NodeSpec> spec = bufferGraph("delay/reverse", "math/add", 0,
                                            { Value{ "size", 1000 } });

        spec[0].values = { Value{ "in0", 0.5f }, Value{ "in1", 0 } };

        if (!render(pluginPath, spec, watch, 256, 6000, got, why))
            fail("delay::reverse renders", why);
        else
            okOrFail(fabs(got[0][5000] - 0.5) < 1e-4,
                     "delay::reverse: a constant comes through at its level",
                     num(got[0][5000]));
    }

    /* A hit, sharp at the front and decaying: backwards, its energy comes
       before its peak where going in it came after. */
    {
        vector<NodeSpec> spec = bufferGraph("delay/reverse", "env/ad", 0,
                                            { Value{ "size", 2000 } });

        spec[0].values = { Value{ "a", 0 }, Value{ "d", 300 },
                           Value{ "p", 1 } };

        if (!render(pluginPath, spec, watch, 256, 6000, got, why))
            fail("delay::reverse renders", why);
        else
        {
            auto shape = [](const vector<float> &v, double &peakAt,
                            double &center) {
                double e = 0, top = 0;

                center = 0;
                peakAt = 0;

                for (size_t i = 0; i < v.size(); i++)
                {
                    const double a = fabs(v[i]);

                    e += a;
                    center += a * i;

                    if (a > top)
                    {
                        top = a;
                        peakAt = (double)i;
                    }
                }

                center = e > 0 ? center / e : 0;
            };
            double inPeak, inCenter, outPeak, outCenter;

            shape(got[1], inPeak, inCenter);
            shape(got[0], outPeak, outCenter);

            okOrFail(inCenter > inPeak + 10 && outCenter < outPeak - 10,
                     "delay::reverse: a hit comes out swelling into its "
                     "attack",
                     "in: peak " + num(inPeak) + ", center " +
                     num(inCenter) + "; out: peak " + num(outPeak) +
                     ", center " + num(outCenter));
        }
    }

    windowsAgree(pluginPath, bufferGraph("delay/reverse", "osc/simple", 330,
                                         { Value{ "size", 777 } }),
                 "b", "out",
                 "delay::reverse: the same at one sample a window and at "
                 "five hundred");

    /* Held from 0.5 s to 1 s, a 300-sample length. */
    {
        vector<NodeSpec> spec = bufferGraph("delay/stutter", "osc/simple", 431,
                                            { Value{ "length", 300 } });
        NodeSpec gate;
        const unsigned sr = TH_DEFAULT_SAMPLES;

        gate.name = "gate";
        gate.spelling = "osc/simple";
        gate.values.push_back(Value{ "freq", 1 });
        gate.values.push_back(Value{ "waveform", 2 });
        spec.push_back(gate);
        spec[1].wires.push_back(Wire{ "hold", "gate", "out" });

        vector<Watch> three = watch;

        three.push_back(Watch{ "gate", "out" });

        /* Held for one half of the second and not the other; the square
           says which. Past the fades at each end of the hold. */
        if (!render(pluginPath, spec, three, 256, sr, got, why))
            fail("delay::stutter renders", why);
        else
        {
            double periodic = 0, through = 0;

            for (size_t i = 1000; i + 300 < sr - 1000; i++)
            {
                const bool held = got[2][i] > 0 && got[2][i + 300] > 0 &&
                                  got[2][i - 900] > 0;
                const bool free = got[2][i] <= 0 && got[2][i - 900] <= 0;

                if (held)
                    periodic = fmax(periodic,
                                    fabs(got[0][i] - got[0][i + 300]));
                else if (free)
                    through = fmax(through, fabs(got[0][i] - got[1][i]));
            }

            okOrFail(periodic < 1e-6 && through < 1e-6,
                     "delay::stutter: held it repeats every `length', let go "
                     "it is the input",
                     "repeat off by " + num(periodic) + ", input by " +
                     num(through));
        }

        windowsAgree(pluginPath, spec, "b", "out",
                     "delay::stutter: the same at one sample a window and at "
                     "five hundred");

        /* A roll: the length drops to 150 halfway through the hold, and
           from the next seam the repeat is every 150. */
        NodeSpec half, len;

        half.name = "half";
        half.spelling = "osc/simple";
        half.values.push_back(Value{ "freq", 2 });
        half.values.push_back(Value{ "waveform", 2 });
        spec.push_back(half);

        len.name = "len";
        len.spelling = "math/add";
        len.values.push_back(Value{ "in1", 225 });
        spec.push_back(len);

        NodeSpec scale;

        scale.name = "scale";
        scale.spelling = "math/mul";
        scale.values.push_back(Value{ "in1", 75 });
        scale.wires.push_back(Wire{ "in0", "half", "out" });
        spec.push_back(scale);

        spec[spec.size() - 2].wires.push_back(Wire{ "in0", "scale", "out" });
        spec[1].values.clear();
        spec[1].wires.push_back(Wire{ "length", "len", "out" });

        three.push_back(Watch{ "len", "out" });

        if (!render(pluginPath, spec, three, 256, sr, got, why))
            fail("delay::stutter renders a roll", why);
        else
        {
            double rolled = 0;
            int seen = 0;

            for (size_t i = 900; i + 150 < sr; i++)
                if (got[2][i] > 0 && got[2][i + 150] > 0 &&
                    got[3][i - 600] < 200 && got[3][i + 150] < 200)
                {
                    rolled = fmax(rolled, fabs(got[0][i] - got[0][i + 150]));
                    seen++;
                }

            okOrFail(seen > 1000 && rolled < 1e-6,
                     "delay::stutter: a shorter length while held repeats "
                     "every new length from the next seam",
                     num(seen) + " samples, off by " + num(rolled));
        }
    }
}

/* ---- a loop in the graph -------------------------------------------------
 *
 * A one-pole lowpass out of arithmetic: y = z + a * (x - z), where z is y
 * one sample ago, through a node that reads y back. The engine runs a graph
 * with a cycle a sample at a time, so this is the difference equation
 * exactly -- written out here and compared -- and the same at any window,
 * where it used to be a window late and different at each length.
 */
static vector<NodeSpec> loopGraph (void)
{
    vector<NodeSpec> spec;
    NodeSpec x, z, diff, d, y;

    y.name = "a";
    y.spelling = "math/add";
    y.wires.push_back(Wire{ "in0", "z", "out" });
    y.wires.push_back(Wire{ "in1", "d", "out" });
    spec.push_back(y);

    x.name = "x";
    x.spelling = "osc/simple";
    x.values.push_back(Value{ "freq", 3000 });
    x.values.push_back(Value{ "waveform", 0 });
    spec.push_back(x);

    z.name = "z";
    z.spelling = "math/add";
    z.values.push_back(Value{ "in1", 0 });
    z.wires.push_back(Wire{ "in0", "a", "out" });
    spec.push_back(z);

    diff.name = "diff";
    diff.spelling = "math/sub";
    diff.wires.push_back(Wire{ "in0", "x", "out" });
    diff.wires.push_back(Wire{ "in1", "z", "out" });
    spec.push_back(diff);

    d.name = "d";
    d.spelling = "math/mul";
    d.values.push_back(Value{ "in1", 0.1f });
    d.wires.push_back(Wire{ "in0", "diff", "out" });
    spec.push_back(d);

    return spec;
}

static void checkLoop (const string &pluginPath)
{
    vector<Watch> watch;
    vector< vector<float> > got;
    string why;

    watch.push_back(Watch{ "a", "out" });
    watch.push_back(Watch{ "x", "out" });

    if (!render(pluginPath, loopGraph(), watch, 256, 4000, got, why))
    {
        fail("a graph with a loop renders", why);
        return;
    }

    double worst = 0;
    float prev = 0;

    for (size_t i = 0; i < got[0].size(); i++)
    {
        const float want = prev + 0.1f * (got[1][i] - prev);

        worst = fmax(worst, fabs(got[0][i] - want));
        prev = got[0][i];
    }

    okOrFail(peak(got[0], 100) > 0.1 && worst < 1e-6,
             "a loop through three nodes is the one-pole filter it spells, a "
             "sample of delay round it", "off by " + num(worst));

    windowsAgree(pluginPath, loopGraph(), "a", "out",
                 "a graph with a loop: the same at one sample a window and at "
                 "five hundred");
}

static void checkBlep (const string &pluginPath)
{
    const struct { float wave, pw; const char *what; } shapes[] = {
        { 0, 0.5f, "the saw" },
        { 1, 0.5f, "a square" },
        { 1, 0.1f, "a narrow pulse" },
        { 2, 0.5f, "the triangle" },
        { 2, 0.1f, "the triangle at a width of 0.1" },
        { 2, 0.9f, "the triangle at a width of 0.9" },
    };

    for (const auto &sh : shapes)
    {
        vector<float> got;
        string why;

        if (!render1(pluginPath, blepGraph(440, sh.wave, sh.pw, 0), "osc",
                     "out", 256, TH_DEFAULT_SAMPLES, got, why))
        {
            fail(string("osc::blep renders ") + sh.what, why);
            continue;
        }

        /* A pulse's mean is its width's business; everything else is
           centered, the triangle included at any width. Past full scale
           only by a correction's overshoot. */
        const double mean = meanOf(got, 4410);
        const bool centered = sh.wave == 1 || fabs(mean) < 0.01;

        okOrFail(allFinite(got) && peak(got, 0) <= 1.1 && centered,
                 string("osc::blep: ") + sh.what + " stays within full "
                 "scale" + (sh.wave == 1 ? "" : ", centered"),
                 "peak " + num(peak(got, 0)) + ", mean " + num(mean));
    }

    /* A selector that is not one of the three plays the saw. */
    {
        vector<float> saw, odd;
        string why;
        bool same = render1(pluginPath, blepGraph(440, 0, 0.5f, 0), "osc",
                            "out", 256, 4096, saw, why);
        const float odds[] = { NAN, 7, -3 };

        for (float w : odds)
            same = same && render1(pluginPath, blepGraph(440, w, 0.5f, 0),
                                   "osc", "out", 256, 4096, odd, why) &&
                   memcmp(saw.data(), odd.data(),
                          saw.size() * sizeof(float)) == 0;

        okOrFail(same, "osc::blep: a waveform of NaN, 7 or -3 plays the saw",
                 why);
    }

    /* `phase' is where the cycle starts: a saw a quarter in is at -0.5. */
    {
        vector<float> got;
        string why;

        const bool rendered = render1(pluginPath,
                                      blepGraph(100, 0, 0.5f, 0.25f), "osc",
                                      "out", 256, 256, got, why);

        okOrFail(rendered && fabs(got[0] + 0.5) < 0.01,
                 "osc::blep: `phase' sets where the cycle starts",
                 rendered ? "first sample " + num(got[0]) : why);
    }

    /* `sync' once a cycle: 440 in a second. */
    {
        vector<float> got;
        string why;
        int wraps = 0;

        if (render1(pluginPath, blepGraph(440, 0, 0.5f, 0), "osc", "sync",
                    256, TH_DEFAULT_SAMPLES, got, why))
            for (float v : got)
                wraps += v > 0;

        okOrFail(abs(wraps - 440) <= 1,
                 "osc::blep: `sync' fires once a cycle",
                 why.empty() ? num(wraps) + " in a second at 440 Hz" : why);
    }

    /* The point of the node. A C7 saw's 21st harmonic is at 43953 Hz and
       folds to 147; a naive saw puts it there at a 21st of the fundamental
       (-26 dB), and the corrections are what take it down. */
    {
        vector<float> got;
        string why;
        const double f0 = 2093.0045;
        const double alias = TH_DEFAULT_SAMPLES - 21 * f0;

        if (!render1(pluginPath, blepGraph((float)f0, 0, 0.5f, 0), "osc",
                     "out", 256, TH_DEFAULT_SAMPLES, got, why))
            fail("osc::blep renders a C7 saw", why);
        else
        {
            const double db = 20 * log10(
                bin(got, 0, TH_DEFAULT_SAMPLES, alias) /
                bin(got, 0, TH_DEFAULT_SAMPLES, f0));

            okOrFail(db < -40, "osc::blep: a C7 saw's folded 21st harmonic "
                     "is more than 40 dB under its fundamental",
                     num(db) + " dB");
        }
    }

    windowsAgree(pluginPath, blepGraph(440, 2, 0.3f, 0.1f), "osc", "out",
                 "osc::blep: the same triangle at one sample a window and at "
                 "five hundred");

    /* Hard sync. A 1 kHz master's harmonics fold onto multiples of
       100 Hz at 44.1 kHz, so the loudest of those that are not multiples
       of 1 kHz is the aliasing. Reset by `edge' it is corrected; reset by
       the 0/1 `sync' it is the unsmoothed step. Under 5 kHz, because
       PolyBLEP leaves what folds from just past Nyquist nearly as loud. */
    {
        const struct { const char *from, *what; } by[] = {
            { "edge", "edge" }, { "sync", "a 0/1 trigger" },
        };
        double db[2] = { 0, 0 };

        for (int k = 0; k < 2; k++)
        {
            vector<NodeSpec> spec = blepGraph(1000, 0, 0.5f, 0);
            vector<NodeSpec> slave = blepGraph(2700, 0, 0.5f, 0);
            vector<float> got;
            string why;

            spec[0].name = "master";
            slave[0].wires.push_back(Wire{ "reset", "master", by[k].from });
            spec.push_back(slave[0]);

            if (!render1(pluginPath, spec, "osc", "out", 256,
                         TH_DEFAULT_SAMPLES, got, why))
            {
                fail(string("osc::blep renders synced by ") + by[k].what,
                     why);
                return;
            }

            double worst = 0;

            for (int hz = 100; hz < 5000; hz += 100)
                if (hz % 1000 != 0)
                    worst = fmax(worst, bin(got, 0, TH_DEFAULT_SAMPLES, hz));
            db[k] = 20 * log10(worst / bin(got, 0, TH_DEFAULT_SAMPLES, 1000));
        }

        okOrFail(db[0] < -50 && db[0] < db[1] - 30,
                 "osc::blep: synced by `edge', the aliasing under 5 kHz is "
                 "over 50 dB under the fundamental and 30 dB under a 0/1 "
                 "reset's",
                 num(db[0]) + " dB by edge, " + num(db[1]) + " dB by sync");
    }

    /* A synced triangle stays where an unsynced one does: within full
       scale and centered, at slaves that do and do not divide evenly. */
    {
        const struct { float hz, pw; } cases[] = {
            { 2700, 0.4f }, { 3900, 0.4f }, { 2615, 0.5f }, { 2700, 0.15f },
            { 1200, 0.05f },
        };

        for (const auto &c : cases)
        {
            vector<NodeSpec> spec = blepGraph(523, 0, 0.5f, 0);
            vector<NodeSpec> slave = blepGraph(c.hz, 2, c.pw, 0);
            vector<float> got;
            string why;

            spec[0].name = "master";
            slave[0].wires.push_back(Wire{ "reset", "master", "edge" });
            spec.push_back(slave[0]);

            const bool rendered = render1(pluginPath, spec, "osc", "out", 256,
                                          TH_DEFAULT_SAMPLES, got, why);
            const double mean = rendered ? meanOf(got, 4410) : 0;

            okOrFail(rendered && allFinite(got) && peak(got, 0) <= 1.1 &&
                     fabs(mean) < 0.05,
                     "osc::blep: a triangle at " + num(c.hz) + " Hz, width " +
                     num(c.pw) + ", synced to 523 Hz stays within full "
                     "scale, centered",
                     rendered ? "peak " + num(peak(got, 0)) + ", mean " +
                                num(mean) : why);
        }
    }

    windowsAgree(pluginPath, blepSyncGraph(),
                 "osc", "out",
                 "osc::blep: the same synced pulse at one sample a window and "
                 "at five hundred");
}

/* ---- osc::pd ------------------------------------------------------------ */

static vector<NodeSpec> pdGraph (float freq, float wave, float amount,
                                 float reso, float phase)
{
    NodeSpec n;

    n.name = "osc";
    n.spelling = "osc/pd";
    n.values.push_back(Value{ "freq", freq });
    n.values.push_back(Value{ "waveform", wave });
    n.values.push_back(Value{ "amount", amount });
    n.values.push_back(Value{ "reso", reso });
    n.values.push_back(Value{ "phase", phase });

    return vector<NodeSpec>(1, n);
}

/* A pd slave reset by a 1 kHz blep's `from', `edge' or `sync'. */
static vector<NodeSpec> pdSyncGraph (const char *from, float freq, float wave,
                                     float amount, float reso)
{
    vector<NodeSpec> spec = blepGraph(1000, 0, 0.5f, 0);
    vector<NodeSpec> slave = pdGraph(freq, wave, amount, reso, 0);

    spec[0].name = "master";
    slave[0].wires.push_back(Wire{ "reset", "master", from });
    spec.push_back(slave[0]);

    return spec;
}

static void checkPd (const string &pluginPath)
{
    /* Every wave, unbent to bent, within full scale and centered: the
       holds' DC is taken off in the plugin as in the kernel. */
    for (int w = 0; w < 8; w++)
        for (float a : { 0.0f, 0.5f, 1.0f })
        {
            vector<float> got;
            string why;
            const bool rendered = render1(pluginPath, pdGraph(440, (float)w, a, 8, 0),
                                          "osc", "out", 256, TH_DEFAULT_SAMPLES, got,
                                          why);
            const double mean = rendered ? meanOf(got, 0) : 0;

            okOrFail(rendered && allFinite(got) && peak(got, 0) <= 1 &&
                     fabs(mean) < 0.01,
                     "osc::pd: waveform " + num(w) + " at amount " + num(a) +
                     " stays within full scale, centered",
                     rendered ? "peak " + num(peak(got, 0)) + ", mean " + num(mean)
                              : why);
        }

    /* `phase' is where the cycle starts: unbent, half a cycle in is the
       cosine's trough. */
    {
        vector<float> got;
        string why;
        const bool rendered = render1(pluginPath, pdGraph(100, 0, 0, 8, 0.5f), "osc",
                                      "out", 256, 256, got, why);

        okOrFail(rendered && fabs(got[0] + 1) < 0.01,
                 "osc::pd: `phase' sets where the cycle starts",
                 rendered ? "first sample " + num(got[0]) : why);
    }

    /* `sync' once a cycle: 440 in a second. */
    {
        vector<float> got;
        string why;
        int wraps = 0;

        if (render1(pluginPath, pdGraph(440, 5, 0.6f, 8, 0), "osc", "sync", 256,
                    TH_DEFAULT_SAMPLES, got, why))
            for (float v : got)
                wraps += v > 0;

        okOrFail(abs(wraps - 440) <= 1, "osc::pd: `sync' fires once a cycle",
                 why.empty() ? num(wraps) + " in a second at 440 Hz" : why);
    }

    /* An amount arriving a sample at a time -- a sine times 0, plus 0.6 --
       makes the control every sample; held, it is the same number, so the
       same wave to the bit. */
    {
        vector<NodeSpec> wired = pdGraph(440, 6, 0, 5.3f, 0);
        NodeSpec lfo, zero, held;
        vector<float> once, every;
        string why;

        lfo.name = "lfo";
        lfo.spelling = "osc/simple";
        lfo.values.push_back(Value{ "freq", 3 });
        zero.name = "zero";
        zero.spelling = "mixer/mul";
        zero.wires.push_back(Wire{ "in0", "lfo", "out" });
        zero.values.push_back(Value{ "in1", 0 });
        held.name = "held";
        held.spelling = "math/add";
        held.wires.push_back(Wire{ "in0", "zero", "out" });
        held.values.push_back(Value{ "in1", 0.6f });
        wired[0].values.erase(wired[0].values.begin() + 2);
        wired[0].wires.push_back(Wire{ "amount", "held", "out" });
        wired.insert(wired.begin(), { lfo, zero, held });

        const bool same =
            render1(pluginPath, pdGraph(440, 6, 0.6f, 5.3f, 0), "osc", "out", 256,
                    4096, once, why) &&
            render1(pluginPath, wired, "osc", "out", 256, 4096, every, why) &&
            once.size() == every.size() &&
            memcmp(once.data(), every.data(), once.size() * sizeof(float)) == 0;

        okOrFail(same, "osc::pd: an amount wired in renders as the same number "
                 "written in", why);
    }

    windowsAgree(pluginPath, pdGraph(440, 6, 0.6f, 5.3f, 0.1f), "osc", "out",
                 "osc::pd: the same resonant wave at one sample a window and at "
                 "five hundred");
    windowsAgree(pluginPath, pdSyncGraph("edge", 2700, 0, 0.5f, 8), "osc", "out",
                 "osc::pd: the same synced saw at one sample a window and at "
                 "five hundred");

    /* Hard sync from a 1 kHz master: what folds onto the 100s of Hz that
       are not the master's harmonics is the aliasing. `edge' places each
       restart between two samples, where the 0/1 `sync' puts it on one;
       the step's correction is kernelcheck's. */
    {
        const char *const from[] = { "edge", "sync" };
        double db[2] = { 0, 0 };

        for (int k = 0; k < 2; k++)
        {
            vector<float> got;
            string why;

            if (!render1(pluginPath, pdSyncGraph(from[k], 2700, 0, 0.5f, 8), "osc",
                         "out", 256, TH_DEFAULT_SAMPLES, got, why))
            {
                fail(string("osc::pd renders synced by ") + from[k], why);
                return;
            }

            double worst = 0;

            for (int hz = 100; hz < 5000; hz += 100)
                if (hz % 1000 != 0)
                    worst = fmax(worst, bin(got, 0, TH_DEFAULT_SAMPLES, hz));
            db[k] = 20 * log10(worst / bin(got, 0, TH_DEFAULT_SAMPLES, 1000));
        }

        okOrFail(db[0] < db[1] - 20,
                 "osc::pd: synced by `edge', placed between samples, the "
                 "aliasing under 5 kHz is 20 dB under a 0/1 reset's",
                 num(db[0]) + " dB by edge, " + num(db[1]) + " dB by sync");
    }
}

/* ---- env::adsr, gated ----------------------------------------------------
 *
 * A wired trigger: a square at 2 Hz, low for its first quarter second and
 * high for the next, or a constant routed through a node so that it is a
 * wire and not a number. A trigger written as a number takes the
 * free-running path, which is checked by being what every shipped one-shot
 * plays and is not repeated here.
 */

static vector<NodeSpec> adsrGraph (const char *trigger, float a, float d,
                                   float s, float r, float hz = 2)
{
    vector<NodeSpec> spec;
    NodeSpec sq, one, env;

    sq.name = "sq";
    sq.spelling = "osc/simple";
    sq.values.push_back(Value{ "freq", hz });
    sq.values.push_back(Value{ "waveform", 2 });
    spec.push_back(sq);

    one.name = "one";
    one.spelling = "math/add";
    one.values.push_back(Value{ "in0", 1 });
    one.values.push_back(Value{ "in1", 0 });
    spec.push_back(one);

    env.name = "env";
    env.spelling = "env/adsr";
    env.values.push_back(Value{ "a", a });
    env.values.push_back(Value{ "d", d });
    env.values.push_back(Value{ "s", s });
    env.values.push_back(Value{ "r", r });
    if (strcmp(trigger, "none") != 0)
        env.wires.push_back(Wire{ "trigger", trigger, "out" });
    spec.push_back(env);

    return spec;
}

/* osc::unison against osc::blep saws built beside it: voice k's pitch
   from math nodes, multiplied by exp2 of the steps going up and divided
   going down, so each side's mean is checked bit for bit. `f' and `d' are the frequency and the
   detune, each an add node so a check can move either with an LFO. */
static const char *const unisonNames[][5] = {
    { "b0", "e0", "s0", "o0", "m0" }, { "b1", "e1", "s1", "o1", "m1" },
    { "b2", "e2", "s2", "o2", "m2" }, { "b3", "e3", "s3", "o3", "m3" },
    { "b4", "e4", "s4", "o4", "m4" }, { "b5", "e5", "s5", "o5", "m5" },
    { "b6", "e6", "s6", "o6", "m6" },
};

static vector<NodeSpec> stackGraph (float voices, float freq, float detune,
                                     float freqWobble, float detuneWobble)
{
    vector<NodeSpec> g;
    NodeSpec u, f, d, lf, ld;

    lf.name = "lf";
    lf.spelling = "osc/simple";
    lf.values = { { "freq", 5 }, { "amp", freqWobble }, { "waveform", 0 } };
    ld.name = "ld";
    ld.spelling = "osc/simple";
    ld.values = { { "freq", 7 }, { "amp", detuneWobble }, { "waveform", 0 } };
    f.name = "f";
    f.spelling = "math/add";
    f.values = { { "in0", freq } };
    /* An amp of 0 is osc::simple's full scale, so a still one is unwired. */
    if (freqWobble != 0)
        f.wires = { { "in1", "lf", "out" } };
    d.name = "d";
    d.spelling = "math/add";
    d.values = { { "in0", detune } };
    if (detuneWobble != 0)
        d.wires = { { "in1", "ld", "out" } };
    u.name = "u";
    u.spelling = "osc/unison";
    u.values = { { "voices", voices } };
    u.wires = { { "freq", "f", "out" }, { "detune", "d", "out" } };
    g = { lf, ld, f, d, u };

    for (int k = 0; k < 7; k++)
    {
        const int steps = (k + 1) / 2;
        NodeSpec b = blepGraph(0, 0, 0.5f, (float)fmod(k * 0.6180339887498949, 1.0))[0];

        b.name = unisonNames[k][0];
        if (k == 0)
            b.wires = { { "freq", "f", "out" } };
        else
        {
            NodeSpec cents, over, e, m;

            /* `d * steps / 1200', then exp2, then the frequency times it
               going up and divided by it going down. */
            cents.name = unisonNames[k][2];
            cents.spelling = "math/mul";
            cents.values = { { "in1", (float)steps } };
            cents.wires = { { "in0", "d", "out" } };
            over.name = unisonNames[k][3];
            over.spelling = "math/div";
            over.values = { { "in1", 1200 } };
            over.wires = { { "in0", cents.name, "out" } };
            e.name = unisonNames[k][1];
            e.spelling = "math/exp2";
            e.wires = { { "in", over.name, "out" } };
            m.name = unisonNames[k][4];
            m.spelling = k % 2 ? "math/mul" : "math/div";
            m.wires = { { "in0", "f", "out" }, { "in1", e.name, "out" } };
            g.insert(g.end(), { cents, over, e, m });
            b.wires = { { "freq", m.name, "out" } };
        }
        g.push_back(b);
    }

    return g;
}

/* The mean of the reference saws in `which', in ascending order, as the
   node is to sum them. */
static vector<float> unisonMean (const vector< vector<float> > &saws,
                                 const vector<int> &which)
{
    vector<float> m(saws[0].size(), 0);

    for (size_t i = 0; i < m.size(); i++)
    {
        float sum = 0;

        for (int k : which)
            sum += saws[k][i];
        m[i] = sum / which.size();
    }

    return m;
}

static void checkUnison (const string &pluginPath)
{
    vector<Watch> watch = { { "u", "out" }, { "u", "out_left" },
                            { "u", "out_right" } };

    for (int k = 0; k < 7; k++)
        watch.push_back(Watch{ unisonNames[k][0], "out" });

    /* Which voices each side holds: the center on both, the ones above on
       the left and the ones below on the right. Steady pitches, then both
       moving within a window, which is when a held cycle or ratio would
       go stale. */
    const struct { float voices, wobble; vector<int> all, left, right; } layouts[] = {
        { 1, 0, { 0 }, { 0 }, { 0 } },
        { 2, 0, { 0, 1 }, { 0, 1 }, { 0 } },
        { 4, 0, { 0, 1, 2, 3 }, { 0, 1, 3 }, { 0, 2 } },
        { 7, 0, { 0, 1, 2, 3, 4, 5, 6 }, { 0, 1, 3, 5 }, { 0, 2, 4, 6 } },
        { 7, 1, { 0, 1, 2, 3, 4, 5, 6 }, { 0, 1, 3, 5 }, { 0, 2, 4, 6 } },
    };

    for (const auto &l : layouts)
    {
        vector< vector<float> > got;
        string why;
        const string what = "osc::unison: " + num(l.voices) + " voices" +
                            (l.wobble ? ", pitch and detune moving," : "");

        if (!render(pluginPath, stackGraph(l.voices, 440, 10, 30 * l.wobble,
                                            5 * l.wobble),
                    watch, 256, 8192, got, why))
        {
            fail(what + " renders", why);
            continue;
        }

        const vector< vector<float> > saws(got.begin() + 3, got.end());

        okOrFail(got[0] == unisonMean(saws, l.all) &&
                 got[1] == unisonMean(saws, l.left) &&
                 got[2] == unisonMean(saws, l.right),
                 what + " the mean of osc::blep saws, all, above and below",
                 "out " + string(got[0] == unisonMean(saws, l.all) ? "agrees" : "differs") +
                 ", left " + (got[1] == unisonMean(saws, l.left) ? "agrees" : "differs") +
                 ", right " + (got[2] == unisonMean(saws, l.right) ? "agrees" : "differs"));
    }

    /* What makes no number plays as the nearest that does. */
    {
        const struct { float voices, detune, voices2, detune2; const char *what; } same[] = {
            { NAN, 10, 1, 10, "a NaN `voices' plays one voice" },
            { 7, NAN, 7, 0, "a NaN `detune' plays every voice on the center" },
        };

        for (const auto &c : same)
        {
            vector<float> a, b;
            string why;

            if (!render1(pluginPath, stackGraph(c.voices, 440, c.detune, 0, 0),
                         "u", "out_left", 256, 4096, a, why) ||
                !render1(pluginPath, stackGraph(c.voices2, 440, c.detune2, 0, 0),
                         "u", "out_left", 256, 4096, b, why))
                fail(string("osc::unison: ") + c.what, why);
            else
                okOrFail(a == b, string("osc::unison: ") + c.what, "differs");
        }
    }

    /* Past half the rate a voice is silent: at 15 kHz an octave a step
       puts the one above at 30 kHz. */
    {
        vector< vector<float> > got;
        string why;

        if (!render(pluginPath, stackGraph(2, 15000, 1200, 0, 0), watch,
                    256, 4096, got, why))
            fail("osc::unison renders a voice past half the rate", why);
        else
        {
            vector< vector<float> > saws(got.begin() + 3, got.end());
            const vector<float> both = unisonMean(saws, { 0, 1 });

            /* Silent and still counted: the center over two. */
            saws[1].assign(saws[1].size(), 0);
            okOrFail(got[1] == unisonMean(saws, { 0, 1 }) && got[1] != both &&
                     peak(got[1], 0) > 0,
                     "osc::unison: a voice past half the rate is silent",
                     "left " + num(peak(got[1], 0)) + " at its peak");
        }
    }

    /* `voices' is the note's from its first sample: one rising from 7 to
       10 over the render plays as 7 throughout, and one past the most
       plays as the most. */
    {
        vector<NodeSpec> rising = stackGraph(7, 440, 10, 0, 0);
        NodeSpec v, lv;

        lv.name = "lv";
        lv.spelling = "osc/simple";
        lv.values = { { "freq", 20 }, { "amp", 2 }, { "waveform", 1 } };
        v.name = "v";
        v.spelling = "math/add";
        v.values = { { "in0", 9 } };
        v.wires = { { "in1", "lv", "out" } };
        for (NodeSpec &n : rising)
            if (!strcmp(n.name, "u"))
            {
                n.values.clear();
                n.wires.push_back(Wire{ "voices", "v", "out" });
            }
        rising.insert(rising.begin(), { lv, v });

        const struct { vector<NodeSpec> a, b, c; const char *what; } held[] = {
            { rising, stackGraph(7, 440, 10, 0, 0), stackGraph(8, 440, 10, 0, 0),
              "a `voices' that rises after the note's first sample plays the first" },
            { stackGraph(100, 440, 10, 0, 0), stackGraph(16, 440, 10, 0, 0),
              stackGraph(15, 440, 10, 0, 0), "100 `voices' plays as 16" },
        };

        for (const auto &h : held)
        {
            vector<float> a, b, c;
            string why;

            if (!render1(pluginPath, h.a, "u", "out", 256, 4096, a, why) ||
                !render1(pluginPath, h.b, "u", "out", 256, 4096, b, why) ||
                !render1(pluginPath, h.c, "u", "out", 256, 4096, c, why))
                fail(string("osc::unison: ") + h.what, why);
            else
                okOrFail(a == b && a != c, string("osc::unison: ") + h.what,
                         a == b ? "and so does one voice more" : "differs");
        }
    }

    windowsAgree(pluginPath, stackGraph(7, 440, 10, 30, 5), "u", "out_left",
                 "osc::unison: the same moving unison at one sample a window "
                 "and at five hundred");
}

/* ---- filt::eq ----------------------------------------------------------- */

static NodeSpec specNode (const char *name, const char *spelling,
                        const vector<Value> &values, const vector<Wire> &wires)
{
    NodeSpec n;

    n.name = name;
    n.spelling = spelling;
    n.values = values;
    n.wires = wires;

    return n;
}

/* The band, fed from `src', with its freq and q either held or moved: a
   freq swept by `sweep' hertz either side of `freq' at 3 Hz, and a q by
   half of it at 2. */
static vector<NodeSpec> eqGraph (vector<NodeSpec> src, float type, float freq,
                                 float gain, float q, float sweep = 0)
{
    vector<NodeSpec> spec = src;
    vector<Value> v = { { "type", type }, { "gain", gain } };
    vector<Wire> w = { { "in", "src", "out" } };

    if (sweep == 0)
    {
        v.push_back({ "freq", freq });
        v.push_back({ "q", q });
    }
    else
    {
        spec.push_back(specNode("lf", "osc/simple",
                              { { "freq", 3 }, { "amp", sweep }, { "waveform", 0 } }, {}));
        spec.push_back(specNode("f", "math/add", { { "in1", freq } }, { { "in0", "lf", "out" } }));
        spec.push_back(specNode("lq", "osc/simple",
                              { { "freq", 2 }, { "amp", q / 2 }, { "waveform", 0 } }, {}));
        spec.push_back(specNode("qq", "math/add", { { "in1", q } }, { { "in0", "lq", "out" } }));
        w.push_back({ "freq", "f", "out" });
        w.push_back({ "q", "qq", "out" });
    }
    spec.insert(spec.begin(), specNode("eq", "filt/eq", v, w));

    return spec;
}

/* White noise times `amp', as the node `src'. */
static vector<NodeSpec> eqNoise (float amp)
{
    return { specNode("nz", "osc/noise", { { "amp", 1 } }, {}),
             specNode("src", "math/mul", { { "in1", amp } }, { { "in0", "nz", "out" } }) };
}

static vector<NodeSpec> eqSine (float freq, float amp)
{
    return { specNode("src", "osc/simple",
                    { { "freq", freq }, { "amp", amp }, { "waveform", 0 } }, {}) };
}

static void checkEq (const string &pluginPath)
{
    static const char *const TYPES[] = { "peak", "low shelf", "high shelf" };

    /* ---- at 0 dB a wire, whatever the rest is doing ---- */
    {
        bool good = true;
        string detail;

        /* Four times full scale, so a full-scale clamp on the way in
           shows. */
        for (int type = 0; type < 3 && good; type++)
        {
            vector<Watch> watch = { { "src", "out" }, { "eq", "out" } };
            vector< vector<float> > got;
            string why;

            if (!render(pluginPath, eqGraph(eqNoise(4), type, 2000, 0, 2, 1500), watch,
                        256, 8192, got, why))
            {
                good = false;
                detail = why;
                break;
            }
            for (size_t i = 0; i < got[0].size(); i++)
                if (memcmp(&got[0][i], &got[1][i], sizeof(float)))
                {
                    good = false;
                    detail = string(TYPES[type]) + ", sample " + num((double)i) + ": " +
                             num(got[0][i]) + " in, " + num(got[1][i]) + " out";
                    break;
                }
        }
        okOrFail(good, "filt::eq: at 0 dB the output is the input, bit for bit, "
                       "freq and q moving", detail);
    }

    /* ---- the gain where it is asked for: a peak's whole at its center, a
       shelf's half at its corner, whatever q is ---- */
    {
        double worst = 0;
        string detail, why;
        bool rendered = true;

        for (int type = 0; type < 3 && rendered; type++)
            for (float gain : { -12.0f, 9.0f })
                for (float q : { 0.707f, 1.8f })
                {
                    vector<Watch> watch = { { "src", "out" }, { "eq", "out" } };
                    vector< vector<float> > got;

                    if (!render(pluginPath, eqGraph(eqSine(1000, 0.1f), type, 1000, gain, q),
                                watch, 441, 88200, got, why))
                    {
                        rendered = false;
                        break;
                    }

                    const double want = type == 0 ? gain : gain / 2.0;
                    const double db = 20 * log10(rms(got[1], 44100) / rms(got[0], 44100));

                    if (fabs(db - want) > worst)
                    {
                        worst = fabs(db - want);
                        detail = string(TYPES[type]) + " at " + num(gain) + " dB, q " +
                                 num(q) + ": " + num(db) + " dB";
                    }
                }
        if (!rendered)
            fail("filt::eq renders a sine", why);
        else
            okOrFail(worst < 0.02, "filt::eq: a peak's gain at its center, a shelf's "
                                   "half at its corner", detail);
    }

    /* ---- what it makes of a value it cannot use: the same as the value it
       stands for ---- */
    {
        struct Case { const char *what; int type; float freq, gain, q; float in;
                      int asType; float asFreq, asGain, asQ; float asIn; };
        static const Case CASES[] = {
            { "a NaN gain as 0 dB", 0, 900, NAN, 2, 1, 0, 900, 0, 2, 1 },
            { "a gain of 100 as 24", 0, 900, 100, 2, 1, 0, 900, 24, 2, 1 },
            { "a peak's q of 1000 as 18", 0, 900, 6, 1000, 1, 0, 900, 6, 18, 1 },
            { "a shelf's q of 1000 as 2", 1, 900, 6, 1000, 1, 1, 900, 6, 2, 1 },
            { "a NaN q as 0.1", 2, 900, 6, NAN, 1, 2, 900, 6, 0.1f, 1 },
            { "a NaN type as a peak", -1, 900, 6, 2, 1, 0, 900, 6, 2, 1 },
            { "a type of 7 as a peak", 7, 900, 6, 2, 1, 0, 900, 6, 2, 1 },
            { "a NaN freq as 10 Hz", 0, NAN, 6, 2, 1, 0, 10, 6, 2, 1 },
            { "an infinite freq as 10 Hz", 1, INFINITY, 6, 2, 1, 1, 10, 6, 2, 1 },
            { "an infinite gain as 0 dB", 2, 900, -INFINITY, 2, 1, 2, 900, 0, 2, 1 },
            { "a freq of 0 as 10 Hz", 2, 0, 6, 2, 1, 2, 10, 6, 2, 1 },
            { "an infinite in as 0", 0, 900, 6, 2, INFINITY, 0, 900, 6, 2, 0 },
        };

        for (const Case &k : CASES)
        {
            const float type = k.type == -1 ? NAN : (float)k.type;
            vector<float> a, b;
            string why;

            /* `in' scales the noise, so a non-finite one is every sample. */
            if (!render1(pluginPath, eqGraph(eqNoise(k.in), type, k.freq, k.gain, k.q), "eq",
                         "out", 256, 4096, a, why) ||
                !render1(pluginPath, eqGraph(eqNoise(k.asIn), k.asType, k.asFreq, k.asGain,
                                             k.asQ), "eq", "out", 256, 4096, b, why))
            {
                fail(string("filt::eq renders ") + k.what, why);
                continue;
            }
            okOrFail(a.size() == b.size() &&
                         !memcmp(a.data(), b.data(), a.size() * sizeof(float)),
                     string("filt::eq takes ") + k.what, "");
        }
    }

    /* ---- a q or a gain that moves while freq holds still moves the band:
       a square stepping it from `at' to three times `at' an eighth of a
       second in, against the arg held at `at', alike before the step and not
       after it ---- */
    for (const char *arg : { "q", "gain" })
    {
        const float at = string(arg) == "q" ? 0.5f : 6;
        vector<NodeSpec> held = eqGraph(eqNoise(1), 0, 1000, 6, 0.5f), moving = held;
        vector<float> a, b;
        string why;

        moving[0].values = { { "type", 0 }, { "freq", 1000 },
                             { string(arg) == "q" ? "gain" : "q", string(arg) == "q" ? 6 : 0.5f } };
        moving[0].wires.push_back({ arg, "m", "out" });
        moving.push_back(specNode("sq", "osc/simple",
                                { { "freq", 4 }, { "amp", at }, { "waveform", 2 } }, {}));
        moving.push_back(specNode("m", "math/add", { { "in1", 2 * at } }, { { "in0", "sq", "out" } }));
        /* One window, since a window's start works the band out afresh
           and would hide a step the window's samples missed. */
        if (!render1(pluginPath, moving, "eq", "out", 11025, 11025, a, why) ||
            !render1(pluginPath, held, "eq", "out", 11025, 11025, b, why))
            fail(string("filt::eq renders a moving ") + arg, why);
        else
        {
            const size_t step = 5500;

            okOrFail(!memcmp(a.data(), b.data(), step * sizeof(float)) &&
                         memcmp(a.data() + step, b.data() + step,
                                (a.size() - step) * sizeof(float)),
                     string("filt::eq: a ") + arg + " that moves while freq holds still "
                     "moves the band", [&] {
                         size_t i = 0;
                         while (i < a.size() && !memcmp(&a[i], &b[i], sizeof(float)))
                             i++;
                         return "first differs at sample " + num((double)i);
                     }());
        }
    }

    /* ---- a band stopped while it rings lets go ----
       Noise through a +24 dB peak at 1 kHz for two seconds, then the noise
       gone and the freq dropped to 0 together: what is left has to die
       away rather than hold the integrators' last value as an offset. */
    {
        vector<NodeSpec> spec = {
            specNode("sq", "osc/simple",
                   { { "freq", 0.25f }, { "amp", 1 }, { "waveform", 2 } }, {}),
            specNode("off", "math/sub", { { "in0", 1 } }, { { "in1", "sq", "out" } }),
            specNode("on", "math/mul", { { "in1", 0.5f } }, { { "in0", "off", "out" } }),
            specNode("fq", "math/mul", { { "in1", 1000 } }, { { "in0", "on", "out" } }),
            specNode("nz", "osc/noise", { { "amp", 1 } }, {}),
            specNode("src", "math/mul", {}, { { "in0", "nz", "out" }, { "in1", "on", "out" } }),
            specNode("eq", "filt/eq", { { "type", 0 }, { "gain", 24 }, { "q", 0.707f } },
                   { { "in", "src", "out" }, { "freq", "fq", "out" } }),
        };
        vector<float> got;
        string why;

        if (!render1(pluginPath, spec, "eq", "out", 256, 4 * 44100, got, why))
            fail("filt::eq renders a band stopped while it rings", why);
        else
        {
            vector<float> before(got.begin() + 44100, got.begin() + 2 * 44100);
            const double was = rms(before, 0), left = rms(got, 4 * 44100 - 4410);

            okOrFail(was > 0.1 && left < was * 1e-3,
                     "filt::eq: a band stopped while it rings dies away",
                     "RMS " + num(was) + " ringing, " + num(left) + " two seconds on");
        }
    }

    /* ---- every type swept hard at both ends of q stays a number ---- */
    {
        bool good = true;
        string detail;

        for (int type = 0; type < 3; type++)
            for (float q : { 0.1f, 18.0f })
            {
                vector<NodeSpec> spec = eqGraph(eqNoise(1), (float)type, 10, 24, q);

                /* freq from -1 kHz to 0.6 of the rate at 50 Hz, past
                   both ends of its range, and gain from -24 dB to 24 at
                   7. */
                spec[0].values = { { "type", (float)type }, { "q", q } };
                spec[0].wires = { { "in", "src", "out" }, { "freq", "f", "out" },
                                  { "gain", "lg", "out" } };
                spec.push_back(specNode("lf", "osc/simple",
                                      { { "freq", 50 }, { "amp", 13730 },
                                        { "waveform", 0 } }, {}));
                spec.push_back(specNode("f", "math/add", { { "in1", 12730 } },
                                      { { "in0", "lf", "out" } }));
                spec.push_back(specNode("lg", "osc/simple",
                                      { { "freq", 7 }, { "amp", 24 }, { "waveform", 0 } }, {}));

                vector<float> got;
                string why;

                if (!render1(pluginPath, spec, "eq", "out", 256, 2 * 44100, got, why))
                {
                    good = false;
                    detail = why;
                    break;
                }
                for (size_t i = 0; i < got.size() && good; i++)
                    if (!thIsFinite(got[i]) || fabsf(got[i]) > 1000)
                    {
                        good = false;
                        detail = string(TYPES[type]) + ", q " + num(q) + ", sample " +
                                 num((double)i) + ": " + num(got[i]);
                    }
                if (type == 2 && q > 1)
                    windowsAgree(pluginPath, spec, "eq", "out",
                                 "filt::eq: the same sweep at one sample a window and "
                                 "at five hundred");
            }
        okOrFail(good, "filt::eq: swept across its whole range, finite and bounded",
                 detail);
    }
}

/* ---- fft::freeze -------------------------------------------------------- */

static const double FZ_RATE = 44100;

/* A NodeSpec keeps its names as pointers; these graphs' names are built,
   so each is kept for the life of the check, in a deque, which moves
   nothing it already holds as it grows. */
static const char *fzName (const string &name)
{
    static std::deque<string> names;

    names.push_back(name);
    return names.back().c_str();
}

/* `name' steps from 0 to 1 at `at' seconds: a saw a hundred seconds long,
   taken past its value at that moment and squared off. */
static void fzStep (vector<NodeSpec> &spec, const string &name, double at)
{
    const char *saw = fzName(name + "_saw"), *off = fzName(name + "_off");
    const char *x = fzName(name + "_x"), *step = fzName(name);

    spec.push_back(specNode(saw, "osc/simple",
                            { { "freq", 0.01f }, { "amp", 1 }, { "waveform", 1 } }, {}));
    spec.push_back(specNode(off, "math/sub", { { "in1", (float)(2 * at / 100 - 1) } },
                            { { "in0", saw, "out" } }));
    spec.push_back(specNode(x, "math/mul", { { "in1", 1e6f } }, { { "in0", off, "out" } }));
    spec.push_back(specNode(step, "math/clamp", { { "lo", 0 }, { "hi", 1 } },
                            { { "in", x, "out" } }));
}

struct FzRun
{
    float freq = 1000, freq2 = 0;   /* the sine, and what it turns to at `turn' */
    double turn = 0;
    double silence = 0;             /* the sine stops then, if not 0 */
    std::vector<std::pair<double, double>> held;    /* freeze up from, to */
    float size = 2048, random = 0, fade = 0.03f * 44100, seed = 0;
    bool fixed = false;             /* `freeze' the number freezeValue, not the steps */
    float freezeValue = 0;
    bool noise = false;
    bool constant = false;          /* the input the number `level' */
    float level = 0;
};

static vector<NodeSpec> fzGraph (const FzRun &run)
{
    vector<NodeSpec> spec;

    if (run.constant)
        spec.push_back(specNode("src0", "math/add", { { "in0", run.level }, { "in1", 0 } }, {}));
    else if (run.noise)
        spec.push_back(specNode("src0", "osc/noise", { { "amp", 0.5f } }, {}));
    else
        spec.push_back(specNode("src0", "osc/simple",
                                { { "freq", run.freq }, { "amp", 0.5f }, { "waveform", 0 } }, {}));
    string src = "src0";

    if (run.freq2 > 0)
    {
        spec.push_back(specNode("src2", "osc/simple",
                                { { "freq", run.freq2 }, { "amp", 0.5f }, { "waveform", 0 } }, {}));
        fzStep(spec, "turn", run.turn);
        spec.push_back(specNode("a", "math/sub", { { "in0", 1 } }, { { "in1", "turn", "out" } }));
        spec.push_back(specNode("a1", "math/mul", {}, { { "in0", "src0", "out" }, { "in1", "a", "out" } }));
        spec.push_back(specNode("a2", "math/mul", {}, { { "in0", "src2", "out" }, { "in1", "turn", "out" } }));
        spec.push_back(specNode("mixed", "math/add", {}, { { "in0", "a1", "out" }, { "in1", "a2", "out" } }));
        src = "mixed";
    }
    if (run.silence > 0)
    {
        fzStep(spec, "quiet", run.silence);
        spec.push_back(specNode("left", "math/sub", { { "in0", 1 } }, { { "in1", "quiet", "out" } }));
        spec.push_back(specNode("src", "math/mul", {}, { { "in0", fzName(src), "out" }, { "in1", "left", "out" } }));
    }
    else
        spec.push_back(specNode("src", "math/add", { { "in1", 0 } }, { { "in0", fzName(src), "out" } }));

    vector<Value> v = { { "size", run.size }, { "random", run.random }, { "fade", run.fade },
                        { "seed", run.seed } };
    vector<Wire> w = { { "in", "src", "out" } };

    if (run.fixed || run.held.empty())
        v.push_back({ "freeze", run.freezeValue });
    else
    {
        string sum;

        for (size_t k = 0; k < run.held.size(); k++)
        {
            const string on = "on" + std::to_string(k), off = "off" + std::to_string(k);
            const string up = "up" + std::to_string(k);

            fzStep(spec, on, run.held[k].first);
            fzStep(spec, off, run.held[k].second);
            spec.push_back(specNode(fzName(up), "math/sub", {},
                                    { { "in0", fzName(on), "out" }, { "in1", fzName(off), "out" } }));
            if (k == 0)
                sum = up;
            else
            {
                const string next = "sum" + std::to_string(k);

                spec.push_back(specNode(fzName(next), "math/add", {},
                                        { { "in0", fzName(sum), "out" }, { "in1", fzName(up), "out" } }));
                sum = next;
            }
        }
        w.push_back({ "freeze", fzName(sum), "out" });
    }
    spec.insert(spec.begin(), specNode("fz", "fft/freeze", v, w));
    return spec;
}

/* The input and the freeze's output for `run', `samples' long. */
static bool fzRender (const string &pluginPath, const FzRun &run, unsigned samples,
                      unsigned windowlen, vector<float> &in, vector<float> &out, string &why)
{
    vector<Watch> watch = { { "src", "out" }, { "fz", "out" } };
    vector< vector<float> > got;

    if (!render(pluginPath, fzGraph(run), watch, windowlen, samples, got, why))
        return false;
    in = got[0];
    out = got[1];
    return true;
}

static double fzRms (const vector<float> &v, double from, double to)
{
    double sum = 0;
    size_t a = (size_t)(from * FZ_RATE), b = std::min(v.size(), (size_t)(to * FZ_RATE));

    for (size_t i = a; i < b; i++)
        sum += (double)v[i] * v[i];
    return b > a ? sqrt(sum / (double)(b - a)) : 0;
}

/* The frequency from rising zero crossings, with the fraction between
   samples, from `from' to `to' seconds. */
static double fzFreq (const vector<float> &v, double from, double to)
{
    size_t a = (size_t)(from * FZ_RATE), b = std::min(v.size(), (size_t)(to * FZ_RATE));
    double first = -1, last = -1;
    int count = 0;

    for (size_t i = a + 1; i < b; i++)
        if (v[i - 1] < 0 && v[i] >= 0)
        {
            const double t = (double)(i - 1) + v[i - 1] / (v[i - 1] - v[i]);

            if (first < 0)
                first = t;
            else
                count++;
            last = t;
        }
    return count > 0 ? count / ((last - first) / FZ_RATE) : 0;
}

static void checkFreeze (const string &pluginPath)
{
    const double sineRms = 0.5 / sqrt(2.0);

    /* ---- not frozen, a wire ---- */
    {
        FzRun run;
        vector<float> in, out;
        string why;

        run.noise = true;
        if (!fzRender(pluginPath, run, 20000, 256, in, out, why))
            fail("fft::freeze renders", why);
        else
            okOrFail(in.size() == out.size() &&
                         !memcmp(in.data(), out.data(), in.size() * sizeof(float)),
                     "fft::freeze: not frozen, the output is the input, bit for bit", "");
    }

    /* ---- frozen while the sine goes on: the held sound continues it ---- */
    for (float size : { 256.0f, 2048.0f })
    {
        FzRun run;
        vector<float> in, out;
        string why;

        run.size = size;
        run.held = { { 0.3, 9 } };
        if (!fzRender(pluginPath, run, (unsigned)(1.0 * FZ_RATE), 256, in, out, why))
        {
            fail("fft::freeze renders a held sine", why);
            continue;
        }

        double worst = 0;

        for (size_t i = (size_t)(0.3 * FZ_RATE); i < out.size(); i++)
            worst = std::max(worst, fabs((double)out[i] - in[i]));
        /* A 256-point frame leaks a 1 kHz sine's negative frequency into its
           own bins, 0.06 dB of it; a frame a sample out of place is 0.07
           out. */
        okOrFail(worst < (size < 1000 ? 1e-2 : 1e-3),
                 "fft::freeze at " + num(size) + ": a steady sine frozen goes on as "
                 "itself, through the fade and after",
                 "worst " + num(worst));
    }

    /* ---- frozen and then silenced: the level held, at each random ---- */
    for (float size : { 256.0f, 2048.0f })
        for (float r : { 0.0f, 0.5f, 1.0f })
        {
            FzRun run;
            vector<float> in, out;
            string why;

            run.size = size;
            run.random = r;
            run.held = { { 0.3, 9 } };
            run.silence = 0.31;
            if (!fzRender(pluginPath, run, (unsigned)(2.6 * FZ_RATE), 256, in, out, why))
            {
                fail("fft::freeze renders a held sine silenced", why);
                continue;
            }

            const double db = 20 * log10(fzRms(out, 0.5, 2.5) / sineRms);
            const double f = fzFreq(out, 0.5, 2.5);
            const bool good = fabs(db) < (r == 0 ? 0.5 : 1.5) &&
                              (r > 0 || fabs(f / 1000 - 1) < 1e-3);

            okOrFail(good, "fft::freeze at " + num(size) + ", random " + num(r) +
                               ": the sine held at its level" +
                               (r == 0 ? " and its frequency" : ""),
                     num(db) + " dB, " + num(f) + " Hz");
        }

    /* ---- noise at random 1 held at its level too ---- */
    {
        FzRun run;
        vector<float> in, out;
        string why;

        run.noise = true;
        run.random = 1;
        run.held = { { 0.3, 9 } };
        run.silence = 0.31;
        if (!fzRender(pluginPath, run, (unsigned)(2.6 * FZ_RATE), 256, in, out, why))
            fail("fft::freeze renders held noise", why);
        else
        {
            const double db = 20 * log10(fzRms(out, 0.5, 2.5) / fzRms(in, 0, 0.3));

            okOrFail(fabs(db) < 1.5, "fft::freeze at random 1: noise held at its level",
                     num(db) + " dB");
        }
    }

    const auto same = [](const vector<float> &a, const vector<float> &b, size_t from, size_t to) {
        to = std::min(to, std::min(a.size(), b.size()));
        return from < to && !memcmp(a.data() + from, b.data() + from, (to - from) * sizeof(float));
    };

    /* ---- held a minute, as it was held at first ---- */
    {
        FzRun run;
        vector<float> in, out;
        string why;

        run.held = { { 0.3, 99 } };
        run.silence = 0.31;
        if (!fzRender(pluginPath, run, (unsigned)(60 * FZ_RATE), 256, in, out, why))
            fail("fft::freeze renders a minute", why);
        else
        {
            const double db = 20 * log10(fzRms(out, 59, 60) / fzRms(out, 1, 2));

            okOrFail(fabs(db) < 0.1, "fft::freeze: a minute's freeze ends at the level it began",
                     num(db) + " dB");
        }
    }

    /* ---- released, the input again, bit for bit ---- */
    {
        FzRun run;
        vector<float> in, out;
        string why;

        run.held = { { 0.3, 0.8 } };
        if (!fzRender(pluginPath, run, (unsigned)(1.2 * FZ_RATE), 256, in, out, why))
            fail("fft::freeze renders a release", why);
        else
            okOrFail(same(in, out, (size_t)(0.84 * FZ_RATE), out.size()),
                     "fft::freeze: once the fade back is done, the output is the input, bit "
                     "for bit", "");
    }

    /* ---- a second capture holds what played then; a fall and a rise in
       the fade in keep what is held ---- */
    {
        FzRun again, flick;
        vector<float> in, out, in2, out2;
        string why;

        again.freq2 = 1500;
        again.turn = 0.9;
        again.held = { { 0.3, 0.6 }, { 1.3, 9 } };
        again.silence = 1.31;
        /* Up at 0.3 s and the fade a fifth in by 0.33, down then and up
           again at 0.335, well before the fade back reaches dry; the sine
           is 1.5 kHz from 0.305, so a second capture would hold that. */
        flick.freq2 = 1500;
        flick.turn = 0.305;
        flick.fade = 0.1f * (float)FZ_RATE;
        flick.held = { { 0.3, 0.33 }, { 0.335, 9 } };
        flick.silence = 0.34;
        if (!fzRender(pluginPath, again, (unsigned)(2.6 * FZ_RATE), 256, in, out, why) ||
            !fzRender(pluginPath, flick, (unsigned)(2.6 * FZ_RATE), 256, in2, out2, why))
            fail("fft::freeze renders two captures", why);
        else
        {
            const double f = fzFreq(out, 1.6, 2.5), f2 = fzFreq(out2, 0.6, 2.5);

            okOrFail(fabs(f / 1500 - 1) < 1e-3,
                     "fft::freeze: frozen again after a release, it holds the new sound",
                     num(f) + " Hz");
            okOrFail(fabs(f2 / 1000 - 1) < 1e-3,
                     "fft::freeze: let go and frozen again inside the fade, it keeps what it "
                     "held", num(f2) + " Hz");
        }
    }

    /* ---- frozen from the first sample: a silence, held ---- */
    {
        FzRun run;
        vector<float> in, out;
        string why;

        run.fixed = true;
        run.freezeValue = 1;
        if (!fzRender(pluginPath, run, (unsigned)(0.5 * FZ_RATE), 256, in, out, why))
            fail("fft::freeze renders a freeze from the first sample", why);
        else
            okOrFail(fzRms(out, 0.1, 0.5) == 0 && fzRms(in, 0.1, 0.5) > 0.3,
                     "fft::freeze: frozen from the first sample, it holds the silence there "
                     "was", "");
    }

    /* ---- a seed is its own shimmer, and the same one twice ---- */
    {
        FzRun run;
        vector<float> in, a, b, c;
        string why;

        run.random = 1;
        run.held = { { 0.3, 9 } };
        bool good = fzRender(pluginPath, run, (unsigned)(1.0 * FZ_RATE), 256, in, a, why) &&
                    fzRender(pluginPath, run, (unsigned)(1.0 * FZ_RATE), 256, in, b, why);

        run.seed = 1;
        good = good && fzRender(pluginPath, run, (unsigned)(1.0 * FZ_RATE), 256, in, c, why);
        if (!good)
            fail("fft::freeze renders its seeds", why);
        else
            okOrFail(same(a, b, 0, a.size()) && !same(a, c, (size_t)(0.5 * FZ_RATE), a.size()),
                     "fft::freeze: one seed renders the same twice, another differently", "");
    }

    /* ---- a size changed while frozen waits for the next capture, and a
       fall before the frozen sound starts leaves the input alone ---- */
    {
        FzRun run, quick;
        vector<float> in, a, b;
        string why;

        run.held = { { 0.3, 9 } };
        run.silence = 0.31;
        quick.held = { { 0.3, 0.3 + 100 / FZ_RATE } };

        vector<NodeSpec> moved = fzGraph(run);

        /* size 2048, and 256 from 0.35 s */
        fzStep(moved, "resize", 0.35);
        moved.push_back(specNode("sz", "math/mul", { { "in1", -1792 } }, { { "in0", "resize", "out" } }));
        moved.push_back(specNode("sz2", "math/add", { { "in1", 2048 } }, { { "in0", "sz", "out" } }));
        for (Value &v : moved[0].values)
            if (string(v.arg) == "size")
                v.arg = "unused";
        moved[0].wires.push_back({ "size", "sz2", "out" });

        if (!render1(pluginPath, moved, "fz", "out", 256, (unsigned)(0.8 * FZ_RATE), a, why) ||
            !render1(pluginPath, fzGraph(run), "fz", "out", 256, (unsigned)(0.8 * FZ_RATE), b, why))
            fail("fft::freeze renders a size changed while frozen", why);
        else
            okOrFail(same(a, b, 0, a.size()),
                     "fft::freeze: a size changed while frozen waits for the next capture", "");

        if (!fzRender(pluginPath, quick, (unsigned)(0.5 * FZ_RATE), 256, in, a, why))
            fail("fft::freeze renders a freeze let go at once", why);
        else
            okOrFail(same(in, a, 0, in.size()),
                     "fft::freeze: let go before the frozen sound starts, the input is "
                     "untouched", "");
    }

    /* ---- a fall before the frozen sound starts drops the capture, and a
       rise soon after captures once a hop has passed since the first:
       as if it had risen then and only then ---- */
    {
        const double at = 0.3, hopS = 64 / FZ_RATE;
        FzRun twice, once;
        vector<float> in, a, b;
        string why;

        twice.size = once.size = 256;
        twice.held = { { at, at + 10 / FZ_RATE }, { at + 40 / FZ_RATE, 9 } };
        once.held = { { at + hopS, 9 } };
        if (!fzRender(pluginPath, twice, (unsigned)(0.5 * FZ_RATE), 256, in, a, why) ||
            !fzRender(pluginPath, once, (unsigned)(0.5 * FZ_RATE), 256, in, b, why))
            fail("fft::freeze renders a capture dropped and taken again", why);
        else
            okOrFail(same(a, b, 0, a.size()),
                     "fft::freeze: let go in the hop after a capture and frozen again, it "
                     "captures afresh a hop after the first", "");
    }

    /* ---- a capture and a release at any window length ---- */
    {
        FzRun run;

        run.size = 256;
        run.random = 0.5f;
        run.fade = 100;
        run.held = { { 500 / FZ_RATE, 1500 / FZ_RATE } };
        windowsAgree(pluginPath, fzGraph(run), "fz", "out",
                     "fft::freeze: a capture and a release the same at one sample a window and "
                     "at five hundred");
    }

    /* ---- what it makes of a value it cannot use: the value it stands
       for ---- */
    {
        struct Case { const char *what; FzRun a, b; };
        FzRun held, nanFreeze, zeroFreeze;

        held.held = { { 0.1, 9 } };
        nanFreeze.fixed = zeroFreeze.fixed = true;
        nanFreeze.freezeValue = NAN;

        vector<Case> cases;
        const auto with = [&](FzRun r, auto set) { set(r); return r; };

        cases.push_back({ "a NaN freeze as 0", nanFreeze, zeroFreeze });
        cases.push_back({ "an infinite freeze as 0",
                          with(nanFreeze, [](FzRun &r) { r.freezeValue = INFINITY; }), zeroFreeze });
        cases.push_back({ "a NaN random as 0", with(held, [](FzRun &r) { r.random = NAN; }), held });
        cases.push_back({ "a NaN size as 2048", with(held, [](FzRun &r) { r.size = NAN; }),
                          with(held, [](FzRun &r) { r.size = 2048; }) });
        cases.push_back({ "a size of 0 as 2048", with(held, [](FzRun &r) { r.size = 0; }),
                          with(held, [](FzRun &r) { r.size = 2048; }) });
        cases.push_back({ "a size of 100000 as 4096", with(held, [](FzRun &r) { r.size = 100000; }),
                          with(held, [](FzRun &r) { r.size = 4096; }) });
        cases.push_back({ "a size of 300 as 256", with(held, [](FzRun &r) { r.size = 300; }),
                          with(held, [](FzRun &r) { r.size = 256; }) });
        cases.push_back({ "a NaN fade as a hop", with(held, [](FzRun &r) { r.fade = NAN; }),
                          with(held, [](FzRun &r) { r.fade = 512; }) });
        cases.push_back({ "a NaN seed as 0", with(held, [](FzRun &r) { r.seed = NAN; r.random = 1; }),
                          with(held, [](FzRun &r) { r.random = 1; }) });
        cases.push_back({ "an infinite in as 0",
                          with(held, [](FzRun &r) { r.constant = true; r.level = INFINITY; }),
                          with(held, [](FzRun &r) { r.constant = true; r.level = 0; }) });

        /* And the ends of the range are sizes of their own, not 2048 again. */
        for (float size : { 256.0f, 4096.0f })
        {
            vector<float> in, a, b;
            string why;
            FzRun at = held, mid = held;

            at.size = size;
            mid.size = 2048;
            at.silence = mid.silence = 0.11;
            if (!fzRender(pluginPath, at, (unsigned)(0.4 * FZ_RATE), 256, in, a, why) ||
                !fzRender(pluginPath, mid, (unsigned)(0.4 * FZ_RATE), 256, in, b, why))
                fail("fft::freeze renders its sizes", why);
            else
                okOrFail(!same(a, b, (size_t)(0.2 * FZ_RATE), a.size()),
                         "fft::freeze: a size of " + num(size) + " is its own, not 2048", "");
        }

        for (const Case &k : cases)
        {
            vector<float> in, a, b;
            string why;

            if (!fzRender(pluginPath, k.a, (unsigned)(0.4 * FZ_RATE), 256, in, a, why) ||
                !fzRender(pluginPath, k.b, (unsigned)(0.4 * FZ_RATE), 256, in, b, why))
                fail(string("fft::freeze renders ") + k.what, why);
            else
                okOrFail(same(a, b, 0, a.size()), string("fft::freeze takes ") + k.what, "");
        }
    }
}

/* ---- fft::blur ---------------------------------------------------------- */

struct BlRun
{
    enum Source { SINE, SWITCH, NOISE, CLICK } source = NOISE;
    double at = 2;                  /* the switch or the click, in seconds */
    float size = 2048, blur = 0, random = 0, mix = 1, seed = 0;
    float level = 0;                /* for a constant input */
    bool constant = false;
    bool resize = false;            /* size 2048, then 256 from 0.1 s */
};

static vector<NodeSpec> blGraph (const BlRun &run)
{
    vector<NodeSpec> spec;

    if (run.constant)
        spec.push_back(specNode("src", "math/add", { { "in0", run.level }, { "in1", 0 } }, {}));
    else if (run.source == BlRun::NOISE)
    {
        spec.push_back(specNode("nz", "osc/noise", { { "amp", 0.5f } }, {}));
        spec.push_back(specNode("src", "math/add", { { "in1", 0 } }, { { "in0", "nz", "out" } }));
    }
    else if (run.source == BlRun::CLICK)
    {
        /* Twenty samples of full scale at `at', in silence. */
        fzStep(spec, "clickon", run.at);
        fzStep(spec, "clickoff", run.at + 20 / FZ_RATE);
        spec.push_back(specNode("src", "math/sub", {},
                                { { "in0", "clickon", "out" }, { "in1", "clickoff", "out" } }));
    }
    else
    {
        FzRun sine;

        sine.freq = 1000;
        sine.freq2 = run.source == BlRun::SWITCH ? 1500 : 0;
        sine.turn = run.at;
        for (NodeSpec &n : fzGraph(sine))
            if (string(n.name) != "fz")
                spec.push_back(n);
    }

    vector<Value> v = { { "blur", run.blur }, { "random", run.random }, { "mix", run.mix },
                        { "seed", run.seed } };
    vector<Wire> w = { { "in", "src", "out" } };

    if (run.resize)
    {
        fzStep(spec, "resize", 0.1);
        spec.push_back(specNode("sz", "math/mul", { { "in1", -1792 } }, { { "in0", "resize", "out" } }));
        spec.push_back(specNode("sz2", "math/add", { { "in1", 2048 } }, { { "in0", "sz", "out" } }));
        w.push_back({ "size", "sz2", "out" });
    }
    else
        v.push_back({ "size", run.size });
    spec.insert(spec.begin(), specNode("bl", "fft/blur", v, w));
    return spec;
}

static bool blRender (const string &pluginPath, const BlRun &run, double seconds,
                      unsigned windowlen, vector<float> &in, vector<float> &out, string &why)
{
    vector<Watch> watch = { { "src", "out" }, { "bl", "out" } };
    vector< vector<float> > got;

    if (!render(pluginPath, blGraph(run), watch, windowlen, (unsigned)(seconds * FZ_RATE), got,
                why))
        return false;
    in = got[0];
    out = got[1];
    return true;
}

/* A sine's amplitude at `freq' over `len' seconds from `from'. */
static double blAt (const vector<float> &v, double freq, double from, double len)
{
    const size_t a = (size_t)(from * FZ_RATE), b = std::min(v.size(), (size_t)((from + len) * FZ_RATE));
    double c = 0, s = 0;

    for (size_t i = a; i < b; i++)
    {
        const double ph = 2 * M_PI * freq * (double)i / FZ_RATE;

        c += v[i] * cos(ph);
        s += v[i] * sin(ph);
    }
    return b > a ? 2 * hypot(c, s) / (double)(b - a) : 0;
}

static void checkBlur (const string &pluginPath)
{
    const auto same = [](const vector<float> &a, const vector<float> &b, size_t from, size_t to) {
        to = std::min(to, std::min(a.size(), b.size()));
        return from < to && !memcmp(a.data() + from, b.data() + from, (to - from) * sizeof(float));
    };
    const double late = 2048 / FZ_RATE;

    /* ---- at blur 0 the input a frame late, and at mix 0 the input a
       frame late exactly ---- */
    {
        BlRun run, dry;
        vector<float> in, out, in2, out2;
        string why;

        dry.blur = 0.3f * (float)FZ_RATE;
        dry.mix = 0;
        if (!blRender(pluginPath, run, 1, 256, in, out, why) ||
            !blRender(pluginPath, dry, 1, 256, in2, out2, why))
            fail("fft::blur renders", why);
        else
        {
            double worst = 0;
            bool exact = true;

            for (size_t i = 2048; i < out.size(); i++)
            {
                worst = std::max(worst, fabs((double)out[i] - in[i - 2048]));
                exact = exact && !memcmp(&out2[i], &in2[i - 2048], sizeof(float));
            }
            okOrFail(worst < 1e-5, "fft::blur: at blur 0, the input a frame late",
                     "worst " + num(worst));
            okOrFail(exact, "fft::blur: at mix 0, the input a frame late, bit for bit", "");
        }

        /* And between, the blend of the two ends, off the middle so that
           which end is which shows. */
        BlRun wet = dry, half = dry;
        vector<float> in3, out3, in4, out4;

        wet.mix = 1;
        half.mix = 0.25f;
        if (!blRender(pluginPath, wet, 1, 256, in3, out3, why) ||
            !blRender(pluginPath, half, 1, 256, in4, out4, why))
            fail("fft::blur renders a blend", why);
        else
        {
            double worst = 0;

            for (size_t i = 0; i < out4.size(); i++)
                worst = std::max(worst, fabs((double)out4[i] - (0.75 * out2[i] + 0.25 * out3[i])));
            okOrFail(worst < 1e-6, "fft::blur: at mix 0.25, a quarter the blurred and the rest "
                                   "the input a frame late", "worst " + num(worst));
        }
    }

    /* ---- a sine that stops fades out over `blur', as itself at random 0 ---- */
    {
        BlRun run;
        vector<float> in, out;
        string why;

        run.source = BlRun::SWITCH;
        run.at = 2;
        run.blur = 0.5f * (float)FZ_RATE;
        if (!blRender(pluginPath, run, 3.2 + 0.1, 256, in, out, why))
            fail("fft::blur renders a sine that stops", why);
        else
        {
            /* From a little under the sine -- the edges of its lobe learn
               their turns in the frames where it stops -- and then at the
               blur's time constant. */
            /* Every tenth of a second for a second, against e^(-t / blur):
               a partial whose bins turned each their own way would beat,
               dipping and coming back, rather than fall. */
            const double t = 2 + late, before = blAt(out, 1000, t - 0.15, 0.05);
            double lo = 1e9, hi = 0;

            for (double d = 0.1; d < 1.05; d += 0.1)
            {
                const double rel = blAt(out, 1000, t + d, 0.05) / before / exp(-(d + 0.025) / 0.5);

                /* A silent output is 0 / 0, which min and max would skip. */
                lo = std::isfinite(rel) ? std::min(lo, rel) : 0;
                hi = std::max(hi, rel);
            }
            okOrFail(lo > 0.5 && hi / lo < 1.41,
                     "fft::blur at random 0: a sine that stops fades over blur's time "
                     "constant, steadily",
                     "against e^(-t/blur), from " + num(lo) + " to " + num(hi) + " of the sine");
        }
    }

    /* ---- a click leaves a tail at random 1 ---- */
    {
        BlRun run;
        vector<float> in, out;
        string why;

        run.source = BlRun::CLICK;
        run.at = 1;
        run.blur = 0.3f * (float)FZ_RATE;
        run.random = 1;
        if (!blRender(pluginPath, run, 2, 256, in, out, why))
            fail("fft::blur renders a click", why);
        else
        {
            const double t = 1 + late, first = fzRms(out, t, t + 0.05);
            const double then = fzRms(out, t + 0.1, t + 0.2);

            okOrFail(first > 0 && then > 0.2 * first,
                     "fft::blur at random 1: a click leaves a tail",
                     "RMS " + num(then) + " a tenth of a second on, against " + num(first) +
                         " in the first twentieth");
        }
    }

    /* ---- steady noise under a long blur keeps its level ---- */
    for (float r : { 0.0f, 0.5f, 1.0f })
    {
        BlRun run;
        vector<float> in, out;
        string why;

        run.blur = 0.5f * (float)FZ_RATE;
        run.random = r;
        if (!blRender(pluginPath, run, 5, 256, in, out, why))
            fail("fft::blur renders noise", why);
        else
        {
            const double db = 20 * log10(fzRms(out, 3, 5) / fzRms(in, 3, 5));

            okOrFail(fabs(db) < 2, "fft::blur at random " + num(r) +
                                       ": steady noise under a long blur keeps its level",
                     num(db) + " dB");
        }
    }

    /* ---- at any window length ---- */
    {
        BlRun run;

        run.size = 256;
        run.blur = 1000;
        run.random = 0.5f;
        windowsAgree(pluginPath, blGraph(run), "bl", "out",
                     "fft::blur: the same at one sample a window and at five hundred");
    }

    /* ---- what it makes of a value it cannot use ---- */
    {
        struct Case { const char *what; BlRun a, b; };
        BlRun base;
        const auto with = [&](BlRun r, auto set) { set(r); return r; };

        base.blur = 0.2f * (float)FZ_RATE;
        base.random = 0.5f;
        const vector<Case> cases = {
            { "a NaN blur as 0", with(base, [](BlRun &r) { r.blur = NAN; }),
              with(base, [](BlRun &r) { r.blur = 0; }) },
            { "a NaN random as 0", with(base, [](BlRun &r) { r.random = NAN; }),
              with(base, [](BlRun &r) { r.random = 0; }) },
            { "a NaN mix as 0", with(base, [](BlRun &r) { r.mix = NAN; }),
              with(base, [](BlRun &r) { r.mix = 0; }) },
            { "a NaN size as 2048", with(base, [](BlRun &r) { r.size = NAN; }),
              with(base, [](BlRun &r) { r.size = 2048; }) },
            { "a size changed while it runs as the size it started with",
              with(base, [](BlRun &r) { r.resize = true; }), base },
            { "a NaN seed as 0", with(base, [](BlRun &r) { r.seed = NAN; }), base },
            { "an infinite in as 0", with(base, [](BlRun &r) { r.constant = true; r.level = INFINITY; }),
              with(base, [](BlRun &r) { r.constant = true; r.level = 0; }) },
        };

        for (const Case &k : cases)
        {
            vector<float> in, a, b;
            string why;

            if (!blRender(pluginPath, k.a, 0.5, 256, in, a, why) ||
                !blRender(pluginPath, k.b, 0.5, 256, in, b, why))
                fail(string("fft::blur renders ") + k.what, why);
            else
                okOrFail(same(a, b, 0, a.size()), string("fft::blur takes ") + k.what, "");
        }
    }
}

/* ---- fft::gate ---------------------------------------------------------- */

struct GtRun
{
    float sine = 0.5f, noise = 0.06f;   /* a 1 kHz sine, and white noise 20 dB under it */
    float sine2 = 0;                    /* a 3 kHz sine */
    double onset = 0;                   /* silence until then, in seconds */
    double stop = 0;                    /* the 1 kHz sine stops then, if not 0 */
    float size = 2048, thresh = -30, invert = 0, smooth = 0, mix = 1;
    bool constant = false;              /* the input the number `level' */
    float level = 0;
    bool resize = false;                /* size 2048, then 256 from 0.1 s */
};

static vector<NodeSpec> gtGraph (const GtRun &run)
{
    vector<NodeSpec> spec;

    if (run.constant)
        spec.push_back(specNode("src", "math/add", { { "in0", run.level }, { "in1", 0 } }, {}));
    else
    {
        spec.push_back(specNode("sn", "osc/simple",
                                { { "freq", 1000 }, { "amp", run.sine }, { "waveform", 0 } }, {}));
        if (run.stop > 0)
        {
            spec.back().name = "sn0";
            fzStep(spec, "off", run.stop);
            spec.push_back(specNode("left", "math/sub", { { "in0", 1 } }, { { "in1", "off", "out" } }));
            spec.push_back(specNode("sn", "math/mul", {}, { { "in0", "sn0", "out" }, { "in1", "left", "out" } }));
        }

        /* Each only when asked for: an osc's amp of 0 is its default, full scale. */
        string sum = "sn";

        if (run.sine2 != 0)
        {
            spec.push_back(specNode("sn2", "osc/simple",
                                    { { "freq", 3000 }, { "amp", run.sine2 }, { "waveform", 0 } }, {}));
            spec.push_back(specNode("s3", "math/add", {}, { { "in0", "sn", "out" }, { "in1", "sn2", "out" } }));
            sum = "s3";
        }
        if (run.noise != 0)
        {
            spec.push_back(specNode("nz", "osc/noise", { { "amp", run.noise } }, {}));
            spec.push_back(specNode("src", "math/add", {},
                                    { { "in0", fzName(sum), "out" }, { "in1", "nz", "out" } }));
        }
        else
            spec.push_back(specNode("src", "math/add", { { "in1", 0 } }, { { "in0", fzName(sum), "out" } }));
        if (run.onset > 0)
        {
            spec.back().name = "loud";
            fzStep(spec, "on", run.onset);
            spec.push_back(specNode("src", "math/mul", {}, { { "in0", "loud", "out" }, { "in1", "on", "out" } }));
        }
    }

    vector<Value> v = { { "thresh", run.thresh }, { "invert", run.invert }, { "smooth", run.smooth },
                        { "mix", run.mix } };
    vector<Wire> w = { { "in", "src", "out" } };

    if (run.resize)
    {
        fzStep(spec, "resize", 0.1);
        spec.push_back(specNode("sz", "math/mul", { { "in1", -1792 } }, { { "in0", "resize", "out" } }));
        spec.push_back(specNode("sz2", "math/add", { { "in1", 2048 } }, { { "in0", "sz", "out" } }));
        w.push_back({ "size", "sz2", "out" });
    }
    else
        v.push_back({ "size", run.size });
    spec.insert(spec.begin(), specNode("gt", "fft/gate", v, w));
    return spec;
}

static bool gtRender (const string &pluginPath, const GtRun &run, double seconds,
                      unsigned windowlen, vector<float> &in, vector<float> &out, string &why)
{
    vector<Watch> watch = { { "src", "out" }, { "gt", "out" } };
    vector< vector<float> > got;

    if (!render(pluginPath, gtGraph(run), watch, windowlen, (unsigned)(seconds * FZ_RATE), got,
                why))
        return false;
    in = got[0];
    out = got[1];
    return true;
}

/* The 1 kHz sine's level and everything else's, in dB, from `from' to `to'
   seconds: the power at 1 kHz, and the rest of the power. */
static void gtLevels (const vector<float> &v, double from, double to, double &sine, double &rest)
{
    const double amp = blAt(v, 1000, from, to - from), all = fzRms(v, from, to);
    const double p = amp * amp / 2;

    sine = 10 * log10(p);
    rest = 10 * log10(std::max(all * all - p, 1e-20));
}

static void checkGate (const string &pluginPath)
{
    const auto same = [](const vector<float> &a, const vector<float> &b, size_t from, size_t to) {
        to = std::min(to, std::min(a.size(), b.size()));
        return from < to && !memcmp(a.data() + from, b.data() + from, (to - from) * sizeof(float));
    };
    const double late = 2048 / FZ_RATE;

    /* ---- at -90 dB the input a frame late, and at mix 0 the input a frame
       late exactly ---- */
    {
        GtRun run, dry;
        vector<float> in, out, in2, out2;
        string why;

        run.thresh = -90;
        dry.mix = 0;
        if (!gtRender(pluginPath, run, 1, 256, in, out, why) ||
            !gtRender(pluginPath, dry, 1, 256, in2, out2, why))
            fail("fft::gate renders", why);
        else
        {
            double worst = 0;
            bool exact = true;

            for (size_t i = 2048; i < out.size(); i++)
            {
                worst = std::max(worst, fabs((double)out[i] - in[i - 2048]));
                exact = exact && !memcmp(&out2[i], &in2[i - 2048], sizeof(float));
            }
            okOrFail(worst < 1e-5, "fft::gate: at -90 dB, the input a frame late",
                     "worst " + num(worst));
            okOrFail(exact, "fft::gate: at mix 0, the input a frame late, bit for bit", "");
        }

        /* And between, the blend of the two ends, off the middle so that
           which end is which shows. */
        GtRun wet = dry, part = dry;
        vector<float> in3, out3, in4, out4;

        wet.mix = 1;
        part.mix = 0.25f;
        if (!gtRender(pluginPath, wet, 1, 256, in3, out3, why) ||
            !gtRender(pluginPath, part, 1, 256, in4, out4, why))
            fail("fft::gate renders a blend", why);
        else
        {
            double worst = 0;

            for (size_t i = 0; i < out4.size(); i++)
                worst = std::max(worst, fabs((double)out4[i] - (0.75 * out2[i] + 0.25 * out3[i])));
            okOrFail(worst < 1e-6, "fft::gate: at mix 0.25, a quarter the gated and the rest "
                                   "the input a frame late", "worst " + num(worst));
        }
    }

    /* ---- a sine over noise: the gate keeps the sine and takes the noise,
       and inverted takes the sine and keeps the noise ---- */
    for (float inv : { 0.0f, 1.0f })
    {
        GtRun run;
        vector<float> in, out;
        string why;

        run.invert = inv;
        if (!gtRender(pluginPath, run, 2, 256, in, out, why))
            fail("fft::gate renders a sine over noise", why);
        else
        {
            double si, ri, so, ro;

            gtLevels(in, 0.5, 1.5, si, ri);
            gtLevels(out, 0.5 + late, 1.5 + late, so, ro);
            if (inv == 0)
                okOrFail(fabs(so - si) < 1 && ro < ri - 15,
                         "fft::gate at -30 dB: a sine over noise keeps the sine and loses the "
                         "noise",
                         "sine " + num(so - si) + " dB, noise " + num(ro - ri) + " dB");
            else
                okOrFail(so < si - 30 && fabs(ro - ri) < 2,
                         "fft::gate inverted: a sine over noise loses the sine and keeps the "
                         "noise",
                         "sine " + num(so - si) + " dB, noise " + num(ro - ri) + " dB");
        }
    }

    /* ---- thresh in dB: a partial 20 dB under the loudest passes at -30
       and not at -10 ---- */
    for (float t : { -30.0f, -10.0f })
    {
        GtRun run;
        vector<float> in, out;
        string why;

        run.noise = 0;
        run.sine2 = 0.05f;
        run.thresh = t;
        if (!gtRender(pluginPath, run, 2, 256, in, out, why))
            fail("fft::gate renders two sines", why);
        else
        {
            const double db = 20 * log10(blAt(out, 3000, 0.5 + late, 1) / blAt(in, 3000, 0.5, 1));

            okOrFail(t == -30 ? fabs(db) < 1 : db < -30,
                     "fft::gate at " + num(t) + " dB: a partial 20 dB under the loudest " +
                         (t == -30 ? "passes" : "does not"),
                     num(db) + " dB");
        }
    }

    /* ---- a gain moves over `smooth' as a one-pole: shutting, a bin's
       noise one time constant on is 1/e of it, -8.7 dB. From open at the
       start, after silence, and after silence inverted, where a silent
       frame shutting every bin would show. ---- */
    struct Smoothed { const char *what; double onset; float invert; };

    for (const Smoothed &c : { Smoothed { "from a fresh state", 0, 0 },
                               Smoothed { "after silence", 1, 0 },
                               Smoothed { "after silence, inverted", 1, 1 } })
    {
        GtRun run;
        vector<float> in, out;
        string why;

        run.smooth = 0.5f * (float)FZ_RATE;
        run.onset = c.onset;
        run.invert = c.invert;
        if (!gtRender(pluginPath, run, c.onset + 4, 256, in, out, why))
            fail("fft::gate renders a smoothed gate", why);
        else
        {
            const double t = c.onset + late;
            double si, ri, s1, r1, s2, r2, s3, r3;

            gtLevels(in, c.onset + 0.5, c.onset + 3.5, si, ri);
            gtLevels(out, t, t + 0.1, s1, r1);
            gtLevels(out, t + 0.475, t + 0.525, s2, r2);
            gtLevels(out, t + 3, t + 3.5, s3, r3);
            okOrFail(fabs(r1 - ri) < 3 &&
                     (c.invert ? fabs(r3 - ri) < 2 : fabs(r2 - ri + 8.7) < 2 && r3 < ri - 15),
                     string("fft::gate: a smoothed gate starts open ") + c.what +
                         (c.invert ? ", and the noise stays" : ", and shuts over `smooth'"),
                     "noise " + num(r1 - ri) + " dB at first, " + num(r2 - ri) + " dB at 0.5 s, " +
                         num(r3 - ri) + " dB 3 s on");
        }
    }

    /* ---- and opens over it: once the sine stops, the noise is the
       loudest, and its bins come back to 1 - 1/e, -4 dB, one time
       constant on ---- */
    {
        GtRun run;
        vector<float> in, out;
        string why;

        run.smooth = 0.5f * (float)FZ_RATE;
        run.stop = 3;
        if (!gtRender(pluginPath, run, 5, 256, in, out, why))
            fail("fft::gate renders a sine that stops", why);
        else
        {
            const double t = 3 + late;
            double si, ri, s1, r1, s2, r2;

            gtLevels(in, 3.5, 5, si, ri);
            gtLevels(out, t + 0.05, t + 0.1, s1, r1);
            gtLevels(out, t + 0.475, t + 0.525, s2, r2);
            okOrFail(r1 < ri - 8 && fabs(r2 - ri + 4) < 2,
                     "fft::gate: shut bins open over `smooth' when the loudest stops",
                     "noise " + num(r1 - ri) + " dB at first, " + num(r2 - ri) + " dB at 0.5 s");
        }
    }

    /* ---- at any window length ---- */
    {
        GtRun run;

        run.size = 256;
        run.smooth = 1000;
        windowsAgree(pluginPath, gtGraph(run), "gt", "out",
                     "fft::gate: the same at one sample a window and at five hundred");
    }

    /* ---- what it makes of a value it cannot use ---- */
    {
        struct Case { const char *what; GtRun a, b; };
        GtRun base;
        const auto with = [&](GtRun r, auto set) { set(r); return r; };

        base.smooth = 0.05f * (float)FZ_RATE;
        const vector<Case> cases = {
            { "a NaN thresh as -30", with(base, [](GtRun &r) { r.thresh = NAN; }), base },
            { "a thresh of 0 as -30", with(base, [](GtRun &r) { r.thresh = 0; }), base },
            { "a NaN invert as off", with(base, [](GtRun &r) { r.invert = NAN; }), base },
            { "a NaN smooth as 0", with(base, [](GtRun &r) { r.smooth = NAN; }),
              with(base, [](GtRun &r) { r.smooth = 0; }) },
            { "a NaN mix as 0", with(base, [](GtRun &r) { r.mix = NAN; }),
              with(base, [](GtRun &r) { r.mix = 0; }) },
            { "a NaN size as 2048", with(base, [](GtRun &r) { r.size = NAN; }), base },
            { "a size changed while it runs as the size it started with",
              with(base, [](GtRun &r) { r.resize = true; }), base },
            { "an infinite in as 0", with(base, [](GtRun &r) { r.constant = true; r.level = INFINITY; }),
              with(base, [](GtRun &r) { r.constant = true; r.level = 0; }) },
        };

        for (const Case &k : cases)
        {
            vector<float> in, a, b;
            string why;

            if (!gtRender(pluginPath, k.a, 0.5, 256, in, a, why) ||
                !gtRender(pluginPath, k.b, 0.5, 256, in, b, why))
                fail(string("fft::gate renders ") + k.what, why);
            else
                okOrFail(same(a, b, 0, a.size()), string("fft::gate takes ") + k.what, "");
        }
    }
}

/* ---- the fft nodes' `play' --------------------------------------------- */

/* `spec''s source, `src', scaled by `gain' and, from `stop' seconds if
   not 0, silent. */
static void fpQuiet (vector<NodeSpec> &spec, float gain, double stop)
{
    for (NodeSpec &n : spec)
        if (string(n.name) == "src")
            n.name = "loud";

    string from = "loud";

    if (stop > 0)
    {
        fzStep(spec, "fpstop", stop);
        spec.push_back(specNode("fpleft", "math/sub", { { "in0", 1 } }, { { "in1", "fpstop", "out" } }));
        spec.push_back(specNode("fpcut", "math/mul", {}, { { "in0", "loud", "out" }, { "in1", "fpleft", "out" } }));
        from = "fpcut";
    }
    spec.push_back(specNode("src", "math/mul", { { "in1", gain } }, { { "in0", fzName(from), "out" } }));
}

/* Samples heard, over 1e-4, while `play' is 0. */
static long fpUnheld (const vector<float> &out, const vector<float> &play)
{
    long n = 0;

    for (size_t i = 0; i < out.size(); i++)
        if (play[i] == 0 && fabsf(out[i]) > 1e-4f)
            n++;
    return n;
}

/* The last sample `play' is 1 in, or -1. */
static long fpLast (const vector<float> &play)
{
    for (size_t i = play.size(); i-- > 0;)
        if (play[i] != 0)
            return (long)i;
    return -1;
}

static void checkFftPlay (const string &pluginPath)
{
    const long n = 2048;

    /* ---- blur: a click's tail keeps it up until the tail is under the
       floor, and then lets go ---- */
    {
        BlRun run;
        vector< vector<float> > got;
        string why;

        run.source = BlRun::CLICK;
        run.at = 1;
        run.blur = 0.5f * (float)FZ_RATE;
        if (!render(pluginPath, blGraph(run), { { "bl", "out" }, { "bl", "play" } }, 256,
                    (unsigned)(8 * FZ_RATE), got, why))
            fail("fft::blur renders a click for play", why);
        else
        {
            const vector<float> &out = got[0], &play = got[1];
            const long click = (long)(run.at * FZ_RATE), end = fpLast(play);
            long heard = -1;
            float after = 0;

            for (size_t i = 0; i < out.size(); i++)
                if (fabsf(out[i]) > 1e-4f)
                    heard = (long)i;
            for (size_t i = end + 1; i < out.size(); i++)
                after = fmaxf(after, fabsf(out[i]));
            /* Over, but not at once: the levels' power is what the frames
               hold, and a click's frames partly cancel as they overlap, so
               play outlasts what is heard by up to a few time constants. */
            okOrFail(play[click - 1] == 0 && play[click] == 1 && end >= heard &&
                         end <= heard + (long)(4 * run.blur) && after < 1e-4f,
                     "fft::blur: play is 1 from a click until its tail is under the floor, then 0",
                     "play from " + num((double)click) + " to " + num((double)end) +
                         ", heard to " + num((double)heard) + ", " + num(after) + " after");
        }
    }

    /* ---- gate: within two frames of the input stopping, then silence ---- */
    {
        GtRun run;
        vector< vector<float> > got;
        string why;

        run.noise = 0;
        run.stop = 1;
        if (!render(pluginPath, gtGraph(run), { { "gt", "out" }, { "gt", "play" } }, 256,
                    (unsigned)(2 * FZ_RATE), got, why))
            fail("fft::gate renders a sine that stops for play", why);
        else
        {
            const vector<float> &out = got[0], &play = got[1];
            const long stop = (long)(run.stop * FZ_RATE), end = fpLast(play);
            float after = 0;

            for (size_t i = end + 1; i < out.size(); i++)
                after = fmaxf(after, fabsf(out[i]));
            okOrFail(play[0] == 1 && end <= stop + 2 * n && after == 0,
                     "fft::gate: play ends within two frames of the input, and then it is "
                     "silent",
                     "play to " + num((double)end) + " for an input stopping at " +
                         num((double)stop) + ", " + num(after) + " after");
        }
    }

    /* ---- freeze: up while what is held is sounding, input or none; not
       for a held silence, even one held after a sound was ---- */
    {
        FzRun loud, quiet;
        vector< vector<float> > a, b;
        string why;

        loud.silence = 1;
        loud.held = { { 0.5, 2 } };
        quiet.silence = 0.5;
        quiet.held = { { 0.3, 0.4 }, { 1, 2 } };
        if (!render(pluginPath, fzGraph(loud), { { "fz", "play" } }, 256, (unsigned)(3 * FZ_RATE), a,
                    why) ||
            !render(pluginPath, fzGraph(quiet), { { "fz", "play" } }, 256, (unsigned)(3 * FZ_RATE), b,
                    why))
            fail("fft::freeze renders for play", why);
        else
        {
            const double faded = 2 + loud.fade / FZ_RATE + 0.01;
            const long endA = fpLast(a[0]), endB = fpLast(b[0]);

            okOrFail(a[0][(size_t)(1.5 * FZ_RATE)] == 1 && endA < (long)(faded * FZ_RATE) &&
                         endA > (long)(2 * FZ_RATE) &&
                         endB < (long)(quiet.held[1].first * FZ_RATE),
                     "fft::freeze: play holds while a sound is held and the input is silent, "
                     "until the fade back, and not for a held silence",
                     "last at " + num(endA / FZ_RATE) + " s, and " + num(endB / FZ_RATE) +
                         " s for the silence");
        }
    }

    /* ---- quiet and dense: a tail whose every frequency is under the
       floor while their sum is heard still holds it ---- */
    {
        struct Case { const char *what; bool freeze; BlRun bl; FzRun fz; float gain; double stop; };
        const auto bl = [](BlRun::Source source, float size, float random) {
            BlRun r;

            r.source = source;
            r.at = 0.2;
            r.size = size;
            r.blur = 0.5f * (float)FZ_RATE;
            r.random = random;
            return r;
        };
        const auto fz = [](bool noise, float freq, float size, float random) {
            FzRun r;

            r.noise = noise;
            r.freq = freq;
            r.size = size;
            r.random = random;
            r.silence = 1;
            r.held = { { 0.5, 2 } };
            return r;
        };
        const vector<Case> cases = {
            { "fft::blur: a quiet noise's tail", false, bl(BlRun::NOISE, 2048, 0), {}, 0.01f, 0.5 },
            { "fft::blur: a quiet noise's tail at 256", false, bl(BlRun::NOISE, 256, 0), {}, 0.01f, 0.5 },
            { "fft::blur: a quiet noise's tail at 4096", false, bl(BlRun::NOISE, 4096, 0), {}, 0.01f, 0.5 },
            { "fft::blur: a click's tail at random 1", false, bl(BlRun::CLICK, 2048, 1), {}, 1, 0 },
            { "fft::freeze: a quiet noise held", true, {}, fz(true, 1000, 2048, 0), 0.001f, 0 },
            { "fft::freeze: a quiet noise held at random 1, 4096", true, {}, fz(true, 1000, 4096, 1), 0.002f, 0 },
            { "fft::freeze: a sine near the floor, between two bins", true, {}, fz(false, 1001.5f, 2048, 0),
              2.3e-4f, 0 },
        };

        for (const Case &c : cases)
        {
            vector<NodeSpec> spec = c.freeze ? fzGraph(c.fz) : blGraph(c.bl);
            const char *node = c.freeze ? "fz" : "bl";
            vector< vector<float> > got;
            string why;

            fpQuiet(spec, c.gain, c.stop);
            if (!render(pluginPath, spec, { { node, "out" }, { node, "play" } }, 256, (unsigned)(4 * FZ_RATE),
                        got, why))
                fail(string(c.what) + " renders", why);
            else
            {
                const long unheld = fpUnheld(got[0], got[1]);

                okOrFail(unheld == 0, string(c.what) + " holds play while it is heard",
                         num((double)unheld) + " samples heard with play at 0");
            }
        }

        /* And a sine held a quarter under the floor does not. */
        vector<NodeSpec> spec = fzGraph(fz(false, 1001.5f, 2048, 0));
        vector< vector<float> > got;
        string why;

        fpQuiet(spec, 0.25e-4f / 0.5f, 0);
        if (!render(pluginPath, spec, { { "fz", "play" } }, 256, (unsigned)(2 * FZ_RATE), got, why))
            fail("fft::freeze renders a sine under the floor", why);
        else
            okOrFail(got[0][(size_t)(1.5 * FZ_RATE)] == 0,
                     "fft::freeze: a sine held under the floor does not hold play", "");
    }

    /* ---- at any window length ---- */
    {
        BlRun run;

        run.source = BlRun::CLICK;
        run.at = 0.2;
        run.size = 256;
        run.blur = 1000;
        windowsAgree(pluginPath, blGraph(run), "bl", "play",
                     "fft::blur: play the same at one sample a window and at five hundred");
    }
}

/* ---- fft::shift --------------------------------------------------------- */

struct ShRun
{
    enum Source { SINE, NOISE, CHIRP, VIBRATO, TRIAD, PAIR, RESONANT, CLICK, STEEP } source = SINE;
    float freq = 440;
    float size = 2048, ratio = 1, offset = 0, formant = 0, mix = 1;
    bool constant = false;          /* the input the number `level' */
    float level = 0;
    bool resize = false;            /* size 2048, then 256 from 0.1 s */
};

static void shSine (vector<NodeSpec> &spec, const char *name, float freq, float amp)
{
    spec.push_back(specNode(name, "osc/simple", { { "freq", freq }, { "amp", amp }, { "waveform", 0 } }, {}));
}

static vector<NodeSpec> shGraph (const ShRun &run)
{
    vector<NodeSpec> spec;
    const auto sum = [&](const char *name, const char *a, const char *b) {
        spec.push_back(specNode(name, "math/add", {}, { { "in0", a, "out" }, { "in1", b, "out" } }));
    };

    if (run.constant)
        spec.push_back(specNode("src", "math/add", { { "in0", run.level }, { "in1", 0 } }, {}));
    else
        switch (run.source)
        {
        case ShRun::SINE:
            shSine(spec, "src", run.freq, 0.3f);
            break;
        case ShRun::NOISE:
            spec.push_back(specNode("src", "osc/noise", { { "amp", 0.5f } }, {}));
            break;
        case ShRun::CHIRP:
            /* 200 Hz rising 400 Hz a second, from a saw a hundred seconds long. */
            spec.push_back(specNode("ramp", "osc/simple", { { "freq", 0.01f }, { "amp", 1 }, { "waveform", 1 } }, {}));
            spec.push_back(specNode("rampf", "math/mul", { { "in1", 20000 } }, { { "in0", "ramp", "out" } }));
            spec.push_back(specNode("chf", "math/add", { { "in1", 20200 } }, { { "in0", "rampf", "out" } }));
            spec.push_back(specNode("src", "osc/simple", { { "amp", 0.3f }, { "waveform", 0 } },
                                    { { "freq", "chf", "out" } }));
            break;
        case ShRun::VIBRATO:
            /* 440 Hz, 3% either way at 5 Hz. */
            shSine(spec, "lfo", 5, 13.2f);
            spec.push_back(specNode("vf", "math/add", { { "in1", 440 } }, { { "in0", "lfo", "out" } }));
            spec.push_back(specNode("src", "osc/simple", { { "amp", 0.3f }, { "waveform", 0 } },
                                    { { "freq", "vf", "out" } }));
            break;
        case ShRun::TRIAD:
            shSine(spec, "c", 261.63f, 0.3f);
            shSine(spec, "e", 329.63f, 0.3f);
            shSine(spec, "g", 392, 0.3f);
            sum("ce", "c", "e");
            sum("src", "ce", "g");
            break;
        case ShRun::PAIR:
            shSine(spec, "p1", 440, 0.3f);
            shSine(spec, "p2", 500, 0.3f);
            sum("src", "p1", "p2");
            break;
        case ShRun::RESONANT:
            /* A saw at `freq', band-limited so that nothing lies between
               its harmonics, with a resonance at 1000 Hz, over a noise floor
               100 dB down. */
            spec.push_back(specNode("saw", "osc/blep", { { "freq", run.freq }, { "waveform", 0 } }, {}));
            spec.push_back(specNode("res", "filt/svf", { { "cutoff", 1000 }, { "res", 0.9f } },
                                    { { "in", "saw", "out" } }));
            spec.push_back(specNode("floor", "osc/noise", { { "amp", 1e-5f } }, {}));
            spec.push_back(specNode("src", "math/add", {}, { { "in0", "res", "out_band" }, { "in1", "floor", "out" } }));
            break;
        case ShRun::STEEP:
            /* 440 Hz and, 38 dB under it, 1000: an envelope falling 30 dB
               from 440 to 880. */
            shSine(spec, "p1", 440, 0.3f);
            shSine(spec, "p2", 1000, 0.3f * 0.0126f);
            sum("src", "p1", "p2");
            break;
        case ShRun::CLICK:
            fzStep(spec, "clickon", 1);
            fzStep(spec, "clickoff", 1 + 20 / FZ_RATE);
            spec.push_back(specNode("src", "math/sub", {},
                                    { { "in0", "clickon", "out" }, { "in1", "clickoff", "out" } }));
            break;
        }

    vector<Value> v = { { "ratio", run.ratio }, { "offset", run.offset }, { "formant", run.formant },
                        { "mix", run.mix } };
    vector<Wire> w = { { "in", "src", "out" } };

    if (run.resize)
    {
        fzStep(spec, "resize", 0.1);
        spec.push_back(specNode("sz", "math/mul", { { "in1", -1792 } }, { { "in0", "resize", "out" } }));
        spec.push_back(specNode("sz2", "math/add", { { "in1", 2048 } }, { { "in0", "sz", "out" } }));
        w.push_back({ "size", "sz2", "out" });
    }
    else
        v.push_back({ "size", run.size });
    spec.insert(spec.begin(), specNode("sh", "fft/shift", v, w));
    return spec;
}

static bool shRender (const string &pluginPath, const ShRun &run, double seconds, unsigned windowlen,
                      vector<float> &in, vector<float> &out, string &why, int rate = TH_DEFAULT_SAMPLES)
{
    vector< vector<float> > got;

    if (!render(pluginPath, shGraph(run), { { "src", "out" }, { "sh", "out" } }, windowlen,
                (unsigned)(seconds * rate), got, why, rate))
        return false;
    in = got[0];
    out = got[1];

    /* A NaN would slip past every max and comparison the checks make. */
    if (!allFinite(out))
    {
        why = "an output sample that is not a number";
        return false;
    }
    return true;
}

static double shDb (double a, double b)
{
    return 20 * log10(std::max(a, 1e-30) / std::max(b, 1e-30));
}

/* ---- fft::morph ----------------------------------------------------------
 *
 * A carrier and a modulator, each built from a few nodes, into a morph. The
 * taps are the carrier, the modulator, the morph's out and its play. */

struct MoRun
{
    enum Source { NONE, SILENT, SINE, NOISE, SAW220, SAW110, FORMANT, BURST, FADE, BASS, STOP, FALL };
    Source carrier = NOISE, side = NOISE;
    float carrierAmp = 0.5f, sideAmp = 0.5f;
    float morph = 1, width = 400, mix = 1;
    bool same = false;              /* the carrier is the side */
    bool sweep = false;             /* morph from 0 to 1 over 2 s */
    bool moving = false;            /* morph and width on LFOs */
    float fadeDb = 0;               /* FADE: the carrier this far down */
};

/* `name', 0 for half a second, rising to 1 over the next two and held: a
   saw eight seconds long from its bottom, scaled, offset and capped. */
static void moRamp (vector<NodeSpec> &spec, const char *name)
{
    const string saw = string(name) + "saw", up = string(name) + "up", lo = string(name) + "lo";

    spec.push_back(specNode(fzName(saw), "osc/simple", { { "freq", 0.125f }, { "amp", 2 }, { "waveform", 1 } }, {}));
    spec.push_back(specNode(fzName(up), "math/add", { { "in1", 1.75f } }, { { "in0", fzName(saw), "out" } }));
    spec.push_back(specNode(fzName(lo), "math/max", { { "in1", 0 } }, { { "in0", fzName(up), "out" } }));
    spec.push_back(specNode(name, "math/min", { { "in1", 1 } }, { { "in0", fzName(lo), "out" } }));
}

/* `name' as the source, at `amp' -- a bare `name' for those that take no
   level of their own. */
static void moSource (vector<NodeSpec> &spec, const char *name, MoRun::Source src, float amp,
                      float fadeDb)
{
    const string raw = string(name) + "raw";

    switch (src)
    {
    case MoRun::SILENT:
        spec.push_back(specNode(name, "math/add", { { "in0", 0 }, { "in1", 0 } }, {}));
        return;
    case MoRun::SINE:
        spec.push_back(specNode(name, "osc/simple", { { "freq", 440 }, { "amp", amp }, { "waveform", 0 } }, {}));
        return;
    case MoRun::NOISE:
        spec.push_back(specNode(name, "osc/noise", { { "amp", amp } }, {}));
        return;
    case MoRun::FADE:
        spec.push_back(specNode(name, "osc/noise", { { "amp", amp * (float)pow(10, fadeDb / 20) } }, {}));
        return;
    case MoRun::SAW220:
    case MoRun::SAW110:
        spec.push_back(specNode(fzName(raw), "osc/blep",
                                { { "freq", src == MoRun::SAW220 ? 220.0f : 110.0f }, { "waveform", 0 } }, {}));
        break;
    case MoRun::FORMANT:
        /* Noise with a band at 1 kHz, over the noise itself 20 dB down. */
        spec.push_back(specNode(fzName(string(name) + "n"), "osc/noise", { { "amp", 1 } }, {}));
        spec.push_back(specNode(fzName(string(name) + "b"), "filt/svf", { { "cutoff", 1000 }, { "res", 0.9f } },
                                { { "in", fzName(string(name) + "n"), "out" } }));
        spec.push_back(specNode(fzName(string(name) + "s"), "math/mul", { { "in1", 0.1f } },
                                { { "in0", fzName(string(name) + "n"), "out" } }));
        spec.push_back(specNode(fzName(raw), "math/add", {},
                                { { "in0", fzName(string(name) + "b"), "out_band" },
                                  { "in1", fzName(string(name) + "s"), "out" } }));
        break;
    case MoRun::BURST:
        /* Noise switched on and off at 2 Hz: sharp onsets. */
        spec.push_back(specNode(fzName(string(name) + "n"), "osc/noise", { { "amp", 1 } }, {}));
        spec.push_back(specNode(fzName(string(name) + "q"), "osc/simple", { { "freq", 2 }, { "amp", 1 }, { "waveform", 2 } }, {}));
        spec.push_back(specNode(fzName(string(name) + "g"), "math/max", { { "in1", 0 } },
                                { { "in0", fzName(string(name) + "q"), "out" } }));
        spec.push_back(specNode(fzName(raw), "math/mul", {},
                                { { "in0", fzName(string(name) + "n"), "out" },
                                  { "in1", fzName(string(name) + "g"), "out" } }));
        break;
    case MoRun::BASS:
        /* A loud 100 Hz over hiss 80 dB under it: the bands above the bass
           are nothing beside its running sum, in float. */
        spec.push_back(specNode(fzName(string(name) + "l"), "osc/simple", { { "freq", 100 }, { "amp", 0.9f }, { "waveform", 0 } }, {}));
        spec.push_back(specNode(fzName(string(name) + "h"), "osc/noise", { { "amp", 1e-4f } }, {}));
        spec.push_back(specNode(fzName(raw), "math/add", {},
                                { { "in0", fzName(string(name) + "l"), "out" },
                                  { "in1", fzName(string(name) + "h"), "out" } }));
        break;
    case MoRun::STOP:
        /* Noise for a second, then nothing: a square, which starts low,
           turned over and its lower half cut off. */
        spec.push_back(specNode(fzName(string(name) + "n"), "osc/noise", { { "amp", 1 } }, {}));
        spec.push_back(specNode(fzName(string(name) + "q"), "osc/simple", { { "freq", 0.5f }, { "amp", 1 }, { "waveform", 2 } }, {}));
        spec.push_back(specNode(fzName(string(name) + "v"), "math/mul", { { "in1", -1 } },
                                { { "in0", fzName(string(name) + "q"), "out" } }));
        spec.push_back(specNode(fzName(string(name) + "g"), "math/max", { { "in1", 0 } },
                                { { "in0", fzName(string(name) + "v"), "out" } }));
        spec.push_back(specNode(fzName(raw), "math/mul", {},
                                { { "in0", fzName(string(name) + "n"), "out" },
                                  { "in1", fzName(string(name) + "g"), "out" } }));
        break;
    case MoRun::FALL:
        /* Noise falling 100 dB from half a second in to two and a half,
           evenly in dB. */
        moRamp(spec, fzName(string(name) + "r"));
        spec.push_back(specNode(fzName(string(name) + "e"), "math/mul", { { "in1", -5 } },
                                { { "in0", fzName(string(name) + "r"), "out" } }));
        spec.push_back(specNode(fzName(string(name) + "d"), "math/pow", { { "base", 10 } },
                                { { "exp", fzName(string(name) + "e"), "out" } }));
        spec.push_back(specNode(fzName(string(name) + "n"), "osc/noise", { { "amp", 1 } }, {}));
        spec.push_back(specNode(fzName(raw), "math/mul", {},
                                { { "in0", fzName(string(name) + "n"), "out" },
                                  { "in1", fzName(string(name) + "d"), "out" } }));
        break;
    case MoRun::NONE:
        return;
    }
    spec.push_back(specNode(name, "math/mul", { { "in1", amp } }, { { "in0", fzName(raw), "out" } }));
}

static vector<NodeSpec> moGraph (const MoRun &run)
{
    vector<NodeSpec> spec;

    moSource(spec, "car", run.carrier, run.carrierAmp, run.fadeDb);
    if (!run.same)
        moSource(spec, "mod", run.side, run.sideAmp, 0);

    vector<Value> values = { { "size", 2048 }, { "width", run.width }, { "mix", run.mix } };
    vector<Wire> wires = { { "in", "car", "out" } };

    if (run.same)
        wires.push_back(Wire{ "side", "car", "out" });
    else if (run.side != MoRun::NONE)
        wires.push_back(Wire{ "side", "mod", "out" });

    if (run.sweep)
    {
        moRamp(spec, "ramp");
        wires.push_back(Wire{ "morph", "ramp", "out" });
    }
    else if (run.moving)
    {
        spec.push_back(specNode("lm", "osc/simple", { { "freq", 3 }, { "amp", 0.5f }, { "waveform", 0 } }, {}));
        spec.push_back(specNode("lmo", "math/add", { { "in1", 0.5f } }, { { "in0", "lm", "out" } }));
        spec.push_back(specNode("lw", "osc/simple", { { "freq", 1.3f }, { "amp", 300 }, { "waveform", 0 } }, {}));
        spec.push_back(specNode("lwo", "math/add", { { "in1", 400 } }, { { "in0", "lw", "out" } }));
        wires.push_back(Wire{ "morph", "lmo", "out" });
        wires.push_back(Wire{ "width", "lwo", "out" });
        values.erase(values.begin() + 1);
    }
    else
        values.push_back(Value{ "morph", run.morph });

    spec.push_back(specNode("mo", "fft/morph", values, wires));
    return spec;
}

static bool moRender (const string &pluginPath, const MoRun &run, double seconds, unsigned windowlen,
                      vector< vector<float> > &got, string &why)
{
    vector<Watch> taps = { { "car", "out" }, { "mo", "out" }, { "mo", "play" } };

    if (!run.same && run.side != MoRun::NONE)
        taps.push_back(Watch{ "mod", "out" });
    if (!render(pluginPath, moGraph(run), taps, windowlen, (unsigned)(seconds * FZ_RATE), got, why))
        return false;
    if (!allFinite(got[1]))
    {
        why = "an output sample that is not a number";
        return false;
    }
    return true;
}

/* The energy within `half' Hz of hz over the second from `from', a bin a
   hertz. */
static double moBand (const vector<float> &v, size_t from, double hz, double half)
{
    double e = 0;

    for (double f = hz - half; f <= hz + half; f += 1)
        e += pow(bin(v, from, (size_t)FZ_RATE, f), 2) / 2;
    return e;
}

static double moDb (double a, double b)
{
    return 10 * log10(std::max(a, 1e-300) / std::max(b, 1e-300));
}

static void checkMorph (const string &pluginPath)
{
    const size_t n = 2048, second = (size_t)FZ_RATE;
    const auto same = [](const vector<float> &a, const vector<float> &b) {
        return a.size() == b.size() && !memcmp(a.data(), b.data(), a.size() * sizeof(float));
    };
    /* The worst sample of out off the carrier a frame late, against the
       carrier's peak, in dB. */
    const auto late = [&](const vector< vector<float> > &got) {
        double worst = 0, peak = 0;

        for (size_t i = 2 * n; i < got[1].size(); i++)
        {
            worst = std::max(worst, fabs((double)got[1][i] - got[0][i - n]));
            peak = std::max(peak, fabs((double)got[0][i - n]));
        }
        return 20 * log10(std::max(worst, 1e-30) / std::max(peak, 1e-30));
    };

    /* ---- morph 0, an unwired side, and in = side: the carrier a frame late ---- */
    {
        const struct { const char *what; MoRun::Source car; float morph, width; bool same, unwired; } cases[] = {
            { "morph 0: noise a frame late", MoRun::NOISE, 0, 400, false, false },
            { "an unwired side passes the carrier through", MoRun::NOISE, 1, 400, false, true },
            { "the carrier as its own side, width 0: itself a frame late", MoRun::BURST, 1, 0, true, false },
            { "the carrier as its own side, width 400: itself a frame late", MoRun::BURST, 1, 400, true, false },
            { "a bass over hiss as its own side: itself a frame late, the hiss kept", MoRun::BASS, 1, 400, true, false },
        };

        for (const auto &c : cases)
        {
            MoRun run;
            vector< vector<float> > got;
            string why;

            run.carrier = c.car;
            run.morph = c.morph;
            run.width = c.width;
            run.same = c.same;
            if (c.unwired)
                run.side = MoRun::NONE;
            if (!moRender(pluginPath, run, 1.5, 256, got, why))
            {
                fail(string("fft::morph renders: ") + c.what, why);
                continue;
            }

            const double db = late(got);

            okOrFail(db < -90, string("fft::morph: ") + c.what, num(db) + " dB off");
        }
    }

    /* ---- mix 0 the carrier a frame late exactly, 0.25 the blend ---- */
    {
        MoRun run;
        vector< vector<float> > dry, wet, quarter;
        string why;

        run.mix = 0;
        const bool r0 = moRender(pluginPath, run, 1, 256, dry, why);
        run.mix = 1;
        const bool r1 = r0 && moRender(pluginPath, run, 1, 256, wet, why);
        run.mix = 0.25f;
        const bool r2 = r1 && moRender(pluginPath, run, 1, 256, quarter, why);
        bool exact = r2;
        double worst = 0;

        for (size_t i = n; exact && i < dry[1].size(); i++)
        {
            exact = dry[1][i] == dry[0][i - n];
            worst = std::max(worst, fabs((double)quarter[1][i] - (0.75 * dry[1][i] + 0.25 * wet[1][i])));
        }
        okOrFail(exact && worst < 1e-6, "fft::morph: mix 0 is the carrier a frame late to the bit, "
                 "0.25 the blend", r2 ? "blend off by " + num(worst) : why);
    }

    /* ---- raw: a noise carrier at a saw's own magnitudes ---- */
    {
        MoRun run;
        vector< vector<float> > got;
        string why;

        run.side = MoRun::SAW220;
        run.sideAmp = 0.3f;
        run.width = 0;
        if (!moRender(pluginPath, run, 2.5, 256, got, why))
            fail("fft::morph renders a noise carrier on a saw's magnitudes", why);
        else
        {
            const vector<float> &out = got[1], &mod = got[3];
            double diff[10], offset = 0, worst = 0, between = 0, harm = 0;

            for (int h = 1; h <= 10; h++)
            {
                const double o = moBand(out, second, 220.0 * h, 20), m = moBand(mod, second, 220.0 * h, 20);

                diff[h - 1] = moDb(o, m);
                offset += diff[h - 1] / 10;
                harm += o / 10;
                between += moBand(out, second, 220.0 * h + 110, 20) / 10;
            }
            for (double d : diff)
                worst = std::max(worst, fabs(d - offset));
            okOrFail(worst < 1 && fabs(offset) < 3.5 && moDb(harm, between) > 20,
                     "fft::morph at width 0: a noise carrier takes a saw's harmonics, their shape "
                     "within 1 dB and their level within 3.5, nothing between",
                     "shape off by " + num(worst) + " dB, level " + num(offset) + " dB, between " +
                     num(moDb(between, harm)) + " dB");
        }
    }

    /* ---- the vocoder: a saw carrier at a formant's levels, and its
       contrast halved in dB at morph 0.5 ---- */
    {
        const auto contrast = [&](const vector<float> &v, bool harmonics) {
            double lo = 0, hi = 0;

            for (int h : { 8, 9, 10 })
                lo += moBand(v, second, 110.0 * h, harmonics ? 20 : 50);
            for (int h : { 27, 28, 29 })
                hi += moBand(v, second, 110.0 * h, harmonics ? 20 : 50);
            return moDb(lo, hi);
        };
        double c[3] = { 0, 0, 0 }, off = 0, mod = 0;
        bool rendered = true;
        string why;

        for (int k = 0; k < 3 && rendered; k++)
        {
            MoRun run;
            vector< vector<float> > got;

            run.carrier = MoRun::SAW110;
            run.carrierAmp = 0.3f;
            run.side = MoRun::FORMANT;
            run.sideAmp = 0.3f;
            run.morph = k * 0.5f;
            rendered = moRender(pluginPath, run, 2.5, 256, got, why);
            if (!rendered)
                break;
            c[k] = contrast(got[1], true);
            if (k == 2)
            {
                double on = 0, gap = 0;

                for (int h = 6; h <= 30; h++)
                {
                    on += moBand(got[1], second, 110.0 * h, 10);
                    gap += moBand(got[1], second, 110.0 * h + 55, 10);
                }
                off = moDb(gap, on);
                mod = contrast(got[3], false);
            }
        }
        if (!rendered)
            fail("fft::morph renders a saw on a formant", why);
        else
        {
            okOrFail(fabs(c[2] - mod) < 2 && off < -30,
                     "fft::morph at width 400: a saw takes a formant's contrast within 2 dB, and "
                     "stays on its harmonics",
                     num(c[2]) + " dB against the formant's " + num(mod) + ", " + num(off) +
                     " dB between the harmonics");
            okOrFail(fabs(c[1] - (c[0] + c[2]) / 2) < 1.5,
                     "fft::morph: at morph 0.5 the contrast is halfway in dB",
                     num(c[0]) + ", " + num(c[1]) + ", " + num(c[2]) + " dB at 0, 0.5, 1");
        }
    }

    /* ---- level: the modulator's at morph 1, the carrier's at 0 ---- */
    {
        double lv[2];
        bool rendered = true;
        string why;

        for (int q = 0; q < 2 && rendered; q++)
        {
            MoRun run;
            vector< vector<float> > got;

            run.carrier = MoRun::SAW110;
            run.carrierAmp = 0.3f;
            run.sideAmp = q ? 0.05f : 0.5f;
            rendered = moRender(pluginPath, run, 1.5, 256, got, why);
            if (rendered)
                lv[q] = rms(got[1], second / 2);
        }
        okOrFail(rendered && fabs(shDb(lv[1], lv[0]) + 20) < 1,
                 "fft::morph: a side 20 dB down is the output 20 dB down",
                 rendered ? num(shDb(lv[1], lv[0])) + " dB" : why);
    }

    /* ---- silence: a silent carrier is silence; a silent side is 120 dB
       down at morph 1 and 1.2 dB at 0.01, whatever the carrier ---- */
    {
        MoRun run;
        vector< vector<float> > got;
        string why;
        bool silent = false;

        run.carrier = MoRun::SILENT;
        if (moRender(pluginPath, run, 1, 256, got, why))
        {
            silent = true;
            for (float v : got[1])
                silent = silent && v == 0;
        }
        okOrFail(silent, "fft::morph: a silent carrier is silence", why);

        for (MoRun::Source car : { MoRun::NOISE, MoRun::SINE })
            for (float m : { 1.0f, 0.01f })
            {
                vector< vector<float> > quiet, ref;

                run = MoRun();
                run.carrier = car;
                run.side = MoRun::SILENT;
                run.morph = m;
                const bool r = moRender(pluginPath, run, 1.5, 256, quiet, why);

                run.morph = 0;
                if (!r || !moRender(pluginPath, run, 1.5, 256, ref, why))
                {
                    fail("fft::morph renders a silent side", why);
                    continue;
                }

                const double db = shDb(rms(quiet[1], second / 2), rms(ref[1], second / 2));
                const bool ok = m == 1 ? db < -110 : fabs(db + 1.2) < 0.1;

                okOrFail(ok, string("fft::morph: a silent side on ") + (car == MoRun::NOISE ? "noise" : "a sine") +
                         " at morph " + num(m) + (m == 1 ? " is over 110 dB down" : " is 1.2 dB down"),
                         num(db) + " dB");
            }
    }

    /* ---- a quiet carrier under a loud side is lifted 50 dB at most, and
       play holds while it sounds ---- */
    for (float down : { -30.0f, -60.0f, -90.0f, -110.0f })
    {
        MoRun run;
        vector< vector<float> > got;
        string why;

        run.carrier = MoRun::FADE;
        run.fadeDb = down;
        if (!moRender(pluginPath, run, 1.5, 256, got, why))
        {
            fail("fft::morph renders a quiet carrier", why);
            continue;
        }

        const double out = rms(got[1], second / 2);
        const double want = 0.5 * std::min(1.0, pow(10, (down + 50) / 20)) / sqrt(3.0);
        bool held = true;

        for (size_t i = second / 2; i < got[1].size(); i++)
            held = held && (got[2][i] == 1 || fabsf(got[1][i]) < 1e-4f);
        okOrFail(fabs(shDb(out, want)) < 2 && held,
                 "fft::morph: a carrier " + num(down) + " dB under its side comes out at most "
                 "50 dB over itself, and play holds while it sounds",
                 num(shDb(out, want)) + " dB off, play " + (held ? "held" : "dropped"));
    }

    /* ---- a carrier falling 100 dB under a loud side: lifted until 50 dB
       under, then falling with it, never a step ---- */
    {
        MoRun run;
        vector< vector<float> > got;
        string why;

        run.carrier = MoRun::FALL;
        if (!moRender(pluginPath, run, 3, 256, got, why))
            fail("fft::morph renders a falling carrier", why);
        else
        {
            const vector<float> &car = got[0], &out = got[1], &play = got[2];
            const double hop = 512 / FZ_RATE;
            double step = 0, prev = 0;
            bool held = true;

            for (double at = 2 * n / FZ_RATE; at + hop <= 2.5; at += hop)
            {
                const double lv = fzRms(out, at, at + hop);

                if (prev > 0)
                    step = std::max(step, fabs(shDb(lv, prev)));
                prev = lv;
            }
            for (size_t i = n; i < out.size(); i++)
                held = held && (play[i] == 1 || fabsf(out[i]) < 1e-4f);

            /* Its last tenth of the fall, a frame on: 50 dB over the carrier. */
            const double end = fzRms(out, 2.4 + n / FZ_RATE, 2.5 + n / FZ_RATE);
            const double want = fzRms(car, 2.4, 2.5) * pow(10, 50 / 20.0);

            okOrFail(step < 3 && fabs(shDb(end, want)) < 3 && held,
                     "fft::morph: a carrier falling 100 dB under its side ends 50 dB over itself, "
                     "steps under 3 dB a hop, and play holds while it sounds",
                     "steps to " + num(step) + " dB, " + num(shDb(end, want)) + " dB off at the end, play " +
                         (held ? "held" : "dropped"));
        }
    }

    /* ---- play lets go: within two frames of the carrier stopping under a
       loud side, and silence after ---- */
    {
        MoRun run;
        vector< vector<float> > got;
        string why;

        run.carrier = MoRun::STOP;
        if (!moRender(pluginPath, run, 2, 256, got, why))
            fail("fft::morph renders a carrier that stops", why);
        else
        {
            const vector<float> &out = got[1], &play = got[2];
            const long stop = (long)FZ_RATE, end = fpLast(play);

            float after = 0;

            for (size_t i = end + 1; i < out.size(); i++)
                after = fmaxf(after, fabsf(out[i]));
            okOrFail(play[0] == 1 && end >= stop && end <= stop + 2 * (long)n && after == 0,
                     "fft::morph: play ends within two frames of the carrier, and then it is silent",
                     "play to " + num((double)end) + " for a stop at " + num((double)stop) + ", " +
                         num(after) + " after");
        }
    }

    /* ---- morph swept from 0 to 1: from the carrier's level to the side's,
       with no step ---- */
    {
        MoRun run;
        vector< vector<float> > got;
        string why;

        run.carrier = run.side = MoRun::SINE;
        run.sideAmp = 0.05f;
        run.sweep = true;
        if (!moRender(pluginPath, run, 3.5, 256, got, why))
            fail("fft::morph renders a swept morph", why);
        else
        {
            const double ten = 0.01, late = n / FZ_RATE;
            double step = 0, prev = -1;

            for (double at = 2 * late; at + ten <= 3.5; at += ten)
            {
                const double lv = fzRms(got[1], at, at + ten);

                if (prev > 0)
                    step = std::max(step, fabs(shDb(lv, prev)));
                prev = lv;
            }

            const double start = fzRms(got[1], 2 * late, 0.5), end = fzRms(got[1], 3, 3.5);
            const double car = rms(got[0], 0), mod = rms(got[3], 0);

            /* Sines, so a level that does not wander of itself: the sweep
               is 20 dB over two seconds, 0.1 dB in 10 ms. */
            okOrFail(fabs(shDb(start, car)) < 0.5 && fabs(shDb(end, mod)) < 0.5 && step < 0.3,
                     "fft::morph swept from 0 to 1 starts at the carrier's level, ends at the side's, "
                     "and steps under 0.3 dB in 10 ms",
                     num(shDb(start, car)) + " and " + num(shDb(end, mod)) + " dB off, steps to " +
                         num(step) + " dB");
        }
    }

    {
        MoRun run;

        run.side = MoRun::FORMANT;
        run.moving = true;
        windowsAgree(pluginPath, moGraph(run), "mo", "out",
                     "fft::morph: the same moving morph and width at one sample a window and at five "
                     "hundred", 5 * 2048);
    }

    /* ---- a bad number is its default ---- */
    {
        const struct { const char *arg; float bad, as; } cases[] = {
            { "morph", NAN, 0 }, { "width", NAN, 400 }, { "mix", NAN, 0 },
            { "morph", INFINITY, 0 }, { "width", INFINITY, 400 }, { "width", 1e6, 4000 },
        };

        for (const auto &c : cases)
        {
            vector<float> got, want;
            string why;
            vector<NodeSpec> bad = moGraph(MoRun()), good = moGraph(MoRun());

            for (auto *g : { &bad, &good })
                for (Value &v : g->back().values)
                    if (!strcmp(v.arg, c.arg))
                        v.value = g == &bad ? c.bad : c.as;

            okOrFail(render1(pluginPath, bad, "mo", "out", 256, 8192, got, why) &&
                         render1(pluginPath, good, "mo", "out", 256, 8192, want, why) && allFinite(got) &&
                         same(got, want),
                     string("fft::morph: a ") + c.arg + " of " + num(c.bad) + " plays as " + num(c.as), why);
        }
    }
}

static void checkShift (const string &pluginPath)
{
    const double late = 2048 / FZ_RATE;
    const auto same = [](const vector<float> &a, const vector<float> &b) {
        return a.size() == b.size() && !memcmp(a.data(), b.data(), a.size() * sizeof(float));
    };

    /* ---- at ratio 1 the input a frame late, whatever it is ---- */
    for (ShRun::Source src : { ShRun::SINE, ShRun::NOISE, ShRun::CHIRP, ShRun::VIBRATO })
    {
        ShRun run;
        vector<float> in, out;
        string why;

        run.source = src;
        if (!shRender(pluginPath, run, 1.5, 256, in, out, why))
            fail("fft::shift renders at ratio 1", why);
        else
        {
            double worst = 0, peak = 0;

            for (size_t i = 2 * 2048; i < out.size(); i++)
            {
                worst = std::max(worst, fabs((double)out[i] - in[i - 2048]));
                peak = std::max(peak, fabs((double)in[i - 2048]));
            }

            static const char *const names[] = { "a sine", "noise", "a chirp", "vibrato" };

            okOrFail(worst < 1e-5 * peak, string("fft::shift at ratio 1: ") + names[src] + " a frame late",
                     num(shDb(worst, peak)) + " dB off");
        }
    }

    /* ---- mix 0 the input a frame late exactly, and 0.25 the blend ---- */
    {
        ShRun dry, wet, part;
        vector<float> in, a, b, c;
        string why;

        dry.ratio = wet.ratio = part.ratio = 1.5f;
        dry.mix = 0;
        part.mix = 0.25f;
        if (!shRender(pluginPath, dry, 0.5, 256, in, a, why) || !shRender(pluginPath, wet, 0.5, 256, in, b, why) ||
            !shRender(pluginPath, part, 0.5, 256, in, c, why))
            fail("fft::shift renders a blend", why);
        else
        {
            bool exact = true;
            double worst = 0;

            for (size_t i = 2048; i < a.size(); i++)
                exact = exact && !memcmp(&a[i], &in[i - 2048], sizeof(float));
            for (size_t i = 0; i < c.size(); i++)
                worst = std::max(worst, fabs((double)c[i] - (0.75 * a[i] + 0.25 * b[i])));
            okOrFail(exact, "fft::shift: at mix 0, the input a frame late, bit for bit", "");
            okOrFail(worst < 1e-6, "fft::shift: at mix 0.25, a quarter the shifted and the rest the input",
                     "worst " + num(worst));
        }
    }

    /* ---- a sine moved: its new frequency and level, nothing left at the
       old, no warble at the hop rate ---- */
    {
        struct Case { float ratio, offset, want; };
        const double hopRate = FZ_RATE / 512;

        for (const Case &c : { Case { 1.5f, 0, 660 }, Case { 0.5f, 0, 220 }, Case { 2, 0, 880 },
                               Case { 4, 0, 1760 }, Case { 0.25f, 0, 110 },
                               Case { 1, 100, 540 }, Case { 1, -500, 60 } })
        {
            ShRun run;
            vector<float> in, out;
            string why;

            run.ratio = c.ratio;
            run.offset = c.offset;
            if (!shRender(pluginPath, run, 2, 256, in, out, why))
                fail("fft::shift renders a sine moved", why);
            else
            {
                const double t = 0.5 + late;
                const double level = shDb(blAt(out, c.want, t, 1), 0.3), left = shDb(blAt(out, 440, t, 1), 0.3);
                const double freq = fzFreq(out, t, t + 1);
                const double warble = shDb(std::max(blAt(out, c.want + hopRate, t, 1), blAt(out, c.want - hopRate, t, 1)), 0.3);

                okOrFail(fabs(level) < 0.3 && left < -40 && fabs(freq - c.want) < 1 && warble < -40,
                         "fft::shift: 440 Hz times " + num(c.ratio) + " plus " + num(c.offset) + " Hz is " +
                             num(c.want) + " Hz",
                         num(freq) + " Hz at " + num(level) + " dB, " + num(left) + " dB left at 440, " +
                             "hop-rate sidebands " + num(warble) + " dB");
            }
        }
    }

    /* ---- a partial that moves: vibrato and a chirp up a fifth keep their
       level from moment to moment ---- */
    for (ShRun::Source src : { ShRun::VIBRATO, ShRun::CHIRP })
    {
        ShRun run;
        vector<float> in, out;
        string why;

        run.source = src;
        run.ratio = 1.5f;
        if (!shRender(pluginPath, run, 1.5, 256, in, out, why))
            fail("fft::shift renders a moving partial", why);
        else
        {
            double lo = 1e9, hi = -1e9;

            for (double t = 0.3; t + 0.01 < 1.3; t += 0.01)
            {
                const double db = shDb(fzRms(out, t + late, t + late + 0.01), fzRms(in, t, t + 0.01));

                lo = std::min(lo, db);
                hi = std::max(hi, db);
            }
            okOrFail(lo > -1 && hi < 1,
                     string("fft::shift: ") + (src == ShRun::CHIRP ? "a chirp" : "vibrato") +
                         " up a fifth keeps its level from one 10 ms to the next",
                     "from " + num(lo) + " to " + num(hi) + " dB");
        }
    }

    /* ---- a chord up a fifth, and two partials that land together ---- */
    {
        struct Case { const char *what; ShRun::Source src; float ratio; vector<float> from; };

        for (const Case &c : { Case { "a C major triad up a fifth", ShRun::TRIAD, 1.4983f, { 261.63f, 329.63f, 392 } },
                               Case { "440 and 500 Hz down an octave, a bin and a half apart", ShRun::PAIR, 0.5f,
                                      { 440, 500 } } })
        {
            ShRun run;
            vector<float> in, out;
            string why;

            run.source = c.src;
            run.ratio = c.ratio;
            if (!shRender(pluginPath, run, 2, 256, in, out, why))
                fail(string("fft::shift renders ") + c.what, why);
            else
            {
                double worst = 0;
                string levels;

                for (float f : c.from)
                {
                    const double db = shDb(blAt(out, (double)f * c.ratio, 0.5 + late, 1), 0.3);

                    worst = std::max(worst, fabs(db));
                    levels += num(db) + " ";
                }
                okOrFail(worst < 0.5, string("fft::shift: ") + c.what + ", each partial at its level",
                         levels + "dB");
            }
        }
    }

    /* ---- formants: a resonant tone up a fifth keeps its resonance at
       formant 1, and carries it up at 0; and keeping it, up or down,
       lifts no noise ---- */
    {
        vector<float> in, kept, moved, half, downKept, downMoved;
        string why;
        ShRun run;

        run.source = ShRun::RESONANT;
        run.freq = 220;
        run.ratio = 1.5f;
        run.formant = 1;
        ShRun up = run, down = run, downUp = run, mid = run;

        /* Down, sparser: 440 Hz by 0.7, the floor's peaks far between its
           harmonics. */
        up.formant = 0;
        mid.formant = 0.5f;
        down.freq = downUp.freq = 440;
        down.ratio = downUp.ratio = 0.7f;
        downUp.formant = 0;
        if (!shRender(pluginPath, run, 2, 256, in, kept, why) || !shRender(pluginPath, up, 2, 256, in, moved, why) ||
            !shRender(pluginPath, mid, 2, 256, in, half, why) ||
            !shRender(pluginPath, down, 2, 256, in, downKept, why) ||
            !shRender(pluginPath, downUp, 2, 256, in, downMoved, why))
            fail("fft::shift renders a resonant tone", why);
        else
        {
            const auto loudest = [&](const vector<float> &v, double f0, double &partials) {
                double best = 0, at = 0;

                partials = 0;
                for (int k = 1; f0 * k < 8000; k++)
                {
                    const double a = blAt(v, f0 * k, 0.5 + late, 1);

                    partials += a * a / 2;
                    if (a > best)
                    {
                        best = a;
                        at = f0 * k;
                    }
                }
                return at;
            };
            const auto junk = [&](const vector<float> &v, double partials) {
                const double all = fzRms(v, 0.5 + late, 1.5 + late);

                return shDb(sqrt(std::max(all * all - partials, 1e-30)), sqrt(partials));
            };
            double pk, pm, pdk, pdm;
            const double k = loudest(kept, 330, pk), m = loudest(moved, 330, pm);

            loudest(downKept, 308, pdk);
            loudest(downMoved, 308, pdm);

            const double jk = junk(kept, pk), jm = junk(moved, pm);
            const double jdk = junk(downKept, pdk), jdm = junk(downMoved, pdm);

            /* Off the partials, the shift leaves what lobes cut apart and
               moved by different whole bins leave: the window's sidelobes,
               31 dB down, no longer meeting. Keeping the formants must not
               add to it, as it did through a noise floor's peaks, which
               shows most going down. */
            /* Half way, half the envelope's tilt: the resonance's two
               harmonics balance between where 0 and 1 put them. */
            const auto tilt = [&](const vector<float> &v) {
                return shDb(blAt(v, 990, 0.5 + late, 1), blAt(v, 1320, 0.5 + late, 1));
            };
            const double t0 = tilt(moved), t5 = tilt(half), t1 = tilt(kept);

            okOrFail(t5 > std::min(t0, t1) + 1 && t5 < std::max(t0, t1) - 1,
                     "fft::shift: formant 0.5 tilts the resonance half way",
                     "990 against 1320 Hz: " + num(t0) + " dB at 0, " + num(t5) + " at 0.5, " + num(t1) +
                         " at 1");
            okOrFail(k == 990 && m == 1320 && jm < -30 && jk < jm + 3 && jdk < jdm + 3,
                     "fft::shift: up a fifth, the resonance stays at formant 1 and moves at 0, and "
                     "keeping it lifts nothing between the partials, up or down",
                     "loudest " + num(k) + " and " + num(m) + " Hz; between the partials " + num(jk) +
                         " dB kept, " + num(jm) + " moved; down " + num(jdk) + " kept, " + num(jdm) +
                         " moved");
        }
    }

    /* ---- the offset is hertz at any rate; the formant gain is held to
       24 dB; a partial sent over Nyquist is dropped ---- */
    {
        ShRun at48, steep, high;
        vector<float> in, a, b, c;
        string why;

        at48.offset = 100;
        steep.source = ShRun::STEEP;
        steep.ratio = 2;
        steep.formant = 1;
        high.freq = 15000;
        high.ratio = 2;
        if (!shRender(pluginPath, at48, 2, 256, in, a, why, 48000) ||
            !shRender(pluginPath, steep, 2, 256, in, b, why) || !shRender(pluginPath, high, 2, 256, in, c, why))
            fail("fft::shift renders at 48 kHz, a steep envelope and a high sine", why);
        else
        {
            /* Rising zero crossings over a second at 48 kHz. */
            int rising = 0;

            for (size_t i = 24000 + 1; i < 72000 && i < a.size(); i++)
                rising += a[i - 1] < 0 && a[i] >= 0;

            const double clamped = shDb(blAt(b, 880, 0.5 + late, 1), 0.3);
            float over = 0;

            for (size_t i = 2 * 2048; i < c.size(); i++)
                over = fmaxf(over, fabsf(c[i]));
            okOrFail(abs(rising - 540) <= 1, "fft::shift: 100 Hz is 100 Hz at 48 kHz too",
                     num(rising) + " Hz for 440 plus 100");
            okOrFail(fabs(clamped + 24) < 1, "fft::shift: a formant's gain is held to 24 dB",
                     num(clamped) + " dB where the envelope falls 30");
            okOrFail(over < 1e-4f, "fft::shift: 15 kHz doubled, over Nyquist, is dropped", num(over));
        }
    }

    /* ---- the limits, held where they were measured: noise a few dB
       down once shifted, and a click smeared, but not by more ---- */
    {
        ShRun noise, click;
        vector<float> in, out, cin, cout;
        string why;

        noise.source = ShRun::NOISE;
        noise.ratio = 1.5f;
        click.source = ShRun::CLICK;
        click.ratio = 1.5f;
        if (!shRender(pluginPath, noise, 3, 256, in, out, why) || !shRender(pluginPath, click, 2, 256, cin, cout, why))
            fail("fft::shift renders noise and a click", why);
        else
        {
            const double db = shDb(fzRms(out, 1 + late, 3), fzRms(in, 1, 3 - late));
            const double at = 1 + late;
            const double early = fzRms(cout, at - 0.05, at - 0.005), all = fzRms(cout, at - 0.05, at + 0.1);
            const double earlyDb = 10 * log10(std::max(early * early * 0.045, 1e-30) / (all * all * 0.15));

            okOrFail(db > -4 && db < -1, "fft::shift: noise up a fifth comes out a few dB down",
                     num(db) + " dB");
            okOrFail(earlyDb < -6, "fft::shift: a click up a fifth smears, with little of it early",
                     num(earlyDb) + " dB of it more than 5 ms early");
        }
    }

    /* ---- at any window length ---- */
    {
        ShRun run;

        run.source = ShRun::VIBRATO;
        run.size = 256;
        run.ratio = 1.3f;
        run.formant = 0.5f;
        windowsAgree(pluginPath, shGraph(run), "sh", "out",
                     "fft::shift: the same at one sample a window and at five hundred");
    }

    /* ---- what it makes of a value it cannot use ---- */
    {
        struct Case { const char *what; ShRun a, b; };
        ShRun base;
        const auto with = [&](ShRun r, auto set) { set(r); return r; };

        base.ratio = 1.3f;
        base.formant = 0.5f;
        const vector<Case> cases = {
            { "a NaN ratio as 1", with(base, [](ShRun &r) { r.ratio = NAN; }), with(base, [](ShRun &r) { r.ratio = 1; }) },
            { "a ratio of 0 as 1", with(base, [](ShRun &r) { r.ratio = 0; }), with(base, [](ShRun &r) { r.ratio = 1; }) },
            { "a ratio of 8 as 4", with(base, [](ShRun &r) { r.ratio = 8; }), with(base, [](ShRun &r) { r.ratio = 4; }) },
            { "a ratio of 0.1 as 0.25", with(base, [](ShRun &r) { r.ratio = 0.1f; }),
              with(base, [](ShRun &r) { r.ratio = 0.25f; }) },
            { "a NaN offset as 0", with(base, [](ShRun &r) { r.offset = NAN; }), base },
            { "a NaN formant as 0", with(base, [](ShRun &r) { r.formant = NAN; }),
              with(base, [](ShRun &r) { r.formant = 0; }) },
            { "a NaN mix as 0", with(base, [](ShRun &r) { r.mix = NAN; }), with(base, [](ShRun &r) { r.mix = 0; }) },
            { "a NaN size as 2048", with(base, [](ShRun &r) { r.size = NAN; }), base },
            { "a size changed while it runs as the size it started with",
              with(base, [](ShRun &r) { r.resize = true; }), base },
            { "an infinite in as 0", with(base, [](ShRun &r) { r.constant = true; r.level = INFINITY; }),
              with(base, [](ShRun &r) { r.constant = true; r.level = 0; }) },
        };

        for (const Case &k : cases)
        {
            vector<float> in, a, b;
            string why;

            if (!shRender(pluginPath, k.a, 0.5, 256, in, a, why) || !shRender(pluginPath, k.b, 0.5, 256, in, b, why))
                fail(string("fft::shift renders ") + k.what, why);
            else
                okOrFail(same(a, b), string("fft::shift takes ") + k.what, "");
        }
    }

    /* ---- play: a quiet noise's shifted tail is held while it is heard,
       and let go ---- */
    {
        ShRun run;
        vector<NodeSpec> spec;
        vector< vector<float> > got;
        string why;

        run.source = ShRun::NOISE;
        run.ratio = 1.5f;
        spec = shGraph(run);
        fpQuiet(spec, 0.01f, 0.5);
        if (!render(pluginPath, spec, { { "sh", "out" }, { "sh", "play" } }, 256, (unsigned)(2 * FZ_RATE), got, why))
            fail("fft::shift renders for play", why);
        else
        {
            const long unheld = fpUnheld(got[0], got[1]), end = fpLast(got[1]);

            okOrFail(allFinite(got[0]) && unheld == 0 && end > 0 && end + 1 < (long)got[1].size(),
                     "fft::shift: play holds while the shifted sound is heard, then lets go",
                     num((double)unheld) + " samples heard with play at 0, last at " + num((double)end));
        }
    }
}

static void checkAdsrGated (const string &pluginPath)
{
    const float sr = TH_DEFAULT_SAMPLES;
    vector<float> got;
    string why;

    /* Attack half a second, so the square's fall at 0.5 s lands in it. */
    if (!render1(pluginPath, adsrGraph("sq", sr * 0.5f, 0, 1, sr * 0.05f),
                 "env", "out", 256, (unsigned)sr, got, why))
    {
        fail("env::adsr renders gated", why);
    }
    else
    {
        const size_t rise = (size_t)(sr * 0.25f), fall = (size_t)(sr * 0.5f);
        const float atFall = got[fall - 1];
        float before = 0, after = 0;

        for (size_t i = 0; i < rise - 64; i++)
            before = fmaxf(before, got[i]);
        for (size_t i = fall; i < got.size(); i++)
            after = fmaxf(after, got[i]);

        okOrFail(before == 0, "env::adsr: a wired trigger that starts low "
                 "holds the envelope until it rises", "peak " + num(before));
        okOrFail(atFall > 0.4f && atFall < 0.6f && after <= atFall + 1e-4f,
                 "env::adsr: a fall during the attack releases from the "
                 "level reached, not after the attack",
                 "at the fall " + num(atFall) + ", after it " + num(after));
        okOrFail(got[fall + (size_t)(sr * 0.06f)] == 0,
                 "env::adsr: and the release runs out in its own time",
                 "0.06 s on " + num(got[fall + (size_t)(sr * 0.06f)]));
    }

    /* A decay to 0 under a trigger held up: over, not starting again. */
    if (!render1(pluginPath, adsrGraph("one", 0, sr * 0.1f, 0, sr * 0.05f),
                 "env", "out", 256, (unsigned)sr, got, why))
    {
        fail("env::adsr renders a one-shot", why);
    }
    else
    {
        float late = 0;

        for (size_t i = (size_t)(sr * 0.2f); i < got.size(); i++)
            late = fmaxf(late, got[i]);

        okOrFail(got[0] > 0.99f && late == 0,
                 "env::adsr: a decay to a sustain of 0 under a held trigger "
                 "ends rather than starting over",
                 "first " + num(got[0]) + ", peak after 0.2 s " + num(late));
        okOrFail(got[1] < got[0],
                 "env::adsr: with no attack, the first rise starts the decay "
                 "once, on the first sample",
                 "first " + num(got[0]) + ", second " + num(got[1]));
    }

    /* A trigger that is a number, here none at all: attack, decay, then
       the release, as before. */
    if (!render1(pluginPath, adsrGraph("none", sr * 0.01f, sr * 0.01f, 0.5f,
                                       sr * 0.01f),
                 "env", "out", 256, 4410, got, why))
    {
        fail("env::adsr renders free-running", why);
    }
    else
    {
        okOrFail(peak(got, 0) > 0.99f && got.back() == 0,
                 "env::adsr: an unwired trigger still runs once, attack to "
                 "release", "peak " + num(peak(got, 0)));
    }

    /* At 50 Hz the square is up for 441 samples and down for 441, so
       inside the 2000 compared there are rises, attacks, decays, sustains
       and releases, and a release cut short by the next rise. */
    windowsAgree(pluginPath, adsrGraph("sq", 100, 150, 0.6f, 300, 50),
                 "env", "out",
                 "env::adsr: the same gated envelope at one sample a window "
                 "and at five hundred");
}

/* ---- osc::sample -------------------------------------------------------- */

/* The node that plays a file, and the only one here whose input is not a
 * number. What is claimed:
 *
 *   - at `freq = root' a file comes out frame for frame, exactly, with no
 *     interpolation happening at all -- which is the property a drum
 *     machine rests on and the one that catches an off-by-one in the
 *     playhead;
 *   - at twice `freq' it is half as long, which is what makes `root' a
 *     root note rather than a rate;
 *   - `play' is 1 for exactly as long as there is file and 0 after, so a
 *     graph can wire it straight to its io node and have the note be the
 *     sample's own length;
 *   - `loop' takes the last N frames again, forever, and the wrap lands
 *     on a frame rather than between two;
 *   - a file that is not there is silence and not a crash;
 *   - and a window boundary is not an event.
 *
 * The file is written here rather than shipped: what these want is a ramp
 * whose every frame is known in advance, and a ramp is not a sound
 * anybody would put in a kit.
 */

/* Sixteen-bit mono RIFF, little-endian, assembled byte by byte -- the
   same discipline the reader in plugins/osc/sampleslot.h keeps, and for
   the same reason: a struct write here would be the one place this
   harness stopped being true on a big-endian host. */
/* A wav whose header says something the file does not back up: `declared'
 * bytes in the `data' chunk however many frames actually follow, and
 * whatever `rate' is asked for however absurd.
 *
 * Both numbers size an allocation in the reader, and neither is bounded by
 * anything in the file, so both are worth a case. A `data' length of
 * 0xfffffff0 on a two-hundred-byte file used to reserve 8.6 GB -- which a
 * host with overcommit hands over and a 32-bit emscripten heap answers
 * with an uncaught bad_alloc -- and a sample rate of 1 turns a hundred
 * frames into a hundred seconds of audio on the way in.
 */
static bool writeOddWav (const string &path, size_t frames,
                         unsigned long declared, unsigned rate);

static bool writeWav (const string &path, const vector<float> &frames,
                      unsigned rate)
{
    FILE *f = fopen(path.c_str(), "wb");

    if (f == NULL)
        return false;

    const unsigned long bytes = (unsigned long)frames.size() * 2;
    unsigned char h[44];
    size_t at = 0;

    struct P {
        static void u32 (unsigned char *p, unsigned long v) {
            p[0] = (unsigned char)(v & 0xff);
            p[1] = (unsigned char)((v >> 8) & 0xff);
            p[2] = (unsigned char)((v >> 16) & 0xff);
            p[3] = (unsigned char)((v >> 24) & 0xff);
        }
        static void u16 (unsigned char *p, unsigned v) {
            p[0] = (unsigned char)(v & 0xff);
            p[1] = (unsigned char)((v >> 8) & 0xff);
        }
    };

    memcpy(h + at, "RIFF", 4);              at += 4;
    P::u32(h + at, 36 + bytes);             at += 4;
    memcpy(h + at, "WAVE", 4);              at += 4;
    memcpy(h + at, "fmt ", 4);              at += 4;
    P::u32(h + at, 16);                     at += 4;
    P::u16(h + at, 1);                      at += 2;   /* PCM      */
    P::u16(h + at, 1);                      at += 2;   /* mono     */
    P::u32(h + at, rate);                   at += 4;
    P::u32(h + at, rate * 2);               at += 4;
    P::u16(h + at, 2);                      at += 2;   /* align    */
    P::u16(h + at, 16);                     at += 2;   /* bits     */
    memcpy(h + at, "data", 4);              at += 4;
    P::u32(h + at, bytes);                  at += 4;

    fwrite(h, 1, at, f);

    for (size_t i = 0; i < frames.size(); i++)
    {
        double v = frames[i] * 32767.0;
        int q = (int)((v < 0) ? v - 0.5 : v + 0.5);
        unsigned char b[2];

        if (q > 32767)  q = 32767;
        if (q < -32768) q = -32768;

        P::u16(b, (unsigned)(q & 0xffff));
        fwrite(b, 1, 2, f);
    }

    fclose(f);

    return true;
}

/* The ramp every case below plays: RAMP_LEN frames, frame i holding
   i / RAMP_LEN, so a sample's value *is* its index and a comparison says
   which frame came out rather than merely that something did. */
#define RAMP_LEN 1000

/* See the declaration above. Deliberately not writeWav with arguments:
   what this writes is a header that is wrong, and a writer that can do
   both is a writer somebody edits the wrong half of. */
static bool writeOddWav (const string &path, size_t frames,
                         unsigned long declared, unsigned rate)
{
    FILE *f = fopen(path.c_str(), "wb");

    if (f == NULL)
        return false;

    const unsigned long bytes = (unsigned long)frames * 2;
    unsigned char h[44];
    size_t at = 0;

    struct P {
        static void u32 (unsigned char *p, unsigned long v) {
            p[0] = (unsigned char)(v & 0xff);
            p[1] = (unsigned char)((v >> 8) & 0xff);
            p[2] = (unsigned char)((v >> 16) & 0xff);
            p[3] = (unsigned char)((v >> 24) & 0xff);
        }
        static void u16 (unsigned char *p, unsigned v) {
            p[0] = (unsigned char)(v & 0xff);
            p[1] = (unsigned char)((v >> 8) & 0xff);
        }
    };

    memcpy(h + at, "RIFF", 4);              at += 4;
    P::u32(h + at, 36 + bytes);             at += 4;
    memcpy(h + at, "WAVE", 4);              at += 4;
    memcpy(h + at, "fmt ", 4);              at += 4;
    P::u32(h + at, 16);                     at += 4;
    P::u16(h + at, 1);                      at += 2;   /* PCM      */
    P::u16(h + at, 1);                      at += 2;   /* mono     */
    P::u32(h + at, rate);                   at += 4;
    P::u32(h + at, rate * 2);               at += 4;
    P::u16(h + at, 2);                      at += 2;   /* align    */
    P::u16(h + at, 16);                     at += 2;   /* bits     */
    memcpy(h + at, "data", 4);              at += 4;
    /* The lie, or the truth when the caller passes 0. */
    P::u32(h + at, declared ? declared : bytes);   at += 4;

    fwrite(h, 1, at, f);

    for (size_t i = 0; i < frames; i++)
    {
        /* Something audible, so that a file the reader *should* play is
           not confused with one it refused. */
        const unsigned char b[2] = { 0x00, 0x10 };

        fwrite(b, 1, 2, f);
    }

    return fclose(f) == 0;
}

static vector<NodeSpec> sampleGraph (const char *file, float freq, float root,
                                     float loop, float start)
{
    vector<NodeSpec> spec;
    NodeSpec smp;

    smp.name = "smp";
    smp.spelling = "osc/sample";

    Text f = { "file", file };
    Value fr = { "freq", freq };
    Value rt = { "root", root };
    Value lp = { "loop", loop };
    Value st = { "start", start };

    smp.texts.push_back(f);
    smp.values.push_back(fr);
    smp.values.push_back(rt);
    smp.values.push_back(lp);
    smp.values.push_back(st);

    spec.push_back(smp);

    return spec;
}

static void checkSample (const string &pluginPath)
{
    /* A directory of its own, with the `samples/' the node looks under,
       and THINK_DSP_PATH pointed at it -- which is the same search a
       .dsp goes through, so this exercises the lookup and not a path
       the harness handed over. */
    const string dir = thUtil::tempFile("statecheck-samples-");

    if (dir.empty())
    {
        fail("osc::sample: could not make a scratch directory", "");
        return;
    }

    std::filesystem::remove(dir);

    std::error_code ec;

    std::filesystem::create_directories(dir + "/samples", ec);

    if (ec)
    {
        fail("osc::sample: could not make a scratch directory", ec.message());
        return;
    }

    vector<float> ramp(RAMP_LEN), want(RAMP_LEN);

    for (int i = 0; i < RAMP_LEN; i++)
    {
        ramp[i] = (float)i / RAMP_LEN;

        /* What the file will hand back, which is not quite what went in:
           a 16-bit wav is written by multiplying by 32767 and rounding,
           and read by dividing by 32768. Comparing against the round
           trip rather than against the original lets every check below
           be exact -- a tolerance wide enough to swallow a quantization
           step is also wide enough to swallow a playhead half a frame
           out, which is the mistake these exist to catch. */
        want[i] = (float)((double)(int)(ramp[i] * 32767.0 + 0.5) / 32768.0);
    }

    if (!writeWav(dir + "/samples/ramp.wav", ramp, TH_DEFAULT_SAMPLES))
    {
        fail("osc::sample: could not write the scratch wav", "");
        std::filesystem::remove_all(dir, ec);
        return;
    }

    /* Three known ramps with different slopes; frame 16 separates them. */
    const float levels[] = { 0.0625f, 0.125f, 0.1875f };
    const char *layers[] = { "layer1.wav", "layer2.wav", "layer3.wav" };

    for (unsigned k = 0; k < 3; k++)
    {
        vector<float> layerRamp(64);

        for (unsigned i = 0; i < layerRamp.size(); i++)
            layerRamp[i] = (float)i / 64 * (float)(k + 1) * 0.25f;

        if (!writeWav(dir + "/samples/" + layers[k], layerRamp,
                      TH_DEFAULT_SAMPLES))
        {
            fail("osc::sample: could not write a layer wav", layers[k]);
            std::filesystem::remove_all(dir, ec);
            return;
        }
    }

#ifdef _WIN32
    _putenv_s("THINK_DSP_PATH", dir.c_str());
#else
    setenv("THINK_DSP_PATH", dir.c_str(), 1);
#endif

    /* ---- slices and reverse ---- */

    /* The ramp backwards, one quarter of it, a slice counted from the end,
       and a quarter backwards: each frame for frame between the 2 ms
       fades at its two ends, faded at both, then over. */
    {
        const int q = RAMP_LEN / 4;
        const struct { float slices, slice, reverse; int from, step, n;
                       const char *what; } cases[] = {
            { 0, 0, 1, RAMP_LEN - 1, -1, RAMP_LEN, "`reverse' plays it from "
              "the end back" },
            { 4, 2, 0, 2 * q, 1, q, "`slice = 2' of 4 is the third quarter" },
            { 4, -1, 0, 3 * q, 1, q, "`slice = -1' wraps to the last" },
            { 4, 1, 1, 2 * q - 1, -1, q, "a slice reversed" },
        };

        for (const auto &c : cases)
        {
            vector<NodeSpec> spec = sampleGraph("ramp.wav", 440, 440, 0, 0);
            vector<Watch> watch;
            vector< vector<float> > got;
            string why;

            spec[0].values.push_back(Value{ "slices", c.slices });
            spec[0].values.push_back(Value{ "slice", c.slice });
            spec[0].values.push_back(Value{ "reverse", c.reverse });
            spec[0].values.push_back(Value{ "trigger", 1 });
            watch.push_back(Watch{ "smp", "out" });
            watch.push_back(Watch{ "smp", "play" });

            if (!render(pluginPath, spec, watch, 256, RAMP_LEN + 100, got,
                        why))
            {
                fail("osc::sample renders", why);
                continue;
            }

            const int edge = (int)ceil(0.002 * TH_DEFAULT_SAMPLES) + 1;
            bool same = got[1][c.n] == 0 && got[1][c.n - 1] == 1 &&
                        fabs(got[0][0]) < 0.05 * fabs(want[c.from]) + 1e-6 &&
                        fabs(got[0][c.n - 1]) <
                            0.05 * fabs(want[c.from + (c.n - 1) * c.step]) +
                            1e-6;
            string detail = same ? "" : "it did not fade in and out and stop "
                                        "after " + num((double)c.n) +
                                        " frames";

            for (int i = edge; i < c.n - edge && same; i++)
                if (got[0][i] != want[c.from + i * c.step])
                {
                    same = false;
                    detail = "frame " + num((double)i) + ": " +
                             num(got[0][i]) + " against " +
                             num(want[c.from + i * c.step]);
                }

            okOrFail(same, string("osc::sample: ") + c.what, detail);
        }

        /* More slices than frames: a slice is a frame at the least, and
           nothing is read from outside the file. */
        vector<NodeSpec> spec = sampleGraph("layer1.wav", 440, 440, 0, 0);
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        spec[0].values.push_back(Value{ "slices", 256 });
        spec[0].values.push_back(Value{ "slice", 0 });
        spec[0].values.push_back(Value{ "trigger", 1 });
        watch.push_back(Watch{ "smp", "out" });
        watch.push_back(Watch{ "smp", "play" });

        okOrFail(render(pluginPath, spec, watch, 256, 400, got, why) &&
                 allFinite(got[0]) && peak(got[0], 0) <= 1 &&
                 got[1][0] == 1 && got[1][2] == 0,
                 "osc::sample: a slice shorter than a frame plays one and "
                 "stops, reading nothing outside the file", why);
    }

    /* ---- slices at the hits, and at listed frames ---- */

    /* Four bursts from silence at known frames. Where each slice plays
       from is the detector's (samplehitscheck holds it to the bursts);
       what is checked here is that the node plays exactly that: from its
       first frame with no fade-in, to the next cut with the fade-out, and
       stops there. */
    {
        const int len = 32000;
        const int at[] = { 2000, 9000, 15500, 26000 };
        const float amp[] = { 0.8f, 0.3f, 0.6f, 0.5f };
        vector<float> hits(len, 0), heard(len);
        uint32_t lcg = 7;

        for (int b = 0; b < 4; b++)
            for (int i = at[b]; i < len && i < at[b] + 3000; i++)
            {
                lcg = lcg * 1664525u + 1013904223u;
                hits[i] = amp[b] * expf(-(float)(i - at[b]) / 900.0f) *
                          ((float)(lcg >> 8) / (float)(1u << 23) - 1.0f);
            }

        for (int i = 0; i < len; i++)
        {
            const double v = hits[i] * 32767.0;

            heard[i] = (float)((double)(int)(v < 0 ? v - 0.5 : v + 0.5) /
                               32768.0);
        }

        thSampleHits found;

        thSampleFindHits(heard.data(), heard.size(), TH_DEFAULT_SAMPLES,
                         found);

        if (!writeWav(dir + "/samples/hits.wav", hits, TH_DEFAULT_SAMPLES) ||
            found.hits.size() != 4 || found.leadIn)
            fail("osc::sample: could not plant four hits to slice",
                 num((double)found.hits.size()));
        else
        {
            const size_t h[] = { found.hits[0].frame, found.hits[1].frame,
                                 found.hits[2].frame, found.hits[3].frame };
            /* The two strongest, in time: the first and third bursts. */
            const struct { float cut, slices, sens, slice, reverse;
                           const char *cuts; size_t lo, hi;
                           const char *what; } cases[] = {
                { 1, 0, 0.5f, 0, 0, "", h[0], h[1],
                  "`cut = 1' plays the first hit to the second" },
                { 1, 0, 0.5f, 3, 0, "", h[3], (size_t)len,
                  "...the last to the end of the file" },
                { 1, 0, 0.5f, -1, 0, "", h[3], (size_t)len,
                  "...`slice = -1' wraps to the last" },
                { 1, 2, 0.5f, 1, 0, "", h[2], (size_t)len,
                  "...`slices = 2' keeps the two strongest" },
                { 1, 0, 0.0f, 0, 0, "", 0, (size_t)len,
                  "...at sensitivity 0, none: the whole file, once" },
                { 2, 0, 0.5f, 0, 0, "9000 2000 2000 junk", 2000, 9000,
                  "`cut = 2' plays the frames listed, sorted, each once" },
                { 2, 0, 0.5f, -1, 0, "2000 9000 999999999", 9000,
                  (size_t)len, "...one past the end left out" },
                { 2, 0, 0.5f, 0, 0, "", 0, (size_t)len,
                  "...and with none listed, the whole file, once" },
                { 1, 0, 0.5f, 1, 1, "", h[1], h[2],
                  "a slice at the hits, reversed" },
            };

            for (const auto &c : cases)
            {
                vector<NodeSpec> spec = sampleGraph("hits.wav", 440, 440,
                                                    100, 0);
                vector<Watch> watch;
                vector< vector<float> > got;
                string why;

                spec[0].values.push_back(Value{ "cut", c.cut });
                spec[0].values.push_back(Value{ "slices", c.slices });
                spec[0].values.push_back(Value{ "sensitivity", c.sens });
                spec[0].values.push_back(Value{ "slice", c.slice });
                spec[0].values.push_back(Value{ "reverse", c.reverse });
                spec[0].values.push_back(Value{ "trigger", 1 });

                if (c.cuts[0] != 0)
                    spec[0].texts.push_back(Text{ "cuts", c.cuts });

                watch.push_back(Watch{ "smp", "out" });
                watch.push_back(Watch{ "smp", "play" });

                if (!render(pluginPath, spec, watch, 256, len + 300, got,
                            why))
                {
                    fail("osc::sample renders", why);
                    continue;
                }

                const int n = (int)(c.hi - c.lo);
                const int edge = (int)ceil(0.002 * TH_DEFAULT_SAMPLES) + 1;
                const bool back = c.reverse > 0;
                bool same = got[1][n - 1] == 1 && got[1][n] == 0;
                string detail = same ? "" : "it did not stop after " +
                                            num((double)n) + " frames";

                /* Forward, from frame 0 itself: no fade-in. */
                for (int i = back ? edge : 0; i < n - edge && same; i++)
                {
                    const size_t from = back ? c.hi - 1 - i : c.lo + i;

                    if (got[0][i] != heard[from])
                    {
                        same = false;
                        detail = "frame " + num((double)i) + ": " +
                                 num(got[0][i]) + " against " +
                                 num(heard[from]);
                    }
                }

                okOrFail(same, string("osc::sample: ") + c.what, detail);
            }

            /* Sound before the first hit is a slice of its own, the first:
               a low tone, too slow to be a hit, then a burst. */
            {
                vector<float> lead(hits);

                for (int i = 0; i < at[0]; i++)
                    lead[i] = 0.05f * sinf((float)i * 0.01f);

                vector<NodeSpec> spec = sampleGraph("leadin.wav", 440, 440,
                                                    0, 0);
                vector<Watch> watch;
                vector< vector<float> > got;
                string why;
                size_t played = 0;

                spec[0].values.push_back(Value{ "cut", 1 });
                spec[0].values.push_back(Value{ "slice", 0 });
                spec[0].values.push_back(Value{ "trigger", 1 });
                watch.push_back(Watch{ "smp", "play" });

                const bool rendered =
                    writeWav(dir + "/samples/leadin.wav", lead,
                             TH_DEFAULT_SAMPLES) &&
                    render(pluginPath, spec, watch, 256, len, got, why);

                for (size_t i = 0; rendered && i < got[0].size(); i++)
                    played += got[0][i] > 0;

                okOrFail(rendered && played > 0 && played <= h[0] + 50 &&
                         played + 300 >= h[0],
                         "osc::sample: sound before the first hit plays as "
                         "the first slice, up to that hit",
                         num((double)played) + " frames, the hit at " +
                         num((double)h[0]));
            }

            /* Two listed frames of a 96 kHz file that land on one engine
               frame at 44.1 kHz are one cut, not a slice with nothing in
               it. */
            {
                vector<NodeSpec> spec = sampleGraph("fast.wav", 440, 440, 0,
                                                    0);
                vector<Watch> watch;
                vector< vector<float> > got;
                string why;
                size_t played = 0;

                spec[0].values.push_back(Value{ "cut", 2 });
                spec[0].values.push_back(Value{ "slice", 1 });
                spec[0].values.push_back(Value{ "trigger", 1 });
                spec[0].texts.push_back(Text{ "cuts", "1000 1001 5000" });
                watch.push_back(Watch{ "smp", "play" });

                const bool rendered =
                    writeWav(dir + "/samples/fast.wav", hits, 96000) &&
                    render(pluginPath, spec, watch, 256, 20000, got, why);

                for (size_t i = 0; rendered && i < got[0].size(); i++)
                    played += got[0][i] > 0;

                const size_t from = thSampleEngineFrame(5000,
                                                        TH_DEFAULT_SAMPLES,
                                                        96000);
                const size_t to = thSampleEngineFrame(len, TH_DEFAULT_SAMPLES,
                                                      96000);

                okOrFail(rendered && played + 2 >= to - from &&
                         played <= to - from + 2,
                         "osc::sample: two cuts on one engine frame are one",
                         num((double)played) + " frames, not " +
                         num((double)(to - from)));
            }

            /* In an engine at another rate, the same cut: the first engine
               frame at or past the file's. */
            vector<NodeSpec> spec = sampleGraph("hits.wav", 440, 440, 0, 0);
            vector<Watch> watch;
            vector< vector<float> > got;
            string why;

            spec[0].values.push_back(Value{ "cut", 1 });
            spec[0].values.push_back(Value{ "slice", 1 });
            spec[0].values.push_back(Value{ "trigger", 1 });
            watch.push_back(Watch{ "smp", "play" });

            const size_t lo = thSampleEngineFrame(h[1], 48000,
                                                  TH_DEFAULT_SAMPLES);
            const size_t hi = thSampleEngineFrame(h[2], 48000,
                                                  TH_DEFAULT_SAMPLES);
            const bool rendered = render(pluginPath, spec, watch, 256,
                                         40000, got, why, 48000);
            size_t played = 0;

            for (size_t i = 0; rendered && i < got[0].size(); i++)
                played += got[0][i] > 0;

            okOrFail(rendered && played == hi - lo,
                     "osc::sample: a slice at the hits, in an engine at "
                     "48 kHz, is the same stretch of a 44.1 kHz file",
                     num((double)played) + " frames, not " +
                     num((double)(hi - lo)));
        }
    }

    /* ---- frame for frame at freq = root ---- */

    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "smp", "out" };
        Watch w1 = { "smp", "play" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath, sampleGraph("ramp.wav", 440, 440, 0, 0),
                    watch, 256, RAMP_LEN + 500, got, why))
            fail("osc::sample renders", why);
        else
        {
            bool same = true;
            string detail;

            for (int i = 0; i < RAMP_LEN && same; i++)
                if (got[0][i] != want[i])
                {
                    same = false;
                    detail = "frame " + num((double)i) + ": " +
                             num(got[0][i]) + " against " + num(want[i]);
                }

            okOrFail(same, "osc::sample: at `freq = root' the file comes out "
                           "frame for frame", detail);

            /* ---- and `play' is the file's own length ---- */

            bool held = true;

            for (int i = 0; i < RAMP_LEN && held; i++)
                if (got[1][i] != 1)
                {
                    held = false;
                    detail = "`play' was " + num(got[1][i]) + " at frame " +
                             num((double)i) + ", inside the file";
                }

            for (size_t i = RAMP_LEN; i < got[1].size() && held; i++)
                if (got[1][i] != 0)
                {
                    held = false;
                    detail = "`play' was " + num(got[1][i]) + " at frame " +
                             num((double)i) + ", past the end";
                }

            okOrFail(held, "osc::sample: `play' is 1 for exactly the frames "
                           "the file has", detail);
        }
    }

    /* ---- an octave up is half as long ---- */

    /* Which is the whole of what `root' means: the file is read at
       freq/root frames a sample, so 880 against a root of 440 takes half
       the time and every other frame comes out. */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "smp", "out" };
        Watch w1 = { "smp", "play" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath, sampleGraph("ramp.wav", 880, 440, 0, 0),
                    watch, 256, RAMP_LEN, got, why))
            fail("osc::sample renders", why);
        else
        {
            bool same = true;
            string detail;

            for (int i = 0; i < RAMP_LEN / 2 && same; i++)
                if (got[0][i] != want[i * 2])
                {
                    same = false;
                    detail = "frame " + num((double)i) + ": " +
                             num(got[0][i]) + " against frame " +
                             num((double)(i * 2)) + "'s " + num(want[i * 2]);
                }

            okOrFail(same && got[1][RAMP_LEN / 2 + 2] == 0,
                     "osc::sample: at twice `root' it is half as long",
                     detail.empty() ? "`play' did not drop at the halfway "
                                      "mark" : detail);
        }
    }

    /* ---- the loop takes the last frames again ---- */

    /* `loop = 200' means the last two hundred frames repeat, so after
       frame 999 the playhead is at 800 and the output is the ramp's top
       fifth over and over. Landing on a frame rather than between two is
       what stops the wrap clicking, and a ramp is the signal that shows
       it: any error puts a step in a straight line. */
    {
        vector<float> out;
        string why;
        const int loop = 200;

        if (!render1(pluginPath,
                     sampleGraph("ramp.wav", 440, 440, (float)loop, 0),
                     "smp", "out", 256, RAMP_LEN * 3, out, why))
            fail("osc::sample renders", why);
        else
        {
            bool wraps = true;
            string detail;

            for (size_t i = RAMP_LEN; i < out.size() && wraps; i++)
            {
                const int at = RAMP_LEN - loop +
                               (int)((i - RAMP_LEN) % (size_t)loop);

                if (out[i] != want[at])
                {
                    wraps = false;
                    detail = "frame " + num((double)i) + ": " +
                             num(out[i]) + " against frame " +
                             num((double)at) + "'s " + num(want[at]);
                }
            }

            okOrFail(wraps, "osc::sample: `loop' takes the last frames again, "
                            "landing on one", detail);
        }
    }

    /* ---- and a file that is not there is silence ---- */

    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "smp", "out" };
        Watch w1 = { "smp", "play" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath, sampleGraph("nosuchthing.wav", 440, 440, 0, 0),
                    watch, 256, 2000, got, why))
            fail("osc::sample renders", why);
        else
        {
            bool quiet = true;

            for (size_t i = 0; i < got[0].size() && quiet; i++)
                if (got[0][i] != 0 || got[1][i] != 0)
                    quiet = false;

            okOrFail(quiet, "osc::sample: a file that is not there is silence "
                            "with `play' down, not a crash", "");
        }
    }

    /* ---- a header that says more than the file holds ---- */

    /* Every one of these is silence rather than a crash, which is the same
       promise the missing file above makes. They are rendered rather than
       reasoned about because what they are guarding is an allocation: the
       sizes come out of the header, and the only way to know a bound is
       enforced is to hand it a number past the bound. */
    {
        static const struct { const char *file; const char *what;
                              size_t frames; unsigned long declared;
                              unsigned rate; bool plays; } odd[] = {
            /* Claims ~4 GB of data and holds four hundred bytes. Read: the
               frames that are there are real and get played, and only the
               length field was nonsense. */
            { "hugelen.wav",  "a `data' length past the end of the file",
              200, 0xfffffff0UL, TH_DEFAULT_SAMPLES, true },
            /* Claims twice the frames it has: the honest truncation, which
               is a thing a half-written file really is. Read, for the same
               reason. */
            { "trunc.wav",    "a `data' length twice the frames there are",
              200, 800UL, TH_DEFAULT_SAMPLES, true },
            /* One hertz: resampling to the synth's rate asks for forty
               thousand times as many frames as the file has, which is past
               what the playhead can address. Refused. */
            { "slowrate.wav", "a sample rate of 1 Hz",
              1000, 0, 1, false },
        };

        for (size_t c = 0; c < sizeof(odd) / sizeof(odd[0]); c++)
        {
            vector<Watch> watch;
            vector< vector<float> > got;
            string why;

            Watch w0 = { "smp", "out" };
            Watch w1 = { "smp", "play" };

            watch.push_back(w0);
            watch.push_back(w1);

            if (!writeOddWav(dir + "/samples/" + odd[c].file,
                             odd[c].frames, odd[c].declared, odd[c].rate))
            {
                fail("osc::sample: could not write the scratch wav", "");
                continue;
            }

            if (!render(pluginPath, sampleGraph(odd[c].file, 440, 440, 0, 0),
                        watch, 256, 2000, got, why))
            {
                fail(string("osc::sample: ") + odd[c].what +
                     " brought the render down", why);
                continue;
            }

            /* Which of the two answers, and not merely "it did not
               crash": a host that overcommits hands over the 8.6 GB the
               bad length asks for and carries on, so a case that only
               asserted survival would pass on the code that had no bound
               at all. `hugelen' and `trunc' hold real frames and have to
               come out sounding; the length that cannot be played has to
               come out silent. */
            bool sounded = false, finite = true;

            for (size_t i = 0; i < got[0].size(); i++)
            {
                if (!thIsFinite(got[0][i]) || !thIsFinite(got[1][i]))
                    finite = false;

                if (got[0][i] != 0 || got[1][i] != 0)
                    sounded = true;
            }

            okOrFail(finite && sounded == odd[c].plays,
                     string("osc::sample: ") + odd[c].what +
                     (odd[c].plays ? " plays the frames that are there"
                                   : " is refused, and is silence"),
                     finite ? (sounded ? "it sounded" : "it was silent")
                            : "a sample was not a number");
        }
    }

    /* ---- velocity boundaries, fallback, and one choice per hit ---- */

    {
        static const float selects[] = { 0, 0.33334f, 0.66667f, 1 };
        static const unsigned chosen[] = { 0, 1, 2, 2 };
        bool good = true;
        string detail;

        for (unsigned k = 0; k < 4 && good; k++)
        {
            vector<NodeSpec> spec = sampleGraph(layers[0], 440, 440, 0, 16);
            spec[0].texts.push_back(Text{ "file2", layers[1] });
            spec[0].texts.push_back(Text{ "file3", layers[2] });
            spec[0].values.push_back(Value{ "select", selects[k] });
            spec[0].values.push_back(Value{ "trigger", 1 });
            vector<float> out;
            string why;

            if (!render1(pluginPath, spec, "smp", "out", 1, 1, out, why))
            {
                good = false;
                detail = why;
            }
            else if (fabs(out[0] / TH_MAX - levels[chosen[k]]) > 0.0001f)
            {
                good = false;
                detail = "select " + num(selects[k]) + " gave " +
                         num(out[0] / TH_MAX);
            }
        }

        okOrFail(good, "osc::sample: select chooses the three layers at "
                       "the split boundaries", detail);

        vector<NodeSpec> spec = sampleGraph(layers[0], 440, 440, 0, 16);
        spec[0].texts.push_back(Text{ "file2", layers[1] });
        spec[0].values.push_back(Value{ "select", 1 });
        spec[0].values.push_back(Value{ "trigger", 1 });
        vector<float> out;
        string why;

        if (!render1(pluginPath, spec, "smp", "out", 1, 1, out, why))
            fail("osc::sample: missing layer fallback renders", why);
        else
            okOrFail(fabs(out[0] / TH_MAX - levels[1]) < 0.0001f,
                     "osc::sample: an empty file3 falls back to file2", "");

        spec[0].texts.clear();
        spec[0].texts.push_back(Text{ "file", layers[0] });

        if (!render1(pluginPath, spec, "smp", "out", 1, 1, out, why))
            fail("osc::sample: single-file fallback renders", why);
        else
            okOrFail(fabs(out[0] / TH_MAX - levels[0]) < 0.0001f,
                     "osc::sample: missing file2 and file3 use file", "");
    }

    /* The alternate counter belongs to the synth, not the voice: send
       successive edges to two nodes and verify 1, 2, 3, 1. In the same
       run, every edge is counted once, including after the other voice
       was last to sound. */
    {
        thSynth synth(pluginPath, 1, TH_DEFAULT_SAMPLES);
        thSynthTree tree("sample-layers", &synth);
        vector<NodeSpec> spec = sampleGraph(layers[0], 440, 440, 0, 16);
        spec[0].texts.push_back(Text{ "file2", layers[1] });
        spec[0].texts.push_back(Text{ "file3", layers[2] });
        spec[0].values.push_back(Value{ "alternate", 1 });
        NodeSpec other = spec[0];
        other.name = "other";
        spec.push_back(other);
        string why;

        if (!buildGraph(synth, tree, spec, why))
            fail("osc::sample: alternate graph loads", why);
        else
        {
            thNode *nodes[] = { tree.findNode("smp"), tree.findNode("other") };
            bool good = true;
            string detail;

            for (unsigned hit = 0; hit < 4 && good; hit++)
            {
                nodes[0]->setArg("trigger", 0.0f);
                nodes[1]->setArg("trigger", 0.0f);
                tree.setActiveNodes();
                tree.process(1);

                thNode *n = nodes[hit % 2];
                n->setArg("trigger", 1.0f);
                tree.setActiveNodes();
                tree.process(1);
                const float actual = (*n->getArg("out"))[0] / TH_MAX;

                if (fabs(actual - levels[hit % 3]) > 0.0001f)
                {
                    good = false;
                    detail = "hit " + num(hit) + " gave " + num(actual);
                }
            }

            okOrFail(good, "osc::sample: alternate cycles 1, 2, 3, 1 "
                           "across voices", detail);
        }
    }

    {
        thSynth synth(pluginPath, 1, TH_DEFAULT_SAMPLES);
        thSynthTree tree("sample-select-latch", &synth);
        vector<NodeSpec> spec = sampleGraph(layers[0], 440, 440, 0, 16);
        spec[0].texts.push_back(Text{ "file2", layers[1] });
        spec[0].texts.push_back(Text{ "file3", layers[2] });
        string why;

        if (!buildGraph(synth, tree, spec, why))
            fail("osc::sample: select latch graph loads", why);
        else
        {
            thNode *n = tree.findNode("smp");
            n->setArg("trigger", 1.0f);
            n->setArg("select", 0.0f);
            tree.setActiveNodes();
            tree.process(1);

            n->setArg("select", 1.0f);
            tree.setActiveNodes();
            tree.process(1);
            const float held = (*n->getArg("out"))[0] / TH_MAX;

            n->setArg("trigger", 0.0f);
            tree.setActiveNodes();
            tree.process(1);
            n->setArg("trigger", 1.0f);
            tree.setActiveNodes();
            tree.process(1);
            const float next = (*n->getArg("out"))[0] / TH_MAX;

            okOrFail(fabs(held - 17.0f / 64 * 0.25f) < 0.0001f &&
                     fabs(next - levels[2]) < 0.0001f,
                     "osc::sample: select is latched until the next "
                     "trigger edge",
                     "held " + num(held) + ", next " + num(next));
        }
    }

    /* ---- `xfade' takes the seam out of a loop ---- */

    /* The ramp looped over its last 200 frames jumps from 0.999 back to
       0.8 every time round, which is the click a loop cut from a
       recording makes. With a hundred frames of crossfade the largest
       step from one sample to the next has to be under a tenth of that
       jump. Not down to the ramp's own slope: the two ends of a ramp are
       correlated, and an equal-power fade of correlated signals bulges by
       up to a factor of root two in the middle, which on a jump of a
       fifth is a step of about 0.015 a frame -- and
       at `xfade = 0' the jump has to still be there, to the bit, so the
       knob at zero is the loop it always was. */
    {
        vector<NodeSpec> plain = sampleGraph("ramp.wav", 440, 440, 200, 0);
        vector<NodeSpec> faded = plain;
        vector<NodeSpec> zero = plain;
        vector<float> a, b, z;
        string why;

        faded[0].values.push_back(Value{ "xfade", 100 });
        zero[0].values.push_back(Value{ "xfade", 0 });

        if (!render1(pluginPath, plain, "smp", "out", 256, 3000, a, why) ||
            !render1(pluginPath, faded, "smp", "out", 256, 3000, b, why) ||
            !render1(pluginPath, zero, "smp", "out", 256, 3000, z, why))
            fail("osc::sample renders", why);
        else
        {
            double da = 0, db = 0;

            for (size_t i = 1; i < a.size(); i++)
            {
                da = fmax(da, fabs((double)a[i] - a[i - 1]) / TH_MAX);
                db = fmax(db, fabs((double)b[i] - b[i - 1]) / TH_MAX);
            }

            okOrFail(da > 0.15 && db < da / 10 && a == z,
                     "osc::sample: `xfade' crossfades the loop's seam, and "
                     "at 0 leaves the jump exactly where it was",
                     "largest step " + num(da) + " without, " + num(db) +
                     " with");
        }
    }

    windowsAgree(pluginPath, sampleGraph("ramp.wav", 331, 440, 200, 17),
                 "smp", "out",
                 "osc::sample: the same playback at one sample a window and "
                 "at five hundred");

    std::filesystem::remove_all(dir, ec);
}

/* osc::wavetable, rendered: the frames where `position' says, from where
   `reset' says, at the pitch `freq' says, never aliasing, and continuous
   across every level and frame it crossfades. */
static vector<NodeSpec> wavetableGraph (const char *file, float freq,
                                        float position, float phase)
{
    vector<NodeSpec> spec;
    NodeSpec wt;

    wt.name = "wt";
    wt.spelling = "osc/wavetable";
    wt.texts.push_back(Text{ "file", file });
    wt.values.push_back(Value{ "freq", freq });
    wt.values.push_back(Value{ "position", position });
    wt.values.push_back(Value{ "phase", phase });
    wt.values.push_back(Value{ "reset", 1 });
    spec.push_back(wt);

    return spec;
}

static bool renderWavetable (const string &pluginPath, const char *file,
                             float freq, float position, float phase,
                             unsigned samples, vector<float> &got,
                             int rate = TH_DEFAULT_SAMPLES)
{
    vector<Watch> watch = { Watch{ "wt", "out" } };
    vector< vector<float> > out;
    string why;

    if (!render(pluginPath, wavetableGraph(file, freq, position, phase),
                watch, 256, samples, out, why, rate))
    {
        fail("osc::wavetable renders", why);
        return false;
    }

    got = out[0];

    if (!allFinite(got))
    {
        fail("osc::wavetable renders", "a sample that is not a number");
        return false;
    }

    return true;
}

/* The worst bin of `y' that is not a harmonic of `hz', against its
   fundamental, in dB: Blackman-Harris windowed, so a harmonic's leakage is
   not taken for an image. */
static double imagesDb (vector<float> y, double hz, int rate)
{
    const size_t n = 1 << 14;
    vector<double> re(n, 0.0), im(n, 0.0);
    const thWaveTwiddles &tw = thWaveTwiddleTable();

    for (size_t i = 0; i < n && i < y.size(); i++)
    {
        const double a = 2 * M_PI * (double)i / n;

        re[i] = y[i] * (0.35875 - 0.48829 * cos(a) + 0.14128 * cos(2 * a) -
                        0.01168 * cos(3 * a));
    }

    thRealFft(re, im, 14, tw.wr, tw.wi, 1);

    const double binHz = (double)rate / n;
    double fundamental = 0, worst = 0;

    for (size_t b = 1; b < n / 2; b++)
    {
        const double mag = sqrt(re[b] * re[b] + im[b] * im[b]);
        const double f = b * binHz;
        const double near = fabs(f / hz - floor(f / hz + 0.5)) * hz;

        if (fabs(f - hz) < 2 * binHz)
            fundamental = fmax(fundamental, mag);
        else if (near > 6 * binHz)
            worst = fmax(worst, mag);
    }

    return 20 * log10(worst / fundamental);
}

static void checkWavetable (const string &pluginPath)
{
    const string dir = thUtil::tempFile("statecheck-wavetables-");
    std::error_code ec;

    std::filesystem::remove(dir);
    std::filesystem::create_directories(dir + "/samples", ec);

    if (dir.empty() || ec)
    {
        fail("osc::wavetable: could not make a scratch directory", "");
        return;
    }

#ifdef _WIN32
    _putenv_s("THINK_DSP_PATH", dir.c_str());
#else
    setenv("THINK_DSP_PATH", dir.c_str(), 1);
#endif

    /* Four frames of 2048: a sine, a saw of 20, a square of 20, the second
       harmonic. As functions of the phase, for what each should sound. */
    const size_t n = 2048;
    auto wave = [] (int frame, double ph)
    {
        double v = 0;

        if (frame == 0)
            v = sin(2 * M_PI * ph);
        else if (frame == 3)
            v = sin(4 * M_PI * ph);
        else
            for (int h = 1; h <= 20; h++)
                if (frame == 1 || h % 2)
                    v += 0.5 * sin(2 * M_PI * h * ph) / h;

        return v;
    };
    vector<float> four, saw;

    for (int f = 0; f < 4; f++)
        for (size_t t = 0; t < n; t++)
            four.push_back((float)wave(f, (double)t / n));

    for (size_t t = 0; t < n; t++)
    {
        double v = 0;

        for (int h = 1; h <= 1023; h++)
            v += 0.5 * sin(2 * M_PI * (double)((h * t) % n) / n) / h;

        saw.push_back((float)v);
    }

    if (!writeWav(dir + "/samples/four.wav", four, 44100) ||
        !writeWav(dir + "/samples/saw.wav", saw, 44100))
    {
        fail("osc::wavetable: could not write the scratch tables", "");
        std::filesystem::remove_all(dir, ec);
        return;
    }

    const int R = TH_DEFAULT_SAMPLES;
    /* Low enough that level 0 alone plays, and a step of one sample of it
       a frame, so the read lands on its samples. */
    const float slow = (float)R / 4096;

    /* `position' through the frames, from `reset' at `phase'. */
    {
        const struct { float position, phase, freq;
                       double a, b, mix; const char *what; } cases[] = {
            { 0, 0, slow, 0, 0, 0, "position 0 is the first frame" },
            { 1.0f / 3, 0, slow, 1, 1, 0, "1/3 the second" },
            { 1.0f / 6, 0, slow, 0, 1, 0.5, "1/6 halfway from the first "
              "to the second" },
            { 1, 0, slow, 3, 3, 0, "1 the last" },
            { 0, 0.25f, slow, 0, 0, 0, "`reset' starts it at `phase'" },
            { 0, 0, -slow, 0, 0, 0, "a negative `freq' runs it backward" },
            { 0, 0.25f, 0, 0, 0, 0, "a `freq' of 0 holds the wave where it "
              "is" },
        };

        for (const auto &c : cases)
        {
            vector<float> got;

            if (!renderWavetable(pluginPath, "four.wav", c.freq, c.position,
                                 c.phase, 600, got))
                continue;

            double worst = 0;

            for (size_t i = 0; i < got.size(); i++)
            {
                double ph = c.phase + (double)i * c.freq / R;

                ph -= floor(ph);

                const double want = wave((int)c.a, ph) +
                    (wave((int)c.b, ph) - wave((int)c.a, ph)) * c.mix;

                worst = fmax(worst, fabs(got[i] - want));
            }

            okOrFail(worst < 2e-3, string("osc::wavetable: ") + c.what,
                     "off by " + num(worst));
        }
    }

    /* What it should not play: NaN `position' is 0; NaN, 0 and past
       Nyquist `freq' silence; a note under Nyquist and over every level
       finite. */
    {
        vector<float> nanPos, zeroPos, nanHz, over, high, none;
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const bool rendered =
            renderWavetable(pluginPath, "four.wav", 440, nan, 0, 400, nanPos) &&
            renderWavetable(pluginPath, "four.wav", 440, 0, 0, 400, zeroPos) &&
            renderWavetable(pluginPath, "four.wav", nan, 0, 0, 400, nanHz) &&
            renderWavetable(pluginPath, "four.wav", 30000, 0, 0, 400, over) &&
            renderWavetable(pluginPath, "saw.wav", 21000, 0, 0, 400, high) &&
            renderWavetable(pluginPath, "nosuch.wav", 440, 0, 0, 400, none);

        okOrFail(rendered && nanPos == zeroPos && peak(nanHz, 0) == 0 &&
                 peak(over, 0) == 0 && allFinite(high) &&
                 peak(high, 0) <= 1.3 && peak(none, 0) == 0,
                 "osc::wavetable: NaN `position' is 0; NaN `freq', past "
                 "Nyquist and no file are silent; just under Nyquist is "
                 "finite", "");
    }

    /* No aliasing: a saw of every harmonic a frame can hold, at three
       pitches, nothing but its harmonics over the line. */
    for (double hz : { 344.0, 5000.0, 10000.0 })
    {
        vector<float> got;

        if (!renderWavetable(pluginPath, "saw.wav", (float)hz, 0, 0,
                             1 << 14, got))
            continue;

        const double db = imagesDb(got, hz, R);

        okOrFail(db < -75, "osc::wavetable: a saw at " + num(hz) +
                           " Hz has nothing but its harmonics over -75 dB",
                 num(db) + " dB");
    }

    /* Continuous across every level boundary (where a half-octave more
       stops fitting) and across a frame boundary: just either side, the
       same wave. */
    {
        double worstLevel = 0;

        for (int m = 0; m < 16; m++)
        {
            const double fit = 511.0 / pow(2.0, m / 2.0);
            const double hz = R * 0.5 / fit;

            if (hz >= R * 0.45)
                break;

            vector<float> below, above;

            if (!renderWavetable(pluginPath, "saw.wav", (float)(hz * 0.99999),
                                 0, 0, 256, below) ||
                !renderWavetable(pluginPath, "saw.wav", (float)(hz * 1.00001),
                                 0, 0, 256, above))
                continue;

            /* The phases part by 1e-5 a cycle a cycle: a few periods. */
            for (size_t i = 0; i < 64; i++)
                worstLevel = fmax(worstLevel, fabs(below[i] - above[i]));
        }

        vector<float> before, after;
        const bool framed =
            renderWavetable(pluginPath, "four.wav", 440, 1.0f / 3 - 1e-6f, 0,
                            256, before) &&
            renderWavetable(pluginPath, "four.wav", 440, 1.0f / 3 + 1e-6f, 0,
                            256, after);
        double worstFrame = 0;

        for (size_t i = 0; framed && i < before.size(); i++)
            worstFrame = fmax(worstFrame, fabs(before[i] - after[i]));

        okOrFail(worstLevel < 5e-3 && framed && worstFrame < 1e-4,
                 "osc::wavetable: continuous across every level and frame "
                 "it crossfades",
                 "levels " + num(worstLevel) + ", frames " + num(worstFrame));
    }

    /* A note too high for any harmonic but its first still has that one
       whole: the saw's, half full scale. */
    {
        vector<float> got;
        double sum = 0;

        if (renderWavetable(pluginPath, "saw.wav", 18000, 0, 0, 4096, got))
            for (size_t i = 256; i < got.size(); i++)
                sum += (double)got[i] * got[i];

        const double rms = sqrt(sum / (got.size() > 256 ? got.size() - 256
                                                        : 1));

        okOrFail(fabs(rms - 0.5 / sqrt(2.0)) < 0.02,
                 "osc::wavetable: at 18 kHz the fundamental plays whole",
                 "RMS " + num(rms));
    }

    /* A table is cycles at any rate: in an engine at 48 kHz, 440 Hz is
       440 cycles a second. */
    {
        vector<float> got;
        int up = 0;

        if (renderWavetable(pluginPath, "four.wav", 440, 0, 0, 48000, got,
                            48000))
            for (size_t i = 1; i < got.size(); i++)
                up += got[i - 1] < 0 && got[i] >= 0;

        okOrFail(up >= 439 && up <= 441,
                 "osc::wavetable: a 44.1 kHz table at 440 Hz in a 48 kHz "
                 "engine", num((double)up) + " cycles");
    }

    std::filesystem::remove_all(dir, ec);
}

/* Zones, and a file that arrives late. Each wav is one constant level, so
   which zone played is the level that came out. */
static vector<NodeSpec> zoneGraph (const char *file, float freq)
{
    vector<NodeSpec> spec = sampleGraph(file, freq, 261.63f, 0, 0);

    spec[0].values.push_back(Value{ "trigger", 1 });

    return spec;
}

static float zoneLevel (const string &pluginPath, const char *file, int note,
                        string &why)
{
    vector<float> out;
    const float freq = (float)(440.0 * pow(2.0, (note - 69) / 12.0));

    if (!render1(pluginPath, zoneGraph(file, freq), "smp", "out", 256, 512,
                 out, why))
        return -1;

    return out[300];
}

/* ---- osc::stretch --------------------------------------------------------
 *
 * Two seconds of a 440 Hz sine at half scale. At half speed it is still
 * 440 and lasts four seconds; at pitch 2 it is 880 and lasts two; a
 * steady tone comes out at its own level, the four Hann grains summing to
 * a constant; and a looped playhead never runs out.
 */
static vector<NodeSpec> stretchGraph (float speed, float pitch, float loop)
{
    NodeSpec n;

    n.name = "st";
    n.spelling = "osc/stretch";
    n.texts.push_back(Text{ "file", "tone.wav" });
    n.values.push_back(Value{ "speed", speed });
    n.values.push_back(Value{ "pitch", pitch });
    n.values.push_back(Value{ "size", 2048 });
    n.values.push_back(Value{ "loop", loop });

    return vector<NodeSpec>(1, n);
}

static void checkStretch (const string &pluginPath)
{
    const string dir = thUtil::tempFile("statecheck-stretch-");
    std::error_code ec;

    if (dir.empty())
    {
        fail("osc::stretch: could not make a scratch directory", "");
        return;
    }

    std::filesystem::remove(dir);
    std::filesystem::create_directories(dir + "/samples", ec);

    vector<float> tone(2 * TH_DEFAULT_SAMPLES);

    for (size_t i = 0; i < tone.size(); i++)
        tone[i] = 0.5f * (float)sin(2 * M_PI * 440 * (double)i /
                                    TH_DEFAULT_SAMPLES);

    if (ec || !writeWav(dir + "/samples/tone.wav", tone, TH_DEFAULT_SAMPLES))
    {
        fail("osc::stretch: could not write the scratch wav", "");
        std::filesystem::remove_all(dir, ec);
        return;
    }

#ifdef _WIN32
    _putenv_s("THINK_DSP_PATH", dir.c_str());
#else
    setenv("THINK_DSP_PATH", dir.c_str(), 1);
#endif

    const unsigned sr = TH_DEFAULT_SAMPLES;
    const struct { float speed, pitch; double hz, lasts; const char *what; }
        cases[] = {
        { 0.5f, 1, 440, 4, "half speed is the same pitch for twice as long" },
        { 1, 2, 880, 2, "pitch 2 is an octave up for as long as it was" },
    };

    for (const auto &c : cases)
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        watch.push_back(Watch{ "st", "out" });
        watch.push_back(Watch{ "st", "play" });

        if (!render(pluginPath, stretchGraph(c.speed, c.pitch, 0), watch, 256,
                    5 * sr, got, why))
        {
            fail("osc::stretch renders", why);
            continue;
        }

        const double at = bin(got[0], sr / 2, sr / 2, c.hz);
        const double off = bin(got[0], sr / 2, sr / 2, 1320 - c.hz);
        size_t end = 0;

        while (end < got[1].size() && got[1][end] > 0)
            end++;

        const double rmsDb =
            20 * log10(rms(vector<float>(got[0].begin() + sr / 2,
                                         got[0].begin() + sr), 0) /
                       (0.5 / sqrt(2.0)));

        okOrFail(at > off * 10 && fabs((double)end / sr - c.lasts) < 0.05 &&
                 fabs(rmsDb) < 1.5,
                 string("osc::stretch: ") + c.what + ", at its own level",
                 num(c.hz) + " Hz " + num(at) + " against " + num(off) +
                 ", lasts " + num((double)end / sr) + " s, level " +
                 num(rmsDb) + " dB");
    }

    {
        vector<float> play;
        string why;
        const bool rendered = render1(pluginPath, stretchGraph(1, 1, 1),
                                      "st", "play", 256, 3 * sr, play, why);

        okOrFail(rendered && play.back() == 1,
                 "osc::stretch: a looped playhead never runs out", why);
    }

    /* Eight seconds at 0.7 lasts 8 / 0.7: the playhead's step is the step
       asked for at every position, not rounded to what a float holds
       there. And a looped tone is at its level from the first samples,
       not faded in over a grain. */
    {
        vector<float> eight(8 * sr), play;
        string why;

        for (size_t i = 0; i < eight.size(); i++)
            eight[i] = 0.5f * (float)sin(2 * M_PI * 440 * (double)i / sr);

        vector<NodeSpec> spec = stretchGraph(0.7f, 1, 0);

        spec[0].texts[0].value = "eight.wav";

        const bool rendered =
            writeWav(dir + "/samples/eight.wav", eight, sr) &&
            render1(pluginPath, spec, "st", "play", 256, 12 * sr, play, why);
        size_t end = 0;

        while (end < play.size() && play[end] > 0)
            end++;

        okOrFail(rendered && fabs((double)end / sr - 8 / 0.7) < 0.002,
                 "osc::stretch: eight seconds at speed 0.7 lasts 8 / 0.7",
                 rendered ? num((double)end / sr) + " s" : why);
    }

    {
        vector<float> got;
        string why;
        const bool rendered = render1(pluginPath, stretchGraph(1, 1, 1),
                                      "st", "out", 256, sr, got, why);
        const double head = rendered
            ? rms(vector<float>(got.begin(), got.begin() + 512), 0) : 0;
        const double steady = rendered
            ? rms(vector<float>(got.begin() + sr / 2, got.end()), 0) : 1;

        okOrFail(rendered && head > steady * 0.7,
                 "osc::stretch: a looped tone is at its level from the start",
                 rendered ? "first 512 samples " + num(head) + ", steady " +
                            num(steady) : why);
    }

    windowsAgree(pluginPath, stretchGraph(0.7f, 1.3f, 1), "st", "out",
                 "osc::stretch: the same grains at one sample a window and "
                 "at five hundred");

    std::filesystem::remove_all(dir, ec);
}

static void checkSampleZones (const string &pluginPath)
{
    const string dir = thUtil::tempFile("statecheck-zones-");
    std::error_code ec;

    std::filesystem::remove(dir, ec);
    std::filesystem::create_directories(dir + "/samples", ec);

    const vector<float> low(4000, 0.25f), high(4000, 0.5f);

    if (ec || !writeWav(dir + "/samples/low.wav", low, TH_DEFAULT_SAMPLES) ||
        !writeWav(dir + "/samples/high.wav", high, TH_DEFAULT_SAMPLES) ||
        !writeWav(dir + "/samples/take@2.wav", high, TH_DEFAULT_SAMPLES))
    {
        fail("osc::sample zones: could not write the scratch wavs", "");
        return;
    }

#ifdef _WIN32
    _putenv_s("THINK_DSP_PATH", dir.c_str());
#else
    setenv("THINK_DSP_PATH", dir.c_str(), 1);
#endif

    const char *zones = "low.wav@60 high.wav@72";
    const struct { int note; float level; const char *what; } cases[] = {
        { 62, 0.25f, "a note near the lower zone plays it" },
        { 70, 0.5f,  "a note near the upper zone plays it" },
        { 66, 0.25f, "a note between two zones plays the lower" },
        { 30, 0.25f, "a note under every zone plays the lowest" },
    };

    {
        string why;
        const float got = zoneLevel(pluginPath, "take@2.wav", 60, why);

        okOrFail(fabsf(got - 0.5f) < 1e-3f,
                 "osc::sample: a plain name with an `@' in it is a file, "
                 "not zones", why.empty() ? "came out at " + num(got) : why);
    }

    for (const auto &c : cases)
    {
        string why;
        const float got = zoneLevel(pluginPath, zones, c.note, why);

        okOrFail(fabsf(got - c.level) < 1e-3f,
                 string("osc::sample zones: ") + c.what,
                 why.empty() ? "note " + num(c.note) + " came out at " +
                               num(got) : why);
    }

    /* One synth throughout: a file missing on its first read is cached as
       silence, and read again only once the host says files have changed
       and prepares the graph, as thSynth does at a load. */
    {
        thSynth synth(pluginPath, 256, TH_DEFAULT_SAMPLES);
        thSynthTree tree("statecheck", &synth);
        string why;

        if (!buildGraph(synth, tree, zoneGraph("late.wav", 261.63f), why))
        {
            fail("osc::sample: a late file renders", why);
        }
        else
        {
            thArg *out = tree.findNode("smp")->getArg("out");
            auto window = [&](void) {
                tree.setActiveNodes();
                tree.process(256);
                return (*out)[100];
            };

            const float before = window();
            const bool wrote = writeWav(dir + "/samples/late.wav", high,
                                        TH_DEFAULT_SAMPLES);
            const float cached = window();

            thUtil::dataFilesChanged();
            tree.prepare();

            const float after = window();

            okOrFail(wrote && before == 0 && cached == 0,
                     "osc::sample: a missing file stays silent until the "
                     "host says files changed",
                     "before " + num(before) + ", after writing " +
                     num(cached));
            okOrFail(fabsf(after - 0.5f) < 1e-3f,
                     "osc::sample: once it does, the file plays",
                     "came out at " + num(after));

            /* Written over while it plays: the old frames until the host
               names the file, the new ones after. */
            const bool rewrote = writeWav(dir + "/samples/late.wav", low,
                                          TH_DEFAULT_SAMPLES);
            const float stale = window();

            thUtil::dataFileChanged("samples/late.wav");
            tree.prepare();

            const float fresh = window();

            okOrFail(rewrote && fabsf(stale - 0.5f) < 1e-3f &&
                     fabsf(fresh - 0.25f) < 1e-3f,
                     "osc::sample: a file written over is read again once "
                     "the host names it, and not before",
                     "before " + num(stale) + ", after " + num(fresh));
        }
    }

    std::filesystem::remove_all(dir, ec);
}

/* ---- misc::drift -------------------------------------------------------- */

static vector<NodeSpec> driftGraph (float rate, float depth, float center,
                                    float seed)
{
    vector<NodeSpec> spec;
    NodeSpec d;

    d.name = "drift";
    d.spelling = "misc/drift";

    Value r = { "rate", rate };
    Value dp = { "depth", depth };
    Value c = { "center", center };
    Value s = { "seed", seed };

    d.values.push_back(r);
    d.values.push_back(dp);
    d.values.push_back(c);
    d.values.push_back(s);

    spec.push_back(d);

    return spec;
}

static void checkDrift (const string &pluginPath)
{
    const float rate = 4, depth = 0.3f, center = 0.5f;
    vector<float> a, b, c;
    string why;

    if (!render1(pluginPath, driftGraph(rate, depth, center, 7), "drift",
                 "out", 256, 10 * TH_DEFAULT_SAMPLES, a, why) ||
        !render1(pluginPath, driftGraph(rate, depth, center, 7), "drift",
                 "out", 256, 10 * TH_DEFAULT_SAMPLES, b, why) ||
        !render1(pluginPath, driftGraph(rate, depth, center, 8), "drift",
                 "out", 256, 10 * TH_DEFAULT_SAMPLES, c, why))
    {
        fail("misc::drift renders", why);
        return;
    }

    /* ---- inside center +- depth, and using it ---- */
    {
        double lo = 1e9, hi = -1e9;

        for (size_t i = 0; i < a.size(); i++)
        {
            lo = fmin(lo, a[i]);
            hi = fmax(hi, a[i]);
        }

        okOrFail(lo >= center - depth - 1e-6 && hi <= center + depth + 1e-6 &&
                 hi - lo > depth,
                 "misc::drift: stays within `depth' of `center' and wanders "
                 "across most of it",
                 "ran " + num(lo) + " to " + num(hi));
    }

    /* ---- smooth: no step, and no corner ---- */

    /* A half cosine from one target to the next moves at most
       pi * rate * depth / rate-of-samples a sample (the targets are at
       most 2 * depth apart), and its slope changes by at most
       pi^2 * rate^2 * depth / rate-of-samples^2 a sample -- at the joins
       as well as between them, which is what `continuous derivative'
       comes to on a tape. A latch-and-lag drift fails the second by
       orders of magnitude at every join.

       Forty hertz of full-scale drift about zero, and not the slow one
       above: at four hertz the change of slope is 2e-8 a sample, a third
       of one float step at 0.5, and what the check would read is the
       rounding. */
    {
        const double fast = 40, sr = TH_DEFAULT_SAMPLES;
        const double slope = M_PI * fast / sr;
        const double bend = M_PI * M_PI * fast * fast / (sr * sr);
        vector<float> f;
        double d1 = 0, d2 = 0;

        if (!render1(pluginPath, driftGraph((float)fast, 1, 0, 7), "drift",
                     "out", 256, 2 * TH_DEFAULT_SAMPLES, f, why))
        {
            fail("misc::drift renders", why);
            return;
        }

        for (size_t i = 2; i < f.size(); i++)
        {
            d1 = fmax(d1, fabs((double)f[i] - f[i - 1]));
            d2 = fmax(d2, fabs((double)f[i] - 2.0 * f[i - 1] + f[i - 2]));
        }

        okOrFail(d1 <= slope * 1.01 + 2.4e-7 && d2 <= bend * 1.1 + 4.8e-7,
                 "misc::drift: moves by a half cosine, with no step and no "
                 "corner, joins included",
                 "largest step " + num(d1) + " against " + num(slope) +
                 ", largest change of slope " + num(d2) + " against " +
                 num(bend));
    }

    okOrFail(a == b && a != c,
             "misc::drift: the same seed wanders the same way, and another "
             "seed does not", "");

    {
        vector<float> held;

        if (!render1(pluginPath, driftGraph(0, depth, center, 7), "drift",
                     "out", 256, TH_DEFAULT_SAMPLES, held, why))
            fail("misc::drift renders", why);
        else
        {
            bool still = true;

            for (size_t i = 1; i < held.size() && still; i++)
                if (held[i] != held[0])
                    still = false;

            okOrFail(still, "misc::drift: at `rate = 0' it holds", "");
        }
    }

    windowsAgree(pluginPath, driftGraph(40, depth, center, 7), "drift", "out",
                 "misc::drift: the same path at one sample a window and at "
                 "five hundred");
}

/* ---- osc::grain --------------------------------------------------------- */

struct GrainArgs
{
    float position, spread, size, density, pitch, jitter, seed;
};

static vector<NodeSpec> grainGraph (const char *file, const GrainArgs &g)
{
    vector<NodeSpec> spec;
    NodeSpec n;

    n.name = "grain";
    n.spelling = "osc/grain";

    Text f = { "file", file };

    n.texts.push_back(f);
    n.values.push_back(Value{ "position", g.position });
    n.values.push_back(Value{ "spread", g.spread });
    n.values.push_back(Value{ "size", g.size });
    n.values.push_back(Value{ "density", g.density });
    n.values.push_back(Value{ "pitch", g.pitch });
    n.values.push_back(Value{ "jitter", g.jitter });
    n.values.push_back(Value{ "seed", g.seed });

    spec.push_back(n);

    return spec;
}

/* The power within `half' hertz of `hz', from bins a hertz apart over a
   second from `from'. */
static double powerNear (const vector<float> &v, size_t from, double hz,
                         double half)
{
    double sum = 0;

    for (double f = hz - half; f <= hz + half; f += 1)
    {
        const double a = bin(v, from, TH_DEFAULT_SAMPLES, f);

        sum += a * a;
    }

    return sum;
}

static void checkGrain (const string &pluginPath)
{
    const string dir = thUtil::tempFile("statecheck-grains-");
    std::error_code ec;

    if (dir.empty())
    {
        fail("osc::grain: could not make a scratch directory", "");
        return;
    }

    std::filesystem::remove(dir);
    std::filesystem::create_directories(dir + "/samples", ec);

    /* Two seconds of a 220 Hz sine at half scale: a source whose every
       grain is the same pitch, so what comes out says what the grains did
       to it and nothing else. */
    vector<float> sine(2 * TH_DEFAULT_SAMPLES);

    for (size_t i = 0; i < sine.size(); i++)
        sine[i] = 0.5f * (float)sin(2 * M_PI * 220 * (double)i /
                                    TH_DEFAULT_SAMPLES);

    if (ec || !writeWav(dir + "/samples/sine220.wav", sine,
                        TH_DEFAULT_SAMPLES))
    {
        fail("osc::grain: could not write the scratch wav", ec.message());
        std::filesystem::remove_all(dir, ec);
        return;
    }

#ifdef _WIN32
    _putenv_s("THINK_DSP_PATH", dir.c_str());
#else
    setenv("THINK_DSP_PATH", dir.c_str(), 1);
#endif

    const float ms = TH_DEFAULT_SAMPLES / 1000.0f;

    /* ---- dense enough and there is no grain to hear ---- */

    /* A thousand grains a second, four milliseconds each, all from one
       place: the RMS of every twentieth of a second, over a second, has
       to be within five percent of the mean -- which is a cloud with no
       gaps in it and no pulse at the launch rate either. */
    {
        vector<float> got;
        string why;
        const GrainArgs g = { 0.5f, 0, 4 * ms, 1000, 1, 0, 1 };

        if (!render1(pluginPath, grainGraph("sine220.wav", g), "grain", "out",
                     256, TH_DEFAULT_SAMPLES + TH_DEFAULT_SAMPLES / 10, got,
                     why))
            fail("osc::grain renders", why);
        else
        {
            const size_t block = TH_DEFAULT_SAMPLES / 20;
            vector<double> level;
            double mean = 0, worst = 0;

            for (size_t at = TH_DEFAULT_SAMPLES / 10;
                 at + block <= got.size(); at += block)
            {
                level.push_back(rms(vector<float>(got.begin() + at,
                                                  got.begin() + at + block),
                                    0));
                mean += level.back();
            }

            mean /= level.size();

            for (size_t k = 0; k < level.size(); k++)
                worst = fmax(worst, fabs(level[k] / mean - 1));

            okOrFail(mean > 0.05 && worst < 0.05,
                     "osc::grain: a thousand four-millisecond grains a second "
                     "are a steady sound",
                     "mean RMS " + num(mean) + ", worst block " +
                     num(worst * 100) + "% off it");
        }
    }

    /* ---- pitch is pitch ---- */

    /* Grains from all over the file at twice its speed: the power within
       ten hertz of 440 has to be ten times what is left within ten of
       220, and three times what lands a semitone above 440. */
    {
        vector<float> got;
        string why;
        const GrainArgs g = { 0.5f, 0.3f, 50 * ms, 100, 2, 0, 1 };

        if (!render1(pluginPath, grainGraph("sine220.wav", g), "grain", "out",
                     256, 2 * TH_DEFAULT_SAMPLES, got, why))
            fail("osc::grain renders", why);
        else
        {
            const size_t from = TH_DEFAULT_SAMPLES / 2;
            const double up = powerNear(got, from, 440, 10);
            const double left = powerNear(got, from, 220, 10);
            const double off = powerNear(got, from, 466, 10);

            okOrFail(up > 10 * left && up > 3 * off,
                     "osc::grain: `pitch = 2' plays a 220 Hz file at 440",
                     "near 440 " + num(up) + ", near 220 " + num(left) +
                     ", near 466 " + num(off));
        }
    }

    /* ---- and a keyboard plays it ---- */
    {
        vector<NodeSpec> spec =
            grainGraph("sine220.wav", GrainArgs{ 0.5f, 0.3f, 50 * ms, 100,
                                                 1, 0, 1 });
        vector<float> got;
        string why;

        spec[0].values.push_back(Value{ "freq", 330 });
        spec[0].values.push_back(Value{ "root", 220 });

        if (!render1(pluginPath, spec, "grain", "out", 256,
                     2 * TH_DEFAULT_SAMPLES, got, why))
            fail("osc::grain renders", why);
        else
        {
            const size_t from = TH_DEFAULT_SAMPLES / 2;
            const double fifth = powerNear(got, from, 330, 10);
            const double left = powerNear(got, from, 220, 10);

            okOrFail(fifth > 10 * left,
                     "osc::grain: `freq = 330, root = 220' plays the file a "
                     "fifth up",
                     "near 330 " + num(fifth) + ", near 220 " + num(left));
        }
    }

    /* ---- the same cloud twice ---- */
    {
        const GrainArgs g = { 0.3f, 0.5f, 30 * ms, 300, 1, 3, 5 };
        GrainArgs other = g;
        vector<float> a, b, c;
        string why;

        other.seed = 6;

        if (!render1(pluginPath, grainGraph("sine220.wav", g), "grain",
                     "out", 256, TH_DEFAULT_SAMPLES, a, why) ||
            !render1(pluginPath, grainGraph("sine220.wav", g), "grain",
                     "out", 256, TH_DEFAULT_SAMPLES, b, why) ||
            !render1(pluginPath, grainGraph("sine220.wav", other), "grain",
                     "out", 256, TH_DEFAULT_SAMPLES, c, why))
            fail("osc::grain renders", why);
        else
            okOrFail(a == b && a != c,
                     "osc::grain: two fresh voices with one seed are the same "
                     "cloud, bit for bit, and another seed is another", "");
    }

    /* ---- a position swept smoothly does not click ---- */

    /* The same cloud with `position' held and with it swept most of the
       way through the file and back by a sine at half a hertz. The source
       is one steady sine, so a grain that jumped -- which a node that
       re-read `position' inside a sounding grain would do -- is a step,
       and a step is a second difference the size of the step, where a
       220 Hz sine's is a thousandth of its amplitude. Relative to each
       render's own peak, since moving the reads moves how the grains'
       phases line up and so the level, which is not a click. */
    {
        vector<NodeSpec> held = grainGraph("sine220.wav",
            GrainArgs{ 0.5f, 0, 40 * ms, 200, 1, 0, 1 });
        vector<NodeSpec> swept = held;
        NodeSpec lfo, place;
        vector<float> a, b;
        string why;

        lfo.name = "lfo";
        lfo.spelling = "osc/simple";
        lfo.values.push_back(Value{ "freq", 0.5f });
        lfo.values.push_back(Value{ "amp", 0.4f });
        lfo.values.push_back(Value{ "waveform", 0 });

        place.name = "place";
        place.spelling = "math/add";
        place.values.push_back(Value{ "in1", 0.5f });
        place.wires.push_back(Wire{ "in0", "lfo", "out" });

        swept[0].values.erase(swept[0].values.begin());
        swept[0].wires.push_back(Wire{ "position", "place", "out" });
        swept.insert(swept.begin(), place);
        swept.insert(swept.begin(), lfo);

        if (!render1(pluginPath, held, "grain", "out", 256,
                     2 * TH_DEFAULT_SAMPLES, a, why) ||
            !render1(pluginPath, swept, "grain", "out", 256,
                     2 * TH_DEFAULT_SAMPLES, b, why))
            fail("osc::grain renders", why);
        else
        {
            double da = 0, db = 0;

            for (size_t i = TH_DEFAULT_SAMPLES / 10; i < a.size(); i++)
            {
                da = fmax(da, fabs((double)a[i] - 2.0 * a[i - 1] + a[i - 2]));
                db = fmax(db, fabs((double)b[i] - 2.0 * b[i - 1] + b[i - 2]));
            }

            da /= peak(a, TH_DEFAULT_SAMPLES / 10);
            db /= peak(b, TH_DEFAULT_SAMPLES / 10);

            okOrFail(db < da * 1.5 && db < 0.01,
                     "osc::grain: a position swept through the file does not "
                     "click",
                     "largest second difference over the peak " + num(db) +
                     " swept, " + num(da) + " held");
        }
    }

    /* ---- the live ring ---- */

    /* `source = 1' on a 440 Hz sine it is fed: the grains read what the
       ring has recorded, at `pitch' times its speed, so the output is at
       440 and at `pitch = 2' at 880. With `freeze' held from the start the
       ring never records and the cloud is silent. */
    {
        auto live = [&](float pitch, float freeze, vector<float> &got,
                        string &why) {
            vector<NodeSpec> spec;
            NodeSpec src, g;

            src.name = "src";
            src.spelling = "osc/simple";
            src.values.push_back(Value{ "freq", 440 });
            src.values.push_back(Value{ "amp", 0.5f });
            src.values.push_back(Value{ "waveform", 0 });

            g.name = "grain";
            g.spelling = "osc/grain";
            g.values.push_back(Value{ "source", 1 });
            g.values.push_back(Value{ "position", 0.05f });
            g.values.push_back(Value{ "spread", 0.02f });
            g.values.push_back(Value{ "size", 50 * ms });
            g.values.push_back(Value{ "density", 100 });
            g.values.push_back(Value{ "pitch", pitch });
            g.values.push_back(Value{ "freeze", freeze });
            g.wires.push_back(Wire{ "in", "src", "out" });

            spec.push_back(src);
            spec.push_back(g);

            return render1(pluginPath, spec, "grain", "out", 256,
                           2 * TH_DEFAULT_SAMPLES, got, why);
        };

        vector<float> one, two, frozen;
        string why;

        if (!live(1, 0, one, why) || !live(2, 0, two, why) ||
            !live(1, 1, frozen, why))
            fail("osc::grain renders", why);
        else
        {
            const size_t from = TH_DEFAULT_SAMPLES;
            const double at440 = powerNear(one, from, 440, 10);
            const double at880 = powerNear(two, from, 880, 10);
            const double left = powerNear(two, from, 440, 10);

            okOrFail(at440 > 0.01 && at880 > 10 * left &&
                     peak(frozen, 0) == 0,
                     "osc::grain: a live ring plays what it heard, shifted by "
                     "`pitch', and a ring frozen from the start is silent",
                     "440 at pitch 1: " + num(at440) + "; at pitch 2, 880: " +
                     num(at880) + " and 440: " + num(left) +
                     "; frozen peak " + num(peak(frozen, 0)));
        }
    }

    /* ---- finite at every corner ---- */
    {
        static const float sizes[] = { -1, 0, 1, 44100, 1e9f };
        static const float densities[] = { -5, 0, 2000, 1e9f };
        static const float pitches[] = { -1, 0, 0.01f, 100 };
        static const float places[] = { -2, 0, 1, 7 };
        bool finite = true;
        string detail;

        for (float sz : sizes)
            for (float dn : densities)
                for (float pt : pitches)
                    for (float pl : places)
                    {
                        vector<float> got;
                        string why;
                        const GrainArgs g = { pl, pl, sz, dn, pt, 100, 1 };

                        if (!render1(pluginPath,
                                     grainGraph("sine220.wav", g), "grain",
                                     "out", 256, 4410, got, why))
                        {
                            fail("osc::grain renders", why);
                            std::filesystem::remove_all(dir, ec);
                            return;
                        }

                        if (finite && !(allFinite(got) && peak(got, 0) < 4))
                        {
                            finite = false;
                            detail = "size " + num(sz) + ", density " +
                                     num(dn) + ", pitch " + num(pt) +
                                     ", position " + num(pl) + ": peak " +
                                     num(peak(got, 0));
                        }
                    }

        okOrFail(finite, "osc::grain: finite and bounded at every corner",
                 detail);
    }

    {
        vector<float> got;
        string why;
        const GrainArgs g = { 0.5f, 0.1f, 10 * ms, 100, 1, 0, 1 };

        if (!render1(pluginPath, grainGraph("nosuchthing.wav", g), "grain",
                     "out", 256, 4410, got, why))
            fail("osc::grain renders", why);
        else
            okOrFail(allFinite(got) && peak(got, 0) == 0,
                     "osc::grain: a file that is not there is silence", "");
    }

    windowsAgree(pluginPath,
                 grainGraph("sine220.wav",
                            GrainArgs{ 0.2f, 0.3f, 7 * ms, 700, 1.3f, 2, 4 }),
                 "grain", "out",
                 "osc::grain: the same cloud at one sample a window and at "
                 "five hundred");

    std::filesystem::remove_all(dir, ec);
}

/* ---- osc::pad ----------------------------------------------------------- */

static vector<NodeSpec> padGraph (float freq, float partials, float bandwidth,
                                  float bwscale, float tilt, float stretch)
{
    vector<NodeSpec> spec;
    NodeSpec p;

    p.name = "pad";
    p.spelling = "osc/pad";
    p.values.push_back(Value{ "freq", freq });
    p.values.push_back(Value{ "partials", partials });
    p.values.push_back(Value{ "bandwidth", bandwidth });
    p.values.push_back(Value{ "bwscale", bwscale });
    p.values.push_back(Value{ "tilt", tilt });
    p.values.push_back(Value{ "stretch", stretch });

    spec.push_back(p);

    return spec;
}

/* The power-weighted mean and standard deviation of the spectrum within
   `half' hertz of `hz', and the total power there. */
static void bandStats (const vector<double> &power, size_t n, double hz,
                       double half, double &mean, double &sd, double &total)
{
    const double perBin = (double)TH_DEFAULT_SAMPLES / (double)n;
    double s0 = 0, s1 = 0, s2 = 0;

    for (size_t k = (size_t)fmax(1, (hz - half) / perBin);
         k < power.size() && k * perBin <= hz + half; k++)
    {
        const double f = k * perBin;

        s0 += power[k];
        s1 += power[k] * f;
        s2 += power[k] * f * f;
    }

    total = s0;
    mean = s0 > 0 ? s1 / s0 : 0;
    sd = s0 > 0 ? sqrt(fmax(0, s2 / s0 - mean * mean)) : 0;
}

static void checkPad (const string &pluginPath)
{
    const size_t n = 131072;              /* three seconds, 0.34 Hz a bin */
    const float c4 = 261.63f;

    /* ---- at no bandwidth, lines ---- */

    /* Sixteen partials at middle C, which is octave 0's own base, so the
       table is read at one sample a sample: nearly all the power has to be
       within a hertz and a half of a harmonic -- the Hann window's own
       main lobe, and nothing wider. */
    {
        vector<float> got;
        string why;

        if (!render1(pluginPath, padGraph(c4, 16, 0, 1, -6, 0), "pad", "out",
                     256, (unsigned)n + 4410, got, why))
        {
            fail("osc::pad renders", why);
            return;
        }

        const vector<double> power = powerSpectrum(got, 4410, n);
        const double perBin = (double)TH_DEFAULT_SAMPLES / (double)n;
        double all = 0, lines = 0;

        for (size_t k = 1; k < power.size(); k++)
        {
            const double f = k * perBin;
            const double h = floor(f / c4 + 0.5);

            all += power[k];

            if (h >= 1 && h <= 16 && fabs(f - h * c4) <= 1.5)
                lines += power[k];
        }

        okOrFail(all > 0 && lines / all > 0.99,
                 "osc::pad: at `bandwidth = 0' the table is a sum of sines "
                 "at the harmonics",
                 num(100 * lines / all) + "% of the power on them");
    }

    /* ---- at 40 cents, bands of 40 cents ---- */

    /* A partial's band is a Gaussian in magnitude whose full width is
       `bandwidth' cents of its own pitch at `bwscale = 1' -- a standard
       deviation of half that in hertz, 3.1 Hz at the fundamental and 12.2
       at the fourth -- and so a Gaussian in power narrower by root two.
       Measured as the power-weighted spread within four sigmas either
       side, it has to come out within a quarter of that, centered on the
       partial. The phases are random, so each bin's power is too; a
       quarter is what that leaves room for. */
    {
        vector<float> got;
        string why;

        if (!render1(pluginPath, padGraph(c4, 8, 40, 1, 0, 0), "pad", "out",
                     256, (unsigned)n + 4410, got, why))
        {
            fail("osc::pad renders", why);
            return;
        }

        const vector<double> power = powerSpectrum(got, 4410, n);
        const double width = (pow(2.0, 40.0 / 1200) - 1) * c4;
        bool good = true;
        string detail;

        for (int h = 1; h <= 4; h *= 4)
        {
            const double sigma = width * h / 2;
            double mean, sd, total;

            bandStats(power, n, c4 * h, 4 * sigma, mean, sd, total);

            if (!(fabs(mean - c4 * h) < sigma / 4 &&
                  fabs(sd / (sigma / sqrt(2.0)) - 1) < 0.25))
            {
                good = false;
                detail = "partial " + num(h) + ": centered on " + num(mean) +
                         " Hz with a spread of " + num(sd) + " against " +
                         num(sigma);
            }
        }

        okOrFail(good, "osc::pad: at 40 cents each partial's power is a band "
                       "that wide, centered on the partial", detail);
    }

    /* ---- the same table twice, and a second side that is not the first */
    {
        vector<Watch> watch;
        vector< vector<float> > a, b;
        string why;

        watch.push_back(Watch{ "pad", "out" });
        watch.push_back(Watch{ "pad", "out2" });

        if (!render(pluginPath, padGraph(220, 32, 25, 1, -6, 0.0004f), watch,
                    256, TH_DEFAULT_SAMPLES, a, why) ||
            !render(pluginPath, padGraph(220, 32, 25, 1, -6, 0.0004f), watch,
                    256, TH_DEFAULT_SAMPLES, b, why))
            fail("osc::pad renders", why);
        else
        {
            double ll = 0, rr = 0, lr = 0;

            for (size_t i = 0; i < a[0].size(); i++)
            {
                ll += (double)a[0][i] * a[0][i];
                rr += (double)a[1][i] * a[1][i];
                lr += (double)a[0][i] * a[1][i];
            }

            okOrFail(a == b, "osc::pad: two synths render the same samples",
                     "");
            okOrFail(fabs(lr / sqrt(ll * rr)) < 0.2,
                     "osc::pad: `out2' is the same pad, decorrelated",
                     "correlation " + num(lr / sqrt(ll * rr)));
        }
    }

    /* ---- finite and in range at every corner ---- */
    {
        /* Every table is an FFT of 2^18, so the ends only: the middle of
           each range is what the checks above already render. */
        static const float freqs[] = { -1, 20, 20000 };
        static const float counts[] = { 0, 1e6f };
        static const float widths[] = { -5, 1e9f };
        static const float tilts[] = { -100, 100 };
        bool finite = true;
        string detail;

        for (float fr : freqs)
            for (float pc : counts)
                for (float bw : widths)
                    for (float tl : tilts)
                    {
                        vector<float> got;
                        string why;

                        if (!render1(pluginPath,
                                     padGraph(fr, pc, bw, 2, tl, 1), "pad",
                                     "out", 256, 2000, got, why))
                        {
                            fail("osc::pad renders", why);
                            return;
                        }

                        if (finite && !(allFinite(got) &&
                                        peak(got, 0) <= TH_MAX))
                        {
                            finite = false;
                            detail = "freq " + num(fr) + ", partials " +
                                     num(pc) + ", bandwidth " + num(bw) +
                                     ", tilt " + num(tl);
                        }
                    }

        okOrFail(finite, "osc::pad: finite and in range at every corner",
                 detail);
    }

    windowsAgree(pluginPath, padGraph(331, 24, 30, 1, -6, 0), "pad", "out",
                 "osc::pad: the same pad at one sample a window and at five "
                 "hundred");
}

/* ---- filt::pianostring -------------------------------------------------- */

/* What the node claims, and what each check is for:
 *
 *   - the fundamental is `freq' to within half a cent, from A0 to C7, with
 *     the dispersion filter's delay and the loss filter's in the loop, and
 *     within a cent up to the top of the MIDI range;
 *
 *   - the partials sit at n f0 sqrt(1 + b n^2), f0 sqrt(1 + b) = `freq', to
 *     within a few cents, for every partial the fit covers -- the stretch
 *     that is the reason the node exists, and which filt::comb cannot make;
 *
 *   - the fundamental falls sixty decibels in `decay', and with `hidecay'
 *     shorter the partials near 3 kHz fall in that instead;
 *
 *   - `gate = 0' brings the string down in `damper', stiff or not, and
 *     `play' follows the string rather than the gate, and ends even when
 *     the excitation has a net DC;
 *
 *   - and a window boundary is not an event.
 */

static vector<NodeSpec> pianoGraph (float freq, float b, float decay,
                                    float hidecay, float damper, float gate,
                                    float pulse = 1)
{
    vector<NodeSpec> spec;
    NodeSpec src, str;

    src.name = "src";
    src.spelling = "env/ad";

    Value a = { "a", 0 };
    Value d = { "d", pulse };
    Value p = { "p", TH_MAX };

    src.values.push_back(a);
    src.values.push_back(d);
    src.values.push_back(p);

    str.name = "string";
    str.spelling = "filt/pianostring";

    Value f = { "freq", freq };
    Value bv = { "b", b };
    Value dc = { "decay", decay };
    Value hd = { "hidecay", hidecay };
    Value dm = { "damper", damper };
    Value gt = { "gate", gate };
    Wire  in = { "in", "src", "out" };

    str.values.push_back(f);
    str.values.push_back(bv);
    str.values.push_back(dc);
    str.values.push_back(hd);
    str.values.push_back(dm);
    str.values.push_back(gt);
    str.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(str);

    return spec;
}

/* The magnitude of `n' samples from `from' at `hz', through a four-term
   Blackman-Harris window: its sidelobes are 92 dB down, so a partial is
   not pulled by its neighbors, and its main lobe is four bins either
   side, which a one-second window keeps inside the 27 Hz between A0's
   partials. */
static double windowedMag (const vector<float> &v, size_t from, size_t n,
                           double hz)
{
    const double w = 2.0 * M_PI * hz / TH_DEFAULT_SAMPLES;
    double re = 0, im = 0;

    for (size_t i = 0; i < n && from + i < v.size(); i++)
    {
        const double x = 2.0 * M_PI * (double)i / (double)(n - 1);
        const double win = 0.35875 - 0.48829 * cos(x) +
                           0.14128 * cos(2 * x) - 0.01168 * cos(3 * x);

        re += win * v[from + i] * cos(w * i);
        im -= win * v[from + i] * sin(w * i);
    }

    return sqrt(re * re + im * im);
}

/* Where the spectrum peaks within `span' cents of `hz': a scan at a cent
   and a golden-section search on the best of it. */
static double peakNear (const vector<float> &v, size_t from, size_t n,
                        double hz, double span)
{
    const double golden = 0.6180339887498949;
    double best = 0, bestAt = hz, lo, hi;

    for (double c = -span; c <= span; c += 1)
    {
        const double f = hz * pow(2.0, c / 1200);
        const double m = windowedMag(v, from, n, f);

        if (m > best)
        {
            best = m;
            bestAt = f;
        }
    }

    lo = bestAt * pow(2.0, -1.0 / 1200);
    hi = bestAt * pow(2.0, 1.0 / 1200);

    for (int i = 0; i < 30; i++)
    {
        const double x0 = hi - golden * (hi - lo);
        const double x1 = lo + golden * (hi - lo);

        if (windowedMag(v, from, n, x0) > windowedMag(v, from, n, x1))
            hi = x1;
        else
            lo = x0;
    }

    return 0.5 * (lo + hi);
}

/* A plausible piano's inharmonicity by MIDI key: about 2e-4 at A0, least
   in the tenor, 1.6e-2 at C8. */
static double pianoB (int key)
{
    return 1e-4 * (pow(2.0, (key - 48) * 0.1218) +
                   pow(2.0, (48 - key) * 0.0385));
}

static void checkPianostring (const string &pluginPath)
{
    const double rate = TH_DEFAULT_SAMPLES;

    /* ---- the fundamental and the partials ---- */

    /* An impulse into a string that barely decays, and a second of it
       after the first twentieth. Every partial under 6 kHz up to the
       eighth, against the stiff-string formula with its first partial at
       `freq': the fundamental to half a cent, the rest to two. */
    {
        static const int keys[] = { 21, 33, 45, 60, 69, 81, 96 };

        for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
        {
            const double hz = 440 * pow(2.0, (keys[k] - 69) / 12.0);
            const double b = pianoB(keys[k]);
            const double f0 = hz / sqrt(1 + b);
            const size_t from = (size_t)(rate / 20);
            const size_t n = (size_t)rate;
            vector<float> out;
            string why, detail;
            double worst = 0;
            bool good = true;

            if (!render1(pluginPath,
                         pianoGraph((float)hz, (float)b, 60, 0, 0, 1),
                         "string", "out", 256, (unsigned)(from + n), out,
                         why))
            {
                fail("filt::pianostring renders", why);
                return;
            }

            for (int p = 1; p <= 8; p++)
            {
                const double want = p == 1 ? hz
                                           : p * f0 * sqrt(1 + b * p * p);
                double got, off;

                if (want > 6000)
                    break;

                got = peakNear(out, from, n, want, 50);
                off = cents(got, want);

                if (fabs(off) > fabs(worst))
                    worst = off;

                if (fabs(off) > (p == 1 ? 0.5 : 2))
                {
                    good = false;
                    detail = "key " + num(keys[k]) + " partial " + num(p) +
                             " at " + num(got) + " Hz for " + num(want) +
                             ", " + num(off) + " cents";
                    break;
                }
            }

            okOrFail(good, "filt::pianostring: key " + num(keys[k]) +
                           "'s partials are n f0 sqrt(1 + b n^2) (worst " +
                           num(worst) + " cents)",
                     detail);
        }
    }

    /* The top of the MIDI range, where the fundamental is over a quarter of
       the rate and the Thiran's phase delay there is far from its
       fraction. */
    {
        static const int keys[] = { 108, 116, 120, 124, 127 };
        string detail;
        double worst = 0;
        bool good = true;

        for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
        {
            const double hz = 440 * pow(2.0, (keys[k] - 69) / 12.0);
            const double b = pianoB(keys[k]) < 0.05 ? pianoB(keys[k]) : 0.05;
            const size_t from = (size_t)(rate / 20);
            const size_t n = (size_t)rate;
            vector<float> out;
            string why;
            double off;

            if (!render1(pluginPath,
                         pianoGraph((float)hz, (float)b, 60, 0, 0, 1),
                         "string", "out", 256, (unsigned)(from + n), out,
                         why))
            {
                fail("filt::pianostring renders", why);
                return;
            }

            off = cents(peakNear(out, from, n, hz, 60), hz);

            if (fabs(off) > fabs(worst))
                worst = off;

            if (fabs(off) > 1 && good)
            {
                good = false;
                detail = "key " + num(keys[k]) + " is " + num(off) +
                         " cents out";
            }
        }

        okOrFail(good, "filt::pianostring: keys 108 to 127 are `freq' to "
                       "a cent (worst " + num(worst) + " cents)",
                 detail);
    }

    /* ---- the two decays ---- */

    /* 500 Hz with no stiffness, so the sixth partial is at 3 kHz exactly,
       where `hidecay' is measured. Each partial's level a quarter-second
       in and three quarters in: half a second, so a T60 of t falls 30 / t
       decibels between them. */
    {
        static const float hidecays[] = { 0, 0.5f };

        for (size_t h = 0; h < 2; h++)
        {
            const double f0 = 500;
            const float decay = 2;
            const size_t n = (size_t)(rate / 10);
            const size_t t1 = (size_t)(rate / 4), t2 = (size_t)(rate * 3 / 4);
            vector<float> out;
            string why;

            if (!render1(pluginPath,
                         pianoGraph((float)f0, 0, decay, hidecays[h], 0, 1),
                         "string", "out", 256, (unsigned)(t2 + n), out, why))
            {
                fail("filt::pianostring renders", why);
                return;
            }

            for (int p = 1; p <= 6; p += 5)
            {
                const double hz = p * f0;
                const double fell =
                    20 * log10(windowedMag(out, t2, n, hz) /
                               windowedMag(out, t1, n, hz));
                const double t60 = -60 * (double)(t2 - t1) / rate / fell;
                const double want = (p == 6 && hidecays[h] > 0)
                                    ? hidecays[h] : decay;

                okOrFail(fabs(t60 / want - 1) < 0.1,
                         "filt::pianostring: " +
                         string(hidecays[h] > 0 ? "with `hidecay' 0.5, "
                                                : "with `hidecay' 0, ") +
                         "partial " + num(p) + " falls 60 dB in " +
                         num(want) + " s",
                         "it took " + num(t60) + " s");
            }
        }
    }

    /* ---- the damper, and `play' ---- */

    /* `gate = 0' from the start: a free string's `decay' and the damper's
       together are 1 / (1 / decay + 1 / damper). A harmonic string, and
       two stiff ones whose loops are longer than a period at the
       fundamental by what the dispersion filter delays it: A0 on the
       second-order cascade, F6 on the first-order one. */
    {
        /* The key is 0 for no stiffness. Seconds, and each window long
           enough to hold several periods. */
        struct Damped {
            double hz;
            int key;
            double decay, damper, t1, t2, n;
        };
        static const Damped cases[] = {
            { 220, 0, 10, 0.3, 0.05, 0.2, 0.05 },
            { 27.5, 21, 60, 1, 0.1, 0.6, 0.25 },
            { 1396.9, 89, 60, 0.3, 0.05, 0.2, 0.05 },
        };

        for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
        {
            const Damped &k = cases[c];
            const double b = k.key > 0 ? pianoB(k.key) : 0;
            const size_t n = (size_t)(rate * k.n);
            const size_t t1 = (size_t)(rate * k.t1);
            const size_t t2 = (size_t)(rate * k.t2);
            vector<float> out;
            string why;

            if (!render1(pluginPath,
                         pianoGraph((float)k.hz, (float)b, (float)k.decay, 0,
                                    (float)k.damper, 0),
                         "string", "out", 256, (unsigned)(t2 + n), out, why))
            {
                fail("filt::pianostring renders", why);
                return;
            }

            const double fell = 20 * log10(windowedMag(out, t2, n, k.hz) /
                                           windowedMag(out, t1, n, k.hz));
            const double t60 = -60 * (double)(t2 - t1) / rate / fell;
            const double want = 1 / (1 / k.decay + 1 / k.damper);

            okOrFail(fabs(t60 / want - 1) < 0.1,
                     "filt::pianostring: at " + num(k.hz) + " Hz, b " +
                     num(b) + ", with the damper down the string falls 60 "
                     "dB in `damper' and `decay' together",
                     "it took " + num(t60) + " s for " + num(want));
        }
    }

    {
        vector< vector<float> > got[2];
        static const float gates[] = { 1, 0 };
        bool bad = false;

        for (size_t g = 0; g < 2 && !bad; g++)
        {
            vector<Watch> watch;
            string why;
            Watch w = { "string", "play" };

            watch.push_back(w);

            if (!render(pluginPath, pianoGraph(220, 0, 10, 0, 0.1f, gates[g]),
                        watch, 256, (unsigned)rate, got[g], why))
            {
                fail("filt::pianostring renders", why);
                bad = true;
            }
        }

        if (!bad)
        {
            const vector<float> &held = got[0][0], &damped = got[1][0];

            okOrFail(held.back() == 1 && damped[0] == 1 && damped.back() == 0,
                     "filt::pianostring: `play' is 1 while the string "
                     "sounds and 0 once the damper has stopped it",
                     "held ends " + num(held.back()) + ", damped starts " +
                     num(damped[0]) + " and ends " + num(damped.back()));
        }
    }

    /* A pulse that is all one sign has a net DC, and the loop's gain at DC
       is its highest: with `hidecay' this much shorter than `decay' at
       1.5 kHz the loss filter's gain there is at its clamp. Unless the
       string keeps DC out, that mode outlasts the fundamental's two
       seconds by hours and `play' never falls. */
    {
        vector<float> play;
        string why;

        if (!render1(pluginPath,
                     pianoGraph(1500, 0, 2, 0.3f, 0, 1, (float)(rate / 100)),
                     "string", "play", 256, (unsigned)(rate * 4), play, why))
        {
            fail("filt::pianostring renders", why);
            return;
        }

        okOrFail(play.back() == 0,
                 "filt::pianostring: a pulse with a net DC ends in the "
                 "fundamental's time, not the DC's",
                 "`play' is still " + num(play.back()) + " after 4 s");
    }

    /* The line, the Thiran, sixteen sections' states, the loss filter and
       the damper's fade all cross a window boundary. A0, so the
       second-order cascade is the one in the loop. */
    windowsAgree(pluginPath,
                 pianoGraph(27.5f, (float)pianoB(21), 20, 2, 0.2f, 1),
                 "string", "out",
                 "filt::pianostring: the same string at one sample a window "
                 "and at five hundred");
    windowsAgree(pluginPath,
                 pianoGraph(440, (float)pianoB(69), 8, 1, 0.2f, 0),
                 "string", "out",
                 "filt::pianostring: and the first-order cascade, damped");
}

/* The same string with `strings', `unison' and `prompt' set. */
static vector<NodeSpec> unisonGraph (float freq, float b, float decay,
                                     float strings, float unison,
                                     float prompt)
{
    vector<NodeSpec> spec = pianoGraph(freq, b, decay, 0, 0, 1);
    Value n = { "strings", strings };
    Value u = { "unison", unison };
    Value p = { "prompt", prompt };

    spec[1].values.push_back(n);
    spec[1].values.push_back(u);
    spec[1].values.push_back(p);

    return spec;
}

/* The fundamental's level, in decibels, over `n' samples from `from'. */
static double levelAt (const vector<float> &v, double hz, double from,
                       double n)
{
    return 20 * log10(windowedMag(v, (size_t)(from * TH_DEFAULT_SAMPLES),
                                  (size_t)(n * TH_DEFAULT_SAMPLES), hz) +
                      1e-30);
}

static void checkPianoUnison (const string &pluginPath)
{
    const double rate = TH_DEFAULT_SAMPLES;

    /* ---- each string at its own pitch ---- */

    /* Uncoupled and fifty cents apart, so a one-second window resolves
       them: 440 Hz's neighbors are 13 Hz away. Two strings sit either side
       of the note and three on it and either side. */
    for (int strings = 2; strings <= 3; strings++)
    {
        const double f0 = 440;
        const size_t from = (size_t)(rate / 20), n = (size_t)rate;
        vector<float> out;
        string why, detail;
        bool good = true;

        if (!render1(pluginPath, unisonGraph((float)f0, 0, 60, strings, 50, 0),
                     "string", "out", 256, (unsigned)(from + n), out, why))
        {
            fail("filt::pianostring renders", why);
            return;
        }

        for (int k = 0; k < strings && good; k++)
        {
            const double want = f0 * pow(2.0, (k - 0.5 * (strings - 1)) *
                                              50 / 1200);
            const double got = peakNear(out, from, n, want, 15);

            if (fabs(cents(got, want)) > 0.5)
            {
                good = false;
                detail = "string " + num(k) + " at " + num(got) + " Hz for " +
                         num(want);
            }
        }

        okOrFail(good, "filt::pianostring: " + num(strings) + " strings "
                       "`unison' cents apart each ring at their own pitch",
                 detail);
    }

    /* ---- the bridge takes the in-phase motion in `prompt' ---- */

    /* In tune and struck together, the strings only ever move together,
       so they lose to the bridge and to their own loss at once:
       1 / (1/10 + 1/0.5) is 0.476 s. */
    {
        const double f0 = 262;
        vector<float> out;
        string why;

        if (!render1(pluginPath, unisonGraph((float)f0, 0, 10, 3, 0, 0.5f),
                     "string", "out", 256, (unsigned)(rate / 2), out, why))
        {
            fail("filt::pianostring renders", why);
            return;
        }

        const double fell = levelAt(out, f0, 0.25, 0.1) -
                            levelAt(out, f0, 0.05, 0.1);
        const double t60 = -60 * 0.2 / fell;
        const double want = 1 / (1 / 10.0 + 1 / 0.5);

        okOrFail(fabs(t60 / want - 1) < 0.1,
                 "filt::pianostring: three strings in tune fall 60 dB in "
                 "`prompt' and `decay' together",
                 "it took " + num(t60) + " s for " + num(want));
    }

    /* ---- an uneven blow leaves an aftersound in tune ---- */

    /* Two strings struck and heard 1.2 and 0.8: the in-phase part falls
       in `prompt' and `decay' together as above, and the 0.2 against it
       is the bridge-free motion, heard at 0.2 of that and falling in
       `decay' alone -- 4 dB a second for fifteen, exactly, since in tune
       it is a mode of its own. */
    {
        const double f0 = 262;
        vector<NodeSpec> spec = unisonGraph((float)f0, 0, 15, 2, 0, 0.5f);
        Value im = { "imbalance", 0.2f };
        vector<float> out;
        string why;

        spec[1].values.push_back(im);

        if (!render1(pluginPath, spec, "string", "out", 256,
                     (unsigned)(rate * 6), out, why))
        {
            fail("filt::pianostring renders", why);
            return;
        }

        const double early = (levelAt(out, f0, 0.25, 0.1) -
                              levelAt(out, f0, 0.05, 0.1)) / 0.2;
        const double late = (levelAt(out, f0, 4, 1) -
                             levelAt(out, f0, 2, 1)) / 2;

        okOrFail(early < -40 && fabs(late / -4 - 1) < 0.1,
                 "filt::pianostring: a tilted unison in tune "
                 "leaves motion the bridge does not take, falling in "
                 "`decay'",
                 "early " + num(early) + " dB/s, late " + num(late) +
                 " dB/s for -4");
    }

    /* ---- and the mistuning leaves an aftersound ---- */

    /* The same three strings a cent and a half apart, with `prompt' at a
       second and `decay' at fifteen. The prompt sound falls at about
       60 dB a second. What is left is mostly the strings moving against
       each other, which the bridge does not take, so it falls at least
       five times slower -- but not as slowly as `decay''s 4 dB a second
       alone, since a mistuned mode is never wholly out of phase and keeps
       leaking into the bridge (about 10 dB a second here). The late rate
       is over two-second windows three seconds apart, which average the
       beating out. In tune, the same graph has no aftersound at all --
       the control. */
    {
        static const float unisons[] = { 1.5f, 0 };
        const double f0 = 262;
        double late[2] = { 0, 0 }, early[2] = { 0, 0 };
        bool bad = false;

        for (size_t u = 0; u < 2 && !bad; u++)
        {
            vector<float> out;
            string why;

            if (!render1(pluginPath,
                         unisonGraph((float)f0, 0, 15, 3, unisons[u], 1),
                         "string", "out", 256, (unsigned)(rate * 8), out,
                         why))
            {
                fail("filt::pianostring renders", why);
                bad = true;
                break;
            }

            early[u] = (levelAt(out, f0, 0.3, 0.1) -
                        levelAt(out, f0, 0.05, 0.1)) / 0.25;
            late[u] = (levelAt(out, f0, 5, 2) - levelAt(out, f0, 2, 2)) / 3;
        }

        if (!bad)
        {
            okOrFail(early[0] < -20 && late[0] > early[0] / 5 &&
                     late[0] < -3.5,
                     "filt::pianostring: mistuned unison strings fall fast "
                     "and then slowly: the two-stage decay",
                     "early " + num(early[0]) + " dB/s, late " +
                     num(late[0]) + " dB/s");
            okOrFail(late[1] < -30,
                     "filt::pianostring: and in tune they only fall fast",
                     "late " + num(late[1]) + " dB/s");
        }
    }

    /* ---- the flattest string still fits its line ---- */

    /* The lowest note with the widest unison puts the outer strings a
       semitone either side of FREQ_MIN, the flat one below it. Uncoupled
       and eight seconds long, so the window resolves the 0.9 Hz between
       them. */
    {
        const double f0 = 16;
        const size_t from = (size_t)(rate / 20), n = (size_t)(rate * 8);
        vector<float> out;
        string why, detail;
        bool good = true;

        if (!render1(pluginPath, unisonGraph((float)f0, 0, 60, 3, 100, 0),
                     "string", "out", 256, (unsigned)(from + n), out, why))
        {
            fail("filt::pianostring renders", why);
            return;
        }

        for (int k = 0; k < 3 && good; k++)
        {
            const double want = f0 * pow(2.0, (k - 1) * 100 / 1200.0);
            const double got = peakNear(out, from, n, want, 30);

            if (fabs(cents(got, want)) > 2)
            {
                good = false;
                detail = "string " + num(k) + " at " + num(got) + " Hz for " +
                         num(want);
            }
        }

        okOrFail(good, "filt::pianostring: the widest unison on the lowest "
                       "note rings each string at its own pitch",
                 detail);
    }

    /* ---- strings rejoin the unison at rest ---- */

    /* Three strings struck, two of them dropped at 1.5 s and taken back at
       3 s. Falling 60 dB in three seconds, the one left is 30 dB below
       where the others stopped; had they kept what they held, taking
       them back would bring the note up by that much. */
    {
        const unsigned windowlen = 256;
        const unsigned drop = (unsigned)(rate * 1.5) / windowlen * windowlen;
        const unsigned back = (unsigned)(rate * 3) / windowlen * windowlen;
        const unsigned total = back + (unsigned)(rate / 2);
        const size_t span = (size_t)(rate / 10);
        thSynth synth(pluginPath, (int)windowlen, TH_DEFAULT_SAMPLES);
        thSynthTree tree("statecheck", &synth);
        vector<float> out;
        string why;

        if (!buildGraph(synth, tree, unisonGraph(262, 0, 3, 3, 0, 0), why))
        {
            fail("filt::pianostring renders", why);
            return;
        }

        thNode *str = tree.findNode("string");
        thArg *arg = str->getArg("out");

        for (unsigned done = 0; done < total; done += windowlen)
        {
            if (done == drop)
                str->setArg("strings", 1);
            else if (done == back)
                str->setArg("strings", 3);

            tree.setActiveNodes();
            tree.process(windowlen);

            for (unsigned i = 0; i < windowlen; i++)
                out.push_back((*arg)[i]);
        }

        double before = 0, after = 0;

        for (size_t i = 0; i < span; i++)
        {
            before += (double)out[back - span + i] * out[back - span + i];
            after += (double)out[back + i] * out[back + i];
        }

        const double rise = 10 * log10((after + 1e-30) / (before + 1e-30));

        okOrFail(rise < 1,
                 "filt::pianostring: strings taken back into the unison "
                 "start at rest",
                 "the note rose " + num(rise) + " dB");
    }

    windowsAgree(pluginPath,
                 unisonGraph(110, (float)pianoB(45), 10, 3, 1.5f, 1),
                 "string", "out",
                 "filt::pianostring: three coupled strings the same at one "
                 "sample a window and at five hundred");
}

/* ---- filt::pianostring's hammer ------------------------------------------ */

/* What the hammer claims:
 *
 *   - a harder blow is a shorter one and a brighter note -- the felt's
 *     nonlinearity, which nothing else in the node or the graph supplies;
 *   - it leaves: after the blow the force is 0 and stays there;
 *   - the strike point is a node of the partials it divides: struck an
 *     eighth of the way along, the 8th partial is missing;
 *   - it stays finite at every corner of its args;
 *   - and a window boundary is not an event.
 */

static vector<NodeSpec> hammerGraph (float freq, float strings, float velocity,
                                     float mass, float felt, float exponent,
                                     float position)
{
    vector<NodeSpec> spec = unisonGraph(freq, 0, 20, strings, 1, 8);
    Value v[] = { { "strike", 1 }, { "velocity", velocity },
                  { "mass", mass }, { "felt", felt },
                  { "exponent", exponent }, { "position", position } };

    /* No click: the hammer is the excitation. (`p = 0' would not do it:
       env::ad reads 0 as full scale.) */
    spec[1].wires.clear();

    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++)
        spec[1].values.push_back(v[i]);

    return spec;
}

/* Spectral centroid of `n' samples from `from', over `f0', from half the
   fundamental up. */
static double centroidOver (const vector<float> &v, size_t from, size_t n,
                            double f0)
{
    double num = 0, den = 0;

    for (double hz = f0 / 2; hz < 8000; hz += f0 / 8)
    {
        const double m = windowedMag(v, from, n, hz);

        num += m * m * hz;
        den += m * m;
    }

    return den > 0 ? num / den / f0 : 0;
}

static void checkHammer (const string &pluginPath)
{
    const double rate = TH_DEFAULT_SAMPLES;

    /* ---- a harder blow is shorter and brighter ---- */
    {
        static const float speeds[] = { 0.3f, 1 };
        double contact[2] = { 0, 0 }, bright[2] = { 0, 0 };
        bool bad = false;

        for (size_t v = 0; v < 2 && !bad; v++)
        {
            vector<Watch> watch;
            vector< vector<float> > got;
            string why;
            Watch w0 = { "string", "out" };
            Watch w1 = { "string", "force" };

            watch.push_back(w0);
            watch.push_back(w1);

            if (!render(pluginPath,
                        hammerGraph(261.63f, 3, speeds[v], 1.7f, 250, 2.5f,
                                    0.125f),
                        watch, 256, (unsigned)(rate / 2), got, why))
            {
                fail("filt::pianostring renders with a hammer", why);
                bad = true;
                break;
            }

            size_t first = got[1].size(), last = 0;

            for (size_t i = 0; i < got[1].size(); i++)
                if (got[1][i] > 0)
                {
                    if (first == got[1].size())
                        first = i;

                    last = i;
                }

            contact[v] = first < last ? (last - first) / rate * 1000 : 0;
            bright[v] = centroidOver(got[0], (size_t)(rate / 50),
                                     (size_t)(rate / 5), 261.63);
        }

        if (!bad)
            okOrFail(contact[0] > contact[1] && contact[1] > 0.5 &&
                     contact[0] < 10 && bright[1] > bright[0] * 1.1,
                     "filt::pianostring: a harder blow is a shorter one and "
                     "a brighter note",
                     "contact " + num(contact[0]) + " ms at 0.3, " +
                     num(contact[1]) + " ms at 1; centroid " +
                     num(bright[0]) + " and " + num(bright[1]) + " f0");
    }

    /* ---- it leaves ---- */
    {
        vector<float> force;
        string why;

        if (!render1(pluginPath,
                     hammerGraph(261.63f, 1, 0.7f, 1.7f, 250, 2.5f, 0.125f),
                     "string", "force", 256, (unsigned)(rate / 4), force, why))
            fail("filt::pianostring renders with a hammer", why);
        else
        {
            const size_t after = (size_t)(rate / 50);
            bool clear = true;

            for (size_t i = after; i < force.size(); i++)
                if (force[i] != 0)
                    clear = false;

            okOrFail(peak(force, 0) > 0 && clear,
                     "filt::pianostring: the hammer strikes and then is "
                     "clear of the string",
                     "peak force " + num(peak(force, 0)) +
                     (clear ? "" : ", still in contact after 20 ms"));
        }
    }

    /* ---- the strike point is a node ---- */

    /* One harmonic string, struck an eighth along: the 8th partial against
       the 7th and 9th either side of it. */
    {
        const double f0 = 220;
        vector<float> out;
        string why;

        if (!render1(pluginPath,
                     hammerGraph((float)f0, 1, 0.7f, 1.7f, 250, 2.5f, 0.125f),
                     "string", "out", 256, (unsigned)rate, out, why))
            fail("filt::pianostring renders with a hammer", why);
        else
        {
            const size_t from = (size_t)(rate / 10), n = (size_t)(rate / 2);
            const double m7 = windowedMag(out, from, n, 7 * f0);
            const double m8 = windowedMag(out, from, n, 8 * f0);
            const double m9 = windowedMag(out, from, n, 9 * f0);
            const double dip = 20 * log10(m8 / sqrt(m7 * m9));

            okOrFail(dip < -20,
                     "filt::pianostring: struck an eighth along, the 8th "
                     "partial is missing",
                     "the 8th is " + num(dip) + " dB against the 7th and 9th");
        }
    }

    /* ---- finite at every corner ---- */
    {
        static const float masses[] = { 0.01f, 100 };
        static const float felts[] = { 0.001f, 1e8f };
        static const float exps[] = { 1, 5 };
        bool good = true;
        string detail;

        for (size_t a = 0; a < 2 && good; a++)
            for (size_t b = 0; b < 2 && good; b++)
                for (size_t c = 0; c < 2 && good; c++)
                    for (int note = 0; note < 2 && good; note++)
                    {
                        vector<float> out;
                        string why;
                        const float hz = note ? 4186 : 27.5f;

                        if (!render1(pluginPath,
                                     hammerGraph(hz, 3, 1, masses[a],
                                                 felts[b], exps[c], 0.5f),
                                     "string", "out", 256,
                                     (unsigned)(rate / 4), out, why))
                        {
                            good = false;
                            detail = why;
                        }
                        else if (!allFinite(out) || peak(out, 0) > 100)
                        {
                            good = false;
                            detail = num(hz) + " Hz, mass " +
                                     num(masses[a]) + ", felt " +
                                     num(felts[b]) + ", exponent " +
                                     num(exps[c]) + ": peak " +
                                     num(peak(out, 0));
                        }
                    }

        okOrFail(good, "filt::pianostring: the hammer stays finite at every "
                       "corner of mass, felt and exponent", detail);
    }

    /* ---- idle until the first blow ---- */

    /* `strike' held at 0 and the string rung through `in' instead: the
       hammer is never launched, so it must never touch the string -- no
       force, and the same sound as with no felt on it at all. */
    {
        vector< vector<float> > got[2];
        static const float felts[] = { 250, 0 };
        bool bad = false;

        for (size_t a = 0; a < 2 && !bad; a++)
        {
            vector<NodeSpec> spec = hammerGraph(261.63f, 3, 1, 1.7f, felts[a],
                                                2.5f, 0.125f);
            vector<Watch> watch;
            string why;
            Watch w0 = { "string", "out" };
            Watch w1 = { "string", "force" };
            Wire in = { "in", "src", "out" };

            for (size_t i = 0; i < spec[1].values.size(); i++)
                if (string(spec[1].values[i].arg) == "strike")
                    spec[1].values[i].value = 0;

            spec[1].wires.push_back(in);
            watch.push_back(w0);
            watch.push_back(w1);

            if (!render(pluginPath, spec, watch, 256, (unsigned)(rate / 10),
                        got[a], why))
            {
                fail("filt::pianostring renders with a hammer", why);
                bad = true;
            }
        }

        if (!bad)
            okOrFail(peak(got[0][1], 0) == 0 && peak(got[0][0], 0) > 0 &&
                     got[0][0] == got[1][0],
                     "filt::pianostring: the hammer is idle until `strike' "
                     "first rises",
                     "peak force " + num(peak(got[0][1], 0)) +
                     (got[0][0] == got[1][0] ? ""
                                             : ", and the felt changes the "
                                               "sound"));
    }

    windowsAgree(pluginPath,
                 hammerGraph(110, 3, 0.8f, 0.5f, 250, 2.5f, 0.125f),
                 "string", "out",
                 "filt::pianostring: the hammer the same at one sample a "
                 "window and at five hundred");
}

/* ---- filt::sympathetic -------------------------------------------------- */

/* What the node claims:
 *
 *   - a free string passes a sine at its own pitch at unity, whatever its
 *     decay, and a damped one next to nothing;
 *   - `pedal' is what frees them, and the keys from `undamped' up are free
 *     without it;
 *   - a free string rings at its key's pitch and falls in `decay' at middle
 *     C, shorter above;
 *   - and a window boundary is not an event.
 */

static vector<NodeSpec> sympatheticGraph (const NodeSpec &src, float low,
                                          float high, float pedal,
                                          float undamped, float decay,
                                          float damp)
{
    vector<NodeSpec> spec;
    NodeSpec bank;

    bank.name = "bank";
    bank.spelling = "filt/sympathetic";

    Value l = { "low", low };
    Value h = { "high", high };
    Value p = { "pedal", pedal };
    Value u = { "undamped", undamped };
    Value d = { "decay", decay };
    Value dp = { "damp", damp };
    Wire  in = { "in", "src", "out" };

    bank.values.push_back(l);
    bank.values.push_back(h);
    bank.values.push_back(p);
    bank.values.push_back(u);
    bank.values.push_back(d);
    bank.values.push_back(dp);
    bank.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(bank);

    return spec;
}

static NodeSpec sineSource (float hz)
{
    NodeSpec osc;

    osc.name = "src";
    osc.spelling = "osc/simple";

    Value f = { "freq", hz };
    Value w = { "waveform", 0 };
    Value a = { "amp", 0.5f };

    osc.values.push_back(f);
    osc.values.push_back(w);
    osc.values.push_back(a);

    return osc;
}

static NodeSpec clickSource (void)
{
    NodeSpec src;

    src.name = "src";
    src.spelling = "env/ad";

    Value a = { "a", 0 };
    Value d = { "d", 1 };
    Value p = { "p", TH_MAX };

    src.values.push_back(a);
    src.values.push_back(d);
    src.values.push_back(p);

    return src;
}

static void checkSympathetic (const string &pluginPath)
{
    const double rate = TH_DEFAULT_SAMPLES;

    /* ---- a free string at unity, a damped one near nothing ---- */

    /* One string fed a sine at its own pitch for two seconds -- long past
       a two-second string's rise -- and the last tenth measured. The input
       peaks at 0.5, so unity is 0.5 out. Four cases: pedal down, pedal up,
       pedal up on a key above `undamped', and pedal up on that key with
       nothing undamped. A damped string still passes about `damper' over
       its free T60 of a sine at its pitch: a tenth of a second against two
       at A4, but against 0.8 at key 96, so that key's bound is looser --
       and still well under the 0.5 it passes when free. */
    {
        struct Case {
            float key, pedal, undamped;
            float most;             /* the damped bound; 0 for free */
            const char *what;
        };
        static const Case cases[] = {
            { 69, 1, 109, 0,     "with the pedal down a string at its own "
                                 "pitch passes it at unity" },
            { 69, 0, 90,  0.05f, "with the pedal up a key below "
                                 "`undamped' is damped" },
            { 96, 0, 90,  0,     "and a key above `undamped' is free with "
                                 "the pedal up" },
            { 96, 0, 109, 0.1f,  "and with nothing undamped the same key "
                                 "is damped" },
        };

        for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
        {
            const double hz = 440 * pow(2.0, (cases[c].key - 69) / 12.0);
            vector<float> out;
            string why;

            if (!render1(pluginPath,
                         sympatheticGraph(sineSource((float)hz), cases[c].key,
                                          cases[c].key, cases[c].pedal,
                                          cases[c].undamped, 2, 0),
                         "bank", "out", 256, (unsigned)(rate * 2), out, why))
            {
                fail("filt::sympathetic renders", why);
                return;
            }

            const double got = peak(out, out.size() - (size_t)(rate / 10));

            okOrFail(cases[c].most == 0 ? fabs(got / 0.5 - 1) < 0.02
                                        : got < cases[c].most,
                     string("filt::sympathetic: ") + cases[c].what,
                     "peak " + num(got) + " for a 0.5 input");
        }
    }

    /* ---- at its pitch, and in `decay' ---- */

    /* A click into one free string: it rings at its key's pitch to a cent
       with `damp' in the loop, and falls 60 dB in `decay' at middle C and
       in 2^(-12/28) of it an octave up. */
    {
        static const int keys[] = { 60, 72 };

        for (size_t k = 0; k < 2; k++)
        {
            const double hz = 440 * pow(2.0, (keys[k] - 69) / 12.0);
            vector<float> out;
            string why;

            if (!render1(pluginPath,
                         sympatheticGraph(clickSource(), keys[k], keys[k], 1,
                                          109, 2, 0.3f),
                         "bank", "out", 256, (unsigned)(rate * 1.2), out,
                         why))
            {
                fail("filt::sympathetic renders", why);
                return;
            }

            const double pitch = peakNear(out, (size_t)(rate / 10),
                                          (size_t)rate, hz, 20);
            const double fell = levelAt(out, hz, 0.8, 0.1) -
                                levelAt(out, hz, 0.1, 0.1);
            const double t60 = -60 * 0.7 / fell;
            const double want = 2 * pow(2.0, (60 - keys[k]) / 28.0);

            okOrFail(fabs(cents(pitch, hz)) < 1 && fabs(t60 / want - 1) < 0.1,
                     "filt::sympathetic: key " + num(keys[k]) + " rings at "
                     "its pitch and falls 60 dB in " + num(want) + " s",
                     num(cents(pitch, hz)) + " cents, " + num(t60) + " s");
        }
    }

    /* The worst corner: `decay' two hundred seconds and `damp' as dark as
       it goes. Compensating the low-pass at a string's pitch lifts the
       loop's gain at DC toward one, and must stop short of it. In the top
       two octaves at this `damp' a string's own pitch is gone within half
       a second, and what is left is what each loop holds at DC: that has
       to fall, the last second quieter than the half second after the
       click. A loop gaining a part in two thousand a trip is over ten
       times louder by then. */
    {
        vector<float> out;
        string why;

        if (!render1(pluginPath,
                     sympatheticGraph(clickSource(), 84, 108, 1, 109, 200,
                                      0.95f),
                     "bank", "out", 256, (unsigned)(rate * 5), out, why))
            fail("filt::sympathetic renders", why);
        else
        {
            const vector<float> early(out.begin() + (size_t)(rate / 2),
                                      out.begin() + (size_t)rate);
            const double first = peak(early, 0);
            const double last = peak(out, (size_t)(rate * 4));

            okOrFail(allFinite(out) && last < first,
                     "filt::sympathetic: at `damp' 0.95 and `decay' 200 "
                     "the top strings fall rather than grow",
                     "0.5 to 1 s " + num(first) + ", last second " +
                     num(last));
        }
    }

    /* Eighty-eight lines, their low-passes and the pedal's follower all
       cross a window boundary. */
    {
        vector<NodeSpec> spec = sympatheticGraph(clickSource(), 21, 108, 1,
                                                 90, 8, 0.3f);

        windowsAgree(pluginPath, spec, "bank", "out",
                     "filt::sympathetic: the same bank at one sample a "
                     "window and at five hundred");
    }
}

/* ---- filt::vowel -------------------------------------------------------- */

/* The gain of a sine through the formants, RMS out over RMS in over a
   settled second. */
static double vowelGain (const string &pluginPath, float hz, float vowel,
                         float gender)
{
    vector<NodeSpec> spec;
    NodeSpec src, v;
    vector<Watch> watch;
    vector< vector<float> > got;
    string why;

    src.name = "src";
    src.spelling = "osc/simple";
    src.values.push_back(Value{ "freq", hz });
    src.values.push_back(Value{ "amp", 0.5f });
    src.values.push_back(Value{ "waveform", 0 });

    v.name = "v";
    v.spelling = "filt/vowel";
    v.values.push_back(Value{ "vowel", vowel });
    v.values.push_back(Value{ "gender", gender });
    v.wires.push_back(Wire{ "in", "src", "out" });

    spec.push_back(src);
    spec.push_back(v);
    watch.push_back(Watch{ "src", "out" });
    watch.push_back(Watch{ "v", "out" });

    if (!render(pluginPath, spec, watch, 256, TH_DEFAULT_SAMPLES / 2, got,
                why))
        return -1;

    return rms(got[1], TH_DEFAULT_SAMPLES / 10) /
           rms(got[0], TH_DEFAULT_SAMPLES / 10);
}

static void checkVowel (const string &pluginPath)
{
    /* ---- each vowel's first formant stands out ---- */

    /* A sine at each vowel's first formant against one midway to its
       second: the first is the formant table's loudest and narrowest, so
       it has to come out at about unity and at least four times the
       trough -- and the trough is exactly what tells an `a' from an `i'. */
    {
        static const float f1[] = { 650, 400, 290, 400, 350 };
        static const float f2[] = { 1080, 1700, 1870, 800, 600 };
        bool good = true;
        string detail;

        for (int v = 0; v < 5; v++)
        {
            const double at = vowelGain(pluginPath, f1[v], (float)v, 0);
            const double mid = vowelGain(pluginPath, (f1[v] + f2[v]) / 2,
                                         (float)v, 0);

            if (!(at > 0.8 && at < 1.5 && at > 4 * mid))
            {
                good = false;
                detail = "vowel " + num(v) + ": " + num(at) + " at " +
                         num(f1[v]) + " Hz, " + num(mid) + " at " +
                         num((f1[v] + f2[v]) / 2);
            }
        }

        okOrFail(good, "filt::vowel: each vowel passes its first formant at "
                       "about unity and a quarter as much between its first "
                       "two", detail);
    }

    /* ---- between two vowels, the formants move ---- */

    /* Halfway from `a' to `e' the first formant is halfway from 650 to 400,
       so 525 has to pass more than either end does. A filter that
       crossfaded two outputs instead would pass the ends and dip here. */
    {
        const double mid = vowelGain(pluginPath, 525, 0.5f, 0);
        const double a = vowelGain(pluginPath, 650, 0.5f, 0);
        const double e = vowelGain(pluginPath, 400, 0.5f, 0);

        okOrFail(mid > a && mid > e,
                 "filt::vowel: halfway from a to e the first formant is "
                 "halfway between theirs",
                 num(mid) + " at 525 Hz, " + num(a) + " at 650, " + num(e) +
                 " at 400");
    }

    /* ---- and `gender' moves all of them ---- */
    {
        const float up = 650 * powf(2, 0.25f);
        const double moved = vowelGain(pluginPath, up, 0, 1);
        const double left = vowelGain(pluginPath, 650, 0, 1);

        okOrFail(moved > 0.8 && moved > 1.5 * left,
                 "filt::vowel: `gender = 1' moves the first formant of `a' "
                 "a quarter octave up",
                 num(moved) + " at " + num(up) + " Hz, " + num(left) +
                 " at 650");
    }

    /* ---- finite at every corner ---- */
    {
        static const float vowels[] = { -5, 0, 2.5f, 4, 100 };
        static const float genders[] = { -10, 0, 10 };
        static const float freqs[] = { 20, 3000, 21000 };
        bool finite = true;
        string detail;

        for (float v : vowels)
            for (float g : genders)
                for (float hz : freqs)
                {
                    vector<NodeSpec> spec;
                    NodeSpec src, n;
                    vector<float> got;
                    string why;

                    src.name = "src";
                    src.spelling = "osc/simple";
                    src.values.push_back(Value{ "freq", hz });
                    src.values.push_back(Value{ "amp", TH_MAX });
                    src.values.push_back(Value{ "waveform", 2 });

                    n.name = "v";
                    n.spelling = "filt/vowel";
                    n.values.push_back(Value{ "vowel", v });
                    n.values.push_back(Value{ "gender", g });
                    n.wires.push_back(Wire{ "in", "src", "out" });

                    spec.push_back(src);
                    spec.push_back(n);

                    if (!render1(pluginPath, spec, "v", "out", 256, 8000, got,
                                 why))
                    {
                        fail("filt::vowel renders", why);
                        return;
                    }

                    if (finite && !(allFinite(got) && peak(got, 0) < 8))
                    {
                        finite = false;
                        detail = "vowel " + num(v) + ", gender " + num(g) +
                                 ", " + num(hz) + " Hz: peak " +
                                 num(peak(got, 0));
                    }
                }

        okOrFail(finite, "filt::vowel: finite and bounded at every corner",
                 detail);
    }

    {
        vector<NodeSpec> spec;
        NodeSpec src, n;

        src.name = "src";
        src.spelling = "osc/simple";
        src.values.push_back(Value{ "freq", 110 });
        src.values.push_back(Value{ "amp", 0.5f });
        src.values.push_back(Value{ "waveform", 1 });

        n.name = "v";
        n.spelling = "filt/vowel";
        n.values.push_back(Value{ "vowel", 1.3f });
        n.values.push_back(Value{ "gender", 0.4f });
        n.wires.push_back(Wire{ "in", "src", "out" });

        spec.push_back(src);
        spec.push_back(n);

        windowsAgree(pluginPath, spec, "v", "out",
                     "filt::vowel: the same formants at one sample a window "
                     "and at five hundred");
    }
}

/* ---- mixer::pan --------------------------------------------------------- */

static void checkPan (const string &pluginPath)
{
    /* A sine through the pan at five places, both sides watched: the two
       sides' powers have to sum to the input's at every sample -- which is
       the law, and is what a linear pan fails by half at the middle --
       with -1 all on the left, 1 all on the right, and the middle equal. */
    static const float places[] = { -1, -0.5f, 0, 0.3f, 1 };
    bool law = true, ends = true;
    string detail;

    for (float place : places)
    {
        vector<NodeSpec> spec;
        NodeSpec src, pan;
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        src.name = "src";
        src.spelling = "osc/simple";
        src.values.push_back(Value{ "freq", 440 });
        src.values.push_back(Value{ "amp", 0.8f });
        src.values.push_back(Value{ "waveform", 0 });

        pan.name = "pan";
        pan.spelling = "mixer/pan";
        pan.values.push_back(Value{ "pan", place });
        pan.wires.push_back(Wire{ "in", "src", "out" });

        spec.push_back(src);
        spec.push_back(pan);
        watch.push_back(Watch{ "src", "out" });
        watch.push_back(Watch{ "pan", "out0" });
        watch.push_back(Watch{ "pan", "out1" });

        if (!render(pluginPath, spec, watch, 256, 4410, got, why))
        {
            fail("mixer::pan renders", why);
            return;
        }

        for (size_t i = 0; i < got[0].size(); i++)
        {
            const double in = got[0][i], l = got[1][i], r = got[2][i];

            if (law && fabs(l * l + r * r - in * in) > 1e-6)
            {
                law = false;
                detail = "at " + num(place) + ", sample " + num((double)i) +
                         ": " + num(l * l + r * r) + " against " +
                         num(in * in);
            }

            if (ends && ((place == -1 && (r != 0 || l != (float)in)) ||
                         (place == 1 && fabs(l) > 1e-6) ||
                         (place == 0 && l != r)))
            {
                ends = false;
                detail = "at " + num(place) + ": left " + num(l) +
                         ", right " + num(r);
            }
        }
    }

    okOrFail(law, "mixer::pan: the two sides' powers sum to the input's "
                  "wherever it is panned", detail);
    okOrFail(ends, "mixer::pan: -1 is the left alone, 1 the right, and 0 "
                   "the two equal", detail);
}

/* ---- mixer::widen -------------------------------------------------------
 *
 * One promise above the rest: summed to mono the side cancels and what is
 * left is the input. Then what the side is: above `low' and not below it,
 * `time' late, unlike the input, and a `time' that steps does not click.
 */

/* `src' into the widener, the three watched: the input and the two sides. */
static vector<NodeSpec> widenGraph (vector<NodeSpec> src, const vector<Value> &values,
                                    const vector<Wire> &wires = {})
{
    vector<Wire> w = wires;

    w.push_back({ "in", "src", "out" });
    src.push_back(specNode("w", "mixer/widen", values, w));

    return src;
}

static bool widenRender (const string &pluginPath, const vector<NodeSpec> &spec,
                         unsigned windowlen, unsigned samples,
                         vector< vector<float> > &got, string &why,
                         int rate = TH_DEFAULT_SAMPLES)
{
    return render(pluginPath, spec, { { "src", "out" }, { "w", "out0" }, { "w", "out1" } },
                  windowlen, samples, got, why, rate);
}

/* `amp' scales the noise after it is made, so a non-finite one reaches the
   widener: osc::noise holds its own `amp' to full scale. */
static vector<NodeSpec> widenNoise (float amp)
{
    return { specNode("nz", "osc/noise", { { "amp", 1 } }, {}),
             specNode("src", "math/mul", { { "in1", amp } }, { { "in0", "nz", "out" } }) };
}

static vector<NodeSpec> widenSine (float hz, float amp)
{
    return { specNode("src", "osc/simple", { { "freq", hz }, { "amp", amp }, { "waveform", 0 } }, {}) };
}

static void checkWiden (const string &pluginPath)
{
    const double rate = TH_DEFAULT_SAMPLES;

    /* ---- mono is the input, at every setting, and the side sounds ---- */
    {
        bool exact = true, wide = true;
        string detail;

        for (float width : { 0.25f, 1.0f, NAN })
            for (float time : { 0.0f, 1.0f, 600.0f, 4000.0f })
                for (float low : { 0.0f, 20.0f, 2000.0f, 5000.0f })
                {
                    vector< vector<float> > got;
                    string why;
                    double side = 0;

                    if (!widenRender(pluginPath,
                                     widenGraph(widenNoise(0.5f),
                                                { { "width", width }, { "time", time }, { "low", low } }),
                                     256, 8192, got, why))
                    {
                        fail("mixer::widen renders noise", why);
                        return;
                    }

                    for (size_t i = 0; i < got[0].size(); i++)
                    {
                        const double in = got[0][i], l = got[1][i], r = got[2][i];

                        /* Written so that a NaN fails it. */
                        if (exact && !(fabs(l + r - 2 * in) <= 1e-6))
                        {
                            exact = false;
                            detail = "width " + num(width) + ", time " + num(time) + ", low " +
                                     num(low) + ", sample " + num((double)i) + ": " +
                                     num(l + r) + " against " + num(2 * in);
                        }
                        side += fabs(l - r);
                    }

                    /* A NaN width is mono; any other is not. */
                    if (wide && (width == width) != (side > 0))
                    {
                        wide = false;
                        detail = "width " + num(width) + ", time " + num(time) + ", low " +
                                 num(low) + ": the sides differ by " + num(side) + " in all";
                    }
                }

        okOrFail(exact, "mixer::widen: the two sides sum to twice the input at every setting",
                 detail);
        okOrFail(wide, "mixer::widen: the sides differ wherever `width' is above 0, and a NaN "
                       "`width' is mono", detail);
    }

    /* ---- `width = 0' is a wire ---- */
    {
        vector< vector<float> > got;
        string why;

        if (!widenRender(pluginPath, widenGraph(widenNoise(0.5f), { { "width", 0 } }), 256, 4096,
                         got, why))
            fail("mixer::widen renders at width 0", why);
        else
            okOrFail(!memcmp(got[0].data(), got[1].data(), got[0].size() * sizeof(float)) &&
                         !memcmp(got[0].data(), got[2].data(), got[0].size() * sizeof(float)),
                     "mixer::widen: at `width = 0' both sides are the input, bit for bit", "");
    }

    /* ---- the side is above `low' and not under it: a 60 Hz sine's side
       20 dB under the middle, a 4 kHz sine's within a decibel of the input,
       measured after a tenth of a second has settled the filters ---- */
    {
        struct Band { float hz; double lo, hi; const char *what; };
        bool all = true;
        string detail;

        for (const Band &b : { Band { 60, -400, -20, "a 60 Hz sine's side is 20 dB under" },
                               Band { 4000, -1, 1, "a 4 kHz sine's side is the input's level" } })
        {
            vector< vector<float> > got;
            string why;
            double in2 = 0, side2 = 0;

            if (!widenRender(pluginPath, widenGraph(widenSine(b.hz, 0.5f),
                                                    { { "width", 1 }, { "low", 250 } }),
                             256, 22050, got, why))
            {
                fail("mixer::widen renders a sine", why);
                return;
            }

            for (size_t i = 4410; i < got[0].size(); i++)
            {
                const double side = (got[1][i] - got[2][i]) / 2;

                in2 += (double)got[0][i] * got[0][i];
                side2 += side * side;
            }

            const double db = 10 * log10(side2 / in2);

            if (!(db >= b.lo && db <= b.hi))
            {
                all = false;
                detail = string(b.what) + ": " + num(db) + " dB";
            }
        }

        okOrFail(all, "mixer::widen: two poles at `low' keep the bass in the middle and pass "
                      "what is above", detail);
    }

    /* ---- where the side is: an impulse's side starts `time' samples on,
       and `time = 0' is 12 ms, at both rates ---- */
    {
        bool all = true;
        string detail;

        for (int at : { 44100, 96000 })
            for (float time : { 600.0f, 0.0f })
            {
                NodeSpec click = specNode("src", "env/ad",
                                          { { "a", 0 }, { "d", 1 }, { "p", TH_MAX } }, {});
                vector< vector<float> > got;
                string why;
                const size_t want = time > 0 ? (size_t)time : (size_t)(0.012 * at);
                size_t first = 0;

                if (!widenRender(pluginPath, widenGraph({ click }, { { "width", 1 }, { "time", time } }),
                                 256, 4096, got, why, at))
                {
                    fail("mixer::widen renders an impulse", why);
                    return;
                }

                while (first < got[1].size() && got[1][first] == got[2][first])
                    first++;

                if (first != want)
                {
                    all = false;
                    detail = "at " + num(at) + " Hz, time " + num(time) + ": the side starts at " +
                             num((double)first) + ", not " + num((double)want);
                }
            }

        okOrFail(all, "mixer::widen: the side starts `time' samples after the input, 12 ms when "
                      "`time' is 0", detail);
    }

    /* ---- the side is unlike the input: their correlation over noise ---- */
    {
        vector< vector<float> > got;
        string why;

        if (!widenRender(pluginPath, widenGraph(widenNoise(0.5f), { { "width", 1 } }), 256, 44100,
                         got, why))
            fail("mixer::widen renders noise", why);
        else
        {
            double xy = 0, xx = 0, yy = 0;

            for (size_t i = 0; i < got[0].size(); i++)
            {
                const double x = got[0][i], y = (got[1][i] - got[2][i]) / 2;

                xy += x * y;
                xx += x * x;
                yy += y * y;
            }

            const double corr = xy / sqrt(xx * yy);

            okOrFail(fabs(corr) < 0.3, "mixer::widen: the side's correlation with the input is "
                                       "under 0.3", num(corr));
        }
    }

    /* ---- a `time' that steps does not click: a square moving it from 200
       to 800 samples and back under a sine, against the same sine with
       `time' held. The sine is 997 Hz and the square 37, so the steps land
       all over its cycle, and some of them where a jump would be steep. The
       read head slides to where it is sent, so the side's steepest sample is
       no steeper than twice the held one's ---- */
    {
        vector<NodeSpec> held = widenGraph(widenSine(997, 0.5f), { { "width", 1 }, { "time", 500 } });
        vector<NodeSpec> moving = widenGraph(widenSine(997, 0.5f), { { "width", 1 } },
                                             { { "time", "m", "out" } });
        vector< vector<float> > a, b;
        string why;

        /* osc::simple's `amp' stops at 1, so the 300 is a multiply. */
        moving.push_back(specNode("sq", "osc/simple", { { "freq", 37 }, { "waveform", 2 } }, {}));
        moving.push_back(specNode("big", "mixer/mul", { { "in1", 300 } }, { { "in0", "sq", "out" } }));
        moving.push_back(specNode("m", "math/add", { { "in1", 500 } }, { { "in0", "big", "out" } }));

        if (!widenRender(pluginPath, moving, 256, 44100, a, why) ||
            !widenRender(pluginPath, held, 256, 44100, b, why))
            fail("mixer::widen renders a moving `time'", why);
        else
        {
            auto steepest = [] (const vector< vector<float> > &g) {
                double most = 0;

                for (size_t i = 1; i < g[1].size(); i++)
                    most = fmax(most, fabs((g[1][i] - g[2][i]) - (g[1][i - 1] - g[2][i - 1])) / 2);
                return most;
            };

            okOrFail(steepest(a) <= 2 * steepest(b),
                     "mixer::widen: a step in `time' slides the side rather than clicking it",
                     num(steepest(a)) + " against " + num(steepest(b)) + " held");
        }
    }

    /* ---- a 0 is the default, and what it cannot use is what it stands for ---- */
    {
        struct Case { const char *what; vector<Value> given, as; float in, asIn; };
        const Case CASES[] = {
            { "`time = 0' as 12 ms", { { "width", 1 }, { "time", 0 } },
              { { "width", 1 }, { "time", (float)(0.012 * rate) } }, 0.5f, 0.5f },
            { "`low = 0' as 250 Hz", { { "width", 1 }, { "low", 0 } },
              { { "width", 1 }, { "low", 250 } }, 0.5f, 0.5f },
            { "the args left out as their defaults", { { "width", 1 } },
              { { "width", 1 }, { "time", (float)(0.012 * rate) }, { "low", 250 } }, 0.5f, 0.5f },
            { "a NaN `time' as 12 ms", { { "width", 1 }, { "time", NAN } },
              { { "width", 1 }, { "time", (float)(0.012 * rate) } }, 0.5f, 0.5f },
            { "an infinite in as 0", { { "width", 1 } }, { { "width", 1 } }, INFINITY, 0 },
        };

        for (const Case &k : CASES)
        {
            vector< vector<float> > a, b;
            string why;

            if (!widenRender(pluginPath, widenGraph(widenNoise(k.in), k.given), 256, 4096, a, why) ||
                !widenRender(pluginPath, widenGraph(widenNoise(k.asIn), k.as), 256, 4096, b, why))
            {
                fail(string("mixer::widen renders ") + k.what, why);
                continue;
            }

            /* By value: a noise times 0 is -0 where the noise is negative. */
            okOrFail(a[1] == b[1] && a[2] == b[2], string("mixer::widen takes ") + k.what, "");
        }
    }

    windowsAgree(pluginPath, widenGraph(widenNoise(0.5f), { { "width", 1 } }), "w", "out1",
                 "mixer::widen: the same at one sample a window as at five hundred");

    /* ---- and across a silence long enough to empty the lines: noise gated
       by a 0.8 Hz square, so 0.6 s of sound, 0.6 of nothing, and sound
       again, one sample a window against five hundred, both sides ---- */
    {
        vector<NodeSpec> gated = { specNode("nz", "osc/noise", { { "amp", 0.25f } }, {}),
                                   specNode("sq", "osc/simple", { { "freq", 0.8f }, { "waveform", 2 } }, {}),
                                   specNode("gate", "math/add", { { "in1", 1 } }, { { "in0", "sq", "out" } }),
                                   specNode("src", "mixer/mul", {},
                                            { { "in0", "nz", "out" }, { "in1", "gate", "out" } }) };
        vector<NodeSpec> spec = widenGraph(gated, { { "width", 1 } });
        vector< vector<float> > one, many;
        string why;

        if (!widenRender(pluginPath, spec, 1, 88200, one, why) ||
            !widenRender(pluginPath, spec, 500, 88200, many, why))
            fail("mixer::widen renders gated noise", why);
        else
        {
            size_t quiet = 0, run = 0;

            for (float x : one[0])
            {
                run = x == 0 ? run + 1 : 0;
                quiet = run > quiet ? run : quiet;
            }

            okOrFail(quiet > TH_DEFAULT_SAMPLES / 2 &&
                         !memcmp(one[1].data(), many[1].data(), one[1].size() * sizeof(float)) &&
                         !memcmp(one[2].data(), many[2].data(), one[2].size() * sizeof(float)),
                     "mixer::widen: the same at one sample a window as at five hundred, across "
                     "a silence and out of it", "the longest silence in is " + num((double)quiet) +
                     " samples");
        }
    }
}

/* mixer::widen over random draws: args anywhere in and past their ranges,
 * an input that is noise, a sine or a square at any level up to twice full
 * scale, and any window length. Every draw is finite, sums to twice its
 * input, and stays within the bound the side's filters allow: the highpass's
 * impulse response sums to 1 + 2/e^2 in magnitude (two poles, critically
 * damped), and each allpass's to 1 + 2g, so the side is at most
 * (1 + 2/e^2) (1 + 2g)^2 times the input -- and never more than (1 + 2g)^2,
 * since the highpass clips at full scale. */
static void checkWidenDraws (const string &pluginPath)
{
    const double g = 0.6, ap = (1 + 2 * g) * (1 + 2 * g), hp = 1 + 2 * exp(-2.0);
    uint64_t seed = 0x9e3779b97f4a7c15ull;
    auto draw = [&seed] () {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return (double)(seed >> 11) / (double)(1ull << 53);
    };
    bool finite = true, exact = true, bounded = true;
    string detail;
    const int draws = 2000;

    for (int d = 0; d < draws && finite && exact && bounded; d++)
    {
        const float width = (float)(draw() * 1.2 - 0.1);
        const float time = draw() < 0.1 ? 0 : (float)(draw() * 2000);
        const float low = draw() < 0.1 ? 0 : (float)(draw() * 3000);
        const float amp = (float)(draw() * 2);
        const int kind = (int)(draw() * 3);
        const unsigned windowlen = 1 + (unsigned)(exp(draw() * log(512.0)) - 1);
        vector<NodeSpec> src;

        if (kind == 0)
            src = widenNoise(amp);
        else
        {
            src = { specNode("osc", "osc/simple",
                             { { "freq", (float)(20 + draw() * 8000) },
                               { "waveform", kind == 1 ? 0.0f : 2.0f } }, {}),
                    specNode("src", "math/mul", { { "in1", amp } }, { { "in0", "osc", "out" } }) };
        }

        vector< vector<float> > got;
        string why;

        if (!widenRender(pluginPath, widenGraph(src, { { "width", width }, { "time", time },
                                                       { "low", low } }),
                         windowlen, 2048, got, why))
        {
            fail("mixer::widen renders a random draw", why);
            return;
        }

        const double w = width < 0 ? 0 : width > 1 ? 1 : width;
        double most = 0;

        for (float x : got[0])
            most = fmax(most, fabs(x));

        const double limit = most + w * fmin(hp * ap * most, ap) + 1e-6;
        const string at = "draw " + num((double)d) + " (width " + num(width) + ", time " +
                          num(time) + ", low " + num(low) + ", amp " + num(amp) + ", input " +
                          num((double)kind) + ", window " + num((double)windowlen) + ")";

        for (size_t i = 0; i < got[0].size(); i++)
        {
            const double in = got[0][i], l = got[1][i], r = got[2][i];

            if (!std::isfinite(l) || !std::isfinite(r))
            {
                finite = false;
                detail = at + ", sample " + num((double)i);
                break;
            }
            if (!(fabs(l + r - 2 * in) <= 1e-6 * (1 + fabs(in))))
            {
                exact = false;
                detail = at + ", sample " + num((double)i) + ": " + num(l + r) + " against " +
                         num(2 * in);
                break;
            }
            if (!(fabs(l) <= limit && fabs(r) <= limit))
            {
                bounded = false;
                detail = at + ", sample " + num((double)i) + ": " + num(fmax(fabs(l), fabs(r))) +
                         " over " + num(limit);
                break;
            }
        }
    }

    okOrFail(finite, "mixer::widen: finite over two thousand random draws", detail);
    okOrFail(exact, "mixer::widen: twice the input over two thousand random draws", detail);
    okOrFail(bounded, "mixer::widen: within its filters' bound over two thousand random draws",
             detail);
}

/* ---- dyn::compressor ----------------------------------------------------
 *
 * Three things a compressor has to be true about, and they are three
 * different measurements.
 *
 * The STATIC CURVE is what `threshold' and `ratio' mean: a steady signal so
 * many dB over the threshold comes out that many dB over, divided by the
 * ratio. Measured on a sine, well after the attack and with a release long
 * enough that the gain has settled.
 *
 * The ATTACK is what `attack' means: the 63% time of the gain's step. That
 * needs a step in the level rather than a note, so the input is a square
 * lifted by its own amplitude -- 0 for half a cycle and full scale for the
 * other half -- and what is watched is the `gain' output, in dB, where the
 * exponential is an exponential rather than something an envelope has
 * already shaped.
 *
 * The KEY is what `side' means: the same quiet signal, with and without a
 * loud key wired in. Only one of them ducks.
 */

/* `in' is a sine, and the compressor is the only other node. */
static vector<NodeSpec> compSineGraph (float amp, float hz, float threshold,
                                       float ratio, float attack,
                                       float release, float makeup,
                                       float knee)
{
    vector<NodeSpec> spec;
    NodeSpec src, comp;

    src.name = "src";
    src.spelling = "osc/simple";

    Value f = { "freq", hz };
    Value a = { "amp", amp };
    Value w = { "waveform", 0 };           /* sine */

    src.values.push_back(f);
    src.values.push_back(a);
    src.values.push_back(w);

    comp.name = "comp";
    comp.spelling = "dyn/compressor";

    Value t = { "threshold", threshold };
    Value r = { "ratio", ratio };
    Value at = { "attack", attack };
    Value re = { "release", release };
    Value k = { "knee", knee };
    Value m = { "makeup", makeup };
    Wire  in = { "in", "src", "out" };

    comp.values.push_back(t);
    comp.values.push_back(r);
    comp.values.push_back(at);
    comp.values.push_back(re);
    comp.values.push_back(k);
    comp.values.push_back(m);
    comp.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(comp);

    return spec;
}

/* A level step: a square at `hz' plus its own amplitude, so the signal is
 * silence for half a cycle and full scale for the other half. `keyed' puts
 * it on `side' and leaves `in' a quiet sine instead, which is the sidechain.
 */
static vector<NodeSpec> compStepGraph (float hz, float threshold, float ratio,
                                       float attack, float release,
                                       bool keyed, float quiet)
{
    vector<NodeSpec> spec;
    NodeSpec src, lift, quietSrc, comp;

    src.name = "src";
    src.spelling = "osc/simple";

    Value f = { "freq", hz };
    Value a = { "amp", (float)(TH_MAX * 0.5) };
    Value w = { "waveform", 2 };           /* square */

    src.values.push_back(f);
    src.values.push_back(a);
    src.values.push_back(w);

    lift.name = "lift";
    lift.spelling = "math/add";

    Value half = { "in1", (float)(TH_MAX * 0.5) };
    Wire  from = { "in0", "src", "out" };

    lift.values.push_back(half);
    lift.wires.push_back(from);

    quietSrc.name = "quiet";
    quietSrc.spelling = "osc/simple";

    Value qf = { "freq", 220 };
    Value qa = { "amp", quiet };
    Value qw = { "waveform", 0 };

    quietSrc.values.push_back(qf);
    quietSrc.values.push_back(qa);
    quietSrc.values.push_back(qw);

    comp.name = "comp";
    comp.spelling = "dyn/compressor";

    Value t = { "threshold", threshold };
    Value r = { "ratio", ratio };
    Value at = { "attack", attack };
    Value re = { "release", release };
    Value k = { "knee", 0 };

    comp.values.push_back(t);
    comp.values.push_back(r);
    comp.values.push_back(at);
    comp.values.push_back(re);
    comp.values.push_back(k);

    if (keyed)
    {
        Wire in = { "in", "quiet", "out" };
        Wire side = { "side", "lift", "out" };

        comp.wires.push_back(in);
        comp.wires.push_back(side);
    }
    else
    {
        Wire in = { "in", "lift", "out" };

        comp.wires.push_back(in);
    }

    spec.push_back(src);
    spec.push_back(lift);
    spec.push_back(quietSrc);
    spec.push_back(comp);

    return spec;
}

/* dB from full scale, which is the unit every number in this plugin is
   written in. */
static double dB (double linear)
{
    return linear > 1e-9 ? 20 * log10(linear) : -180;
}

static void checkCompressor (const string &pluginPath)
{
    const float rate = (float)TH_DEFAULT_SAMPLES;

    /* ---- the static curve --------------------------------------------- */

    /* 12 dB over a -20 dB threshold at 4:1 comes out 3 dB over. A long
     * release and a settled second half, because what is being measured is
     * where the gain ends up and not how it got there.
     */
    {
        const double want = -20 + 12.0 / 4;
        const float amp = (float)(TH_MAX * pow(10.0, -8.0 / 20.0));
        vector<float> got;
        string why;

        if (!render1(pluginPath,
                     compSineGraph(amp, 440, -20, 4, rate / 1000,
                                   rate / 5, 0, 0),
                     "comp", "out", 256, (unsigned)(rate / 2), got, why))
            fail("dyn::compressor renders", why);
        else
        {
            const double heard = dB(peak(got, got.size() / 2));

            okOrFail(allFinite(got) && fabs(heard - want) < 1,
                     "dyn::compressor: 12 dB over the threshold at 4:1 comes "
                     "out 3 dB over",
                     "wanted " + num(want) + " dB, heard " + num(heard));
        }
    }

    /* And under the threshold nothing happens at all -- the same graph, a
       quiet sine, out at the level it went in. Makeup is where an output
       that is not the input comes from, so it is here too. */
    {
        const float amp = (float)(TH_MAX * pow(10.0, -30.0 / 20.0));
        vector<float> plain, lifted;
        string why;

        if (!render1(pluginPath,
                     compSineGraph(amp, 440, -20, 4, rate / 1000, rate / 5,
                                   0, 0),
                     "comp", "out", 256, (unsigned)(rate / 4), plain, why) ||
            !render1(pluginPath,
                     compSineGraph(amp, 440, -20, 4, rate / 1000, rate / 5,
                                   6, 0),
                     "comp", "out", 256, (unsigned)(rate / 4), lifted, why))
            fail("dyn::compressor renders", why);
        else
        {
            const double quiet = dB(peak(plain, plain.size() / 2));
            const double loud = dB(peak(lifted, lifted.size() / 2));

            okOrFail(fabs(quiet - -30) < 0.5 && fabs(loud - quiet - 6) < 0.5,
                     "dyn::compressor: under the threshold it does nothing, "
                     "and `makeup' is added afterwards",
                     "in at -30 dB, out at " + num(quiet) + " dB, and " +
                     num(loud) + " dB with 6 dB of makeup");
        }
    }

    /* ---- the attack is the 63% time of the gain ------------------------ */

    /* A step from silence to full scale against a -20 dB threshold at 4:1 is
     * a reduction of 15 dB. One attack time after the step the gain has to
     * be 63% of the way there, and four of them all but arrived -- which is
     * what an exponential is, and is the claim `attack' makes on a panel.
     */
    {
        const float attack = rate / 100;           /* 10 ms */
        const double full = (1.0 / 4 - 1) * 20;    /* -15 dB */
        vector<float> gain;
        string why;

        if (!render1(pluginPath,
                     compStepGraph(4, -20, 4, attack, rate / 2, false, 0),
                     "comp", "gain", 256, (unsigned)(rate / 2), gain, why))
            fail("dyn::compressor renders", why);
        else
        {
            /* Where the square went up, found rather than assumed: the
               oscillator's phase at sample zero is its own business, and the
               first sample of a ten-millisecond attack has only moved a
               thirtieth of a dB -- so what is looked for is the gain
               *starting* to move, from a sample where it had let go. */
            long step = -1;

            for (size_t i = 1; i < gain.size() && step < 0; i++)
                if (gain[i] < -1e-3 && gain[i - 1] >= -1e-3)
                    step = (long)i;

            const size_t one = (size_t)(step + (long)attack);
            const size_t four = (size_t)(step + 4 * (long)attack);

            if (step < 0 || four >= gain.size())
                fail("dyn::compressor: the level step is in the window",
                     "step at " + num((double)step));
            else
            {
                const double at1 = gain[one] / full;
                const double at4 = gain[four] / full;

                okOrFail(fabs(at1 - 0.63) < 0.05 && at4 > 0.97 && at4 <= 1.01,
                         "dyn::compressor: `attack' is the 63% time of the "
                         "gain step, and four of them is arrival",
                         "one attack in " + num(at1 * 100) + "%, four in " +
                         num(at4 * 100) + "%");
            }
        }
    }

    /* The release is the same exponential the other way: the gain comes back
       to nothing once the key falls under the threshold. Measured at the end
       of the silent half cycle, which is many release times long. */
    {
        const float release = rate / 200;          /* 5 ms */
        vector<float> gain;
        string why;

        if (!render1(pluginPath,
                     compStepGraph(4, -20, 4, rate / 1000, release, false, 0),
                     "comp", "gain", 256, (unsigned)(rate / 2), gain, why))
            fail("dyn::compressor renders", why);
        else
        {
            double worst = 0, back = 0;

            /* The last sample before the square rises again, which is the
               end of a silent half cycle. */
            for (size_t i = 1; i < gain.size(); i++)
            {
                if (gain[i] < worst)
                    worst = gain[i];

                if (gain[i] < -1e-3 && gain[i - 1] >= -1e-3)
                    back = gain[i - 1];
            }

            okOrFail(worst < -14 && fabs(back) < 0.1,
                     "dyn::compressor: the gain lets go again once the key "
                     "is under the threshold",
                     "it pulled down " + num(worst) + " dB and came back to " +
                     num(back));
        }
    }

    /* ---- the key ------------------------------------------------------- */

    /* The same quiet sine, twice: once alone, and once with a full-scale key
     * on `side'. Only the second ducks, and it ducks by what the key is over
     * the threshold -- which is the whole of a sidechain.
     */
    {
        const float quiet = (float)(TH_MAX * pow(10.0, -24.0 / 20.0));
        const vector<NodeSpec> spec =
            compStepGraph(2, -20, 4, rate / 1000, rate / 200, true, quiet);
        vector<Watch> watch;
        vector< vector<float> > got;
        vector<float> alone;
        string why;

        Watch w0 = { "comp", "out" };
        Watch w1 = { "comp", "gain" };

        watch.push_back(w0);
        watch.push_back(w1);

        /* `quiet' out of the same graph is the signal before the compressor
           -- the control, measured rather than assumed. */
        if (!render1(pluginPath, spec, "quiet", "out", 256,
                     (unsigned)(rate / 2), alone, why) ||
            !render(pluginPath, spec, watch, 256, (unsigned)(rate / 2), got,
                    why))
            fail("dyn::compressor renders", why);
        else
        {
            const vector<float> &out = got[0];
            const vector<float> &gain = got[1];

            /* Which samples are "key up" and which are "key down" is the
               gain's own answer, so this does not depend on where the square
               happened to start. Settled samples only: the ramps between are
               the attack and the release, which the checks above are for. */
            double ducked = 0, open = 0;

            for (size_t i = 0; i < out.size() && i < gain.size(); i++)
            {
                if (gain[i] < -14.5 && fabs(out[i]) > ducked)
                    ducked = fabs(out[i]);

                if (gain[i] > -0.1 && fabs(out[i]) > open)
                    open = fabs(out[i]);
            }

            okOrFail(fabs(dB(peak(alone, 0)) - -24) < 0.5 &&
                     fabs(dB(open) - -24) < 0.5 &&
                     fabs(dB(ducked) - (-24 - 15)) < 1,
                     "dyn::compressor: a key on `side' ducks a quiet `in', "
                     "and lets go of it again",
                     "in at " + num(dB(peak(alone, 0))) + " dB, out at " +
                     num(dB(open)) + " dB with the key down and " +
                     num(dB(ducked)) + " dB with it up");
        }
    }

    /* ---- the knee ------------------------------------------------------ */

    /* A signal under the threshold and inside the knee. With a corner it is
     * untouched, because it is under the threshold; with the corner rounded
     * over 24 dB it is already being turned down a little, which is what a
     * soft knee is for -- the moment a compressor starts working is audible
     * where the curve has a corner in it, and not where it does not.
     */
    /* 3 dB under it rather than 6, so that the gate has room. The knee
     * spans the threshold, so over the 24 dB one here the reduction is
     * (1/ratio - 1) * (x - T + W/2)^2 / 2W -- which at 6 dB under is
     * 0.5625 dB, and a `more than half a dB' gate then passes on its
     * last digit. At 3 dB under it is 1.27 dB, and the same gate is
     * asserting the shape of the curve rather than the arithmetic's
     * rounding.
     */
    {
        const float amp = (float)(TH_MAX * pow(10.0, -23.0 / 20.0));
        vector<float> hard, soft;
        string why;

        if (!render1(pluginPath,
                     compSineGraph(amp, 440, -20, 4, rate / 1000, rate / 5,
                                   0, 0),
                     "comp", "out", 256, (unsigned)(rate / 4), hard, why) ||
            !render1(pluginPath,
                     compSineGraph(amp, 440, -20, 4, rate / 1000, rate / 5,
                                   0, 24),
                     "comp", "out", 256, (unsigned)(rate / 4), soft, why))
            fail("dyn::compressor renders", why);
        else
        {
            const double corner = dB(peak(hard, hard.size() / 2));
            const double rounded = dB(peak(soft, soft.size() / 2));

            okOrFail(fabs(corner - -23) < 0.5 &&
                     rounded < corner - 0.5 && rounded > corner - 3,
                     "dyn::compressor: a `knee' reaches under the threshold, "
                     "and a corner does not",
                     "3 dB under the threshold: " + num(corner) +
                     " dB with a corner, " + num(rounded) + " dB with 24 dB "
                     "of knee");
        }
    }

    /* And the state survives a window boundary, like every other stateful
       node here: the gain is a one-pole filter, and a one-pole filter that
       forgets where it was at the end of a window is a different sound at
       every buffer size. */
    windowsAgree(pluginPath,
                 compSineGraph((float)(TH_MAX * 0.5), 220, -20, 4,
                               rate / 1000, rate / 100, 0, 6),
                 "comp", "out",
                 "dyn::compressor: the same signal at one sample a window "
                 "and at five hundred");
}

/* ---- filt::moog --------------------------------------------------------- */

/* The one filter in the tree whose cutoff was not in hertz, and what it
 * costs: a .dsp cannot key-track it, because hertz of pitch is what there is
 * to track with and the language has no rate-aware way to spell a fraction of
 * the rate -- only `ms' and `%' fold against the real one, and `th_sample' is
 * a literal 44100 that is wrong the moment anybody passes `-r 48000'.
 *
 * `cutoffhz' is that cutoff in the units filt::svf takes, and the claim it
 * makes is a measurement: ask for a frequency and the four-pole response is
 * 3 dB down there. Worth a harness rather than a reading of the conversion,
 * because the conversion is the part that could be quietly wrong -- the fit's
 * own `cutoff' is not a fraction of anything, so the mapping is two nested
 * quadratics and a cosine and a plausible one would be off by the 1.55 that
 * separates one stage's corner from four.
 *
 * Also that `cutoffhz' is inert at 0, which is what every graph that has ever
 * used this node leaves it at, and that it wins when both are set.
 *
 * Frequencies that divide the rate exactly, so bin() sees a whole number of
 * cycles and measures a gain rather than a gain plus leakage.
 */
static vector<NodeSpec> moogGraph (float srcHz, float amp, float cutoff,
                                   float cutoffhz, float res, bool wireHz)
{
    vector<NodeSpec> spec;
    NodeSpec src, filt;

    src.name = "src";
    src.spelling = "osc/simple";

    Value f = { "freq", srcHz };
    Value a = { "amp", amp };
    Value w = { "waveform", 0 };

    src.values.push_back(f);
    src.values.push_back(a);
    src.values.push_back(w);

    filt.name = "filt";
    filt.spelling = "filt/moog";

    Value c = { "cutoff", cutoff };
    Value r = { "res", res };
    Wire  in = { "in", "src", "out" };

    filt.values.push_back(c);
    filt.values.push_back(r);

    /* Set at all, against left alone: the two have to be the same render. */
    if (wireHz)
    {
        Value h = { "cutoffhz", cutoffhz };

        filt.values.push_back(h);
    }

    filt.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(filt);

    return spec;
}

static void checkMoog (const string &pluginPath)
{
    /* Well inside the small-signal part of the ladder's cubic soft clip,
       which is the only nonlinearity between the input and out_low. */
    const float amp = 0.1f;

    /* A whole number of cycles in the window measured below. The last two
       are 0.48 and 0.4895 of the rate, past where `cutoff' stops. */
    static const double hzs[] = { 220.5, 441, 2205, 4410, 11025, 21168,
                                  21586.95 };

    /* ---- asking in hertz puts the 3 dB point there ---- */
    for (size_t k = 0; k < sizeof(hzs) / sizeof(hzs[0]); k++)
    {
        const double hz = hzs[k];

        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "src", "out" };
        Watch w1 = { "filt", "out_low" };

        watch.push_back(w0);
        watch.push_back(w1);

        if (!render(pluginPath,
                    moogGraph((float)hz, amp, 0, (float)hz, 0, true),
                    watch, 512, 28672, got, why))
        {
            fail("filt::moog renders at " + num(hz) + " Hz", why);
            continue;
        }

        /* From 8192, which is many time constants at the lowest of these. */
        const double in  = bin(got[0], 8192, 20000, hz);
        const double out = bin(got[1], 8192, 20000, hz);
        const double at  = dB(out / in);

        /* Half a dB. The conversion is exact in double and the filter is
           single precision, so what is left is the soft clip and the last
           bits; a mapping that read the fit as a fraction of anything would
           miss by 3 or 4 dB here and not by a tenth. */
        okOrFail(in > 0 && fabs(at + 3.0) < 0.5,
                 "filt::moog: `cutoffhz' of " + num(hz) +
                 " is 3 dB down at " + num(hz) + " Hz",
                 num(at) + " dB");
    }

    /* ---- and it is a cutoff, not a shelf ---- */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "src", "out" };
        Watch w1 = { "filt", "out_low" };

        watch.push_back(w0);
        watch.push_back(w1);

        /* An octave and a half above a 441 Hz cutoff: four poles is 24 dB an
           octave, so this is a long way down, and a filter that had merely
           got the sign of the mapping right would not be. */
        if (!render(pluginPath, moogGraph(2205, amp, 0, 441, 0, true),
                    watch, 512, 28672, got, why))
            fail("filt::moog renders above its cutoff", why);
        else
        {
            const double at = dB(bin(got[1], 8192, 20000, 2205) /
                                 bin(got[0], 8192, 20000, 2205));

            okOrFail(at < -25,
                     "filt::moog: a `cutoffhz' of 441 is well down by 2205",
                     num(at) + " dB");
        }
    }

    /* ---- 0 is what every graph that predates the arg leaves it at ---- */
    {
        vector<float> unset, zero;
        string why;

        if (!render1(pluginPath, moogGraph(441, amp, 0.18f, 0, 0.5f, false),
                     "filt", "out_low", 512, 8192, unset, why) ||
            !render1(pluginPath, moogGraph(441, amp, 0.18f, 0, 0.5f, true),
                     "filt", "out_low", 512, 8192, zero, why))
        {
            fail("filt::moog renders with `cutoffhz' unset", why);
        }
        else
        {
            okOrFail(unset.size() == zero.size() &&
                     memcmp(&unset[0], &zero[0],
                            unset.size() * sizeof(float)) == 0,
                     "filt::moog: `cutoffhz' at 0 renders what no `cutoffhz' "
                     "at all does, sample for sample", "");
        }
    }

    /* ---- and it wins when both are set ---- */
    {
        vector<Watch> watch;
        vector< vector<float> > got;
        string why;

        Watch w0 = { "src", "out" };
        Watch w1 = { "filt", "out_low" };

        watch.push_back(w0);
        watch.push_back(w1);

        /* `cutoff' wide open and `cutoffhz' shut: if the fraction were still
           being read, or the two were summed, 2205 would come through. */
        if (!render(pluginPath, moogGraph(2205, amp, 0.9f, 441, 0, true),
                    watch, 512, 28672, got, why))
            fail("filt::moog renders with both cutoffs set", why);
        else
        {
            const double at = dB(bin(got[1], 8192, 20000, 2205) /
                                 bin(got[0], 8192, 20000, 2205));

            okOrFail(at < -25,
                     "filt::moog: `cutoffhz' overrides `cutoff' rather than "
                     "adding to it", num(at) + " dB");
        }
    }

    /* ---- what a graph can write on a hertz arg ---- */
    {
        static const float silly[] = { -1000, 0.0001f, 1e9f, 44100, 22050 };

        for (size_t k = 0; k < sizeof(silly) / sizeof(silly[0]); k++)
        {
            vector<float> out;
            string why;

            if (!render1(pluginPath,
                         moogGraph(441, 0.5f, 0.3f, silly[k], 0.9f, true),
                         "filt", "out_low", 512, 8192, out, why))
            {
                fail("filt::moog renders at " + num(silly[k]) + " Hz", why);
                continue;
            }

            okOrFail(allFinite(out) && peak(out, 0) <= 1.0001,
                     "filt::moog: a `cutoffhz' of " + num(silly[k]) +
                     " stays finite and inside full scale",
                     "peak " + num(peak(out, 0)));
        }
    }

    /* ---- the resonance means the same thing all the way up ---- */
    for (float hz : { 20000.0f, 20500.0f, 21168.0f, 21600.0f, 22050.0f })
    {
        /* A click, so what is left at the end is the ladder's own. */
        vector<NodeSpec> spec = moogGraph(0, 0, 0, hz, 0.97f, true);
        vector<float> shy, full;
        string why;

        spec[0].spelling = "env/ad";
        spec[0].values = { { "a", 0 }, { "d", 1 }, { "p", 0.5f } };

        bool ran = render1(pluginPath, spec, "filt", "out_low", 512, 44100,
                           shy, why);

        spec[1].values[1].value = 1;
        ran = ran && render1(pluginPath, spec, "filt", "out_low", 512, 44100,
                             full, why);

        if (!ran)
        {
            fail("filt::moog resonates at " + num(hz) + " Hz", why);
            continue;
        }

        const double rest = peak(shy, 40000), ring = peak(full, 40000);

        okOrFail(allFinite(shy) && allFinite(full) && peak(shy, 0) > 0.01 &&
                 rest < 1e-6 && ring > 0.05 && ring < 0.99,
                 "filt::moog: at " + num(hz) + " Hz a `res' of 0.97 dies away "
                 "and 1 rings, short of full scale",
                 "0.97 ends at " + num(rest) + ", 1 at " + num(ring));
    }

    windowsAgree(pluginPath, moogGraph(441, amp, 0, 1200, 0.7f, true), "filt",
                 "out_low",
                 "filt::moog: the same hertz cutoff at one sample a window "
                 "and at five hundred");
}

/* A modal plugin -- filt::bar, filt::bell, filt::plate, filt::membrane --
   struck by a click, with whatever else a check sets. `strike' is
   env::ad's decay in samples: 1 is a one-sample click of height `hit'. */
static vector<NodeSpec> modalGraph (const char *spelling,
                                    const vector<Value> &set, float strike = 1,
                                    float hit = 1)
{
    vector<NodeSpec> spec;
    NodeSpec src, m;

    src.name = "src";
    src.spelling = "env/ad";

    Value a = { "a", 0 };
    Value d = { "d", strike };
    Value p = { "p", hit };

    src.values.push_back(a);
    src.values.push_back(d);
    src.values.push_back(p);

    m.name = "m";
    m.spelling = spelling;
    m.values = set;

    Wire in = { "in", "src", "out" };

    m.wires.push_back(in);

    spec.push_back(src);
    spec.push_back(m);

    return spec;
}

/* The level of a component at `hz' in `n' samples from `from', through a
   Hann window, so a louder component nearby does not leak into it. */
static double hannBin (const vector<float> &v, size_t from, size_t n, double hz)
{
    double re = 0, im = 0;

    for (size_t i = 0; i < n && from + i < v.size(); i++)
    {
        const double w = 2.0 * M_PI * hz * (double)i / TH_DEFAULT_SAMPLES;
        const double hann = 0.5 - 0.5 * cos(2.0 * M_PI * i / n);

        re += hann * v[from + i] * cos(w);
        im -= hann * v[from + i] * sin(w);
    }

    return 4.0 * sqrt(re * re + im * im) / (double)n;
}

/* How long a component at `hz' takes to fall 60 dB, from its level in
   blocks of 20 ms between `from' and `to' seconds: a line through the
   decibels, as decayTime fits the whole signal's. Each block Hann-windowed,
   or a louder, slower mode leaking into the bin holds the fall up. */
static double modeDecay (const vector<float> &v, double hz, double from,
                         double to)
{
    const size_t block = TH_DEFAULT_SAMPLES / 50;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    int n = 0;

    for (size_t at = (size_t)(from * TH_DEFAULT_SAMPLES);
         at + block <= v.size() && at < (size_t)(to * TH_DEFAULT_SAMPLES);
         at += block)
    {
        const double x = (double)at / TH_DEFAULT_SAMPLES;
        const double y = 20.0 * log10(hannBin(v, at, block, hz) + 1e-300);

        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
        n++;
    }

    return -60.0 / ((n * sxy - sx * sy) / (n * sxx - sx * sx));
}

/* What a material's checks need to know of it: its first six ratios,
   from the physics rather than the plugin's table, and its own d, how
   much faster its high modes die. */
struct Metal
{
    const char *name, *spelling;
    double ratios[6];
    double d;
    const char *material = NULL;   /* filt::modal's name for it */
};

static void checkModal (const string &pluginPath, const Metal &mt)
{
    const double *r = mt.ratios;
    const string name = mt.name;
    const char *sp = mt.spelling;
    const auto graph = [&](const vector<Value> &set, float strike = 1,
                           float hit = 1) {
        vector<NodeSpec> spec = modalGraph(sp, set, strike, hit);

        if (mt.material != NULL)
            spec[1].texts.push_back(Text{ "material", mt.material });
        return spec;
    };
    const double rate = TH_DEFAULT_SAMPLES;
    /* Low enough that the first six modes ring under the fade, which the
       tine's do not at 440. */
    const double f0 = std::min(440.0, 0.35 * rate / r[5]);
    const size_t fftn = 1 << 16;
    /* The lowest mode, which is the one `modes = 1' rings, and its decay
       for a `decay' of 1: below `freq' (the bell's hum) it lasts longer. */
    const double low = r[0], lowDecay = 1 / pow(low, mt.d);
    /* The first mode at least half again `freq', whose decay `damp'
       shapes. */
    const int up = r[1] >= 1.5 ? 1 : r[2] >= 1.5 ? 2 : r[3] >= 1.5 ? 3 : 4;

    /* ---- where the modes are ---- */
    {
        vector<float> out;
        string why;

        if (!render1(pluginPath, graph({ { "freq", (float)f0 }, { "damp", -1 },
                                         { "decay", 2 }, { "modes", 16 } }),
                     "m", "out", 512, fftn, out, why))
            fail(name + " renders", why);
        else
        {
            const vector<double> power = powerSpectrum(out, 0, fftn);
            const double perBin = rate / fftn;
            string bad;

            for (int k = 0; k < 5; k++)
            {
                const double want = f0 * r[k];
                size_t best = 0;

                for (size_t b = (size_t)(want * 0.97 / perBin);
                     b <= (size_t)(want * 1.03 / perBin) && b < power.size(); b++)
                    if (power[b] > power[best])
                        best = b;

                if (fabs(best * perBin - want) > 1.5 * perBin)
                    bad += " " + num(want) + " Hz peaks at " + num(best * perBin);
            }
            okOrFail(bad.empty(), name + ": a click rings at " + num(f0) +
                     " Hz times the first five ratios, to a bin", bad);
        }
    }

    /* ---- how long ---- */
    {
        vector<float> out;
        string why;

        if (render1(pluginPath, graph({ { "freq", 440 }, { "modes", 1 },
                                        { "decay", 0.5f } }),
                    "m", "out", 512, (unsigned)rate, out, why))
        {
            const double want = 0.5 * lowDecay, t = decayTime(out, 0.05, 0.45);

            okOrFail(fabs(t - want) < 0.05 * want, name + ": the lowest mode "
                     "falls 60 dB in decay / r0^d, to 5%",
                     "took " + num(t) + " s, want " + num(want));
        }
        else
            fail(name + " renders one mode", why);

        /* At 1 kHz, so the bell's quint is 300 Hz from its tierce: at 440
           they are 132 apart, inside a 20 ms block's main lobe. */
        for (float damp : { -1.0f, 0.0f, 1.0f })
        {
            if (!render1(pluginPath, graph({ { "freq", 1000 },
                                             { "damp", damp },
                                             { "decay", 2 } }),
                         "m", "out", 512, (unsigned)(2 * rate), out, why))
            {
                fail(name + " renders", why);
                continue;
            }
            const double want = 2 / pow(r[up], std::max(0.0, mt.d + damp));
            const double t = modeDecay(out, 1000 * r[up], 0.05,
                                       0.05 + std::min(1.5, want / 2));

            okOrFail(fabs(t - want) < 0.05 * want,
                     name + ": at `damp' " + num(damp) + " the mode at " +
                     num(r[up]) + " falls 60 dB in decay / r^(d + damp), to 5%",
                     "took " + num(t) + " s, want " + num(want));
        }
    }

    /* ---- how loud: a full-scale click never rings past full scale ---- */
    for (float modes : { 1.0f, 8.0f, 16.0f })
        for (float tilt : { -12.0f, 0.0f, 12.0f })
        {
            if (modes == 1 && tilt != 0)
                continue;   /* one mode's gain is 1 at any tilt */

            vector<float> out;
            string why;

            if (!render1(pluginPath, graph({ { "freq", 220 },
                                             { "modes", modes },
                                             { "tilt", tilt } }),
                         "m", "out", 512, (unsigned)(rate / 2), out, why))
            {
                fail(name + " renders", why);
                continue;
            }
            okOrFail(peak(out, 0) <= 1.0 && peak(out, 0) > 0.1,
                     name + ": a full-scale click at " + num(modes) +
                     " modes and a tilt of " + num(tilt) + " peaks inside full scale",
                     "peak " + num(peak(out, 0)));
        }

    /* ---- above Nyquist: the second mode put at 0.46 of the rate, so all
       the power is the first's ---- */
    {
        vector<float> out;
        string why;
        const double f = 0.46 * rate / r[1], at = f * r[0];

        if (render1(pluginPath, graph({ { "freq", (float)f },
                                        { "modes", 16 } }),
                    "m", "out", 512, fftn, out, why))
        {
            const vector<double> power = powerSpectrum(out, 0, fftn);
            const double perBin = rate / fftn;
            double near = 0, all = 0;

            for (size_t k = 0; k < power.size(); k++)
            {
                all += power[k];
                if (fabs(k * perBin - at) < 50)
                    near += power[k];
            }
            okOrFail(allFinite(out) && all > 0 && near / all > 0.999,
                     name + ": with the second mode past 0.45 of the rate, "
                     "the modes above are left out, none folded back",
                     "share at " + num(at) + " Hz " + num(all > 0 ? near / all : 0));
        }
        else
            fail(name + " renders near Nyquist", why);
    }

    /* ---- the long and the low ---- */
    {
        vector<float> out;
        string why;

        if (render1(pluginPath, graph({ { "freq", 20 }, { "modes", 1 },
                                        { "decay", 60 } }),
                    "m", "out", 512, (unsigned)(4 * rate), out, why))
        {
            const vector<double> ups = upCrossings(out);
            const double hz = ups.size() > 2
                ? (ups.size() - 1) * rate / (ups.back() - ups.front()) : 0;
            const double want = 60 * lowDecay, t = decayTime(out, 0.5, 4);

            okOrFail(allFinite(out) && fabs(hz - 20 * low) < 0.02 &&
                     fabs(t - want) < 0.05 * want,
                     name + ": its lowest mode at `freq' 20 and `decay' 60 "
                     "holds its pitch and falls at the rate asked",
                     num(hz) + " Hz, " + num(t) + " s, want " + num(20 * low) +
                     " Hz, " + num(want) + " s");
        }
        else
            fail(name + " renders at 20 Hz", why);
    }

    /* ---- a 0 is the material: what the node editor writes on a
       disconnect is what a .dsp that never names the arg gets ---- */
    {
        vector<float> left, zero;
        string why;

        if (render1(pluginPath, graph({ { "freq", 440 } }), "m", "out",
                    512, 8192, left, why) &&
            render1(pluginPath, graph({ { "freq", 440 }, { "modes", 0 },
                                        { "decay", 0 } }),
                    "m", "out", 512, 8192, zero, why))
            okOrFail(left == zero && peak(left, 0) > 0.1,
                     name + ": `modes' and `decay' of 0 are the material's own",
                     "they differ");
        else
            fail(name + " renders", why);
    }

    /* ---- a mode `modes' drops is let go, not held: it does not come
       back when `modes' rises again ---- */
    {
        vector<NodeSpec> spec = graph({ { "freq", (float)f0 }, { "decay", 2 },
                                        { "damp", -1 } });
        NodeSpec sq, step;

        sq.name = "sq";
        sq.spelling = "osc/simple";
        sq.values = { { "freq", 2 }, { "amp", 6 }, { "waveform", 2 } };
        step.name = "step";
        step.spelling = "math/sub";
        step.values = { { "in0", 10 } };
        step.wires = { { "in1", "sq", "out" } };
        spec[1].wires.push_back({ "modes", "step", "out" });
        spec.push_back(sq);
        spec.push_back(step);

        vector<Watch> watch = { { "step", "out" }, { "m", "out" } };
        vector< vector<float> > got;
        string why;

        if (render(pluginPath, spec, watch, 512, (unsigned)rate, got, why))
        {
            /* All the modes from the click, then 4, then all again: the
               sixth before the drop and after the rise, in 50 ms either
               side. */
            size_t drop = 0, rise = 0;

            for (size_t i = 1; i < got[0].size(); i++)
            {
                if (!drop && got[0][i] < 10 && got[0][i - 1] > 10)
                    drop = i;
                else if (drop && !rise && got[0][i] > 10)
                    rise = i;
            }
            const size_t block = (size_t)(0.05 * rate);
            const double hz = f0 * r[5];
            const double before = drop > block ? hannBin(got[1], drop - block, block, hz) : 0;
            const double after = rise ? hannBin(got[1], rise, block, hz) : 1;

            okOrFail(drop && rise && before > 0 && after < before * 1e-3,
                     name + ": a mode `modes' drops is let go, and is silent "
                     "when it rises again",
                     "the sixth mode at " + num(before) + " before the drop, " +
                     num(after) + " after the rise");
        }
        else
            fail(name + " renders with `modes' stepping", why);
    }

    /* ---- a strike that is not a number rings as silence, not as NaN in
       every mode ---- */
    {
        vector<NodeSpec> spec = graph({ { "freq", 440 } });
        NodeSpec nan;

        nan.name = "nan";
        nan.spelling = "math/div";
        nan.values = { { "in0", 0 }, { "in1", 0 } };
        spec[1].wires = { { "in", "nan", "out" } };
        spec.push_back(nan);

        vector<float> out;
        string why;

        if (render1(pluginPath, spec, "m", "out", 512, 4096, out, why))
            okOrFail(allFinite(out) && peak(out, 0) == 0,
                     name + ": a NaN strike rings as silence",
                     allFinite(out) ? "peak " + num(peak(out, 0))
                                    : string("the output is not finite"));
        else
            fail(name + " renders a NaN strike", why);
    }

    /* ---- play: 1 while the ring is heard, 0 once it is not ---- */
    {
        vector<float> out;
        string why;

        if (render1(pluginPath, graph({ { "freq", 440 }, { "modes", 1 },
                                        { "decay", 0.3f } }),
                    "m", "play", 512, (unsigned)(1.5 * rate), out, why))
        {
            /* -80 dBFS from a click's full scale is 4/3 of the 60 dB fall,
               and the follower's release adds a little. */
            const double t = 0.3 * lowDecay;
            const size_t on = (size_t)(t * rate), off = (size_t)((t * 4 / 3 + 0.2) * rate);
            bool good = out[on] == 1;

            for (size_t i = off; i < out.size(); i++)
                good = good && out[i] == 0;
            okOrFail(good, name + ": `play' holds while the ring is heard "
                     "and ends after it", "play " + num(out[on]) + " at " +
                     num(t) + " s, " + num(out[off]) + " at " +
                     num((double)off / rate) + " s");
        }
        else
            fail(name + " renders `play'", why);
    }

    /* ---- every draw finite, and never past the strike's sum of |x| ---- */
    {
        unsigned seed = 1;
        auto draw = [&] (double lo, double hi) {
            seed = seed * 1103515245u + 12345u;
            return lo + (hi - lo) * ((seed >> 8) & 0xffff) / 65535.0;
        };
        string bad;

        for (int k = 0; k < 300 && bad.empty(); k++)
        {
            vector<Watch> watch = { { "src", "out" }, { "m", "out" } };
            vector< vector<float> > got;
            string why;
            Value f = { "freq", (float)exp(draw(log(10.0), log(22000.0))) };
            Value m = { "modes", (float)floor(draw(0, 17)) };
            Value dc = { "decay", (float)draw(0, 60) };
            Value dp = { "damp", (float)draw(-1, 1) };
            Value t = { "tilt", (float)draw(-24, 24) };

            if (!render(pluginPath, graph({ f, m, dc, dp, t },
                                               (float)floor(draw(1, 400)),
                                               (float)draw(0, 1)),
                        watch, 512, 8192, got, why))
            {
                bad = why;
                break;
            }
            double sum = 0;

            for (float x : got[0])
                sum += fabs(x);
            if (!allFinite(got[1]) || peak(got[1], 0) > sum + 1e-4)
                bad = "draw " + num(k) + ": freq " + num(f.value) + ", modes " +
                      num(m.value) + ", decay " + num(dc.value) + ", damp " +
                      num(dp.value) + ", tilt " + num(t.value) + ": peak " +
                      num(peak(got[1], 0)) + " against a strike of " + num(sum);
        }
        okOrFail(bad.empty(), name + ": 300 random settings and strikes stay "
                 "finite and inside the strike's sum of |x|", bad);
    }

    {
        const vector<NodeSpec> spec = graph({ { "freq", 440 },
                                              { "decay", 0.5f } });

        windowsAgree(pluginPath, spec, "m", "out",
                     name + ": the same ring at one sample a window and at "
                     "five hundred");

        /* Past the hold, where `play' is the follower's: windowsAgree's
           2000 samples end inside it. */
        vector<float> one, many;
        string why;

        if (render1(pluginPath, spec, "m", "play", 1, (unsigned)(1.2 * rate),
                    one, why) &&
            render1(pluginPath, spec, "m", "play", 500, (unsigned)(1.2 * rate),
                    many, why))
            okOrFail(one == many, name + ": the same `play' at one sample a "
                     "window and at five hundred", "they differ");
        else
            fail(name + " renders `play'", why);
    }
}

/* The materials, each from its textbook solution. */
static void checkMetals (const string &pluginPath)
{
    /* A free-free bar: (beta_n / beta_1)^2, beta the roots of
       cos(b) cosh(b) = 1. */
    checkModal(pluginPath, { "filt::bar", "filt/bar",
                             { 1, 2.7565, 5.4039, 8.9330, 13.3443, 18.6379 }, 1 });
    /* A tuned church bell's partials over the prime, where its strike note
       is heard (Rossing): hum, prime, tierce, quint, nominal, deciem. */
    checkModal(pluginPath, { "filt::bell", "filt/bell",
                             { 0.5, 1, 1.2, 1.5, 2, 2.5 }, 0.7 });
    /* A square plate with its edges supported: (m^2 + n^2) / 2. */
    checkModal(pluginPath, { "filt::plate", "filt/plate",
                             { 1, 2.5, 4, 5, 6.5, 8.5 }, 0.5 });
    /* An ideal circular membrane: the zeros of the Bessel functions over
       the first. */
    checkModal(pluginPath, { "filt::membrane", "filt/membrane",
                             { 1, 1.5933, 2.1355, 2.2954, 2.6531, 2.9173 }, 1 });

    /* filt::modal, each material by name: the four above, a thin ring's
       bending modes, n (n^2 - 1) / sqrt(n^2 + 1) over n = 2's, and a bar
       clamped at one end, beta the roots of cos(b) cosh(b) = -1. */
    checkModal(pluginPath, { "filt::modal bar", "filt/modal",
                             { 1, 2.7565, 5.4039, 8.9330, 13.3443, 18.6379 }, 1,
                             "bar" });
    checkModal(pluginPath, { "filt::modal bell", "filt/modal",
                             { 0.5, 1, 1.2, 1.5, 2, 2.5 }, 0.7, "bell" });
    checkModal(pluginPath, { "filt::modal plate", "filt/modal",
                             { 1, 2.5, 4, 5, 6.5, 8.5 }, 0.5, "plate" });
    checkModal(pluginPath, { "filt::modal membrane", "filt/modal",
                             { 1, 1.5933, 2.1355, 2.2954, 2.6531, 2.9173 }, 1,
                             "membrane" });
    checkModal(pluginPath, { "filt::modal glass", "filt/modal",
                             { 1, 2.8284, 5.4233, 8.7706, 12.8663, 17.7088 }, 1,
                             "glass" });
    checkModal(pluginPath, { "filt::modal tine", "filt/modal",
                             { 1, 6.2669, 17.5475, 34.3861, 56.8426, 84.9130 }, 0.5,
                             "tine" });
}

int main (int argc, char **argv)
{
    string pluginPath = PLUGIN_PATH;

    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-p") && i + 1 < argc)
            pluginPath = argv[++i];

    if (pluginPath.empty() || pluginPath[pluginPath.size() - 1] != '/')
        pluginPath += '/';

    checkSlew(pluginPath);
    checkMetals(pluginPath);
    checkSvf(pluginPath);
    checkReed(pluginPath);
    checkJet(pluginPath);
    checkLip(pluginPath);
    checkBow(pluginPath);
    checkPluck(pluginPath);
    checkBody(pluginPath);
    checkFold(pluginPath);
    checkLpg(pluginPath);
    checkAdLoop(pluginPath);
    checkNoise(pluginPath);
    checkVibrato(pluginPath);
    checkAllpass(pluginPath);
    checkChorus(pluginPath);
    checkComb(pluginPath);
    checkPianostring(pluginPath);
    checkPianoUnison(pluginPath);
    checkHammer(pluginPath);
    checkSympathetic(pluginPath);
    checkPitchshift(pluginPath);
    checkFdn(pluginPath);
    checkFmop(pluginPath);
    checkSimple(pluginPath);
    checkBuffers(pluginPath);
    checkLoop(pluginPath);
    checkBlep(pluginPath);
    checkPd(pluginPath);
    checkUnison(pluginPath);
    checkEq(pluginPath);
    checkFreeze(pluginPath);
    checkBlur(pluginPath);
    checkGate(pluginPath);
    checkFftPlay(pluginPath);
    checkShift(pluginPath);
    checkMorph(pluginPath);
    checkEcho(pluginPath);
    checkVarispeed(pluginPath);
    checkCrush(pluginPath);
    checkSpeak(pluginPath);
    checkSinger(pluginPath);
    checkYin(pluginPath);
    checkAdsrGated(pluginPath);
    checkSample(pluginPath);
    checkWavetable(pluginPath);
    checkSampleZones(pluginPath);
    checkStretch(pluginPath);
    checkGrain(pluginPath);
    checkDrift(pluginPath);
    checkPad(pluginPath);
    checkVowel(pluginPath);
    checkPan(pluginPath);
    checkWiden(pluginPath);
    checkWidenDraws(pluginPath);
    checkCompressor(pluginPath);
    checkMoog(pluginPath);

    printf("\n%d failure(s)\n", failed);

    return failed;
}
