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
 * exprcheck -- arithmetic over signals, and the nodes it turns into.
 *
 * `osc2.freq = freq->out * exp2(@cents / 1200)' is sugar. The audio path
 * never sees an expression: thSynthTree::desugarExprs rewrites each one into
 * the math:: nodes it stands for, at load, and everything downstream sees an
 * ordinary graph. So the claims worth holding down are equivalences.
 *
 *   1. A constant expression is what it always was. The grammar folds it at
 *      parse, to the same number and the same node count -- which is what
 *      lets the corpus render bit-identically over this change. dspcheck and
 *      the wasm comparison prove that over the shipped files; this proves it
 *      over the cases the corpus does not have, including the ones the old
 *      grammar got arguably wrong and must go on getting the same way.
 *
 *   2. An expression renders exactly as the nodes it replaces. `(a + b) * 0.5'
 *      against a hand-written math::add into a math::mul, bitwise.
 *
 *   3. What is refused is refused, and says which line. A unit inside
 *      arithmetic, a control driven by an expression, a modulo over signals,
 *      a function that does not exist or is given the wrong number of
 *      arguments.
 *
 *   4. Each of the six function nodes computes what its description says.
 *      They are plugins usable on their own, so they are checked as plugins
 *      rather than only through the sugar.
 *
 *   5. A knob glides where a plugin asks it to, through arithmetic or
 *      straight into a model's live control, and nowhere else; and the
 *      shipped patches' gains on a signal are where it asks.
 *
 * Needs no display; of the corpus, the breath library and the patches
 * whose gains it turns.
 *
 *     scripts/exprcheck -p build/plugins/
 *
 * Exit status is the number of failures.
 */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "think.h"
#include "NodeGraph.h"
#include "NodeEdit.h"
#include "thUtil.h"
#include "thUnits.h"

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

/* Not "/tmp/...", for the reason argtype spells out: this is a CTest gate and
   the Windows runner has no such directory. */
static string scratchPath (const char *leaf)
{
    std::error_code ec;

    std::filesystem::path dir = std::filesystem::temp_directory_path(ec);

    if (ec)
        dir = ".";

    return (dir / leaf).string();
}

static string scratch;

static bool writeFile (const string &path, const string &text)
{
    std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);

    out << text;
    out.close();

    if (out.good())
        return true;

    fail("could not write", path);

    return false;
}

/* The smallest file that loads, plus whatever the caller wants in it. */
static string wrap (const string &controls, const string &nodes)
{
    return string("name \"exprcheck\";\n\n") + controls +
           "\nnode ionode {\n    channels = 2;\n    play = 1;\n};\n\n" +
           nodes + "\nio ionode;\n";
}

/* One note through one file, four windows, interleaved. A fresh synth each
   time and srand reseeded, for the reason dspcheck spells out. */
static bool render (const string &pluginPath, const string &file,
                    vector<float> &out)
{
    srand(1);

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    if (synth.loadTree(file, 0, 100) == NULL)
        return false;

    synth.addNote(0, 60, 100);

    const int frame = synth.audioChannelCount() * synth.getWindowlen();

    out.clear();

    for (int w = 0; w < 4; w++)
    {
        synth.process();

        out.insert(out.end(), synth.getOutput(), synth.getOutput() + frame);
    }

    return true;
}

/* What a node's arg holds after a load, with no note played: the number the
   grammar folded, or the pointer the desugar wired. */
static bool argValue (thSynth &synth, const string &text, const string &node,
                      const string &arg, float &out, int &nodes)
{
    if (!writeFile(scratch, text))
        return false;

    thSynthTree *tree = synth.parseTree(scratch);

    if (tree == NULL)
        return false;

    thNode *n = tree->findNode(node);
    thArg *a = n ? n->getArg(arg) : NULL;
    bool got = false;

    if (a != NULL && a->type() == thArg::ARG_VALUE)
    {
        out = (*a)[0];
        got = true;
    }

    nodes = (int)tree->nodes().size();

    delete tree;

    return got;
}

struct KnobMove { size_t at; float value; };

/* `samples' of one note through `voice' at a window of `len', its first
   channel, which is the first `len' of a planar window, the chanarg
   `knob' set to each of `moves' at its sample, the first before the note.
   With `fx', the knob is that effect's, on the voice's channel. A fresh
   synth each time, srand reseeded. */
static bool patchRender (const string &pluginPath, const string &voice,
                         const string &fx, const char *knob,
                         const vector<KnobMove> &moves, int len,
                         size_t samples, vector<float> &out)
{
    srand(1);

    thSynth synth(pluginPath, len, TH_DEFAULT_SAMPLES);
    thArg *k = NULL;
    size_t next = 0;

    out.clear();

    if (synth.loadTree(voice, 0, 100) == NULL ||
        (!fx.empty() && synth.loadEffect(fx, 0) == NULL))
        return false;

    if (fx.empty())
        k = synth.getChanArg(0, knob);
    else
    {
        thArgMap args = synth.getEffectArgs(0);
        thArgMap::const_iterator i = args.find(knob);

        k = i == args.end() ? NULL : i->second;
    }

    if (k == NULL)
        return false;

    while (out.size() < samples)
    {
        while (next < moves.size() && moves[next].at <= out.size())
            k->setValue(moves[next++].value);

        if (out.empty())
            synth.addNote(0, 69, 100);

        synth.process();
        out.insert(out.end(), synth.getOutput(), synth.getOutput() + len);
    }

    out.resize(samples);

    return true;
}

/* patchRender over text, for the knob `knob'. */
static bool knobRender (const string &pluginPath, const string &text,
                        const vector<KnobMove> &moves, int len,
                        size_t samples, vector<float> &out,
                        const char *knob = "k")
{
    return writeFile(scratch, text) &&
           patchRender(pluginPath, scratch, "", knob, moves, len, samples, out);
}

/* A .dsp file's text with every read of `@knob' made a read of the knob
   through misc::slew over TH_SMOOTH_MS, its declarations left as they are. */
static string slewKnob (const string &path, const string &knob)
{
    std::ifstream in(path.c_str(), std::ios::binary);
    string line, out;
    const string at = "@" + knob, slew = knob + "Slewed";

    while (std::getline(in, line))
    {
        /* A checkout on Windows ends each line in CR LF. */
        if (!line.empty() && line.back() == '\r')
            line.pop_back();

        const size_t first = line.find_first_not_of(" \t");
        const bool declares = first != string::npos &&
                              line.compare(first, at.size(), at) == 0;

        for (size_t p = 0; !declares && (p = line.find(at, p)) != string::npos; )
        {
            const size_t end = p + at.size();

            if (end < line.size() && (isalnum((unsigned char)line[end]) ||
                                      line[end] == '_'))
            {
                p = end;
                continue;
            }

            line.replace(p, at.size(), slew + "->out");
            p += slew.size() + 5;
        }

        if (line == "io ionode;")
            out += "node " + slew + " misc::slew { in = " + at + "; time = " +
                   std::to_string(TH_SMOOTH_MS) + " ms; };\n";

        out += line + "\n";
    }

    return out;
}

/* The farthest two renders are apart; a NaN in either is infinitely far. */
static float maxApart (const vector<float> &a, const vector<float> &b)
{
    float most = a.size() == b.size() ? 0 : INFINITY;

    for (size_t i = 0; i < a.size() && i < b.size(); i++)
    {
        const float d = fabsf(a[i] - b[i]);

        most = d <= most ? most : (d == d ? d : INFINITY);
    }

    return most;
}

static bool sameBits (const vector<float> &a, const vector<float> &b)
{
    return a.size() == b.size() &&
           (a.empty() || memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
}

static double rmsFrom (const vector<float> &v, size_t from)
{
    double sum = 0;

    for (size_t i = from; i < v.size(); i++)
        sum += (double)v[i] * v[i];

    return from < v.size() ? sqrt(sum / (double)(v.size() - from)) : 0;
}

/* True if `file' does not parse. `why' is not inspected -- the message goes
   to stderr and a harness that pinned its wording would break on every
   rewording -- but the line number is, through the caller. */
static bool refused (thSynth &synth, const string &text)
{
    if (!writeFile(scratch, text))
        return false;

    thSynthTree *tree = synth.parseTree(scratch);

    if (tree == NULL)
        return true;

    delete tree;

    return false;
}

/* Exercise the same prepared tree across differently sized calls. An
   impulse alone hides the choice of back edge at y; observe z as well.
   The second impulse falls inside or on the boundary of different calls. */
static bool feedbackTiming (thSynth &synth, const string &patch, bool self,
                            bool enterAtZ, const vector<int> &blocks)
{
    thSynthTree *tree = synth.parseTreeText("feedback timing", patch);
    if (!tree || !tree->feedback())
    {
        delete tree;
        return false;
    }

    int frame = 0;
    float oldY = 0, oldZ = 0;
    bool match = true;
    for (int frames : blocks)
    {
        thArg *input = tree->IONode()->getArg("in0");
        float *data = input->allocate(frames);
        for (int i = 0; i < frames; ++i)
            data[i] = frame + i == 0 ? 1.f : frame + i == 5 ? -0.25f : 0.f;
        tree->markAllNodes();
        tree->process(frames);

        thArg *y = tree->findNode("y")->getArg("out");
        thArg *z = self ? NULL : tree->findNode("z")->getArg("out");
        for (int i = 0; i < frames; ++i, ++frame)
        {
            const float x = frame == 0 ? 1.f : frame == 5 ? -0.25f : 0.f;
            const float wantY = self ? x + oldY : x + (enterAtZ ? oldZ : oldY * 0.5f);
            const float wantZ = (enterAtZ ? wantY : oldY) * 0.5f;
            if ((*y)[i] != wantY || (z && (*z)[i] != wantZ))
            {
                fprintf(stderr, "feedback frame %d: y=%g expected %g, z=%g expected %g\n",
                        frame, (*y)[i], wantY, z ? (*z)[i] : 0.f, wantZ);
                match = false;
                break;
            }
            oldY = wantY;
            oldZ = wantZ;
        }
        if (!match)
            break;
    }
    delete tree;
    return match;
}

int main (int argc, char **argv)
{
    string pluginPath = PLUGIN_PATH;

    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-p") && i + 1 < argc)
            pluginPath = argv[++i];

    if (pluginPath.empty() || pluginPath[pluginPath.size() - 1] != '/')
        pluginPath += '/';

    scratch = scratchPath("exprcheck-scratch.dsp");

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    /* ---- a constant expression is still one number --------------------- */

    /* Every one of these folded at parse before signal leaves existed, and
     * has to go on folding: a constant that became a math:: node would add a
     * node to nearly every shipped file and stop the corpus rendering
     * bit-identically.
     *
     * `1 - 2 - 3', `1 - 2 + 3' and `8 / 4 / 2' pin the grouping: to the
     * left, as in arithmetic. The grammar was right-recursive once, and
     * `1 - 2 + 3' was -4 -- a `-' took everything to its right.
     *
     * `2 + 3 * 4' and `0 - 3 * 2' pin the precedence, which nothing used to.
     * `-1 + 2' pins where the unary minus stops. It used to sit at the top
     * of an expression and scope over everything after it -- `-(1 + 2)' --
     * while .gen bound it to its operand. It is a `factor' now, and .gen
     * reads its arithmetic with this same parser.
     */
    {
        static const struct { const char *rhs; float want; } cases[] = {
            { "5 * 2",          10 },
            { "(2 + 3) * 4",    20 },
            { "2 + 3 * 4",      14 },
            { "0 - 3 * 2",      -6 },
            { "10 - 4",          6 },
            { "1 - 2 - 3",      -4 },   /* (1 - 2) - 3 */
            { "1 - 2 + 3",       2 },   /* (1 - 2) + 3 */
            { "8 / 4 / 2",       1 },   /* (8 / 4) / 2 */
            { "7 % 4",           3 },
            { "-1 + 2",          1 },   /* (-1) + 2, not -(1 + 2) */
            { "0 - -3",          3 },
            { "2 * -3",         -6 },
            { "th_max * 2",      2 },
            { "50%",           0.5f },
            { "2 s",         88200 },
            { "440 Hz",        440 },
            { "-6 dB",  (float)pow(10.0, -0.3) },
            { "1200 cents",      2 },
            { "1 beats",     22050 },   /* at the default 120 */
            { "exp2(2)",         4 },
            { "pow(3, 2)",       9 },
            { "clamp(9, 0, 1)",  1 },
            { "min(3, 2)",       2 },
            { "max(3, 2)",       3 },
            { "abs(0 - 3)",      3 },
        };

        int checked = 0, baseline = -1;
        bool bad = false;

        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            const string text = wrap("",
                string("node osc osc::simple {\n    mul = ") +
                cases[i].rhs + ";\n};\n");

            float got = 0;
            int nodes = 0;

            if (!argValue(synth, text, "osc", "mul", got, nodes))
            {
                fail("a constant expression loads as a value", cases[i].rhs);
                bad = true;
            }
            else if (got != cases[i].want)
            {
                char said[128];

                snprintf(said, sizeof(said), "%s is %g, not %g",
                         cases[i].rhs, (double)got, (double)cases[i].want);
                fail("a constant expression folds", said);
                bad = true;
            }
            else if (baseline >= 0 && nodes != baseline)
            {
                fail("folding a constant makes no node", cases[i].rhs);
                bad = true;
            }
            else
            {
                baseline = nodes;
                checked++;
            }
        }

        if (!bad)
        {
            char said[96];

            snprintf(said, sizeof(said),
                     "%d constant expressions fold at parse, to a value and "
                     "no node", checked);
            ok(said);
        }
    }

    /* `1 / 0' has always come back an infinity rather than a parse error, and
       math::div's description says a zero denominator is a non-finite result.
       The fold and the node therefore have to agree, which is why thExprOp
       leaves a divide by a zero constant standing rather than folding it. */
    {
        float got = 0;
        int nodes = 0;

        const string text = wrap("",
            "node osc osc::simple {\n    mul = 1 / 0;\n};\n");

        if (!argValue(synth, text, "osc", "mul", got, nodes))
            fail("a constant divide by zero loads", "");
        else if (thIsFinite(got))
            fail("a constant divide by zero is non-finite", "it was finite");
        else
            ok("`1 / 0' folds to an infinity, as it always has");
    }

    /* ---- an expression is the nodes it replaces ------------------------ */

    /* The claim the whole feature rests on. Two files, one written as
     * arithmetic and one as the graph that arithmetic stands for, rendered
     * and compared sample for sample.
     */
    {
        const string sugar = scratchPath("exprcheck-sugar.dsp");
        const string nodes = scratchPath("exprcheck-nodes.dsp");

        const string common =
            "node freq misc::midi2freq {\n"
            "    note = ionode->note;\n"
            "};\n"
            "\n"
            "node osc1 osc::simple {\n"
            "    freq = freq->out;\n"
            "    waveform = 1;\n"
            "};\n"
            "\n"
            "node osc2 osc::simple {\n"
            "    freq = freq->out;\n"
            "    waveform = 2;\n"
            "};\n"
            "\n";

        const bool wrote =
            writeFile(sugar,
                "name \"exprcheck\";\n\n" + common +
                "node ionode {\n"
                "    channels = 2;\n"
                "    play = 1;\n"
                "    out0 = (osc1->out + osc2->out) * 0.5;\n"
                "    out1 = (osc1->out + osc2->out) * 0.5;\n"
                "};\n\nio ionode;\n") &&
            writeFile(nodes,
                "name \"exprcheck\";\n\n" + common +
                "node sum math::add {\n"
                "    in0 = osc1->out;\n"
                "    in1 = osc2->out;\n"
                "};\n"
                "\n"
                "node half math::mul {\n"
                "    in0 = sum->out;\n"
                "    in1 = 0.5;\n"
                "};\n"
                "\n"
                "node ionode {\n"
                "    channels = 2;\n"
                "    play = 1;\n"
                "    out0 = half->out;\n"
                "    out1 = half->out;\n"
                "};\n\nio ionode;\n");

        vector<float> a, b;

        if (!wrote)
            ;
        else if (!render(pluginPath, sugar, a) ||
                 !render(pluginPath, nodes, b))
            fail("both spellings render", "");
        else if (a.empty())
            fail("the rendered note is not silence", "");
        else if (a != b)
            fail("an expression renders as the nodes it stands for",
                 "the two differ");
        else
            ok("`(a + b) * 0.5' renders bit-identically to the add and the "
               "mul it replaces");

        remove(sugar.c_str());
        remove(nodes.c_str());
    }

    /* ---- the arithmetic reaches the arg -------------------------------- */

    /* `exp2(@cents / 1200)' is the detune the function set exists for. A
     * semitone is 100 cents, so the multiplier at 100 is the twelfth root of
     * two -- read off the desugared graph rather than inferred from the
     * sound, because a frequency that came out right for the wrong reason is
     * the failure this is guarding against.
     */
    {
        const string text = wrap(
            "@cents = 100;\n@cents.min = -1200;\n@cents.max = 1200;\n",
            "node osc osc::simple {\n"
            "    freq = ionode->note;\n"
            "    mul = exp2(@cents / 1200);\n"
            "};\n");

        if (!writeFile(scratch, text))
            ;
        else
        {
            thSynth player(pluginPath, TH_DEFAULT_WINDOW_LENGTH,
                           TH_DEFAULT_SAMPLES);
            thSynthTree *tree = player.loadTree(scratch, 0, 100);

            /* The two nodes `exp2(@cents / 1200)' became, fired in order.
               Directly rather than through process(), which walks down from
               the io node and would need the whole instrument wired up to
               reach an arg this test is asking about on its own. */
            thNode *div = tree ? tree->findNode("osc.mul#1") : NULL;
            thNode *exp = tree ? tree->findNode("osc.mul#2") : NULL;
            thNode *osc = tree ? tree->findNode("osc") : NULL;

            if (div && exp)
            {
                div->plugin()->fire(div, tree, TH_DEFAULT_WINDOW_LENGTH,
                                    TH_DEFAULT_SAMPLES);
                exp->plugin()->fire(exp, tree, TH_DEFAULT_WINDOW_LENGTH,
                                    TH_DEFAULT_SAMPLES);
            }

            thArg *mul = osc ? tree->getArg(osc, "mul") : NULL;

            if (mul == NULL || div == NULL || exp == NULL)
                fail("the detune graph loads", "");
            else
            {
                const float want = powf(2.0f, 1.0f / 12.0f);
                const float got = (*mul)[0];

                if (fabsf(got - want) > 1e-6f)
                {
                    char said[128];

                    snprintf(said, sizeof(said), "%g, not %g",
                             (double)got, (double)want);
                    fail("exp2(@cents / 1200) at 100 cents is a semitone",
                         said);
                }
                else
                    ok("`exp2(@cents / 1200)' at 100 cents is a semitone");
            }
        }
    }

    /* ---- the nodes are named after the arg they feed -------------------- */

    /* `#' cannot appear in a .dsp node name -- the lexer starts a comment on
       one -- so these can never collide with an authored node, and a probe or
       a log that names one says where it came from. */
    {
        const string text = wrap("",
            "node osc osc::simple {\n"
            "    freq = ionode->note;\n"
            "    mul = (ionode->velocity + 1) * 2;\n"
            "};\n");

        if (!writeFile(scratch, text))
            ;
        else
        {
            thSynthTree *tree = synth.parseTree(scratch);

            const bool one = tree && tree->findNode("osc.mul#1");
            const bool two = tree && tree->findNode("osc.mul#2");

            if (!one || !two)
                fail("an expression's nodes are named after their arg",
                     "no osc.mul#1 and osc.mul#2");
            else
                ok("an expression becomes nodes named after the arg they "
                   "feed, innermost first");

            delete tree;
        }
    }

    /* ---- a unit is a word only after a number ---------------------------- */

    /* `s' is every envelope's sustain, so the unit words cannot be
       keywords the way `ms' is. */
    {
        float got = 0;
        int nodes = 0;

        okOrFail(argValue(synth, wrap("", "node e env::adsr {\n    s = 0.5;"
                                          "\n};\n"), "e", "s", got, nodes) &&
                 got == 0.5f,
                 "`s' is still an arg name where no number comes before it",
                 "s = 0.5 did not load as 0.5");
    }

    /* ---- the editor writes a unit back the way it was written ------------ */

    {
        static const struct { const char *rhs; double set; const char *want; }
        cases[] = {
            { "2 s",     44100,                  "1 s;" },
            { "1 beats", 11025,                  "0.5 beats;" },
            { "-6 dB",   0.25,                   "dB;" },
            { "-6 dB",   1,                      " 0 dB;" },
            { "7 cents", 2,                      "1200 cents;" },
        };

        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            string text = wrap("", string("node osc osc::simple {\n"
                                          "    mul = ") + cases[i].rhs +
                                   ";\n};\n");
            string why;
            const NodeEdit::Result r =
                NodeEdit::Text::setValue(text, "osc", "mul", cases[i].set, why);

            okOrFail(r == NodeEdit::OK &&
                     text.find(cases[i].want) != string::npos,
                     string("an edit to `") + cases[i].rhs +
                     "' is written back in its unit",
                     r == NodeEdit::OK ? text : why);
        }
    }

    /* A label edit on a control in dB leaves its number alone, sign and
       all; `2 * 3 dB' is refused; and `Hz' is a label, not a fold. */
    {
        string text = wrap("@g = -6 dB;\n", "node osc osc::simple {\n"
                                            "    mul = @g;\n};\n");
        string why;
        float got = 0;
        int nodes = 0;

        okOrFail(NodeEdit::Text::setControlMeta(text, "g", 0, 1, "Gain", "",
                                                why) == NodeEdit::OK &&
                 text.find("@g = -6 dB;") != string::npos,
                 "a label edit keeps `-6 dB' as written", text);
        okOrFail(refused(synth, wrap("", "node osc osc::simple {\n"
                                         "    mul = 2 * 3 dB;\n};\n")),
                 "`2 * 3 dB' is refused", "it loaded");
        okOrFail(argValue(synth, wrap("", "node osc osc::simple {\n"
                                          "    freq = 440 Hz;\n};\n"),
                          "osc", "freq", got, nodes) && got == 440 &&
                 !thUnitIsFolded("Hz"),
                 "`440 Hz' is 440, and Hz is a label", "");
    }

    /* ---- `beats' follow the tempo ----------------------------------------- */

    /* A chanarg and a node arg, loaded at 120 and played at 60: both twice
       as many samples, the chanarg in the copy the channel plays from. */
    {
        const string file = thUtil::tempFile("exprcheck-beats-");

        thSynth beats(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
        thSynthTree *tree = NULL;

        if (writeFile(file, wrap("@d = 1 beats;\n",
                                 "node osc osc::simple {\n    mul = 2 beats;"
                                 "\n    freq = @d;\n};\n")))
            tree = beats.loadTree(file, 0, 100);

        thMidiChan *chan = beats.getChannel(0);

        beats.setTempo(60);
        beats.process();

        thNode *osc = tree ? tree->findNode("osc") : NULL;
        thArg *mul = osc ? osc->getArg("mul") : NULL;
        thArg *d = chan ? chan->getArg("d") : NULL;

        okOrFail(mul && d && (*mul)[0] == 2 * 44100 && (*d)[0] == 44100,
                 "`beats' are refolded when the tempo changes",
                 (mul && d) ? "mul " + std::to_string((*mul)[0]) + ", d " +
                              std::to_string((*d)[0])
                            : string("the file did not load"));
    }

    /* ---- node arrays ---------------------------------------------------- */

    /* Two elements wired in step, the index as a number, one element named
       outright, and the io node's line per channel. */
    {
        const string text =
            "name \"arrays\";\n"
            "node ionode {\n    channels = 2;\n    out[] = gain[]->out;\n};\n"
            "node osc[2] osc::simple {\n    freq = 220 * ([] + 1);\n};\n"
            "node gain[2] math::mul {\n    in0 = osc[]->out;\n"
            "    in1 = 0.5;\n};\n"
            "node tap math::add {\n    in0 = osc[1]->out;\n};\n"
            "io ionode;\n";
        string why;

        if (!writeFile(scratch, text))
            return 1;

        thSynthTree *tree = synth.parseTree(scratch);
        thNode *o1 = tree ? tree->findNode("osc[1]") : NULL;
        thNode *g0 = tree ? tree->findNode("gain[0]") : NULL;
        thNode *tap = tree ? tree->findNode("tap") : NULL;
        thNode *io = tree ? tree->findNode("ionode") : NULL;
        thArg *freq = o1 ? o1->getArg("freq") : NULL;
        thArg *in0 = g0 ? g0->getArg("in0") : NULL;
        thArg *t0 = tap ? tap->getArg("in0") : NULL;
        thArg *out1 = io ? io->getArg("out1") : NULL;

        okOrFail(freq && (*freq)[0] == 440 && in0 &&
                 in0->nodePtrName() == "osc[0]" && t0 &&
                 t0->nodePtrName() == "osc[1]" && out1 &&
                 out1->nodePtrName() == "gain[1]",
                 "`node osc[2]' is osc[0] and osc[1], `[]' is each one's "
                 "index, and `out[]' is a line per channel", "");
        delete tree;

        string edited = text;

        okOrFail(NodeEdit::Text::setValue(edited, "gain[1]", "in1", 0.25,
                                          why) == NodeEdit::OK &&
                 edited.find("in1 = 0.25;") != string::npos &&
                 NodeEdit::Text::shared(edited, "gain[1]", "in1") &&
                 NodeEdit::Text::shared(edited, "ionode", "out0") &&
                 !NodeEdit::Text::shared(edited, "tap", "in0") &&
                 NodeEdit::Text::connect(edited, "gain[0]", "in0", "tap",
                                         "out", why) == NodeEdit::REFUSED,
                 "an edit to one element is an edit to the block, and "
                 "rewiring one is refused", why);

        static const char *const bad[] = {
            "node osc[0] osc::simple { };\n",
            "node osc[1.5] osc::simple { };\n",
            "node osc osc::simple { freq = [] * 2; };\n",
            "node osc osc::simple { freq = x[]->out; };\n",
            "node osc[2] osc::simple { };\nnode m math::add { in0 = osc[2]->out; };\n",
            "node osc[2] osc::simple { freq = @f[]; };\n",
            "node osc osc::simple { };\n]\nnode m math::add { in0 = 1 2; };\n",
        };

        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
            okOrFail(refused(synth, wrap("", bad[i])),
                     string("refused: ") + bad[i], "it loaded");

        /* A `[]' line in the io node needs a channel count it can count. */
        static const char *const counts[] = {
            "channels = 1 + 1;", "channels = 50000000;", "",
        };

        for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
            okOrFail(refused(synth, string("name \"x\";\nnode ionode {\n    ") +
                                    counts[i] + "\n    out[] = osc->out;\n};\n"
                                    "node osc osc::simple { };\nio ionode;\n"),
                     string("refused: out[] with `") + counts[i] + "'",
                     "it loaded");

        /* `tone' and `tone[2]' are two blocks, and an input an element
           feeds can be rewired. */
        string both = "node tone osc::simple {\n    freq = 1;\n};\n"
                      "node tone[2] osc::simple {\n    freq = 2;\n};\n"
                      "node m math::add {\n    in0 = tone[0]->out;\n};\n";

        okOrFail(NodeEdit::Text::setValue(both, "tone[1]", "freq", 3, why) ==
                     NodeEdit::OK &&
                 both.find("freq = 1;") != string::npos &&
                 both.find("freq = 3;") != string::npos &&
                 NodeEdit::Text::connect(both, "m", "in0", "tone", "out",
                                         why) == NodeEdit::OK,
                 "an element's edit finds its array, not the plain node of "
                 "the same name, and an input it feeds can be rewired",
                 both + why);
    }

    /* ---- lists ------------------------------------------------------------- */

    /* An element's entry is its own: edited alone, the list's layout and
       comments kept, and not a line others share. A list inside arithmetic,
       or an entry that is no number, is refused untouched. */
    {
        const string text =
            "name \"lists\";\n"
            "@a1 = 0.3;\n"
            "node ionode {\n    channels = 1;\n    out0 = sum(osc[]->out);\n"
            "    play = 1;\n};\n"
            "node osc[3] osc::simple {\n"
            "    freq = [110,   # low\n"
            "            220,   # mid\n"
            "            330];  # high\n"
            "    amp = 0.5 * [1, 2, 3];\n"
            "    phase = [@a1, 0, 0];\n"
            "    waveform = 1;\n};\n"
            "io ionode;\n";
        string edited = text, why;
        const string want =
            "name \"lists\";\n"
            "@a1 = 0.3;\n"
            "node ionode {\n    channels = 1;\n    out0 = sum(osc[]->out);\n"
            "    play = 1;\n};\n"
            "node osc[3] osc::simple {\n"
            "    freq = [110,   # low\n"
            "            220,   # mid\n"
            "            440];  # high\n"
            "    amp = 0.5 * [1, 2, 3];\n"
            "    phase = [@a1, 0, 0];\n"
            "    waveform = 1;\n};\n"
            "io ionode;\n";

        okOrFail(NodeEdit::Text::setValue(edited, "osc[2]", "freq", 440, why) ==
                     NodeEdit::OK && edited == want,
                 "an element's entry of a list is edited alone, the list as it "
                 "was laid out", edited + why);

        okOrFail(!NodeEdit::Text::shared(text, "osc[1]", "freq") &&
                 NodeEdit::Text::shared(text, "osc[1]", "waveform") &&
                 NodeEdit::Text::shared(text, "osc[1]", "amp") &&
                 !NodeEdit::Text::shared(text, "ionode", "channels"),
                 "a list's entry is no line others share; a block's line, a list "
                 "in arithmetic and a channel count beside only a sum's `[]' are "
                 "as before", "");

        string a = text, b = text;

        /* Laid over lines that end in CR LF, each kept. */
        {
            string crlf = "node osc[3] osc::simple {\r\n    freq = [110,\r\n"
                          "            220,\r\n            330];\r\n};\r\n";

            okOrFail(NodeEdit::Text::setValue(crlf, "osc[1]", "freq", 250, why) ==
                         NodeEdit::OK &&
                     crlf == "node osc[3] osc::simple {\r\n    freq = [110,\r\n"
                             "            250,\r\n            330];\r\n};\r\n",
                     "an entry of a list laid over CR LF lines is edited alone, "
                     "every line ending kept", crlf + why);
        }

        /* Moved away and back, an entry is written as it was spelled. */
        {
            const string spelled = "name \"spelled\";\n"
                "node ionode {\n    channels = 1;\n    out0 = e[0]->out;\n"
                "    play = 1;\n};\n"
                "node e[2] env::ad {\n    a = [0.50 ms, 2 ms];\n};\n"
                "io ionode;\n";
            string moved = spelled;
            double was = 0;

            if (writeFile(scratch, spelled))
            {
                thSynthTree *tree = synth.parseTree(scratch);
                thNode *e0 = tree ? tree->findNode("e[0]") : NULL;
                thArg *arg = e0 ? e0->getArg("a") : NULL;

                was = arg ? (*arg)[0] : 0;
                delete tree;
            }

            okOrFail(was > 0 &&
                     NodeEdit::Text::setValue(moved, "e[0]", "a", was * 2, why) ==
                         NodeEdit::OK && moved != spelled &&
                     NodeEdit::Text::setValue(moved, "e[0]", "a", was, spelled, why) ==
                         NodeEdit::OK && moved == spelled,
                     "an entry moved away and back is spelled as it was saved",
                     moved + why);
        }

        okOrFail(NodeEdit::Text::setValue(a, "osc[0]", "amp", 2, why) ==
                     NodeEdit::REFUSED && a == text &&
                 NodeEdit::Text::setValue(b, "osc[0]", "phase", 0.5, why) ==
                     NodeEdit::NOT_A_VALUE && b == text,
                 "a list in arithmetic, and an entry that is a control, are "
                 "refused untouched", why);
    }

    {
        const string input = "node io1 { channels = 1; in0 = 0; ";
        const string y = "node y math::add { in0 = io1->in0; in1 = ";
        const string z = "node z math::mul { in0 = y->out; in1 = 0.5; }; io io1;";
        struct Case { const char *name; string patch; bool self, enterAtZ; };
        const Case cases[] = {
            {"self edge", input + "out0 = y->out; }; " + y + "y->out; }; io io1;", true, false},
            {"enter y", input + "out0 = y->out; }; " + y + "z->out; }; " + z, false, false},
            {"enter z", input + "out0 = z->out; }; " + y + "z->out; }; " + z, false, true},
            /* readsOf follows the alias, while the child walk sees the I/O
               node. The residual loop walk fires z after y in this fixture. */
            {"io alias", input + "out0 = y->out; zz = z->out; }; " + y + "io1->zz; }; " + z,
             false, true}
        };
        for (const Case &c : cases)
        {
            bool good = true;
            for (const vector<int> &blocks : {vector<int>(16, 1), vector<int>{16},
                                              vector<int>{5, 1, 7, 3}})
                good = feedbackTiming(synth, c.patch, c.self, c.enterAtZ, blocks) && good;
            okOrFail(good, string("sample-exact feedback across block boundaries: ") + c.name, "");
        }
    }

    /* ---- a loop in a graph ------------------------------------------------ */

    /* Only a graph with a way round runs a sample at a time: a voice that
       reads its note from the io node has none. And an effect with one,
       fed the channel's audio, sounds the same at any window. */
    {
        const string plain =
            "name \"plain\";\n"
            "node ionode {\n    channels = 1;\n    out0 = osc->out;\n"
            "    play = 1;\n};\n"
            "node f misc::midi2freq {\n    note = ionode->note;\n};\n"
            "node osc osc::simple {\n    freq = f->out;\n};\n"
            "io ionode;\n";
        const string loop =
            "name \"loop\";\n"
            "node ionode {\n    channels = 1;\n    out0 = y->out;\n"
            "    play = 1;\n};\n"
            "node osc osc::simple {\n};\n"
            "node y math::add {\n    in0 = osc->out;\n    in1 = z->out;\n};\n"
            "node z math::mul {\n    in0 = y->out;\n    in1 = 0.5;\n};\n"
            "io ionode;\n";
        /* The way round is through an arg on the io node. */
        const string viaio =
            "name \"viaio\";\n"
            "node ionode {\n    channels = 1;\n    out0 = y->out;\n"
            "    fb = z->out;\n    play = 1;\n};\n"
            "node osc osc::simple {\n};\n"
            "node y math::add {\n    in0 = osc->out;\n    in1 = ionode->fb;\n};\n"
            "node z math::mul {\n    in0 = y->out;\n    in1 = 0.5;\n};\n"
            "io ionode;\n";
        const string *graphs[3] = { &plain, &loop, &viaio };
        bool flags[3] = { true, false, false };

        for (int k = 0; k < 3; k++)
        {
            thSynthTree *tree = NULL;

            if (writeFile(scratch, *graphs[k]))
                tree = synth.parseTree(scratch);

            flags[k] = tree && tree->feedback();
            delete tree;
        }

        okOrFail(!flags[0] && flags[1] && flags[2],
                 "a graph is run by the sample only when it has a loop, "
                 "through the io node's args or not",
                 string("plain ") + (flags[0] ? "looped" : "not") +
                 ", loop " + (flags[1] ? "looped" : "not") +
                 ", through io " + (flags[2] ? "looped" : "not"));

        /* A glide up to 440 Hz, out of arithmetic: nothing on the loop is
           active or reads anything that is, so nothing but the loop keeps
           it moving. */
        const string voice =
            "name \"glide\";\n"
            "node ionode {\n    channels = 1;\n    out0 = osc->out;\n"
            "    play = 1;\n};\n"
            "node d math::mul {\n    in0 = 440 - z->out;\n"
            "    in1 = 0.001;\n};\n"
            "node y math::add {\n    in0 = z->out;\n    in1 = d->out;\n};\n"
            "node z math::add {\n    in0 = y->out;\n    in1 = 0;\n};\n"
            "node osc osc::simple {\n    freq = y->out;\n};\n"
            "io ionode;\n";
        const string fx =
            "name \"loopfx\";\n"
            "node ionode {\n    channels = 2;\n    in0 = 0;\n    in1 = 0;\n"
            "    out0 = y->out;\n    out1 = ionode->in1;\n};\n"
            "node line delay::echo {\n    in = y->out;\n    size = 1000;\n"
            "    delay = 37;\n    feedback = 0;\n    dry = 0;\n};\n"
            "node y math::add {\n    in0 = ionode->in0;\n"
            "    in1 = line->out * 0.7;\n};\n"
            "io ionode;\n";
        vector<float> heard[2];
        const int lens[2] = { 64, 500 };

        for (int k = 0; k < 2 && writeFile(scratch, voice); k++)
        {
            thSynth s(pluginPath, lens[k], TH_DEFAULT_SAMPLES);

            if (s.loadTree(scratch, 0, 100) == NULL ||
                s.loadEffectText("loopfx", fx, 0) == NULL)
                break;

            s.addNote(0, 60, 100);

            /* The synth's window is planar, a channel after a channel, so
               two lengths of it line up only frame by frame. */
            const int chans = s.audioChannelCount();

            while ((int)heard[k].size() < 8000)
            {
                s.process();

                for (int f = 0; f < lens[k]; f++)
                    for (int c = 0; c < chans; c++)
                        heard[k].push_back(s.getOutput()[c * lens[k] + f]);
            }

            heard[k].resize(8000);
        }

        float loudest = 0;

        for (size_t i = 0; i < heard[0].size(); i++)
            loudest = fmaxf(loudest, fabsf(heard[0][i]));

        okOrFail(heard[0].size() == 8000 && loudest > 0.01f &&
                 heard[0] == heard[1],
                 "a voice and an effect with loops in them sound the same at "
                 "windows of 64 and 500", "the two differ or did not load");
    }

    /* ---- a knob glides ---------------------------------------------------- */

    /* A step in a knob reaches a plugin that asked for smoothing as a
       glide, through arithmetic, and so does a step in the channel's
       level: a sample after it has gone a little of the way, 15 ms after
       nearly all of it, and never past. The oscillator, times nothing,
       is what runs the mixer each window, as one would in a voice. */
    {
        const string text =
            "name \"glide\";\n"
            "    @fade = 0;\n"
            "node ionode {\n    channels = 1;\n    out0 = mix->out;\n"
            "    play = 1;\n};\n"
            "node osc osc::simple { };\n"
            "node mix mixer::fade {\n    in0 = 0;\n"
            "    in1 = 0.5 + osc->out * 0;\n    fade = @fade * 2;\n};\n"
            "io ionode;\n";
        const struct { const char *knob; float from, to; } knobs[] = {
            { "fade", 0, 0.5f },
            { "amp", 50, 100 },
        };
        const int len = 64;

        for (const auto &kn : knobs)
        {
            thSynth s(pluginPath, len, TH_DEFAULT_SAMPLES);
            vector<float> heard;
            thArg *knob = NULL;

            if (writeFile(scratch, text) && s.loadTree(scratch, 0, 100))
            {
                knob = s.getChanArg(0, kn.knob);

                if (knob)
                    knob->setValue(kn.from);

                s.getChanArg(0, "fade")->setValue(kn.knob[0] == 'f' ? 0 : 1);
                s.addNote(0, 60, 100);
            }

            for (int w = 0; knob && w < 20; w++)
            {
                if (w == 4)
                    knob->setValue(kn.to);

                s.process();
                heard.insert(heard.end(), s.getOutput(), s.getOutput() + len);
            }

            const size_t step = 4 * len;
            const size_t settled = step + TH_DEFAULT_SAMPLES * 15 / 1000;
            bool rising = heard.size() == 20 * len;

            for (size_t i = step; rising && i + 1 < heard.size(); i++)
                rising = heard[i + 1] >= heard[i];

            const float last = rising ? heard.back() : 0;
            const float before = rising ? heard[step - 1] : 0;
            const float span = last - before;

            okOrFail(rising && span > 0 &&
                     heard[step] - before < span * 0.1f &&
                     heard[settled] - before > span * 0.95f,
                     string("a step in `") + kn.knob + "' glides", rising ?
                     "a sample in " + std::to_string((heard[step] - before) /
                                                     span) +
                     ", 15 ms in " + std::to_string((heard[settled] - before) /
                                                    span) :
                     "it did not load, or fell back");
        }
    }

    /* A glide that arrives hands the knob back as it is, so a filter stops
       working out its coefficients every sample: within 40 time constants,
       for steps Spring's tone and low cut once stalled short of. */
    {
        static const struct { int rate; float from, to; } steps[] = {
            { 44100, 1200, 9000 }, { 44100, 9000, 1200 },
            { 48000, 1200, 9000 }, { 48000, 9000, 1200 }, { 48000, 30, 700 },
        };
        const int len = 64;

        for (const auto &st : steps)
        {
            thSynth s(pluginPath, len, st.rate);
            const string text =
                "name \"stall\";\n    @k = " + std::to_string(st.from) + ";\n"
                "node ionode {\n    channels = 1;\n    in0 = 0;\n"
                "    out0 = f->out_low;\n};\n"
                "node f filt::svf { in = ionode->in0; cutoff = @k; res = 0; };\n"
                "io ionode;\n";
            thSynthTree *tree = s.loadMasterEffectText("stall", text);
            thNode *f = tree ? tree->findNode("f") : NULL;
            const int windows = 40 * TH_SMOOTH_MS * st.rate / 1000 / len + 1;
            auto live = [&]() {
                for (const thNode::Smooth &sm : f->smoothing())
                    if (f->smoothed(sm.index))
                        return true;
                return false;
            };
            bool moved = false, arrived = false;

            if (f)
            {
                s.process();
                s.getMasterEffect()->getArg("k")->setValue(st.to);
                s.process();
                moved = live();
                for (int w = 0; w < windows && !arrived; w++)
                {
                    s.process();
                    arrived = !live();
                }
            }

            okOrFail(moved && arrived,
                     "filt::svf's cutoff stops gliding after " +
                         std::to_string((int)st.from) + " to " +
                         std::to_string((int)st.to) + " at " +
                         std::to_string(st.rate) + " Hz",
                     !f ? "it did not load" : !moved ? "it never glided"
                                                     : "it glides still");
        }
    }

    /* ---- a model's live controls glide ------------------------------------ */

    /* A breath, a reed's stiffness, a lip's tension, a reverb's damping:
       what a knob or a controller turns while a note sounds glides as the
       same step through misc::slew over TH_SMOOTH_MS does, and what picks
       the note or the instrument steps at once, as it would from a signal.
       Neither depends on the window; a note started with the knob already
       turned starts there; and a NaN in the knob leaves the model
       sounding once it has gone. */
    {
        static const char *const models[][2] = {
            { "osc::reed", "freq = 440; pressure = 0.8; stiffness = 0.5; "
                           "noise = 0.05; position = 0.5;" },
            { "osc::jet", "freq = 440; pressure = 0.85; jet = 0.32; "
                          "noise = 0.05;" },
            { "osc::lip", "freq = 233; pressure = 0.75; lip = 0; "
                          "pedal = 116.5; noise = 0.04;" },
            { "delay::fdn", "in = src->out; size = 1; decay = 2; "
                            "damping = 8000; mod = 4; rate = 0.3; "
                            "diffuse = 0.7; shimmer = 0; interval = 2;" },
            { "osc::bow", "freq = 440; force = 0.6; speed = 0.5; "
                          "position = 0.12; noise = 0.1;" },
        };
        static const struct {
            int model; const char *arg; float from, to; bool glides;
        } rows[] = {
            { 0, "pressure", 0.8f, 0.6f, true },
            { 0, "stiffness", 0.5f, 0.8f, true },
            { 0, "noise", 0.05f, 0.3f, true },
            { 0, "position", 0.5f, 0.25f, true },
            { 0, "freq", 440, 330, false },
            { 1, "pressure", 0.85f, 0.65f, true },
            { 1, "jet", 0.32f, 0.38f, true },
            { 1, "noise", 0.05f, 0.3f, true },
            { 1, "freq", 440, 330, false },
            { 2, "pressure", 0.75f, 0.5f, true },
            { 2, "lip", 0, 0.5f, true },
            { 2, "noise", 0.04f, 0.3f, true },
            { 2, "freq", 233, 175, false },
            { 2, "pedal", 116.5f, 58.3f, false },
            { 3, "decay", 2, 6, true },
            { 3, "damping", 8000, 3000, true },
            { 3, "mod", 4, 16, true },
            { 3, "diffuse", 0.7f, 0.3f, true },
            { 3, "shimmer", 0, 0.5f, true },
            { 3, "size", 1, 1.5f, false },
            { 4, "force", 0.6f, 1.0f, true },
            { 4, "speed", 0.5f, 0.3f, true },
            { 4, "noise", 0.1f, 0.4f, true },
            { 4, "freq", 440, 330, false },
        };
        const int len = 64;
        const size_t step = 100 * len, total = 150 * len;

        for (const auto &r : rows)
        {
            /* The model's args but the one under test, which `expr' feeds. */
            string others;
            const string mine = string(r.arg) + " =";

            for (const char *p = models[r.model][1]; *p; )
            {
                while (*p == ' ')
                    p++;

                const char *end = strchr(p, ';');
                const string one(p, end ? end - p + 1 : strlen(p));

                if (one.compare(0, mine.size(), mine) != 0)
                    others += "    " + one + "\n";

                p += one.size();
            }

            auto text = [&](const string &expr) {
                return "name \"glide\";\n    @k = " + std::to_string(r.from) +
                       ";\nnode ionode {\n    channels = 1;\n"
                       "    out0 = m->out;\n    play = 1;\n};\n"
                       "node src osc::simple { freq = 220; };\n"
                       "node sl misc::slew { in = @k; time = " +
                       std::to_string(TH_SMOOTH_MS) + " ms; };\n"
                       "node m " + models[r.model][0] + " {\n" + others +
                       "    " + r.arg + " = " + expr + ";\n};\nio ionode;\n";
            };
            const string knob = text("@k"), signal = text("@k + src->out * 0"),
                         slewed = text("sl->out");
            const vector<KnobMove> held = { { 0, r.to } };
            const vector<KnobMove> stepped = { { 0, r.from }, { step, r.to } };
            const vector<KnobMove> nan = { { 0, r.from }, { step, NAN },
                                           { step + 8 * len, r.to } };

            vector<float> k0, s0, k, s, sl, k1, kn;
            const bool rendered =
                knobRender(pluginPath, knob, held, len, total, k0) &&
                knobRender(pluginPath, signal, held, len, total, s0) &&
                knobRender(pluginPath, knob, stepped, len, total, k) &&
                knobRender(pluginPath, signal, stepped, len, total, s) &&
                knobRender(pluginPath, slewed, stepped, len, total, sl) &&
                knobRender(pluginPath, knob, stepped, 1, total, k1) &&
                knobRender(pluginPath, knob, nan, len, total, kn);

            const string what = string(models[r.model][0]) + "'s " + r.arg +
                                (r.glides ? " glides" : " steps at once");

            if (!rendered)
            {
                fail(what, "it did not load");
                continue;
            }

            const float apart = maxApart(k, s), near = maxApart(k, sl);
            const size_t tail = total - 2000;
            bool finite = true, compared = true;

            for (float v : kn)
                finite = finite && thIsFinite(v);
            for (const vector<float> *v : { &k0, &s0, &k, &s, &sl, &k1 })
                for (float x : *v)
                    compared = compared && thIsFinite(x);

            const char *wrong =
                !compared ? "a render is not finite" :
                !sameBits(k0, s0) ? "a note started with the knob turned "
                                    "is not where the knob is" :
                !sameBits(k, k1) ? "the step renders differently a sample "
                                   "at a time" :
                !finite ? "a NaN in the knob reached the output" :
                !(rmsFrom(kn, tail) > 0.1 * rmsFrom(k, tail)) ?
                    "the model fell silent after a NaN in the knob" :
                r.glides && !(apart > 1e-6f) ? "the step did not glide" :
                r.glides && !(near <= 0.1f * apart) ? "the glide is not the "
                                                      "slewed step" :
                !r.glides && !sameBits(k, s) ? "the step glided" : NULL;

            okOrFail(wrong == NULL, what,
                     string(wrong ? wrong : "") + ": from the step " +
                         std::to_string(apart) + ", from the slewed step " +
                         std::to_string(near));
        }
    }

    /* The breath library's Breath reaches a reed's pressure through its
       envelope, where the reed could not tell a step from the envelope's
       own movement, so it glides before it gets there: the largest move
       between two samples after a turn under a held note is a sliver of
       the turn. */
    {
        const string text =
            "name \"breathglide\";\nuse \"breath\";\n    @breath = 0.8;\n"
            "node ionode {\n    channels = 1;\n    out0 = wind->pressure;\n"
            "    play = 1;\n};\n"
            "node wind breath {\n    pitch = 440;\n"
            "    trigger = ionode->trigger;\n"
            "    velocity = ionode->velocity;\n    vibrato = 0;\n};\n"
            "io ionode;\n";
        const int len = 64;
        const size_t step = 150 * len;
        vector<float> p;
        float steepest = 0, turned = 0;

        if (knobRender(pluginPath, text, { { 0, 0.8f }, { step, 0.4f } }, len,
                       step + 50 * len, p, "breath"))
        {
            for (size_t i = step - 1; i + 1 < p.size(); i++)
                steepest = fmaxf(steepest, fabsf(p[i + 1] - p[i]));

            turned = fabsf(p.back() - p[step - 1]);
        }

        okOrFail(turned > 0.1f && steepest < 0.1f * turned,
                 "the breath library's Breath glides into the pressure",
                 "the turn moved it " + std::to_string(turned) +
                     ", at most " + std::to_string(steepest) +
                     " in a sample");
    }

    /* The bowing library's controllers reach the bow through its stroke
       envelope and the slur's ease, where osc::bow could not tell a step
       from them, so each glides before it gets there: the largest move
       between two samples after a turn under a held note is a sliver of
       the turn, of the speed for Expression and the force for Pressure. */
    {
        static const struct { const char *knob, *port; float from, to; } rows[] = {
            { "Expression", "speed", 100, 30 },
            { "Pressure", "force", 100, 30 },
        };

        for (const auto &r : rows)
        {
            const string text =
                "name \"bowglide\";\nuse \"bowing\";\n"
                "    @Pressure = -1;\n    @Expression = -1;\n    @ModWheel = -1;\n"
                "node ionode {\n    channels = 1;\n    out0 = arm->" + string(r.port) +
                ";\n    play = 1;\n};\n"
                "node arm bowing {\n    pitch = 440;\n"
                "    trigger = ionode->trigger;\n"
                "    velocity = ionode->velocity;\n    pressure = @Pressure;\n"
                "    expression = @Expression;\n    modwheel = @ModWheel;\n"
                "    vibrato = 0;\n};\n"
                "io ionode;\n";
            const int len = 64;
            const size_t step = 150 * len;
            vector<float> p;
            float steepest = 0, turned = 0;

            if (knobRender(pluginPath, text, { { 0, r.from }, { step, r.to } }, len,
                           step + 50 * len, p, r.knob))
            {
                for (size_t i = step - 1; i + 1 < p.size(); i++)
                    steepest = fmaxf(steepest, fabsf(p[i + 1] - p[i]));

                turned = fabsf(p.back() - p[step - 1]);
            }

            okOrFail(turned > 0.1f && steepest < 0.1f * turned,
                     string("the bowing library's ") + r.knob + " glides into the bow's " +
                         r.port,
                     "the turn moved it " + std::to_string(turned) +
                         ", at most " + std::to_string(steepest) +
                         " in a sample");
        }
    }

    /* The shipped patches' gains on a signal -- a Level on a tail, a Mute
       across a bore and its mute, a reverb's Mix and wet -- glide too.
       Against the same note with the knob left alone, the turn's first
       32 samples change the output by a sliver of the share they have
       changed it by 15 ms on; a step changes it by all of it at once.
       Where the turn reaches the output through a reed or backwards
       through a reverse, which a share cannot follow, the patch renders
       instead as its own text does with the knob read through misc::slew
       over TH_SMOOTH_MS. */
    {
        static const struct {
            const char *voice, *fx, *knob; float from, to; bool slewed;
        } turns[] = {
            { "clarinet.dsp", NULL, "level", 1, 0.5f, false },
            { "flute.dsp", NULL, "level", 1, 0.5f, false },
            { "sax.dsp", NULL, "level", 1, 0.5f, false },
            { "sax.dsp", NULL, "growl", 0, 0.8f, true },
            { "trumpet.dsp", NULL, "level", 1, 0.5f, false },
            { "trumpet.dsp", NULL, "mute", 0, 1, false },
            { "grand.dsp", NULL, "level", 1, 0.5f, false },
            { NULL, "fx/space.dsp", "mix", 0.3f, 0.8f, false },
            { NULL, "fx/space.dsp", "decay", 4, 1, false },
            { NULL, "fx/shimmer.dsp", "decay", 8, 2, false },
            { NULL, "fx/reverse.dsp", "room", 0.7f, 0.2f, true },
            { NULL, "fx/sympathetic.dsp", "amount", 0.3f, 0.9f, false },
        };
        const string fxVoice = scratchPath("exprcheck-fxvoice.dsp");
        const int len = 64;
        const size_t step = 200 * len, total = step + 2 * TH_DEFAULT_SAMPLES;
        const size_t settled = TH_DEFAULT_SAMPLES * 15 / 1000;

        writeFile(fxVoice,
                  "name \"fxvoice\";\nnode ionode {\n    channels = 2;\n"
                  "    out0 = s->out * 0.3 + n->out * 0.1;\n"
                  "    out1 = s->out * 0.3 + n->out * 0.1;\n    play = 1;\n};\n"
                  "node s osc::simple { freq = 220; };\n"
                  "node n osc::noise { amp = 1; };\nio ionode;\n");

        for (const auto &t : turns)
        {
            const string voice = t.voice ? thUtil::findDataFile(t.voice, "dsp",
                                     "THINK_DSP_PATH", DSP_PATH) : fxVoice;
            const string fx = t.fx ? thUtil::findDataFile(t.fx, "dsp",
                                  "THINK_DSP_PATH", DSP_PATH) : "";
            const string what = string(t.fx ? t.fx : t.voice) + "'s " + t.knob +
                                " glides";
            vector<float> held, moved;

            if (!patchRender(pluginPath, voice, fx, t.knob, { { 0, t.from } },
                             len, total, held) ||
                !patchRender(pluginPath, voice, fx, t.knob,
                             { { 0, t.from }, { step, t.to } }, len, total,
                             moved))
            {
                fail(what, "it did not load");
                continue;
            }

            /* Where the turn is first heard, which a delay may put later. */
            const float most = maxApart(moved, held);
            size_t heard = step;

            while (heard < total &&
                   !(fabsf(moved[heard] - held[heard]) > 1e-3f * most))
                heard++;

            if (t.slewed)
            {
                vector<float> slewed;
                const string copy = scratchPath("exprcheck-slewed.dsp");

                if (!writeFile(copy, slewKnob(t.fx ? fx : voice, t.knob)) ||
                    !patchRender(pluginPath, t.fx ? voice : copy,
                                 t.fx ? copy : "", t.knob,
                                 { { 0, t.from }, { step, t.to } }, len,
                                 total, slewed))
                {
                    fail(what, "its slewed copy did not load");
                    continue;
                }

                /* From where it is first heard, before a reed's own
                   feedback has made two near renders two different
                   notes. */
                float apart = 0, near = 0;

                for (size_t i = heard; i < total && i < heard + 2 * settled; i++)
                {
                    apart = fmaxf(apart, fabsf(moved[i] - held[i]));
                    near = fmaxf(near, fabsf(moved[i] - slewed[i]));
                }

                okOrFail(apart > 1e-5f && near <= 0.1f * apart, what,
                         "the turn moved it " + std::to_string(apart) +
                             ", and it is " + std::to_string(near) +
                             " from the slewed copy");
                continue;
            }

            /* As a share of the note where the note is loud enough to
               divide by: the gain the turn has put on it so far. */
            float loud = 0, early = 0, late = 0;

            for (size_t i = heard; i < total && i < heard + 2 * settled; i++)
                loud = fmaxf(loud, fabsf(held[i]));

            for (size_t i = heard; i < total && i < heard + 2 * settled; i++)
                if (fabsf(held[i]) > 0.25f * loud)
                {
                    const float share = fabsf((moved[i] - held[i]) / held[i]);

                    if (i < heard + 32)
                        early = fmaxf(early, share);
                    else if (i >= heard + settled)
                        late = fmaxf(late, share);
                }

            okOrFail(late > 1e-5f && early < 0.3f * late, what,
                     "its first 32 samples moved the output by " +
                         std::to_string(early) + " of itself, 15 ms on by " +
                         std::to_string(late));
        }
    }

    /* ---- the box's text is the graph behind it -------------------------- */

    /* The one lossy step in the whole feature, and three things lean on it.
     *
     * thExprText prints the tree the parse produced, and the editor draws
     * that string in the box. If the string reads back as a different tree,
     * the box is showing the author arithmetic their patch is not doing --
     * and editing the text in place would write it back. So each expression
     * here is parsed, printed, and *re-parsed as the same arg*, and the two
     * files are rendered and compared sample for sample.
     *
     * Every operator in this grammar groups to the left, so a right operand
     * of equal precedence is exactly what needs parentheses: `a - (1 - 2)'
     * printed as `a - 1 - 2' reads back as `(a - 1) - 2', which is `a - 3'.
     * The numbers are here for the other half: `%g' reached for an exponent
     * below 1e-4 and rounded to six significant digits, and the lexer's
     * number has no exponent and no such rounding.
     */
    {
        static const char *const cases[] = {
            "osc1->out - (0.1 - 0.2)",
            "osc1->out + (0.1 + 0.2)",
            "osc1->out * (0.5 * 0.5)",
            "osc1->out / (2 / 2)",
            "osc1->out - 0.1 + 0.2",
            "osc1->out / 2 * 3",
            "osc1->out * 0.0000001",
            "osc1->out * 1.2345678",
            "osc1->out * -0.5",
            "osc1->out - -0.25",
            "(osc1->out + osc2->out) * 0.5",
            "clamp(osc1->out * 2, 0 - 0.5, 0.5)",
            "min(osc1->out, osc2->out) * exp2(0 - 1)",
        };

        const string common =
            "node freq misc::midi2freq {\n    note = ionode->note;\n};\n"
            "\nnode osc1 osc::simple {\n    freq = freq->out;\n"
            "    waveform = 1;\n};\n"
            "\nnode osc2 osc::simple {\n    freq = freq->out;\n"
            "    waveform = 2;\n};\n\n";

        const string wrote = scratchPath("exprcheck-written.dsp");
        const string shown = scratchPath("exprcheck-shown.dsp");

        int checked = 0;
        bool bad = false;

        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]) && !bad; i++)
        {
            const string body =
                "name \"exprcheck\";\n\n" + common +
                "node ionode {\n    channels = 2;\n    play = 1;\n"
                "    out0 = " + cases[i] + ";\n"
                "    out1 = 0;\n};\n\nio ionode;\n";

            if (!writeFile(wrote, body))
            { bad = true; break; }

            /* What the box would draw. */
            string text;

            {
                thSynthTree *tree = synth.parseTree(wrote);

                for (size_t b = 0; tree && b < tree->exprBoxes().size(); b++)
                    if (tree->exprBoxes()[b].node == "ionode" &&
                        tree->exprBoxes()[b].arg == "out0")
                        text = tree->exprBoxes()[b].text;

                delete tree;
            }

            if (text.empty())
            {
                fail("an expression gets a box", cases[i]);
                bad = true;
                break;
            }

            const string echoed =
                "name \"exprcheck\";\n\n" + common +
                "node ionode {\n    channels = 2;\n    play = 1;\n"
                "    out0 = " + text + ";\n"
                "    out1 = 0;\n};\n\nio ionode;\n";

            if (!writeFile(shown, echoed))
            { bad = true; break; }

            vector<float> a, b;

            if (!render(pluginPath, wrote, a))
            {
                fail("the written expression renders", cases[i]);
                bad = true;
            }
            else if (!render(pluginPath, shown, b))
            {
                /* `1e-07' is the shape that fails here: the lexer's number
                   has no exponent, so the box was drawing text the language
                   cannot take back. */
                fail("the box's text parses", string(cases[i]) + " -> " + text);
                bad = true;
            }
            else if (a != b)
            {
                fail("the box's text is the graph behind it",
                     string(cases[i]) + " -> " + text);
                bad = true;
            }
            else
                checked++;
        }

        remove(wrote.c_str());
        remove(shown.c_str());

        if (!bad)
        {
            char said[128];

            snprintf(said, sizeof(said),
                     "%d expressions print as text that re-parses to the same "
                     "graph", checked);
            ok(said);
        }
    }

    /* ---- what is refused ----------------------------------------------- */

    {
        static const struct { const char *what; const char *controls;
                              const char *nodes; } cases[] = {
            { "a unit inside arithmetic", "",
              "node osc osc::simple {\n    mul = 5 ms + 3;\n};\n" },

            { "a unit on a signal", "",
              "node osc osc::simple {\n    mul = ionode->note ms;\n};\n" },

            { "a control driven by an expression", "@a = ionode->note;\n",
              "" },

            { "a control's range driven by an expression",
              "@a = 1;\n@a.max = ionode->note * 2;\n", "" },

            { "a modulo over signals", "",
              "node osc osc::simple {\n    mul = ionode->note % 12;\n};\n" },

            { "a function that does not exist", "",
              "node osc osc::simple {\n    mul = wobble(ionode->note);\n};\n" },

            { "a function given the wrong number of arguments", "",
              "node osc osc::simple {\n    mul = exp2(ionode->note, 2);\n};\n" },

            /* An integer division by zero, which is a SIGFPE and not a
               number. `amp = 7 % 0;' in any .dsp took the process down with
               it, the editor included, for as long as the rule has
               existed. */
            { "a modulo by zero", "",
              "node osc osc::simple {\n    mul = 7 % 0;\n};\n" },

            /* `%' spells two things and a `-' can now begin a factor, so
               `50% - 3' is either the percentage and a subtraction -- which
               carries a unit into arithmetic and is refused, as it always
               was -- or 50 modulo -3, which is 2 and parses. The refusal is
               what says the grammar still reads it the first way. See
               unitFactor in thDspParser.cpp. */
            { "a percentage inside arithmetic", "",
              "node osc osc::simple {\n    mul = 50% - 3;\n};\n" },
        };

        int checked = 0;

        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            if (refused(synth, wrap(cases[i].controls, cases[i].nodes)))
                checked++;
            else
                fail(string(cases[i].what) + " is refused", "it parsed");
        }

        if (checked == (int)(sizeof(cases) / sizeof(cases[0])))
        {
            char said[96];

            snprintf(said, sizeof(said), "%d refusals, each failing the file "
                     "rather than half-building it", checked);
            ok(said);
        }
    }

    /* A chain over a signal long enough to nest past the limit, and one
       long enough that freeing it by recursion would take the stack: both
       refused with a message, neither a crash. */
    for (int terms : { 300, 300000 })
    {
        string sum = "osc->out";

        for (int i = 0; i < terms; i++)
            sum += " + 1";

        if (refused(synth, wrap("", "node osc osc::simple {\n};\n"
                                    "node m math::add {\n    in0 = " + sum +
                                    ";\n};\n")))
            ok("a chain of " + std::to_string(terms) +
               " operators over a signal is refused as too deep");
        else
            fail("a chain too deep to free by recursion is refused",
                 std::to_string(terms) + " terms loaded");
    }

    /* ---- the six function nodes ---------------------------------------- */

    /* As plugins, not as sugar: each is a node a .dsp may write by hand, so
     * each is checked the way a hand-written one would be. Constant inputs,
     * because what is being checked is the arithmetic and not the wiring --
     * and because a constant arg is a buffer of constants, which is the same
     * code path a modulated one takes.
     */
    {
        static const struct { const char *node; const char *body;
                              float want; } cases[] = {
            { "pow",   "base = 3;\n    exp = 2;\n",              9 },
            { "exp2",  "in = 3;\n",                              8 },
            { "abs",   "in = 0 - 2.5;\n",                      2.5f },
            { "min",   "in0 = 4;\n    in1 = 7;\n",               4 },
            { "max",   "in0 = 4;\n    in1 = 7;\n",               7 },
            { "clamp", "in = 9;\n    lo = 1;\n    hi = 5;\n",    5 },
            { "clamp", "in = 0;\n    lo = 1;\n    hi = 5;\n",    1 },
            { "clamp", "in = 3;\n    lo = 1;\n    hi = 5;\n",    3 },
        };

        int checked = 0;

        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            const string text = wrap("",
                string("node n math::") + cases[i].node + " {\n    " +
                cases[i].body + "};\n");

            if (!writeFile(scratch, text))
                continue;

            thSynth player(pluginPath, TH_DEFAULT_WINDOW_LENGTH,
                           TH_DEFAULT_SAMPLES);
            thSynthTree *tree = player.loadTree(scratch, 0, 100);
            thNode *n = tree ? tree->findNode("n") : NULL;

            if (n == NULL)
            {
                fail(string("math::") + cases[i].node + " loads", "");
                continue;
            }

            /* An unreferenced node is not in the active list, so its callback
               is fired directly rather than through process(). */
            n->plugin()->fire(n, tree, TH_DEFAULT_WINDOW_LENGTH,
                              TH_DEFAULT_SAMPLES);

            thArg *out = tree->getArg(n, "out");
            const float got = out ? (*out)[0] : 0;

            if (out == NULL || fabsf(got - cases[i].want) > 1e-6f)
            {
                char said[128];

                snprintf(said, sizeof(said), "math::%s gave %g, not %g",
                         cases[i].node, (double)got, (double)cases[i].want);
                fail("a function node computes what it says", said);
            }
            else
                checked++;
        }

        if (checked == (int)(sizeof(cases) / sizeof(cases[0])))
        {
            char said[96];

            snprintf(said, sizeof(said),
                     "%d function-node results, each as its description says",
                     checked);
            ok(said);
        }
    }

    /* ---- the editor draws one box, and refuses to edit into it --------- */

    /* An expression is three math:: nodes by the time the graph is built.
     * Drawing those would be showing the desugar's working, so NodeGraph
     * collapses them back into one read-only box: the text, an input per
     * signal leaf, one output into the arg.
     */
    {
        const string text = wrap(
            "@cents = 100;\n@cents.widget = 1;\n"
            "@cents.min = -1200;\n@cents.max = 1200;\n",
            "node freq misc::midi2freq {\n"
            "    note = ionode->note;\n"
            "};\n"
            "\n"
            "node osc osc::simple {\n"
            "    freq = freq->out * exp2(@cents / 1200);\n"
            "};\n");

        if (!writeFile(scratch, text))
            ;
        else
        {
            thSynthTree *tree = synth.parseTree(scratch);

            NodeGraph g;

            if (tree == NULL || !g.build(tree))
                fail("an expression file builds a graph", "");
            else
            {
                g.layout();

                int box = -1, mathBoxes = 0;

                for (size_t i = 0; i < g.boxes().size(); i++)
                {
                    if (g.boxes()[i].isExpr)
                        box = (int)i;

                    /* The nodes the desugar made must not be drawn at all. */
                    if (g.boxes()[i].name.find('#') != string::npos)
                        mathBoxes++;
                }

                if (box < 0)
                    fail("an expression gets a box", "");
                else if (mathBoxes != 0)
                    fail("the nodes behind an expression are not drawn",
                         "they are");
                else
                {
                    const NodeGraph::Box &b = g.boxes()[box];

                    int ins = 0, outs = 0, wiredIn = 0, wiredOut = 0;

                    for (size_t q = 0; q < b.ports.size(); q++)
                        (b.ports[q].isInput ? ins : outs)++;

                    for (size_t e = 0; e < g.edges().size(); e++)
                    {
                        if (g.edges()[e].toBox == box)
                            wiredIn++;

                        if (g.edges()[e].fromBox == box)
                            wiredOut++;
                    }

                    /* `freq->out' and `@cents': one port each, both wired,
                       and one wire out into osc.freq. */
                    if (ins != 2 || outs != 1)
                        fail("an expression box has a port per leaf and one "
                             "output", "");
                    else if (wiredIn != 2 || wiredOut != 1)
                        fail("every port of an expression box is attached",
                             "");
                    else if (b.exprText != "freq->out * exp2(@cents / 1200)")
                        fail("the box shows the expression", b.exprText);
                    else if (b.exprNode != "osc" || b.exprArg != "freq")
                        fail("the box names the arg it feeds", b.name);
                    else
                        ok("an expression is one read-only box: its text, a "
                           "port per leaf, one wire out");

                    /* And no wire may be dragged into it, or out of it. */
                    int host = -1;

                    for (size_t i = 0; i < g.boxes().size(); i++)
                        if (g.boxes()[i].name == "freq")
                            host = (int)i;

                    string why;
                    int refusals = 0;

                    if (host >= 0 && !g.canConnect(host, 0, box, 0, why))
                        refusals++;

                    if (host >= 0 && !g.canConnect(box, ins, host, 0, why))
                        refusals++;

                    /* And not onto the arg the expression drives, either. */
                    int oscBox = -1, freqPort = -1;

                    for (size_t i = 0; i < g.boxes().size(); i++)
                        if (g.boxes()[i].name == "osc")
                            oscBox = (int)i;

                    if (oscBox >= 0)
                        for (size_t q = 0; q < g.boxes()[oscBox].ports.size();
                             q++)
                            if (g.boxes()[oscBox].ports[q].name == "freq")
                                freqPort = (int)q;

                    if (oscBox >= 0 && freqPort >= 0 && host >= 0 &&
                        !g.canConnect(host, 0, oscBox, freqPort, why))
                        refusals++;

                    if (refusals != 3)
                        fail("an expression refuses every wire into or out "
                             "of it", "");
                    else
                        ok("canConnect refuses a wire into an expression, out "
                           "of one, and onto the arg one drives");
                }
            }

            delete tree;
        }
    }

    /* ---- the writer leaves the text alone ------------------------------ */

    /* dspwrite's property over the corpus is that a write of the value
     * already there changes no byte. An expression has no value to write, so
     * what has to hold instead is that every edit aimed at one is refused
     * with the file untouched -- and that the one edit that is allowed,
     * removing it, is the same `= 0' rewrite disconnect has always done.
     */
    {
        const string file = scratchPath("exprcheck-edit.dsp");

        const string before = wrap("",
            "node freq misc::midi2freq {\n"
            "    note = ionode->note;\n"
            "};\n"
            "\n"
            "node osc osc::simple {\n"
            "    freq = freq->out * 2;\n"
            "};\n");

        if (!writeFile(file, before))
            ;
        else
        {
            string why;
            int refusals = 0;

            if (NodeEdit::setValue(file, "osc", "freq", 440, why) !=
                    NodeEdit::OK)
                refusals++;

            if (NodeEdit::connect(file, "osc", "freq", "freq", "out", why) !=
                    NodeEdit::OK)
                refusals++;

            string after;

            /* In its own scope, and this is not tidiness. NodeEdit writes a
               temporary and renames it over the target; Windows refuses a
               rename onto a file something still has open, so a reader left
               alive across the disconnect below fails the write with
               "could not write" on one platform and nowhere else. */
            {
                std::ifstream in(file.c_str(), std::ios::binary);

                after.assign((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
            }

            if (refusals != 2)
                fail("setValue and connect refuse an expression", "");
            else if (after != before)
                fail("a refused edit leaves the file alone", "");
            else if (NodeEdit::disconnect(file, "osc", "freq", 0, why) !=
                         NodeEdit::OK)
                fail("disconnect removes an expression", why);
            else
            {
                string gone;

                {
                    std::ifstream cut(file.c_str(), std::ios::binary);

                    gone.assign((std::istreambuf_iterator<char>(cut)),
                                std::istreambuf_iterator<char>());
                }

                if (gone.find("freq = 0;") == string::npos)
                    fail("disconnect rewrites the arg to 0", gone);
                else if (gone.find("freq->out * 2") != string::npos)
                    fail("the expression is gone", gone);
                else
                    ok("setValue and connect refuse an expression and change "
                       "no byte; disconnect rewrites the whole arg to 0");
            }
        }

        remove(file.c_str());
    }

    /* ---- and a node can still be added beside one ---------------------- */

    /* dspnew's property: add a node and remove it again, byte for byte. A
     * file with an expression in it must not be a file the writer has stopped
     * being able to touch -- only the expression itself is off limits.
     */
    {
        const string file = scratchPath("exprcheck-add.dsp");

        const string before = wrap("",
            "node freq misc::midi2freq {\n"
            "    note = ionode->note;\n"
            "};\n"
            "\n"
            "node osc osc::simple {\n"
            "    freq = freq->out * 2;\n"
            "};\n");

        if (!writeFile(file, before))
            ;
        else
        {
            string why;
            int removed = 0;

            if (NodeEdit::addNode(file, "extra", "math::abs", why) !=
                    NodeEdit::OK)
                fail("a node is added beside an expression", why);
            else if (NodeEdit::removeNode(file, "extra", removed, why) !=
                         NodeEdit::OK)
                fail("and removed again", why);
            else
            {
                string after;

                {
                    std::ifstream in(file.c_str(), std::ios::binary);

                    after.assign((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
                }

                if (after != before)
                    fail("add then remove restores the file", "it did not");
                else
                    ok("a node added beside an expression and removed again "
                       "leaves the file byte for byte");
            }
        }

        remove(file.c_str());
    }

    /* ---- removing what an expression reads keeps the arithmetic -------- */

    /* A control and a node are both things an expression can be *part of*,
     * and both used to take the whole arg with them: the writer found the
     * reference anywhere in a right-hand side and replaced the entire
     * right-hand side with 0. Deleting `@detune' turned ladder.dsp's
     * `freq = freq->out + @detune' into `freq = 0', so the oscillator lost
     * its pitch rather than its detune, and the edit reported success.
     *
     * The reference has to go -- it will not resolve -- and nothing else
     * does. A control's own value stands in its place; a node's output has
     * no value to stand in and becomes the 0 a plain binding becomes. A
     * plain binding is untouched either way, which is what keeps disconnect
     * and the `= 0' rewrite above saying the same thing they always did.
     */
    {
        const string file = scratchPath("exprcheck-remove.dsp");

        const string before = wrap(
            "@detune = 1.3;\n@slow = 4 ms;\n",
            "node freq misc::midi2freq {\n"
            "    note = ionode->note;\n"
            "};\n"
            "\n"
            "node osc osc::simple {\n"
            "    freq = freq->out + @detune;\n"
            "    mul = @detune;\n"
            "    pw = freq->out * 0.5;\n"
            "    amp = @slow * 2;\n"
            "};\n"
            "\n"
            "node plain math::abs {\n"
            "    in = freq->out;\n"
            "};\n");

        if (!writeFile(file, before))
            ;
        else
        {
            string why, after;
            int removed = 0;

            if (NodeEdit::removeControl(file, "detune", removed, why) !=
                    NodeEdit::OK)
                fail("a control an expression reads is removed", why);
            else
            {
                {
                    std::ifstream in(file.c_str(), std::ios::binary);

                    after.assign((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
                }

                if (after.find("freq = freq->out + 1.3;") == string::npos)
                    fail("the control's value stands in its place", after);
                else if (after.find("mul = 0;") == string::npos)
                    fail("a plain binding still becomes 0", after);
                else if (after.find("@detune") != string::npos)
                    fail("no reference to the control is left", after);
                else if (NodeEdit::removeControl(file, "slow", removed,
                                                 why) != NodeEdit::OK)
                    fail("a control with a unit is removed", why);
                else
                {
                    std::ifstream in(file.c_str(), std::ios::binary);

                    after.assign((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());

                    /* `4 ms' cannot appear inside an expression, so there is
                       nothing to stand in and the arg falls back to 0. */
                    if (after.find("amp = 0;") == string::npos)
                        fail("a unit-carrying control flattens the arg",
                             after);
                    else
                        ok("removing a control keeps the arithmetic around "
                           "it, and falls back to 0 where its unit cannot");
                }
            }

            if (NodeEdit::removeNode(file, "freq", removed, why) !=
                    NodeEdit::OK)
                fail("a node an expression reads is removed", why);
            else
            {
                std::ifstream in(file.c_str(), std::ios::binary);

                after.assign((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());

                if (after.find("freq = 0 + 1.3;") == string::npos ||
                    after.find("pw = 0 * 0.5;") == string::npos)
                    fail("a removed node leaves the rest of the arithmetic",
                         after);
                else if (after.find("in = 0;") == string::npos)
                    fail("and a plain binding still becomes 0", after);
                else
                    ok("removing a node replaces the reference and not the "
                       "whole arg");
            }
        }

        remove(file.c_str());
    }

    /* A right-hand side over several lines. A reference on any of them goes
       as it would on one: left behind, it names a node or a control that is
       not there, and the file stops parsing. */
    {
        struct Case {
            const char *what;
            bool control;
            const char *name;
        };

        const Case cases[] = {
            { "a node read on a statement's first line", false, "a" },
            { "a node read on a line after it", false, "b" },
            { "a control read on a line after it", true, "c" },
            { "a node read by a line's second statement", false, "d" },
            { "a control read by a line's second statement", true, "e" },
            { "a node read after a statement's last line", false, "f" },
        };

        string text =
            "name \"Lines\";\n"
            "@c = 0.5;\n"
            "@c.widget = 1;\n"
            "@c.min = 0;\n"
            "@c.max = 1;\n"
            "@e = 0.5;\n"
            "@e.widget = 1;\n"
            "@e.min = 0;\n"
            "@e.max = 1;\n"
            "node ionode { channels = 1; out0 = mix->out; "
            "play = env->play; };\n"
            "node a osc::simple { freq = ionode->note; };\n"
            "node b osc::simple { freq = ionode->note; };\n"
            "node env env::adsr { trigger = ionode->trigger; };\n"
            "node d osc::simple { freq = ionode->note; };\n"
            "node f osc::simple { freq = ionode->note; };\n"
            "node one mixer::mul { in0 = env->out; in1 = d->out * @e; };\n"
            "node mix mixer::mul {\n"
            "    in0 = a->out * 0.5 +\n"
            "          b->out * @c; in1 = one->out * f->out;\n"
            "};\n"
            "io ionode;\n";

        okOrFail(!refused(synth, text), "a statement over two lines parses",
                 text);

        for (const Case &c : cases)
        {
            string why;
            int removed = 0;
            const NodeEdit::Result r =
                c.control
                    ? NodeEdit::Text::removeControl(text, c.name, removed, why)
                    : NodeEdit::Text::removeNode(text, c.name, removed, why);

            okOrFail(r == NodeEdit::OK && removed == 1 &&
                     !refused(synth, text),
                     string("removing ") + c.what + " leaves a file that "
                     "parses", text);
        }
    }

    /* The other edits over an arg written across lines: found where it
       is, not taken for absent, which wrote a second assignment beside it
       or did nothing. */
    {
        enum Op { DISCONNECT, CONNECT, SET, FIND };
        struct Case {
            const char *what;
            Op op;
            const char *arg;
            NodeEdit::Result want;
            const char *has;    /* in the text after, or NULL for unchanged */
            bool unended = false;   /* in0's `;' left off, as while typing */
        };

        const Case cases[] = {
            { "disconnecting an expression over two lines", DISCONNECT, "in0",
              NodeEdit::OK, "    # the sum\n    in0 = 0;\n" },
            { "connecting into it is refused", CONNECT, "in0", NodeEdit::REFUSED,
              NULL },
            { "typing a number over it is refused", SET, "in0",
              NodeEdit::NOT_A_VALUE, NULL },
            { "it is found", FIND, "in0", NodeEdit::OK, NULL },
            { "connecting over a wire written across two lines", CONNECT, "in1",
              NodeEdit::OK, "    in1 = c->out;\n};" },
            { "a statement missing its `;' does not take the next one with it",
              DISCONNECT, "in0", NodeEdit::OK, NULL, true },
        };
        const string before =
            "name \"Across\";\n"
            "node ionode { channels = 1; out0 = mix->out; };\n"
            "node a osc::simple { freq = 220; };\n"
            "node b osc::simple { freq = 330; };\n"
            "node c osc::simple { freq = 440; };\n"
            "node mix mixer::mul {\n"
            "    in0 = a->out * 0.5 +   # the sum\n"
            "          b->out;\n"
            "    in1 =\n"
            "          a->out;\n"
            "};\n"
            "io ionode;\n";

        okOrFail(!refused(synth, before), "args written across lines parse", before);

        for (const Case &c : cases)
        {
            string text = before, why;
            NodeEdit::Result r;

            if (c.unended)
                text.replace(text.find("b->out;"), 7, "b->out");

            const string given = text;

            switch (c.op)
            {
            case DISCONNECT:
                r = NodeEdit::Text::disconnect(text, "mix", c.arg, 0, why);
                break;
            case CONNECT:
                r = NodeEdit::Text::connect(text, "mix", c.arg, "c", "out", why);
                break;
            case SET:
                r = NodeEdit::Text::setValue(text, "mix", c.arg, 0.3, why);
                break;
            default:
                r = NodeEdit::Text::find(text, "mix", c.arg);
                break;
            }

            const string assign = string(c.arg) + " =";
            const string::size_type at = text.find(assign);

            okOrFail(r == c.want &&
                     (c.has ? text.find(c.has) != string::npos && !refused(synth, text) &&
                                  text.find(assign, at + 1) == string::npos
                            : text == given),
                     c.what, text);
        }
    }

    /* A number written across lines takes a new value as one line would,
       and an unchanged one leaves the text alone. */
    {
        struct Case {
            const char *what;
            const char *rhs;        /* in1's, after the `=' */
            double value;
            bool saved;             /* through the overload that keeps the saved spelling */
            const char *has;        /* in the text after, or NULL for unchanged */
        };
        const double ms = 44.1;     /* samples, at the rate a .dsp folds at */

        const Case cases[] = {
            { "a `;' on a line of its own", " 4\n          ;", 3, false, "    in1 = 3;\n" },
            { "a unit on the next line", " 4\n          ms;", 2 * ms, false, "    in1 = 2 ms;\n" },
            { "a CRLF file", " 4\r\n          ms;\r", 2 * ms, false, "    in1 = 2 ms;\r\n};" },
            { "the same value through the saved spelling", "\n          440;", 440, true, NULL },
        };

        for (const Case &c : cases)
        {
            const string before = string("name \"Across\";\n"
                                         "node ionode { channels = 1; out0 = mix->out; };\n"
                                         "node mix mixer::mul {\n"
                                         "    in0 = 1;\n"
                                         "    in1 =") + c.rhs + "\n};\nio ionode;\n";
            string text = before, why;
            const NodeEdit::Result r =
                c.saved ? NodeEdit::Text::setValue(text, "mix", "in1", c.value, before, why)
                        : NodeEdit::Text::setValue(text, "mix", "in1", c.value, why);

            okOrFail(r == NodeEdit::OK &&
                     (c.has ? text.find(c.has) != string::npos : text == before),
                     string("setting a number over ") + c.what, text);
        }
    }

    /* Line breaks inside a right-hand side change nothing a removal does:
       where the whole arg would fall back to 0 on one line, it does over
       several. */
    {
        struct Case {
            const char *what;
            bool control;
            const char *name;
            const char *joined;
            const char *split;
        };

        const Case cases[] = {
            { "a plain binding to a control", true, "c",
              "    in1 = @c;\n", "    in1 =\n          @c;\n" },
            { "a control with a unit in arithmetic", true, "slow",
              "    in1 = 100 + @slow;\n",
              "    in1 = 100 +\n          @slow;\n" },
            { "a plain binding to a node", false, "d",
              "    in1 = d->out;\n", "    in1 =\n          d->out;\n" },
        };

        for (const Case &c : cases)
        {
            string forms[2];

            for (int k = 0; k < 2; k++)
            {
                string why;
                int removed = 0;

                /* d after what reads it, so joining lines above its block
                   moves the block. */
                forms[k] = wrap("@c = 0.5;\n@slow = 4 ms;\n",
                                "node m mixer::mul {\n" +
                                string(k ? c.split : c.joined) +
                                "};\n"
                                "node d osc::simple "
                                "{ freq = ionode->note; };\n");

                if ((c.control ? NodeEdit::Text::removeControl(forms[k],
                                     c.name, removed, why)
                               : NodeEdit::Text::removeNode(forms[k], c.name,
                                     removed, why)) != NodeEdit::OK ||
                    removed != 1)
                    forms[k] = "removal failed: " + why;
            }

            okOrFail(forms[0] == forms[1] &&
                     forms[0].find("in1 = 0;") != string::npos,
                     string("removing ") + c.what + " over two lines gives "
                     "what it does on one", forms[0] + "---\n" + forms[1]);
        }
    }

    /* What a join must not take with it: a comment on any line of the
       statement, and, where the `;' is missing, the statements after it. */
    {
        struct Case {
            const char *what;
            const char *body;
            const char *kept[2];
        };

        const Case cases[] = {
            { "a comment on each line of the statement",
              "    in1 = 100 +   # gate in\n"
              "          # was + 3\n"
              "          @slow;  # slow tail\n",
              { "# gate in", "# was + 3" } },
            { "the statement after one missing its `;'",
              "    in1 = 100 +\n"
              "          @slow\n"
              "    in0 = 2;\n",
              { "in0 = 2;", "};" } },
        };

        for (const Case &c : cases)
        {
            string text = wrap("@slow = 4 ms;\n",
                               string("node m mixer::mul {\n") + c.body +
                               "};\n");
            string why;
            int removed = 0;

            okOrFail(NodeEdit::Text::removeControl(text, "slow", removed,
                                                   why) == NodeEdit::OK &&
                     text.find(c.kept[0]) != string::npos &&
                     text.find(c.kept[1]) != string::npos &&
                     text.find("@slow") == string::npos,
                     string("removing a control keeps ") + c.what, text);
        }
    }

    remove(scratch.c_str());

    printf("\n%d failure(s)\n", failed);

    return failed;
}
