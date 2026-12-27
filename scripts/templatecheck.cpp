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
 * templatecheck -- templates in a .dsp: what a patch using one plays and
 * shows, against the same patch written out by hand, and what is refused.
 *
 * Each twin is written by hand, not printed by the expander, so it says
 * what a template means rather than what the code does: its inner nodes
 * are `USE_X' where the expansion's are `USE.X', and a binding or a port
 * that is more than one factor stands in parentheses. The pair must play
 * the same to the bit and show the same controls and graph.
 *
 *   templatecheck --corpus -p PLUGINS file.dsp ...
 *
 * checks what no table lists, over every patch: each with every node
 * renamed plays the same, since a template renames its nodes; and random
 * connected sets of each one's nodes pulled out into a template -- what
 * they read from outside made bindings, what is read of them ports --
 * play the same with the same controls. An effect, which needs input to
 * play, is not swept; nor a node of an array, nor a piece whose control
 * carries a unit after it, which a template refuses.
 *
 *   templatecheck --fuzz N
 *
 * mutates every fixture's tokens N times -- up to three of them deleted,
 * doubled, swapped with the next or replaced by another, or a statement's
 * tail cut -- and reads each: the expander,
 * the grammar, the catalog and two edits must each either take it or say
 * why, and never fall over.
 */

#include "config.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "ArgPanel.h"
#include "DspCatalog.h"
#include "NodeEdit.h"
#include "NodeGraph.h"
#include "NodeLayout.h"
#include "dsptext.h"
#include "think.h"
#include "thDspParser.h"
#include "thLexer.h"
#include "thSynth.h"
#include "thTemplates.h"
#include "thUnits.h"
#include "thUtil.h"

using std::string;
using std::vector;

static int failed = 0;

static void
report (bool ok, const string &what, const string &got)
{
    printf("%s  %s%s%s\n", ok ? "ok  " : "FAIL", what.c_str(),
           got.empty() ? "" : ": ", got.c_str());
    failed += !ok;
}

/* A phrase played through `text': a note, a second over it, the first let
   go. FNV-1a over every sample; false if it does not load. */
static bool
render (const string &plugins, const string &text, uint64_t &hash)
{
    thSynth synth(plugins, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    if (synth.loadTreeText("templatecheck.dsp", text, 0, 100) == NULL)
        return false;

    const size_t samples = thOutputSamples(synth.audioChannelCount(),
                                           synth.getWindowlen());

    hash = 0xcbf29ce484222325ULL;

    for (int w = 0; w < 12; w++)
    {
        if (w == 0)
            synth.addNote(0, 60, 100);
        else if (w == 2)
            synth.addNote(0, 67, 90);
        else if (w == 4)
            synth.delNote(0, 60);

        synth.process();

        const unsigned char *p = (const unsigned char *)synth.getOutput();

        for (size_t i = 0; i < samples * sizeof(float); i++)
            hash = (hash ^ p[i]) * 0x100000001b3ULL;
    }

    return true;
}

/* One synth to parse with: parsing keeps nothing in it, and a synth loads
   its plugins when it is made. */
static std::map<string, thSynth *> parsers;

static thSynth &
parser (const string &plugins)
{
    thSynth *&s = parsers[plugins];

    if (s == NULL)
        s = new thSynth(plugins, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    return *s;
}

/* Every control and every info string, each field of each, one line apiece
   in name order. */
static string
controls (const string &plugins, const string &text)
{
    thSynthTree *tree = parser(plugins).parseTreeText("templatecheck.dsp", text);

    if (tree == NULL)
        return "(does not parse)";

    std::ostringstream out;

    for (const auto &c : tree->chanArgs())
    {
        thArg *a = c.second;

        out << c.first << " =";
        for (unsigned i = 0; i < a->len(); i++)
            out << " " << a->values()[i];
        out << " [" << a->min() << ", " << a->max() << "] label '" << a->label()
            << "' units '" << a->units() << "' group '" << a->group() << "' widget "
            << (int)a->widgetType() << " step " << a->step() << " typed "
            << a->typedByFile() << " text '" << a->text() << "'";
        for (const string &v : a->valueNames())
            out << " '" << v << "'";
        out << "\n";
    }

    delete tree;

    return out.str();
}

typedef std::map<string, std::map<string, string> > GraphArgs;

/* The graph itself: each node and each of its args, a wire as where it
   reads, so a binding or a port built into more nodes than its twin's,
   or a wire turned into an expression, shows. Names lose `strip' and
   have their dots and brackets written `_', as dspexpand prints them.
   False if the text does not parse. */
static bool
graphArgs (const string &plugins, const string &text, GraphArgs &out,
           const string &strip = "")
{
    thSynthTree *tree = parser(plugins).parseTreeText("templatecheck.dsp", text);

    out.clear();
    if (tree == NULL)
        return false;

    const auto name = [&](string n) {
        if (!strip.empty() && n.compare(0, strip.size(), strip) == 0)
            n = n.substr(strip.size());
        std::replace(n.begin(), n.end(), '.', '_');
        std::replace(n.begin(), n.end(), '[', '_');
        n.erase(std::remove(n.begin(), n.end(), ']'), n.end());
        return n;
    };

    for (const auto &n : tree->nodes())
    {
        auto &node = out[name(n.first)];

        for (const auto &a : n.second->args())
        {
            thArg *arg = a.second;
            string &v = node[a.first];

            if (arg->type() == thArg::ARG_POINTER)
                v = name(arg->nodePtrName()) + "->" + arg->argPtrName();
            else if (arg->type() == thArg::ARG_CHANNEL)
                v = "@" + arg->argPtrName();
            else if (arg->type() == thArg::ARG_TEXT)
                v = "'" + arg->text() + "'";
            else
                for (unsigned i = 0; i < arg->len(); i++)
                    v += (i ? "," : "") + std::to_string(arg->values()[i]);
        }
    }

    delete tree;

    return true;
}

/* graphArgs as text, a node a line. */
static string
graph (const string &plugins, const string &text, const string &strip = "")
{
    GraphArgs g;

    if (!graphArgs(plugins, text, g, strip))
        return "(does not parse)";

    string out;

    for (const auto &n : g)
    {
        out += n.first + ":";
        for (const auto &a : n.second)
            out += " " + a.first + "=" + a.second;
        out += "\n";
    }

    return out;
}

/* The template, the use and the patch, and its twin by hand. */
struct Twin
{
    const char *what, *templated, *byHand;
};

static const char *const VOICE = R"(
template voice {
    @note;
    @trigger;
    @attack = 5 ms;
    @attack.widget = 1;
    @attack.min = 1 ms;
    @attack.max = 1000 ms;
    @attack.label = "Attack";

    node freq misc::midi2freq { note = @note; };
    node osc osc::simple { freq = freq->out; waveform = 1; };
    node env env::adsr { a = @attack; d = 200 ms; s = 0.5; r = 100 ms; p = 1;
                         trigger = @trigger; };
    node amp math::mul { in0 = osc->out; in1 = env->out; };

    port out = amp->out;
    port loud = amp->out * 2;
    port hz = freq->out;
    port play = env->play;
};
)";

static const Twin twins[] = {
    { "a string parameter left at its default and one bound, never a control",
      R"(
template smp {
    @trigger;
    @file = "a.wav";
    @file2 = "";
    @gain = 1;
    node s osc::sample { file = @file; file2 = @file2; trigger = @trigger;
                         freq = 440; root = 440; };
    node g math::mul { in0 = s->out; in1 = @gain; };
    port out = g->out;
};
node x smp { trigger = ionode->trigger; file2 = "b.wav"; gain = 0.5; };
node ionode { channels = 1; out0 = x->out; play = 1; };
io ionode;
)",
      R"(
node x_s osc::sample { file = "a.wav"; file2 = "b.wav"; trigger = ionode->trigger;
                       freq = 440; root = 440; };
node x_g math::mul { in0 = x_s->out; in1 = (0.5); };
node ionode { channels = 1; out0 = (x_g->out); play = 1; };
io ionode;
)" },

    { "a use's knobs named by its prefix, their group given by a string",
      R"(
template op {
    @name = "Op";
    @level = 0.5;
    @level.widget = 1;
    @level.min = 0;
    @level.max = 1;
    @level.label = "Level";
    @level.group = @name;
    node o osc::simple { freq = 220; amp = @level; waveform = 0; };
    port out = o->out;
};
node a op knobs "a" { name = "Op A"; };
node b op knobs "b" { name = "Op B"; };
@blevel = 0.7;
node m math::add { in0 = a->out; in1 = b->out; };
node ionode { channels = 1; out0 = m->out; play = 1; };
io ionode;
)",
      R"(
@alevel = 0.5;
@alevel.widget = 1;
@alevel.min = 0;
@alevel.max = 1;
@alevel.label = "Level";
@alevel.group = "Op A";
node a_o osc::simple { freq = 220; amp = (@alevel); waveform = 0; };
node b_o osc::simple { freq = 220; amp = (@blevel); waveform = 0; };
@blevel = 0.7;
@blevel.widget = 1;
@blevel.min = 0;
@blevel.max = 1;
@blevel.label = "Level";
@blevel.group = "Op B";
node m math::add { in0 = (a_o->out); in1 = (b_o->out); };
node ionode { channels = 1; out0 = m->out; play = 1; };
io ionode;
)" },

    { "a bare binding to another parameter's knob reads that knob",
      R"(
template ar {
    @attack = 5;
    @attack.label = "Attack";
    @release = 100;
    @release.label = "Release";
    node f math::add { in0 = @attack; in1 = @release; };
    port out = f->out;
};
node v ar { release = @attack; };
node ionode { channels = 1; out0 = v->out; play = 1; };
io ionode;
)",
      R"(
@attack = 5;
@attack.label = "Attack";
node v_f math::add { in0 = @attack; in1 = (@attack); };
node ionode { channels = 1; out0 = (v_f->out); play = 1; };
io ionode;
)" },

    { "a bare control the patch gives a field of only takes the rest from the parameter",
      R"(
template lw {
    @level = 0.5;
    @level.widget = 1;
    @level.label = "Level";
    node o osc::simple { freq = 220; amp = @level; waveform = 0; };
    port out = o->out;
};
@quiet.label = "Mine";
node a lw { level = @quiet; };
node ionode { channels = 1; out0 = a->out; play = 1; };
io ionode;
)",
      R"(
@quiet = 0.5;
@quiet.widget = 1;
@quiet.label = "Mine";
node a_o osc::simple { freq = 220; amp = (@quiet); waveform = 0; };
node ionode { channels = 1; out0 = (a_o->out); play = 1; };
io ionode;
)" },

    { "a bare control the patch does not declare takes the parameter's declaration",
      R"(
template lv {
    @level = 0.5;
    @level.widget = 1;
    @level.min = 0;
    @level.max = 1;
    @level.label = "Level";
    node o osc::simple { freq = 220; amp = @level; waveform = 0; };
    port out = o->out;
};
node a lv { level = @louder; };
node ionode { channels = 1; out0 = a->out; play = 1; };
io ionode;
)",
      R"(
@louder = 0.5;
@louder.widget = 1;
@louder.min = 0;
@louder.max = 1;
@louder.label = "Level";
node a_o osc::simple { freq = 220; amp = (@louder); waveform = 0; };
node ionode { channels = 1; out0 = (a_o->out); play = 1; };
io ionode;
)" },

    { "one use: wires bound, a knob left to the patch",
      R"(
node v voice { note = ionode->note; trigger = ionode->trigger; };
node ionode { channels = 1; out0 = v->out; play = v->play; };
io ionode;
)",
      R"(
@attack = 5 ms;
@attack.widget = 1;
@attack.min = 1 ms;
@attack.max = 1000 ms;
@attack.label = "Attack";
node v_freq misc::midi2freq { note = ionode->note; };
node v_osc osc::simple { freq = v_freq->out; waveform = 1; };
node v_env env::adsr { a = @attack; d = 200 ms; s = 0.5; r = 100 ms; p = 1;
                       trigger = ionode->trigger; };
node v_amp math::mul { in0 = v_osc->out; in1 = v_env->out; };
node ionode { channels = 1; out0 = v_amp->out; play = v_env->play; };
io ionode;
)" },

    { "two uses: one knob for both, an expression and a number with its "
      "unit bound",
      R"(
node a voice { note = ionode->note; trigger = ionode->trigger; };
node b voice { note = ionode->note + 7; trigger = ionode->trigger;
               attack = 20 ms; };
node mix math::add { in0 = a->out; in1 = b->out; };
node ionode { channels = 1; out0 = mix->out; play = a->play; };
io ionode;
)",
      R"(
@attack = 5 ms;
@attack.widget = 1;
@attack.min = 1 ms;
@attack.max = 1000 ms;
@attack.label = "Attack";
node a_freq misc::midi2freq { note = ionode->note; };
node a_osc osc::simple { freq = a_freq->out; waveform = 1; };
node a_env env::adsr { a = @attack; d = 200 ms; s = 0.5; r = 100 ms; p = 1;
                       trigger = ionode->trigger; };
node a_amp math::mul { in0 = a_osc->out; in1 = a_env->out; };
node b_freq misc::midi2freq { note = (ionode->note + 7); };
node b_osc osc::simple { freq = b_freq->out; waveform = 1; };
node b_env env::adsr { a = 20 ms; d = 200 ms; s = 0.5; r = 100 ms; p = 1;
                       trigger = ionode->trigger; };
node b_amp math::mul { in0 = b_osc->out; in1 = b_env->out; };
node mix math::add { in0 = a_amp->out; in1 = b_amp->out; };
node ionode { channels = 1; out0 = mix->out; play = a_env->play; };
io ionode;
)" },

    { "the patch's word on a knob, merged field by field; a port in an "
      "expression",
      R"(
@attack = 50 ms;
@attack.label = "Atk";
node v voice { note = ionode->note; trigger = ionode->trigger; };
node g math::mul { in0 = 0.5 * v->loud; in1 = 1; };
node ionode { channels = 1; out0 = g->out; play = v->play; };
io ionode;
)",
      R"(
@attack = 50 ms;
@attack.widget = 1;
@attack.min = 1 ms;
@attack.max = 1000 ms;
@attack.label = "Atk";
node v_freq misc::midi2freq { note = ionode->note; };
node v_osc osc::simple { freq = v_freq->out; waveform = 1; };
node v_env env::adsr { a = @attack; d = 200 ms; s = 0.5; r = 100 ms; p = 1;
                       trigger = ionode->trigger; };
node v_amp math::mul { in0 = v_osc->out; in1 = v_env->out; };
node g math::mul { in0 = 0.5 * (v_amp->out * 2); in1 = 1; };
node ionode { channels = 1; out0 = g->out; play = v_env->play; };
io ionode;
)" },

    { "a patch node named like a node inside a use",
      R"(
node v voice { note = ionode->note; trigger = ionode->trigger; };
node env math::mul { in0 = v->out; in1 = 0.5; };
node ionode { channels = 1; out0 = env->out; play = v->play; };
io ionode;
)",
      R"(
@attack = 5 ms;
@attack.widget = 1;
@attack.min = 1 ms;
@attack.max = 1000 ms;
@attack.label = "Attack";
node v_freq misc::midi2freq { note = ionode->note; };
node v_osc osc::simple { freq = v_freq->out; waveform = 1; };
node v_env env::adsr { a = @attack; d = 200 ms; s = 0.5; r = 100 ms; p = 1;
                       trigger = ionode->trigger; };
node v_amp math::mul { in0 = v_osc->out; in1 = v_env->out; };
node env math::mul { in0 = v_amp->out; in1 = 0.5; };
node ionode { channels = 1; out0 = env->out; play = v_env->play; };
io ionode;
)" },

    { "an array inside a template, a parameter in `( ) %', and a binding "
      "that is another use's port",
      R"(
template pair {
    @f;
    @k = 7;
    node w[2] osc::simple { freq = @f * ([] + 1); waveform = (@k) % 3; };
    node s math::add { in0 = w[0]->out; in1 = w[1]->out; };
    port o = s->out;
};
node v voice { note = ionode->note; trigger = ionode->trigger; };
node p pair { f = v->hz; k = 4; };
node g math::mul { in0 = p->o; in1 = v->out; };
node ionode { channels = 1; out0 = g->out; play = v->play; };
io ionode;
)",
      R"(
@attack = 5 ms;
@attack.widget = 1;
@attack.min = 1 ms;
@attack.max = 1000 ms;
@attack.label = "Attack";
node v_freq misc::midi2freq { note = ionode->note; };
node v_osc osc::simple { freq = v_freq->out; waveform = 1; };
node v_env env::adsr { a = @attack; d = 200 ms; s = 0.5; r = 100 ms; p = 1;
                       trigger = ionode->trigger; };
node v_amp math::mul { in0 = v_osc->out; in1 = v_env->out; };
node p_w[2] osc::simple { freq = v_freq->out * ([] + 1); waveform = (4) % 3; };
node p_s math::add { in0 = p_w[0]->out; in1 = p_w[1]->out; };
node g math::mul { in0 = p_s->out; in1 = v_amp->out; };
node ionode { channels = 1; out0 = g->out; play = v_env->play; };
io ionode;
)" },

    { "a template's array and the patch's of the same name, each its own size",
      R"(
template bank {
    @f = 220;
    node tone[3] osc::simple { freq = @f * ([] + 1); waveform = 1; };
    node s math::add { in0 = tone[0]->out; in1 = tone[2]->out; };
    port out = s->out;
};
node tone[2] osc::simple { freq = 100 * ([] + 1); waveform = 1; };
node v bank { f = 330; };
node m math::add { in0 = v->out; in1 = tone[1]->out; };
node ionode { channels = 1; out0 = m->out; play = 1; };
io ionode;
)",
      R"(
node v_tone[3] osc::simple { freq = (330) * ([] + 1); waveform = 1; };
node v_s math::add { in0 = v_tone[0]->out; in1 = v_tone[2]->out; };
node tone[2] osc::simple { freq = 100 * ([] + 1); waveform = 1; };
node m math::add { in0 = (v_s->out); in1 = tone[1]->out; };
node ionode { channels = 1; out0 = m->out; play = 1; };
io ionode;
)" },

    { "lists in an array's block and an io node's line: an expression, a "
      "call with commas, a string and a lone control each an element's",
      R"(
@a1 = 0.3;
@a2 = 0.6;
node osc[3] osc::simple { freq = [110, 220 * 2, min(330, 400)]; amp = [@a1, @a2, 0.5];
                          waveform = 1; };
node s[2] osc::sample { file = ["a.wav", "b.wav"]; trigger = 1; freq = 440; root = 440; };
node m math::add { in0 = osc[0]->out + osc[1]->out; in1 = s[0]->out + s[1]->out; };
node ionode { channels = 2; out[] = [m->out, osc[2]->out * -1]; play = 1; };
io ionode;
)",
      R"(
@a1 = 0.3;
@a2 = 0.6;
node osc_0 osc::simple { freq = (110); amp = @a1; waveform = 1; };
node osc_1 osc::simple { freq = (220 * 2); amp = @a2; waveform = 1; };
node osc_2 osc::simple { freq = (min(330, 400)); amp = (0.5); waveform = 1; };
node s_0 osc::sample { file = "a.wav"; trigger = 1; freq = 440; root = 440; };
node s_1 osc::sample { file = "b.wav"; trigger = 1; freq = 440; root = 440; };
node m math::add { in0 = osc_0->out + osc_1->out; in1 = s_0->out + s_1->out; };
node ionode { channels = 2; out0 = (m->out); out1 = (osc_2->out * -1); play = 1; };
io ionode;
)" },

    { "a sum over an array, with a list in it, inside another array's block, "
      "of a list alone, and in the io node on a line of its own and per channel",
      R"(
node osc[3] osc::simple { freq = 100 * ([] + 1); waveform = 1; };
node m math::mul { in0 = sum(osc[]->out * [0.5, 0.25, 0.125]); in1 = sum([1, 2, 3]) / 6; };
node g[2] math::mul { in0 = sum(osc[]->out - []) * ([] + 1); in1 = 1; };
node ionode { channels = 2; out[] = sum(g[]->out) * ([] + 1) + m->out;
              play = 1 + 0 * sum(osc[]->out); };
io ionode;
)",
      R"(
node osc_0 osc::simple { freq = 100 * (0 + 1); waveform = 1; };
node osc_1 osc::simple { freq = 100 * (1 + 1); waveform = 1; };
node osc_2 osc::simple { freq = 100 * (2 + 1); waveform = 1; };
node m math::mul { in0 = ((osc_0->out * (0.5)) + (osc_1->out * (0.25)) + (osc_2->out * (0.125)));
                   in1 = (((1)) + ((2)) + ((3))) / 6; };
node g_0 math::mul { in0 = ((osc_0->out - 0) + (osc_1->out - 1) + (osc_2->out - 2)) * (0 + 1);
                     in1 = 1; };
node g_1 math::mul { in0 = ((osc_0->out - 0) + (osc_1->out - 1) + (osc_2->out - 2)) * (1 + 1);
                     in1 = 1; };
node ionode { channels = 2; out0 = ((g_0->out) + (g_1->out)) * (0 + 1) + m->out;
              out1 = ((g_0->out) + (g_1->out)) * (1 + 1) + m->out;
              play = 1 + 0 * ((osc_0->out) + (osc_1->out) + (osc_2->out)); };
io ionode;
)" },

    { "a template using a template, twice, a knob both leave unbound shared",
      R"(
template inner {
    @f;
    @g = 0.5;
    @g.widget = 1;
    @g.min = 0;
    @g.max = 1;
    @g.label = "Gain";
    node o osc::simple { freq = @f; amp = @g; waveform = 1; };
    port out = o->out;
};
template outer {
    @f;
    node a inner { f = @f; };
    node b inner { f = @f * 2; };
    node m math::add { in0 = a->out; in1 = b->out; };
    port out = m->out;
};
node x outer { f = 220; };
node ionode { channels = 1; out0 = x->out; play = 1; };
io ionode;
)",
      R"(
@g = 0.5;
@g.widget = 1;
@g.min = 0;
@g.max = 1;
@g.label = "Gain";
node x_a_o osc::simple { freq = ((220)); amp = @g; waveform = 1; };
node x_b_o osc::simple { freq = ((220) * 2); amp = @g; waveform = 1; };
node x_m math::add { in0 = (x_a_o->out); in1 = (x_b_o->out); };
node ionode { channels = 1; out0 = (x_m->out); play = 1; };
io ionode;
)" },

    { "three levels, the middle use's knobs prefixed, an outer port reading an "
      "inner port",
      R"(
template l1 {
    @g = 0.5;
    @g.widget = 1;
    @g.label = "Gain";
    node o osc::simple { freq = 330; amp = @g; waveform = 1; };
    port out = o->out;
};
template l2 {
    node p l1 knobs "p" { };
    port out = p->out * 0.5;
};
template l3 {
    @h = 2;
    node q l2 { };
    node r math::mul { in0 = q->out; in1 = @h; };
    port out = r->out;
};
node z l3 { };
node ionode { channels = 1; out0 = z->out; play = 1; };
io ionode;
)",
      R"(
@pg = 0.5;
@pg.widget = 1;
@pg.label = "Gain";
@h = 2;
node z_q_p_o osc::simple { freq = 330; amp = @pg; waveform = 1; };
node z_r math::mul { in0 = ((z_q_p_o->out) * 0.5); in1 = @h; };
node ionode { channels = 1; out0 = (z_r->out); play = 1; };
io ionode;
)" },

    { "names after `->' and arg names before `[' are not nodes, whatever "
      "the template calls its nodes",
      R"(
template pair2 {
    @f;
    node in osc::simple { freq = @f; waveform = 1; };
    node out[2] math::add { in[] = in->out; };
    node m[2] math::mul { in0 = in->out[]; in1 = 1; };
    port o = out[0]->in0;
};
node p pair2 { f = 220; };
node ionode { channels = 1; out0 = p->o; play = 1; };
io ionode;
)",
      R"(
node p_in osc::simple { freq = (220); waveform = 1; };
node p_out[2] math::add { in[] = p_in->out; };
node p_m[2] math::mul { in0 = p_in->out[]; in1 = 1; };
node ionode { channels = 1; out0 = (p_out[0]->in0); play = 1; };
io ionode;
)" },

    { "a patch's read of a knob is no declaration of it",
      R"(
node v voice { note = ionode->note; trigger = ionode->trigger; };
@attack;
node ionode { channels = 1; out0 = v->out; play = v->play; };
io ionode;
)",
      R"(
@attack = 5 ms;
@attack.widget = 1;
@attack.min = 1 ms;
@attack.max = 1000 ms;
@attack.label = "Attack";
node v_freq misc::midi2freq { note = ionode->note; };
node v_osc osc::simple { freq = v_freq->out; waveform = 1; };
node v_env env::adsr { a = @attack; d = 200 ms; s = 0.5; r = 100 ms; p = 1;
                       trigger = ionode->trigger; };
node v_amp math::mul { in0 = v_osc->out; in1 = v_env->out; };
@attack;
node ionode { channels = 1; out0 = (v_amp->out); play = (v_env->play); };
io ionode;
)" },

    { "a use named like an io line's name",
      R"(
node out voice { note = ionode->note; trigger = ionode->trigger; };
node ionode { channels = 2; out[] = out->out; play = out->play; };
io ionode;
)",
      R"(
@attack = 5 ms;
@attack.widget = 1;
@attack.min = 1 ms;
@attack.max = 1000 ms;
@attack.label = "Attack";
node out_freq misc::midi2freq { note = ionode->note; };
node out_osc osc::simple { freq = out_freq->out; waveform = 1; };
node out_env env::adsr { a = @attack; d = 200 ms; s = 0.5; r = 100 ms; p = 1;
                         trigger = ionode->trigger; };
node out_amp math::mul { in0 = out_osc->out; in1 = out_env->out; };
node ionode { channels = 2; out[] = (out_amp->out); play = (out_env->play); };
io ionode;
)" },
};

static void
twinsAgree (const string &plugins)
{
    for (const Twin &t : twins)
    {
        const string templated = string("name \"t\";\n") + VOICE + t.templated;
        const string byHand = string("name \"t\";\n") + t.byHand;
        uint64_t a = 0, b = 0;
        const bool playsA = render(plugins, templated, a);
        const bool playsB = render(plugins, byHand, b);
        const string ca = controls(plugins, templated);
        const string cb = controls(plugins, byHand);
        const string ga = graph(plugins, templated), gb = graph(plugins, byHand);

        /* And as dspexpand prints it, a patch of its own. */
        vector<thLexToken> expanded;
        string why, printed;
        thLexToken bad;
        uint64_t c = 0;

        if (thLexString(templated, expanded) && thExpandTemplates(expanded, why, bad))
            printed = dspSpell(expanded, true);

        const bool playsC = render(plugins, printed, c);
        const string gc = graph(plugins, printed);

        report(playsA && playsB && a == b && ca == cb && ga == gb && playsC && c == a &&
               gc == ga, t.what,
               !playsA ? "the templated patch does not load"
               : !playsB ? "the twin does not load"
               : a != b ? "they play differently"
               : ca != cb ? "their controls differ:\n" + ca + "  against\n" + cb
               : ga != gb ? "their graphs differ:\n" + ga + "  against\n" + gb
               : !playsC ? "printed expanded, it does not load:\n" + printed
               : c != a ? "printed expanded, it plays differently"
               : gc != ga ? "printed expanded, its graph differs:\n" + gc + "  against\n" + ga
               : "");
    }
}

/* What is refused, and where it is said to be: the message and the line. */
struct Refusal
{
    const char *what, *text, *says;
    int line;
};

/* Each after VOICE; its line counted from its own first, 1. */
static const Refusal refusals[] = {
    { "a parameter with no default left unbound",
      "node v voice { note = ionode->note; };\n",
      "`v' leaves `trigger' unbound", 1 },
    { "a binding to no parameter, with the template's list",
      "node v voice { note = 1; trigger = 1; level = 1; };\n",
      "template `voice' has no parameter `level' (its parameters: note, trigger, "
      "attack)", 1 },
    { "a misspelled parameter, with the nearest",
      "node v voice { note = 1; triger = 1; };\n",
      "has no parameter `triger'; did you mean 'trigger'?", 1 },
    { "a misspelled port, with the nearest and the list",
      "node v voice { note = 1; trigger = 1; };\n"
      "node g math::mul { in0 = v->plya; };\n",
      "has no port `plya'; did you mean 'play'? (its ports: out, loud, hz, play)", 2 },
    { "a field of a port that is not one",
      "template t { node m math::mul { in0 = 1; }; port o = m->out;\n"
      "             port p.units = \"Hz\"; };\n",
      "gives fields to `p', which is not one of its ports", 2 },
    { "a port field there is not",
      "template t { node m math::mul { in0 = 1; }; port o = m->out;\n"
      "             port o.color = 1; };\n",
      "a port's fields are units, min, max and description", 2 },
    { "a port that does not exist",
      "node v voice { note = 1; trigger = 1; };\n"
      "node g math::mul { in0 = v->nope; };\n",
      "template `voice' has no port `nope'", 2 },
    { "a use named like a node",
      "node v voice { note = 1; trigger = 1; };\n"
      "node v math::mul { in0 = 1; };\n",
      "`v' is already", 2 },
    { "a use as an array",
      "node v[2] voice { note = 1; trigger = 1; };\n",
      "a use of a template is not an array", 1 },
    { "`[]' in a binding",
      "node v voice { note = ionode->in[]; trigger = 1; };\n",
      "`in[]' is outside an array node", 1 },
    { "a string bound",
      "node v voice { note = \"x\"; trigger = 1; };\n",
      "a string", 1 },
    { "a use before its template",
      "node v later { x = 1; };\n"
      "template later { @x; node m math::mul { in0 = @x; }; port o = m->out; };\n",
      "before it is defined", 1 },
    { "a template defined twice",
      "template voice { @x; node m math::mul { in0 = @x; }; port o = m->out; };\n",
      "already defined", 1 },
    { "no template by that name",
      "node v nothing { x = 1; };\n",
      "no template called `nothing'", 1 },
    { "an outside name in a template",
      "template t { node m math::mul { in0 = ionode->note; }; port o = m->out; };\n",
      "`ionode' is outside template `t'", 1 },
    { "a control not its own in a template",
      "template t { node m math::mul { in0 = @cutoff; }; port o = m->out; };\n",
      "`@cutoff' is not a parameter of template `t'", 1 },
    { "a node with no plugin in a template",
      "template t { node io2 { channels = 1; }; };\n",
      "a node with no plugin", 1 },
    { "something else in a template",
      "template t { name \"x\"; };\n",
      "a template holds parameters, nodes, ports and its description and tags", 1 },
    { "a string bound to a parameter that takes none",
      "template t { @x = 1; node m math::mul { in0 = @x; }; port o = m->out; };\n"
      "node u t { x = \"s\"; };\n",
      "`x' takes a number, not a string", 2 },
    { "a number bound to a string parameter",
      "template t { @f = \"\"; node s osc::sample { file = @f; }; port o = s->out; };\n"
      "node u t { f = 3; };\n",
      "`f' is a string: bind it to one", 2 },
    { "a string parameter read in arithmetic",
      "template t { @f = \"\"; node m math::mul { in0 = @f + 1; }; port o = m->out; };\n",
      "`@f' is a string, read only as a whole value", 1 },
    { "a string parameter added to",
      "template t { @f = \"\"; node m math::mul { in0 = 1 + @f; }; port o = m->out; };\n",
      "`@f' is a string, read only as a whole value", 1 },
    { "a field given by a string and more",
      "template t { @f = \"\"; @y = 2; @y.label = @f 1; node m math::mul { in0 = @y; }; "
      "port o = m->out; };\n",
      "a field is given by a string parameter, and `@f' is not one", 1 },
    { "a port's field that reads a parameter",
      "template t { @f = \"\"; node m math::mul { in0 = 1; }; port o = m->out; "
      "port o.units = @f; };\n",
      "a port's fields are constants", 1 },
    { "two uses giving one knob's field different strings",
      "template t { @n = \"A\"; @y = 2; @y.group = @n; node m math::mul { in0 = @y; }; "
      "port o = m->out; };\nnode a t { n = \"A\"; };\nnode b t { n = \"B\"; };\n",
      "by uses `a' and `b' of template `t'", 3 },
    { "a string parameter read by a port",
      "template t { @f = \"\"; node m math::mul { in0 = 1; }; port o = @f; };\n",
      "`@f' is a string, read only as a whole value", 1 },
    { "a field given by a parameter that is no string",
      "template t { @x = 1; @y = 2; @y.label = @x; node m math::mul { in0 = @x; in1 = @y; }; "
      "port o = m->out; };\n",
      "a field is given by a string parameter, and `@x' is not one", 1 },
    { "a string giving a field it cannot",
      "template t { @f = \"\"; @y = 2; @y.min = @f; node m math::mul { in0 = @y; }; "
      "port o = m->out; };\n",
      "a string gives only a label, units, a group or values", 1 },
    { "a knobs prefix two uses give",
      "template t { @y = 2; node m math::mul { in0 = @y; }; port o = m->out; };\n"
      "node a t knobs \"p\" { };\nnode b t knobs \"p\" { };\n",
      "`p' is the knobs prefix of `a' too", 3 },
    { "two prefixes making one knob",
      "template t { @bc = 1; @c = 2; node m math::mul { in0 = @bc; in1 = @c; }; "
      "port o = m->out; };\nnode x t knobs \"a\" { };\nnode y t knobs \"ab\" { };\n",
      "makes `@abc', which `x' makes too", 3 },
    { "a knobs prefix that makes the channel's level",
      "template t { @mp = 2; node m math::mul { in0 = @mp; }; port o = m->out; };\n"
      "node a t knobs \"a\" { };\n",
      "makes `@amp', the channel's level", 2 },
    { "a knobs prefix that is not a word",
      "template t { @y = 2; node m math::mul { in0 = @y; }; port o = m->out; };\n"
      "node a t knobs \"a b\" { };\n",
      "a knobs prefix is a letter, then letters, digits and `_'", 2 },
    { "a knobs prefix that starts with a digit",
      "template t { @y = 2; node m math::mul { in0 = @y; }; port o = m->out; };\n"
      "node a t knobs \"1\" { };\n",
      "a knobs prefix is a letter, then letters, digits and `_'", 2 },
    { "a knobs prefix that starts with `_'",
      "template t { @y = 2; node m math::mul { in0 = @y; }; port o = m->out; };\n"
      "node a t knobs \"_a\" { };\n",
      "a knobs prefix is a letter, then letters, digits and `_'", 2 },
    { "knobs with no prefix",
      "template t { @y = 2; node m math::mul { in0 = @y; }; port o = m->out; };\n"
      "node a t knobs { };\n",
      "a use's knobs are named as `knobs \"PREFIX\"'", 2 },
    { "a parameter named as the channel's level",
      "template t { @amp = 1; node m math::mul { in0 = @amp; }; port o = m->out; };\n",
      "`@amp' is the channel's level, not a template's parameter", 1 },
    { "a unit after a parameter",
      "template t { @a; node m math::mul { in0 = @a ms; }; port o = m->out; };\n",
      "a unit after `@a'", 1 },
    { "a chain of ports that comes back to itself",
      "template t { @x; node m math::mul { in0 = 1; }; port o = @x * 2; };\n"
      "node c t { x = c->o; };\n",
      "comes back to itself", 2 },
    { "two templates' knobs of one name that differ",
      "template t { @attack = 9 ms; node m math::mul { in0 = @attack; };\n"
      "             port o = m->out; };\n"
      "node v voice { note = 1; trigger = 1; };\n"
      "node w t { };\n",
      "`@attack' is declared differently", 4 },
    { "a parameter declared twice",
      "template t { @x; @x; node m math::mul { in0 = @x; }; port o = m->out; };\n",
      "`@x' is declared twice", 1 },
    { "a node named `port'",
      "node port math::mul { in0 = 1; };\n",
      "`port' is a word of the language", 1 },
    { "a port that reads nothing",
      "template t { node m math::mul { in0 = 1; }; port o = ; };\n",
      "port `o' reads nothing", 1 },
    { "a template with no `;' after it",
      "template t { node m math::mul { in0 = 1; }; port o = m->out; }\n"
      "@gain = 0.5;\n",
      "a template ends with `};'", 1 },
    { "a template that does not close",
      "template t { node m math::mul { in0 = 1; };\n",
      "does not close", 1 },
    { "`%' after a parameter",
      "template t { @k; node m math::mul { in0 = @k % 3; }; port o = m->out; };\n",
      "a unit after `@k'", 1 },
    { "a default that is not a number",
      "template t { @y = m->out; node m math::mul { in0 = @y; }; port o = m->out; };\n",
      "a parameter's default is a number", 1 },
    { "a use named as the io node",
      "node v voice { note = 1; trigger = 1; };\nio v;\n",
      "`v' is a use of a template, not the io node", 2 },
    { "a misspelled template, with the nearest",
      "node v vioce { note = 1; };\n",
      "no template called `vioce'; did you mean 'voice'?", 1 },
    { "a misspelled parameter inside a template, with the nearest",
      "template t { @attack = 1; node m math::mul { in0 = @atack; }; port o = m->out; };\n",
      "`@atack' is not a parameter of template `t'; did you mean 'attack'?", 1 },
    { "a field that is not set",
      "template t { @x = 1; @x.label; node m math::mul { in0 = @x; }; port o = m->out; };\n",
      "a parameter's field is `@x.label = value;'", 1 },
    { "a binding with no `;'",
      "node v voice { note = 1; trigger = 1 };\n",
      "expected `;' after this binding", 1 },
    { "a use with no `;' after it",
      "node v voice { note = 1; trigger = 1; }\n",
      "a use ends with `};'", 1 },
    { "a binding nothing reads that does not read",
      "template t { @x; @y = 1; node m math::mul { in0 = @x; }; port o = m->out; };\n"
      "node u t { x = 1; y = 1 + ; };\n",
      "`y' is bound to what does not read", 2 },
    { "a port nothing reads that does not read",
      "template t { @x; node m math::mul { in0 = @x; }; port o = m->out; port p = 1 + ; };\n"
      "node u t { x = 1; };\n",
      "port `p' does not read", 1 },
    { "ports read through ports, each twice, past any graph's size",
      "template t { @a; @b; node m math::mul { in0 = 1; }; port o = @a + @b; };\n"
      "node u0 t { a = 1; b = 1; };\n"
      "node u1 t { a = u0->o; b = u0->o; };\nnode u2 t { a = u1->o; b = u1->o; };\nnode u3 t { a = u2->o; b = u2->o; };\nnode u4 t { a = u3->o; b = u3->o; };\nnode u5 t { a = u4->o; b = u4->o; };\nnode u6 t { a = u5->o; b = u5->o; };\nnode u7 t { a = u6->o; b = u6->o; };\nnode u8 t { a = u7->o; b = u7->o; };\nnode u9 t { a = u8->o; b = u8->o; };\nnode u10 t { a = u9->o; b = u9->o; };\nnode u11 t { a = u10->o; b = u10->o; };\nnode u12 t { a = u11->o; b = u11->o; };\nnode u13 t { a = u12->o; b = u12->o; };\nnode u14 t { a = u13->o; b = u13->o; };\nnode u15 t { a = u14->o; b = u14->o; };\nnode u16 t { a = u15->o; b = u15->o; };\nnode u17 t { a = u16->o; b = u16->o; };\nnode u18 t { a = u17->o; b = u17->o; };\nnode u19 t { a = u18->o; b = u18->o; };\nnode u20 t { a = u19->o; b = u19->o; };\nnode u21 t { a = u20->o; b = u20->o; };\nnode u22 t { a = u21->o; b = u21->o; };\nnode u23 t { a = u22->o; b = u22->o; };\n",
      "more than 20000 tokens", 1 },
    { "a port nothing reads, wider than any graph",
      "template t { @a; node m math::mul { in0 = 1; }; port o = @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a + @a; };\n"
      "node u0 t { a = 1; };\nnode u1 t { a = u0->o; };\n",
      "`u1->o' written out is more than 20000 tokens", 1 },
    { "a binding reading a wide port many times, in a port",
      "template t { @a; node m math::mul { in0 = 1; }; port o = @a; };\n"
      "node u0 t { a = 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1; };\n"
      "node u1 t { a = u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o + u0->o; };\n",
      "`u1->o' written out is more than 20000 tokens", 3 },
    { "a chain of ports, written last first, deeper than a stack should go",
      "template t { @a; node m math::mul { in0 = 1; }; port o = @a; };\n"
      "node u299 t { a = u298->o; };\nnode u298 t { a = u297->o; };\nnode u297 t { a = u296->o; };\nnode u296 t { a = u295->o; };\nnode u295 t { a = u294->o; };\nnode u294 t { a = u293->o; };\nnode u293 t { a = u292->o; };\nnode u292 t { a = u291->o; };\nnode u291 t { a = u290->o; };\nnode u290 t { a = u289->o; };\nnode u289 t { a = u288->o; };\nnode u288 t { a = u287->o; };\nnode u287 t { a = u286->o; };\nnode u286 t { a = u285->o; };\nnode u285 t { a = u284->o; };\nnode u284 t { a = u283->o; };\nnode u283 t { a = u282->o; };\nnode u282 t { a = u281->o; };\nnode u281 t { a = u280->o; };\nnode u280 t { a = u279->o; };\nnode u279 t { a = u278->o; };\nnode u278 t { a = u277->o; };\nnode u277 t { a = u276->o; };\nnode u276 t { a = u275->o; };\nnode u275 t { a = u274->o; };\nnode u274 t { a = u273->o; };\nnode u273 t { a = u272->o; };\nnode u272 t { a = u271->o; };\nnode u271 t { a = u270->o; };\nnode u270 t { a = u269->o; };\nnode u269 t { a = u268->o; };\nnode u268 t { a = u267->o; };\nnode u267 t { a = u266->o; };\nnode u266 t { a = u265->o; };\nnode u265 t { a = u264->o; };\nnode u264 t { a = u263->o; };\nnode u263 t { a = u262->o; };\nnode u262 t { a = u261->o; };\nnode u261 t { a = u260->o; };\nnode u260 t { a = u259->o; };\nnode u259 t { a = u258->o; };\nnode u258 t { a = u257->o; };\nnode u257 t { a = u256->o; };\nnode u256 t { a = u255->o; };\nnode u255 t { a = u254->o; };\nnode u254 t { a = u253->o; };\nnode u253 t { a = u252->o; };\nnode u252 t { a = u251->o; };\nnode u251 t { a = u250->o; };\nnode u250 t { a = u249->o; };\nnode u249 t { a = u248->o; };\nnode u248 t { a = u247->o; };\nnode u247 t { a = u246->o; };\nnode u246 t { a = u245->o; };\nnode u245 t { a = u244->o; };\nnode u244 t { a = u243->o; };\nnode u243 t { a = u242->o; };\nnode u242 t { a = u241->o; };\nnode u241 t { a = u240->o; };\nnode u240 t { a = u239->o; };\nnode u239 t { a = u238->o; };\nnode u238 t { a = u237->o; };\nnode u237 t { a = u236->o; };\nnode u236 t { a = u235->o; };\nnode u235 t { a = u234->o; };\nnode u234 t { a = u233->o; };\nnode u233 t { a = u232->o; };\nnode u232 t { a = u231->o; };\nnode u231 t { a = u230->o; };\nnode u230 t { a = u229->o; };\nnode u229 t { a = u228->o; };\nnode u228 t { a = u227->o; };\nnode u227 t { a = u226->o; };\nnode u226 t { a = u225->o; };\nnode u225 t { a = u224->o; };\nnode u224 t { a = u223->o; };\nnode u223 t { a = u222->o; };\nnode u222 t { a = u221->o; };\nnode u221 t { a = u220->o; };\nnode u220 t { a = u219->o; };\nnode u219 t { a = u218->o; };\nnode u218 t { a = u217->o; };\nnode u217 t { a = u216->o; };\nnode u216 t { a = u215->o; };\nnode u215 t { a = u214->o; };\nnode u214 t { a = u213->o; };\nnode u213 t { a = u212->o; };\nnode u212 t { a = u211->o; };\nnode u211 t { a = u210->o; };\nnode u210 t { a = u209->o; };\nnode u209 t { a = u208->o; };\nnode u208 t { a = u207->o; };\nnode u207 t { a = u206->o; };\nnode u206 t { a = u205->o; };\nnode u205 t { a = u204->o; };\nnode u204 t { a = u203->o; };\nnode u203 t { a = u202->o; };\nnode u202 t { a = u201->o; };\nnode u201 t { a = u200->o; };\nnode u200 t { a = u199->o; };\nnode u199 t { a = u198->o; };\nnode u198 t { a = u197->o; };\nnode u197 t { a = u196->o; };\nnode u196 t { a = u195->o; };\nnode u195 t { a = u194->o; };\nnode u194 t { a = u193->o; };\nnode u193 t { a = u192->o; };\nnode u192 t { a = u191->o; };\nnode u191 t { a = u190->o; };\nnode u190 t { a = u189->o; };\nnode u189 t { a = u188->o; };\nnode u188 t { a = u187->o; };\nnode u187 t { a = u186->o; };\nnode u186 t { a = u185->o; };\nnode u185 t { a = u184->o; };\nnode u184 t { a = u183->o; };\nnode u183 t { a = u182->o; };\nnode u182 t { a = u181->o; };\nnode u181 t { a = u180->o; };\nnode u180 t { a = u179->o; };\nnode u179 t { a = u178->o; };\nnode u178 t { a = u177->o; };\nnode u177 t { a = u176->o; };\nnode u176 t { a = u175->o; };\nnode u175 t { a = u174->o; };\nnode u174 t { a = u173->o; };\nnode u173 t { a = u172->o; };\nnode u172 t { a = u171->o; };\nnode u171 t { a = u170->o; };\nnode u170 t { a = u169->o; };\nnode u169 t { a = u168->o; };\nnode u168 t { a = u167->o; };\nnode u167 t { a = u166->o; };\nnode u166 t { a = u165->o; };\nnode u165 t { a = u164->o; };\nnode u164 t { a = u163->o; };\nnode u163 t { a = u162->o; };\nnode u162 t { a = u161->o; };\nnode u161 t { a = u160->o; };\nnode u160 t { a = u159->o; };\nnode u159 t { a = u158->o; };\nnode u158 t { a = u157->o; };\nnode u157 t { a = u156->o; };\nnode u156 t { a = u155->o; };\nnode u155 t { a = u154->o; };\nnode u154 t { a = u153->o; };\nnode u153 t { a = u152->o; };\nnode u152 t { a = u151->o; };\nnode u151 t { a = u150->o; };\nnode u150 t { a = u149->o; };\nnode u149 t { a = u148->o; };\nnode u148 t { a = u147->o; };\nnode u147 t { a = u146->o; };\nnode u146 t { a = u145->o; };\nnode u145 t { a = u144->o; };\nnode u144 t { a = u143->o; };\nnode u143 t { a = u142->o; };\nnode u142 t { a = u141->o; };\nnode u141 t { a = u140->o; };\nnode u140 t { a = u139->o; };\nnode u139 t { a = u138->o; };\nnode u138 t { a = u137->o; };\nnode u137 t { a = u136->o; };\nnode u136 t { a = u135->o; };\nnode u135 t { a = u134->o; };\nnode u134 t { a = u133->o; };\nnode u133 t { a = u132->o; };\nnode u132 t { a = u131->o; };\nnode u131 t { a = u130->o; };\nnode u130 t { a = u129->o; };\nnode u129 t { a = u128->o; };\nnode u128 t { a = u127->o; };\nnode u127 t { a = u126->o; };\nnode u126 t { a = u125->o; };\nnode u125 t { a = u124->o; };\nnode u124 t { a = u123->o; };\nnode u123 t { a = u122->o; };\nnode u122 t { a = u121->o; };\nnode u121 t { a = u120->o; };\nnode u120 t { a = u119->o; };\nnode u119 t { a = u118->o; };\nnode u118 t { a = u117->o; };\nnode u117 t { a = u116->o; };\nnode u116 t { a = u115->o; };\nnode u115 t { a = u114->o; };\nnode u114 t { a = u113->o; };\nnode u113 t { a = u112->o; };\nnode u112 t { a = u111->o; };\nnode u111 t { a = u110->o; };\nnode u110 t { a = u109->o; };\nnode u109 t { a = u108->o; };\nnode u108 t { a = u107->o; };\nnode u107 t { a = u106->o; };\nnode u106 t { a = u105->o; };\nnode u105 t { a = u104->o; };\nnode u104 t { a = u103->o; };\nnode u103 t { a = u102->o; };\nnode u102 t { a = u101->o; };\nnode u101 t { a = u100->o; };\nnode u100 t { a = u99->o; };\nnode u99 t { a = u98->o; };\nnode u98 t { a = u97->o; };\nnode u97 t { a = u96->o; };\nnode u96 t { a = u95->o; };\nnode u95 t { a = u94->o; };\nnode u94 t { a = u93->o; };\nnode u93 t { a = u92->o; };\nnode u92 t { a = u91->o; };\nnode u91 t { a = u90->o; };\nnode u90 t { a = u89->o; };\nnode u89 t { a = u88->o; };\nnode u88 t { a = u87->o; };\nnode u87 t { a = u86->o; };\nnode u86 t { a = u85->o; };\nnode u85 t { a = u84->o; };\nnode u84 t { a = u83->o; };\nnode u83 t { a = u82->o; };\nnode u82 t { a = u81->o; };\nnode u81 t { a = u80->o; };\nnode u80 t { a = u79->o; };\nnode u79 t { a = u78->o; };\nnode u78 t { a = u77->o; };\nnode u77 t { a = u76->o; };\nnode u76 t { a = u75->o; };\nnode u75 t { a = u74->o; };\nnode u74 t { a = u73->o; };\nnode u73 t { a = u72->o; };\nnode u72 t { a = u71->o; };\nnode u71 t { a = u70->o; };\nnode u70 t { a = u69->o; };\nnode u69 t { a = u68->o; };\nnode u68 t { a = u67->o; };\nnode u67 t { a = u66->o; };\nnode u66 t { a = u65->o; };\nnode u65 t { a = u64->o; };\nnode u64 t { a = u63->o; };\nnode u63 t { a = u62->o; };\nnode u62 t { a = u61->o; };\nnode u61 t { a = u60->o; };\nnode u60 t { a = u59->o; };\nnode u59 t { a = u58->o; };\nnode u58 t { a = u57->o; };\nnode u57 t { a = u56->o; };\nnode u56 t { a = u55->o; };\nnode u55 t { a = u54->o; };\nnode u54 t { a = u53->o; };\nnode u53 t { a = u52->o; };\nnode u52 t { a = u51->o; };\nnode u51 t { a = u50->o; };\nnode u50 t { a = u49->o; };\nnode u49 t { a = u48->o; };\nnode u48 t { a = u47->o; };\nnode u47 t { a = u46->o; };\nnode u46 t { a = u45->o; };\nnode u45 t { a = u44->o; };\nnode u44 t { a = u43->o; };\nnode u43 t { a = u42->o; };\nnode u42 t { a = u41->o; };\nnode u41 t { a = u40->o; };\nnode u40 t { a = u39->o; };\nnode u39 t { a = u38->o; };\nnode u38 t { a = u37->o; };\nnode u37 t { a = u36->o; };\nnode u36 t { a = u35->o; };\nnode u35 t { a = u34->o; };\nnode u34 t { a = u33->o; };\nnode u33 t { a = u32->o; };\nnode u32 t { a = u31->o; };\nnode u31 t { a = u30->o; };\nnode u30 t { a = u29->o; };\nnode u29 t { a = u28->o; };\nnode u28 t { a = u27->o; };\nnode u27 t { a = u26->o; };\nnode u26 t { a = u25->o; };\nnode u25 t { a = u24->o; };\nnode u24 t { a = u23->o; };\nnode u23 t { a = u22->o; };\nnode u22 t { a = u21->o; };\nnode u21 t { a = u20->o; };\nnode u20 t { a = u19->o; };\nnode u19 t { a = u18->o; };\nnode u18 t { a = u17->o; };\nnode u17 t { a = u16->o; };\nnode u16 t { a = u15->o; };\nnode u15 t { a = u14->o; };\nnode u14 t { a = u13->o; };\nnode u13 t { a = u12->o; };\nnode u12 t { a = u11->o; };\nnode u11 t { a = u10->o; };\nnode u10 t { a = u9->o; };\nnode u9 t { a = u8->o; };\nnode u8 t { a = u7->o; };\nnode u7 t { a = u6->o; };\nnode u6 t { a = u5->o; };\nnode u5 t { a = u4->o; };\nnode u4 t { a = u3->o; };\nnode u3 t { a = u2->o; };\nnode u2 t { a = u1->o; };\nnode u1 t { a = u0->o; };\n"
      "node u0 t { a = 1; };\n",
      "a chain of more than 256 ports", 258 },
    { "a use beside an array of its name",
      "node v voice { note = 1; trigger = 1; };\nnode v[2] osc::simple { freq = 440; };\n",
      "`v' is already a node or a use", 2 },
    { "a template's node beside its array of the same name",
      "template t {\n    node o osc::simple { freq = 1; };\n"
      "    node o[2] osc::simple { freq = 2; };\n    port p = o->out;\n};\n",
      "`o' is two nodes of template `t'", 3 },
    { "an array named by a word of the language",
      "node port[2] osc::simple { freq = 440; };\n",
      "`port' is a word of the language", 1 },
    { "an array's size past the largest, read before it is declared",
      "node m math::mul { in0 = x[3]->out; in1 = 1; };\n"
      "node x[2147483648] osc::simple { freq = 440; };\n",
      "`node x[N]' wants a whole number from 1 to 64", 2 },
    { "a template inside a template",
      "template a {\n    template b { node o osc::simple { freq = 1; }; port p = o->out; };\n"
      "    node o osc::simple { freq = 1; };\n    port p = o->out;\n};\n",
      "a template holds parameters, nodes, ports", 2 },
    { "a list outside an array",
      "node o osc::simple { freq = [1, 2]; };\n",
      "a list is read in an array node's block", 1 },
    { "a list of another length than its array",
      "node o[2] osc::simple { freq = [1, 2, 3]; };\n",
      "a list of 3 in an array of 2", 1 },
    { "a list inside a list",
      "node o[2] osc::simple { freq = [[1, 2], 3]; };\n",
      "a list inside a list", 1 },
    { "a list with an empty entry",
      "node o[2] osc::simple { freq = [1, ]; };\n",
      "an entry of a list is empty", 1 },
    { "a sum over nothing",
      "node m math::mul { in0 = sum(1 + 2); in1 = 1; };\n",
      "a sum reads no array or list", 1 },
    { "a sum over arrays of two sizes",
      "node a[2] osc::simple { };\nnode b[3] osc::simple { };\n"
      "node m math::mul { in0 = sum(a[]->out * b[]->out); in1 = 1; };\n",
      "a sum over arrays of 2 and 3", 3 },
    { "a sum inside a sum",
      "node a[2] osc::simple { };\n"
      "node m math::mul { in0 = sum(sum(a[]->out) + a[]->out); in1 = 1; };\n",
      "a sum inside a sum", 2 },
    { "a list of another length than its sum",
      "node a[2] osc::simple { };\n"
      "node m math::mul { in0 = sum(a[]->out * [1, 2, 3]); in1 = 1; };\n",
      "a list of 3 in a sum of 2", 2 },
    { "a list closed by a parenthesis",
      "node o[2] osc::simple { freq = [440, 880); };\n",
      "a list's `[' is closed by `)'", 1 },
    { "a sum closed by a bracket",
      "node a[2] osc::simple { };\nnode m math::mul { in0 = sum(a[]->out]; in1 = 1; };\n",
      "a `sum(' is closed by `]'", 2 },
    { "a list that never closes",
      "node o[2] osc::simple {\n    freq = [440, 880;\n};\n",
      "a list's `[' never closes", 2 },
    { "a sum that never closes",
      "node a[2] osc::simple { };\nnode m math::mul { in0 = sum(a[]->out; in1 = 1; };\n",
      "a `sum(' never closes", 2 },
    { "a sum of more terms than an array has elements",
      "node m math::mul { in0 = sum([1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1]); in1 = 1; };\n",
      "a sum of 65 terms: at most 64", 1 },
    { "a template using one defined after it",
      "template a { node u b { }; port o = u->o; };\n"
      "template b { node m math::mul { in0 = 1; }; port o = m->out; };\n",
      "template `b' is used before it is defined", 1 },
    { "a template using itself",
      "template a { node u a { }; node m math::mul { in0 = 1; }; port o = m->out; };\n",
      "template `a' cannot use itself", 1 },
    { "a template declaring a knob a use inside it leaves unbound",
      "template a { @g = 1; node m math::mul { in0 = @g; }; port o = m->out; };\n"
      "template b {\n    @g = 2;\n    node u a { };\n    port o = u->o;\n};\n",
      "`@g' is left to template `b' by `u'", 3 },
    { "a template reading a knob a use inside it leaves unbound, with no default",
      "template a { @g = 1; node m math::mul { in0 = @g; }; port o = m->out; };\n"
      "template b {\n    @g;\n    node u a { };\n    port o = u->o;\n};\n",
      "`@g' is left to template `b' by `u'", 3 },
    { "a string bound inside a template to a parameter",
      "template a { @s = \"x.wav\"; node m osc::sample { file = @s; }; port o = m->out; };\n"
      "template b { @t = \"y.wav\"; node u a { s = @t; }; port o = u->o; };\n",
      "`s' is a string: bind it to one", 2 },
    { "templates nested past the most a patch is written out to",
      "template t0 { node m math::mul { in0 = 1; }; port o = m->out; };\ntemplate t1 { node u0 t0 { }; node u1 t0 { }; node u2 t0 { }; node u3 t0 { }; node u4 t0 { }; node u5 t0 { }; node u6 t0 { }; node u7 t0 { }; node u8 t0 { }; node u9 t0 { }; port o = u0->o; };\ntemplate t2 { node u0 t1 { }; node u1 t1 { }; node u2 t1 { }; node u3 t1 { }; node u4 t1 { }; node u5 t1 { }; node u6 t1 { }; node u7 t1 { }; node u8 t1 { }; node u9 t1 { }; port o = u0->o; };\ntemplate t3 { node u0 t2 { }; node u1 t2 { }; node u2 t2 { }; node u3 t2 { }; node u4 t2 { }; node u5 t2 { }; node u6 t2 { }; node u7 t2 { }; node u8 t2 { }; node u9 t2 { }; port o = u0->o; };\ntemplate t4 { node u0 t3 { }; node u1 t3 { }; node u2 t3 { }; node u3 t3 { }; node u4 t3 { }; node u5 t3 { }; node u6 t3 { }; node u7 t3 { }; node u8 t3 { }; node u9 t3 { }; port o = u0->o; };\ntemplate t5 { node u0 t4 { }; node u1 t4 { }; node u2 t4 { }; node u3 t4 { }; node u4 t4 { }; node u5 t4 { }; node u6 t4 { }; node u7 t4 { }; node u8 t4 { }; node u9 t4 { }; port o = u0->o; };\nnode big t5 { };\n",
      "template `t5' written out is more than 200000 tokens", 6 },
    { "uses of uses with no nodes, past the most once each use inside counts",
      "template c0 { @g = 1; port o = @g; };\ntemplate c1 { node a c0 { }; node b c0 { }; port o = a->o; };\ntemplate c2 { node a c1 { }; node b c1 { }; port o = a->o; };\ntemplate c3 { node a c2 { }; node b c2 { }; port o = a->o; };\ntemplate c4 { node a c3 { }; node b c3 { }; port o = a->o; };\ntemplate c5 { node a c4 { }; node b c4 { }; port o = a->o; };\ntemplate c6 { node a c5 { }; node b c5 { }; port o = a->o; };\ntemplate c7 { node a c6 { }; node b c6 { }; port o = a->o; };\ntemplate c8 { node a c7 { }; node b c7 { }; port o = a->o; };\ntemplate c9 { node a c8 { }; node b c8 { }; port o = a->o; };\ntemplate c10 { node a c9 { }; node b c9 { }; port o = a->o; };\ntemplate c11 { node a c10 { }; node b c10 { }; port o = a->o; };\ntemplate c12 { node a c11 { }; node b c11 { }; port o = a->o; };\ntemplate c13 { node a c12 { }; node b c12 { }; port o = a->o; };\ntemplate c14 { node a c13 { }; node b c13 { }; port o = a->o; };\ntemplate c15 { node a c14 { }; node b c14 { }; port o = a->o; };\ntemplate c16 { node a c15 { }; node b c15 { }; port o = a->o; };\ntemplate c17 { node a c16 { }; node b c16 { }; port o = a->o; };\ntemplate c18 { node a c17 { }; node b c17 { }; port o = a->o; };\ntemplate c19 { node a c18 { }; node b c18 { }; port o = a->o; };\ntemplate c20 { node a c19 { }; node b c19 { }; port o = a->o; };\nnode z c20 { };\n",
      "template `c16' written out is more than the 200000 tokens every template in a file may take", 17 },
    { "the patch's uses of uses with no nodes, past the most together",
      "template c0 { @g = 1; port o = @g; };\ntemplate c1 { node a c0 { }; node b c0 { }; port o = a->o; };\ntemplate c2 { node a c1 { }; node b c1 { }; port o = a->o; };\ntemplate c3 { node a c2 { }; node b c2 { }; port o = a->o; };\ntemplate c4 { node a c3 { }; node b c3 { }; port o = a->o; };\ntemplate c5 { node a c4 { }; node b c4 { }; port o = a->o; };\ntemplate c6 { node a c5 { }; node b c5 { }; port o = a->o; };\ntemplate c7 { node a c6 { }; node b c6 { }; port o = a->o; };\ntemplate c8 { node a c7 { }; node b c7 { }; port o = a->o; };\ntemplate c9 { node a c8 { }; node b c8 { }; port o = a->o; };\ntemplate c10 { node a c9 { }; node b c9 { }; port o = a->o; };\ntemplate c11 { node a c10 { }; node b c10 { }; port o = a->o; };\ntemplate c12 { node a c11 { }; node b c11 { }; port o = a->o; };\ntemplate c13 { node a c12 { }; node b c12 { }; port o = a->o; };\ntemplate c14 { node a c13 { }; node b c13 { }; port o = a->o; };\ntemplate c15 { node a c14 { }; node b c14 { }; port o = a->o; };\nnode z0 c15 { };\nnode z1 c15 { };\nnode z2 c15 { };\nnode z3 c15 { };\nnode z4 c15 { };\n",
      "the patch written out is more than 200000 tokens", 20 },
    { "templates each under the most, past it together",
      "template t0 { node m math::mul { in0 = 1; }; port o = m->out; };\ntemplate t1 { node u0 t0 { }; node u1 t0 { }; node u2 t0 { }; port o = u0->o; };\ntemplate t2 { node u0 t1 { }; node u1 t1 { }; node u2 t1 { }; port o = u0->o; };\ntemplate t3 { node u0 t2 { }; node u1 t2 { }; node u2 t2 { }; port o = u0->o; };\ntemplate t4 { node u0 t3 { }; node u1 t3 { }; node u2 t3 { }; port o = u0->o; };\ntemplate t5 { node u0 t4 { }; node u1 t4 { }; node u2 t4 { }; port o = u0->o; };\ntemplate t6 { node u0 t5 { }; node u1 t5 { }; node u2 t5 { }; port o = u0->o; };\ntemplate t7 { node u0 t6 { }; node u1 t6 { }; node u2 t6 { }; port o = u0->o; };\ntemplate big0 { node a t7 { }; node b t7 { }; port o = a->o; };\ntemplate big1 { node a t7 { }; node b t7 { }; port o = a->o; };\ntemplate big2 { node a t7 { }; node b t7 { }; port o = a->o; };\ntemplate big3 { node a t7 { }; node b t7 { }; port o = a->o; };\ntemplate big4 { node a t7 { }; node b t7 { }; port o = a->o; };\ntemplate big5 { node a t7 { }; node b t7 { }; port o = a->o; };\ntemplate big6 { node a t7 { }; node b t7 { }; port o = a->o; };\ntemplate big7 { node a t7 { }; node b t7 { }; port o = a->o; };\ntemplate big8 { node a t7 { }; node b t7 { }; port o = a->o; };\ntemplate big9 { node a t7 { }; node b t7 { }; port o = a->o; };\n",
      "template `big2' written out is more than the 200000 tokens every template "
      "in a file may take in all", 11 },
    { "a port read by ordinary nodes past the most a patch is written out to",
      "template wide { node m math::mul { in0 = 1; }; port o = m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out; };\nnode w wide { };\nnode r0 math::mul { in0 = w->o; };\nnode r1 math::mul { in0 = w->o; };\nnode r2 math::mul { in0 = w->o; };\nnode r3 math::mul { in0 = w->o; };\nnode r4 math::mul { in0 = w->o; };\nnode r5 math::mul { in0 = w->o; };\nnode r6 math::mul { in0 = w->o; };\nnode r7 math::mul { in0 = w->o; };\nnode r8 math::mul { in0 = w->o; };\nnode r9 math::mul { in0 = w->o; };\nnode r10 math::mul { in0 = w->o; };\nnode r11 math::mul { in0 = w->o; };\nnode r12 math::mul { in0 = w->o; };\nnode r13 math::mul { in0 = w->o; };\nnode r14 math::mul { in0 = w->o; };\nnode r15 math::mul { in0 = w->o; };\nnode r16 math::mul { in0 = w->o; };\nnode r17 math::mul { in0 = w->o; };\nnode r18 math::mul { in0 = w->o; };\nnode r19 math::mul { in0 = w->o; };\nnode r20 math::mul { in0 = w->o; };\nnode r21 math::mul { in0 = w->o; };\nnode r22 math::mul { in0 = w->o; };\nnode r23 math::mul { in0 = w->o; };\nnode r24 math::mul { in0 = w->o; };\nnode r25 math::mul { in0 = w->o; };\nnode r26 math::mul { in0 = w->o; };\nnode r27 math::mul { in0 = w->o; };\nnode r28 math::mul { in0 = w->o; };\nnode r29 math::mul { in0 = w->o; };\nnode r30 math::mul { in0 = w->o; };\nnode r31 math::mul { in0 = w->o; };\nnode r32 math::mul { in0 = w->o; };\nnode r33 math::mul { in0 = w->o; };\nnode r34 math::mul { in0 = w->o; };\nnode r35 math::mul { in0 = w->o; };\nnode r36 math::mul { in0 = w->o; };\nnode r37 math::mul { in0 = w->o; };\nnode r38 math::mul { in0 = w->o; };\nnode r39 math::mul { in0 = w->o; };\nnode r40 math::mul { in0 = w->o; };\nnode r41 math::mul { in0 = w->o; };\nnode r42 math::mul { in0 = w->o; };\nnode r43 math::mul { in0 = w->o; };\nnode r44 math::mul { in0 = w->o; };\nnode r45 math::mul { in0 = w->o; };\nnode r46 math::mul { in0 = w->o; };\nnode r47 math::mul { in0 = w->o; };\nnode r48 math::mul { in0 = w->o; };\nnode r49 math::mul { in0 = w->o; };\nnode r50 math::mul { in0 = w->o; };\nnode r51 math::mul { in0 = w->o; };\nnode r52 math::mul { in0 = w->o; };\nnode r53 math::mul { in0 = w->o; };\nnode r54 math::mul { in0 = w->o; };\nnode r55 math::mul { in0 = w->o; };\nnode r56 math::mul { in0 = w->o; };\nnode r57 math::mul { in0 = w->o; };\nnode r58 math::mul { in0 = w->o; };\nnode r59 math::mul { in0 = w->o; };\nnode r60 math::mul { in0 = w->o; };\nnode r61 math::mul { in0 = w->o; };\nnode r62 math::mul { in0 = w->o; };\nnode r63 math::mul { in0 = w->o; };\nnode r64 math::mul { in0 = w->o; };\nnode r65 math::mul { in0 = w->o; };\nnode r66 math::mul { in0 = w->o; };\nnode r67 math::mul { in0 = w->o; };\nnode r68 math::mul { in0 = w->o; };\nnode r69 math::mul { in0 = w->o; };\nnode r70 math::mul { in0 = w->o; };\nnode r71 math::mul { in0 = w->o; };\nnode r72 math::mul { in0 = w->o; };\nnode r73 math::mul { in0 = w->o; };\nnode r74 math::mul { in0 = w->o; };\nnode r75 math::mul { in0 = w->o; };\nnode r76 math::mul { in0 = w->o; };\nnode r77 math::mul { in0 = w->o; };\nnode r78 math::mul { in0 = w->o; };\nnode r79 math::mul { in0 = w->o; };\nnode r80 math::mul { in0 = w->o; };\nnode r81 math::mul { in0 = w->o; };\nnode r82 math::mul { in0 = w->o; };\nnode r83 math::mul { in0 = w->o; };\nnode r84 math::mul { in0 = w->o; };\nnode r85 math::mul { in0 = w->o; };\nnode r86 math::mul { in0 = w->o; };\nnode r87 math::mul { in0 = w->o; };\nnode r88 math::mul { in0 = w->o; };\nnode r89 math::mul { in0 = w->o; };\nnode r90 math::mul { in0 = w->o; };\nnode r91 math::mul { in0 = w->o; };\nnode r92 math::mul { in0 = w->o; };\nnode r93 math::mul { in0 = w->o; };\nnode r94 math::mul { in0 = w->o; };\nnode r95 math::mul { in0 = w->o; };\nnode r96 math::mul { in0 = w->o; };\nnode r97 math::mul { in0 = w->o; };\nnode r98 math::mul { in0 = w->o; };\nnode r99 math::mul { in0 = w->o; };\nnode r100 math::mul { in0 = w->o; };\nnode r101 math::mul { in0 = w->o; };\nnode r102 math::mul { in0 = w->o; };\nnode r103 math::mul { in0 = w->o; };\nnode r104 math::mul { in0 = w->o; };\nnode r105 math::mul { in0 = w->o; };\nnode r106 math::mul { in0 = w->o; };\nnode r107 math::mul { in0 = w->o; };\nnode r108 math::mul { in0 = w->o; };\nnode r109 math::mul { in0 = w->o; };\nnode r110 math::mul { in0 = w->o; };\nnode r111 math::mul { in0 = w->o; };\nnode r112 math::mul { in0 = w->o; };\nnode r113 math::mul { in0 = w->o; };\nnode r114 math::mul { in0 = w->o; };\nnode r115 math::mul { in0 = w->o; };\nnode r116 math::mul { in0 = w->o; };\nnode r117 math::mul { in0 = w->o; };\nnode r118 math::mul { in0 = w->o; };\nnode r119 math::mul { in0 = w->o; };\nnode r120 math::mul { in0 = w->o; };\nnode r121 math::mul { in0 = w->o; };\nnode r122 math::mul { in0 = w->o; };\nnode r123 math::mul { in0 = w->o; };\nnode r124 math::mul { in0 = w->o; };\nnode r125 math::mul { in0 = w->o; };\nnode r126 math::mul { in0 = w->o; };\nnode r127 math::mul { in0 = w->o; };\nnode r128 math::mul { in0 = w->o; };\nnode r129 math::mul { in0 = w->o; };\nnode r130 math::mul { in0 = w->o; };\nnode r131 math::mul { in0 = w->o; };\nnode r132 math::mul { in0 = w->o; };\nnode r133 math::mul { in0 = w->o; };\nnode r134 math::mul { in0 = w->o; };\nnode r135 math::mul { in0 = w->o; };\nnode r136 math::mul { in0 = w->o; };\nnode r137 math::mul { in0 = w->o; };\nnode r138 math::mul { in0 = w->o; };\nnode r139 math::mul { in0 = w->o; };\nnode r140 math::mul { in0 = w->o; };\nnode r141 math::mul { in0 = w->o; };\nnode r142 math::mul { in0 = w->o; };\nnode r143 math::mul { in0 = w->o; };\nnode r144 math::mul { in0 = w->o; };\nnode r145 math::mul { in0 = w->o; };\nnode r146 math::mul { in0 = w->o; };\nnode r147 math::mul { in0 = w->o; };\nnode r148 math::mul { in0 = w->o; };\nnode r149 math::mul { in0 = w->o; };\nnode r150 math::mul { in0 = w->o; };\nnode r151 math::mul { in0 = w->o; };\nnode r152 math::mul { in0 = w->o; };\nnode r153 math::mul { in0 = w->o; };\nnode r154 math::mul { in0 = w->o; };\nnode r155 math::mul { in0 = w->o; };\nnode r156 math::mul { in0 = w->o; };\nnode r157 math::mul { in0 = w->o; };\nnode r158 math::mul { in0 = w->o; };\nnode r159 math::mul { in0 = w->o; };\nnode r160 math::mul { in0 = w->o; };\nnode r161 math::mul { in0 = w->o; };\nnode r162 math::mul { in0 = w->o; };\nnode r163 math::mul { in0 = w->o; };\nnode r164 math::mul { in0 = w->o; };\nnode r165 math::mul { in0 = w->o; };\nnode r166 math::mul { in0 = w->o; };\nnode r167 math::mul { in0 = w->o; };\nnode r168 math::mul { in0 = w->o; };\nnode r169 math::mul { in0 = w->o; };\nnode r170 math::mul { in0 = w->o; };\nnode r171 math::mul { in0 = w->o; };\nnode r172 math::mul { in0 = w->o; };\nnode r173 math::mul { in0 = w->o; };\nnode r174 math::mul { in0 = w->o; };\nnode r175 math::mul { in0 = w->o; };\nnode r176 math::mul { in0 = w->o; };\nnode r177 math::mul { in0 = w->o; };\nnode r178 math::mul { in0 = w->o; };\nnode r179 math::mul { in0 = w->o; };\nnode r180 math::mul { in0 = w->o; };\nnode r181 math::mul { in0 = w->o; };\nnode r182 math::mul { in0 = w->o; };\nnode r183 math::mul { in0 = w->o; };\nnode r184 math::mul { in0 = w->o; };\nnode r185 math::mul { in0 = w->o; };\nnode r186 math::mul { in0 = w->o; };\nnode r187 math::mul { in0 = w->o; };\nnode r188 math::mul { in0 = w->o; };\nnode r189 math::mul { in0 = w->o; };\nnode r190 math::mul { in0 = w->o; };\nnode r191 math::mul { in0 = w->o; };\nnode r192 math::mul { in0 = w->o; };\nnode r193 math::mul { in0 = w->o; };\nnode r194 math::mul { in0 = w->o; };\nnode r195 math::mul { in0 = w->o; };\nnode r196 math::mul { in0 = w->o; };\nnode r197 math::mul { in0 = w->o; };\nnode r198 math::mul { in0 = w->o; };\nnode r199 math::mul { in0 = w->o; };\nnode r200 math::mul { in0 = w->o; };\nnode r201 math::mul { in0 = w->o; };\nnode r202 math::mul { in0 = w->o; };\nnode r203 math::mul { in0 = w->o; };\nnode r204 math::mul { in0 = w->o; };\nnode r205 math::mul { in0 = w->o; };\nnode r206 math::mul { in0 = w->o; };\nnode r207 math::mul { in0 = w->o; };\nnode r208 math::mul { in0 = w->o; };\nnode r209 math::mul { in0 = w->o; };\nnode r210 math::mul { in0 = w->o; };\nnode r211 math::mul { in0 = w->o; };\nnode r212 math::mul { in0 = w->o; };\nnode r213 math::mul { in0 = w->o; };\nnode r214 math::mul { in0 = w->o; };\nnode r215 math::mul { in0 = w->o; };\nnode r216 math::mul { in0 = w->o; };\nnode r217 math::mul { in0 = w->o; };\nnode r218 math::mul { in0 = w->o; };\nnode r219 math::mul { in0 = w->o; };\nnode r220 math::mul { in0 = w->o; };\nnode r221 math::mul { in0 = w->o; };\nnode r222 math::mul { in0 = w->o; };\nnode r223 math::mul { in0 = w->o; };\nnode r224 math::mul { in0 = w->o; };\nnode r225 math::mul { in0 = w->o; };\nnode r226 math::mul { in0 = w->o; };\nnode r227 math::mul { in0 = w->o; };\nnode r228 math::mul { in0 = w->o; };\nnode r229 math::mul { in0 = w->o; };\nnode r230 math::mul { in0 = w->o; };\nnode r231 math::mul { in0 = w->o; };\nnode r232 math::mul { in0 = w->o; };\nnode r233 math::mul { in0 = w->o; };\nnode r234 math::mul { in0 = w->o; };\nnode r235 math::mul { in0 = w->o; };\nnode r236 math::mul { in0 = w->o; };\nnode r237 math::mul { in0 = w->o; };\nnode r238 math::mul { in0 = w->o; };\nnode r239 math::mul { in0 = w->o; };\nnode r240 math::mul { in0 = w->o; };\nnode r241 math::mul { in0 = w->o; };\nnode r242 math::mul { in0 = w->o; };\nnode r243 math::mul { in0 = w->o; };\nnode r244 math::mul { in0 = w->o; };\nnode r245 math::mul { in0 = w->o; };\nnode r246 math::mul { in0 = w->o; };\nnode r247 math::mul { in0 = w->o; };\nnode r248 math::mul { in0 = w->o; };\nnode r249 math::mul { in0 = w->o; };\nnode r250 math::mul { in0 = w->o; };\nnode r251 math::mul { in0 = w->o; };\nnode r252 math::mul { in0 = w->o; };\nnode r253 math::mul { in0 = w->o; };\nnode r254 math::mul { in0 = w->o; };\nnode r255 math::mul { in0 = w->o; };\nnode r256 math::mul { in0 = w->o; };\nnode r257 math::mul { in0 = w->o; };\nnode r258 math::mul { in0 = w->o; };\nnode r259 math::mul { in0 = w->o; };\nnode r260 math::mul { in0 = w->o; };\nnode r261 math::mul { in0 = w->o; };\nnode r262 math::mul { in0 = w->o; };\nnode r263 math::mul { in0 = w->o; };\nnode r264 math::mul { in0 = w->o; };\nnode r265 math::mul { in0 = w->o; };\nnode r266 math::mul { in0 = w->o; };\nnode r267 math::mul { in0 = w->o; };\nnode r268 math::mul { in0 = w->o; };\nnode r269 math::mul { in0 = w->o; };\nnode r270 math::mul { in0 = w->o; };\nnode r271 math::mul { in0 = w->o; };\nnode r272 math::mul { in0 = w->o; };\nnode r273 math::mul { in0 = w->o; };\nnode r274 math::mul { in0 = w->o; };\nnode r275 math::mul { in0 = w->o; };\nnode r276 math::mul { in0 = w->o; };\nnode r277 math::mul { in0 = w->o; };\nnode r278 math::mul { in0 = w->o; };\nnode r279 math::mul { in0 = w->o; };\nnode r280 math::mul { in0 = w->o; };\nnode r281 math::mul { in0 = w->o; };\nnode r282 math::mul { in0 = w->o; };\nnode r283 math::mul { in0 = w->o; };\nnode r284 math::mul { in0 = w->o; };\nnode r285 math::mul { in0 = w->o; };\nnode r286 math::mul { in0 = w->o; };\nnode r287 math::mul { in0 = w->o; };\nnode r288 math::mul { in0 = w->o; };\nnode r289 math::mul { in0 = w->o; };\nnode r290 math::mul { in0 = w->o; };\nnode r291 math::mul { in0 = w->o; };\nnode r292 math::mul { in0 = w->o; };\nnode r293 math::mul { in0 = w->o; };\nnode r294 math::mul { in0 = w->o; };\nnode r295 math::mul { in0 = w->o; };\nnode r296 math::mul { in0 = w->o; };\nnode r297 math::mul { in0 = w->o; };\nnode r298 math::mul { in0 = w->o; };\nnode r299 math::mul { in0 = w->o; };\nnode r300 math::mul { in0 = w->o; };\nnode r301 math::mul { in0 = w->o; };\nnode r302 math::mul { in0 = w->o; };\nnode r303 math::mul { in0 = w->o; };\nnode r304 math::mul { in0 = w->o; };\nnode r305 math::mul { in0 = w->o; };\nnode r306 math::mul { in0 = w->o; };\nnode r307 math::mul { in0 = w->o; };\nnode r308 math::mul { in0 = w->o; };\nnode r309 math::mul { in0 = w->o; };\nnode r310 math::mul { in0 = w->o; };\nnode r311 math::mul { in0 = w->o; };\nnode r312 math::mul { in0 = w->o; };\nnode r313 math::mul { in0 = w->o; };\nnode r314 math::mul { in0 = w->o; };\nnode r315 math::mul { in0 = w->o; };\nnode r316 math::mul { in0 = w->o; };\nnode r317 math::mul { in0 = w->o; };\nnode r318 math::mul { in0 = w->o; };\nnode r319 math::mul { in0 = w->o; };\nnode r320 math::mul { in0 = w->o; };\nnode r321 math::mul { in0 = w->o; };\nnode r322 math::mul { in0 = w->o; };\nnode r323 math::mul { in0 = w->o; };\nnode r324 math::mul { in0 = w->o; };\nnode r325 math::mul { in0 = w->o; };\nnode r326 math::mul { in0 = w->o; };\nnode r327 math::mul { in0 = w->o; };\nnode r328 math::mul { in0 = w->o; };\nnode r329 math::mul { in0 = w->o; };\nnode r330 math::mul { in0 = w->o; };\nnode r331 math::mul { in0 = w->o; };\nnode r332 math::mul { in0 = w->o; };\nnode r333 math::mul { in0 = w->o; };\nnode r334 math::mul { in0 = w->o; };\nnode r335 math::mul { in0 = w->o; };\nnode r336 math::mul { in0 = w->o; };\nnode r337 math::mul { in0 = w->o; };\nnode r338 math::mul { in0 = w->o; };\nnode r339 math::mul { in0 = w->o; };\nnode r340 math::mul { in0 = w->o; };\nnode r341 math::mul { in0 = w->o; };\nnode r342 math::mul { in0 = w->o; };\nnode r343 math::mul { in0 = w->o; };\nnode r344 math::mul { in0 = w->o; };\nnode r345 math::mul { in0 = w->o; };\nnode r346 math::mul { in0 = w->o; };\nnode r347 math::mul { in0 = w->o; };\nnode r348 math::mul { in0 = w->o; };\nnode r349 math::mul { in0 = w->o; };\nnode r350 math::mul { in0 = w->o; };\nnode r351 math::mul { in0 = w->o; };\nnode r352 math::mul { in0 = w->o; };\nnode r353 math::mul { in0 = w->o; };\nnode r354 math::mul { in0 = w->o; };\nnode r355 math::mul { in0 = w->o; };\nnode r356 math::mul { in0 = w->o; };\nnode r357 math::mul { in0 = w->o; };\nnode r358 math::mul { in0 = w->o; };\nnode r359 math::mul { in0 = w->o; };\nnode r360 math::mul { in0 = w->o; };\nnode r361 math::mul { in0 = w->o; };\nnode r362 math::mul { in0 = w->o; };\nnode r363 math::mul { in0 = w->o; };\nnode r364 math::mul { in0 = w->o; };\nnode r365 math::mul { in0 = w->o; };\nnode r366 math::mul { in0 = w->o; };\nnode r367 math::mul { in0 = w->o; };\nnode r368 math::mul { in0 = w->o; };\nnode r369 math::mul { in0 = w->o; };\nnode r370 math::mul { in0 = w->o; };\nnode r371 math::mul { in0 = w->o; };\nnode r372 math::mul { in0 = w->o; };\nnode r373 math::mul { in0 = w->o; };\nnode r374 math::mul { in0 = w->o; };\nnode r375 math::mul { in0 = w->o; };\nnode r376 math::mul { in0 = w->o; };\nnode r377 math::mul { in0 = w->o; };\nnode r378 math::mul { in0 = w->o; };\nnode r379 math::mul { in0 = w->o; };\nnode r380 math::mul { in0 = w->o; };\nnode r381 math::mul { in0 = w->o; };\nnode r382 math::mul { in0 = w->o; };\nnode r383 math::mul { in0 = w->o; };\nnode r384 math::mul { in0 = w->o; };\nnode r385 math::mul { in0 = w->o; };\nnode r386 math::mul { in0 = w->o; };\nnode r387 math::mul { in0 = w->o; };\nnode r388 math::mul { in0 = w->o; };\nnode r389 math::mul { in0 = w->o; };\nnode r390 math::mul { in0 = w->o; };\nnode r391 math::mul { in0 = w->o; };\nnode r392 math::mul { in0 = w->o; };\nnode r393 math::mul { in0 = w->o; };\nnode r394 math::mul { in0 = w->o; };\nnode r395 math::mul { in0 = w->o; };\nnode r396 math::mul { in0 = w->o; };\nnode r397 math::mul { in0 = w->o; };\nnode r398 math::mul { in0 = w->o; };\nnode r399 math::mul { in0 = w->o; };\nnode r400 math::mul { in0 = w->o; };\nnode r401 math::mul { in0 = w->o; };\nnode r402 math::mul { in0 = w->o; };\nnode r403 math::mul { in0 = w->o; };\nnode r404 math::mul { in0 = w->o; };\nnode r405 math::mul { in0 = w->o; };\nnode r406 math::mul { in0 = w->o; };\nnode r407 math::mul { in0 = w->o; };\nnode r408 math::mul { in0 = w->o; };\nnode r409 math::mul { in0 = w->o; };\nnode r410 math::mul { in0 = w->o; };\nnode r411 math::mul { in0 = w->o; };\nnode r412 math::mul { in0 = w->o; };\nnode r413 math::mul { in0 = w->o; };\nnode r414 math::mul { in0 = w->o; };\nnode r415 math::mul { in0 = w->o; };\nnode r416 math::mul { in0 = w->o; };\nnode r417 math::mul { in0 = w->o; };\nnode r418 math::mul { in0 = w->o; };\nnode r419 math::mul { in0 = w->o; };\nnode r420 math::mul { in0 = w->o; };\nnode r421 math::mul { in0 = w->o; };\nnode r422 math::mul { in0 = w->o; };\nnode r423 math::mul { in0 = w->o; };\nnode r424 math::mul { in0 = w->o; };\nnode r425 math::mul { in0 = w->o; };\nnode r426 math::mul { in0 = w->o; };\nnode r427 math::mul { in0 = w->o; };\nnode r428 math::mul { in0 = w->o; };\nnode r429 math::mul { in0 = w->o; };\nnode r430 math::mul { in0 = w->o; };\nnode r431 math::mul { in0 = w->o; };\nnode r432 math::mul { in0 = w->o; };\nnode r433 math::mul { in0 = w->o; };\nnode r434 math::mul { in0 = w->o; };\nnode r435 math::mul { in0 = w->o; };\nnode r436 math::mul { in0 = w->o; };\nnode r437 math::mul { in0 = w->o; };\nnode r438 math::mul { in0 = w->o; };\nnode r439 math::mul { in0 = w->o; };\nnode r440 math::mul { in0 = w->o; };\nnode r441 math::mul { in0 = w->o; };\nnode r442 math::mul { in0 = w->o; };\nnode r443 math::mul { in0 = w->o; };\nnode r444 math::mul { in0 = w->o; };\nnode r445 math::mul { in0 = w->o; };\nnode r446 math::mul { in0 = w->o; };\nnode r447 math::mul { in0 = w->o; };\nnode r448 math::mul { in0 = w->o; };\nnode r449 math::mul { in0 = w->o; };\nnode r450 math::mul { in0 = w->o; };\nnode r451 math::mul { in0 = w->o; };\nnode r452 math::mul { in0 = w->o; };\nnode r453 math::mul { in0 = w->o; };\nnode r454 math::mul { in0 = w->o; };\nnode r455 math::mul { in0 = w->o; };\nnode r456 math::mul { in0 = w->o; };\nnode r457 math::mul { in0 = w->o; };\nnode r458 math::mul { in0 = w->o; };\nnode r459 math::mul { in0 = w->o; };\nnode r460 math::mul { in0 = w->o; };\nnode r461 math::mul { in0 = w->o; };\nnode r462 math::mul { in0 = w->o; };\nnode r463 math::mul { in0 = w->o; };\nnode r464 math::mul { in0 = w->o; };\nnode r465 math::mul { in0 = w->o; };\nnode r466 math::mul { in0 = w->o; };\nnode r467 math::mul { in0 = w->o; };\nnode r468 math::mul { in0 = w->o; };\nnode r469 math::mul { in0 = w->o; };\nnode r470 math::mul { in0 = w->o; };\nnode r471 math::mul { in0 = w->o; };\nnode r472 math::mul { in0 = w->o; };\nnode r473 math::mul { in0 = w->o; };\nnode r474 math::mul { in0 = w->o; };\nnode r475 math::mul { in0 = w->o; };\nnode r476 math::mul { in0 = w->o; };\nnode r477 math::mul { in0 = w->o; };\nnode r478 math::mul { in0 = w->o; };\nnode r479 math::mul { in0 = w->o; };\nnode r480 math::mul { in0 = w->o; };\nnode r481 math::mul { in0 = w->o; };\nnode r482 math::mul { in0 = w->o; };\nnode r483 math::mul { in0 = w->o; };\nnode r484 math::mul { in0 = w->o; };\nnode r485 math::mul { in0 = w->o; };\nnode r486 math::mul { in0 = w->o; };\nnode r487 math::mul { in0 = w->o; };\nnode r488 math::mul { in0 = w->o; };\nnode r489 math::mul { in0 = w->o; };\nnode r490 math::mul { in0 = w->o; };\nnode r491 math::mul { in0 = w->o; };\nnode r492 math::mul { in0 = w->o; };\nnode r493 math::mul { in0 = w->o; };\nnode r494 math::mul { in0 = w->o; };\nnode r495 math::mul { in0 = w->o; };\nnode r496 math::mul { in0 = w->o; };\nnode r497 math::mul { in0 = w->o; };\nnode r498 math::mul { in0 = w->o; };\nnode r499 math::mul { in0 = w->o; };\nnode r500 math::mul { in0 = w->o; };\nnode r501 math::mul { in0 = w->o; };\nnode r502 math::mul { in0 = w->o; };\nnode r503 math::mul { in0 = w->o; };\nnode r504 math::mul { in0 = w->o; };\nnode r505 math::mul { in0 = w->o; };\nnode r506 math::mul { in0 = w->o; };\nnode r507 math::mul { in0 = w->o; };\nnode r508 math::mul { in0 = w->o; };\nnode r509 math::mul { in0 = w->o; };\nnode r510 math::mul { in0 = w->o; };\nnode r511 math::mul { in0 = w->o; };\nnode r512 math::mul { in0 = w->o; };\nnode r513 math::mul { in0 = w->o; };\nnode r514 math::mul { in0 = w->o; };\nnode r515 math::mul { in0 = w->o; };\nnode r516 math::mul { in0 = w->o; };\nnode r517 math::mul { in0 = w->o; };\nnode r518 math::mul { in0 = w->o; };\nnode r519 math::mul { in0 = w->o; };\nnode r520 math::mul { in0 = w->o; };\nnode r521 math::mul { in0 = w->o; };\nnode r522 math::mul { in0 = w->o; };\nnode r523 math::mul { in0 = w->o; };\nnode r524 math::mul { in0 = w->o; };\nnode r525 math::mul { in0 = w->o; };\nnode r526 math::mul { in0 = w->o; };\nnode r527 math::mul { in0 = w->o; };\nnode r528 math::mul { in0 = w->o; };\nnode r529 math::mul { in0 = w->o; };\nnode r530 math::mul { in0 = w->o; };\nnode r531 math::mul { in0 = w->o; };\nnode r532 math::mul { in0 = w->o; };\nnode r533 math::mul { in0 = w->o; };\nnode r534 math::mul { in0 = w->o; };\nnode r535 math::mul { in0 = w->o; };\nnode r536 math::mul { in0 = w->o; };\nnode r537 math::mul { in0 = w->o; };\nnode r538 math::mul { in0 = w->o; };\nnode r539 math::mul { in0 = w->o; };\nnode r540 math::mul { in0 = w->o; };\nnode r541 math::mul { in0 = w->o; };\nnode r542 math::mul { in0 = w->o; };\nnode r543 math::mul { in0 = w->o; };\nnode r544 math::mul { in0 = w->o; };\nnode r545 math::mul { in0 = w->o; };\nnode r546 math::mul { in0 = w->o; };\nnode r547 math::mul { in0 = w->o; };\nnode r548 math::mul { in0 = w->o; };\nnode r549 math::mul { in0 = w->o; };\nnode r550 math::mul { in0 = w->o; };\nnode r551 math::mul { in0 = w->o; };\nnode r552 math::mul { in0 = w->o; };\nnode r553 math::mul { in0 = w->o; };\nnode r554 math::mul { in0 = w->o; };\nnode r555 math::mul { in0 = w->o; };\nnode r556 math::mul { in0 = w->o; };\nnode r557 math::mul { in0 = w->o; };\nnode r558 math::mul { in0 = w->o; };\nnode r559 math::mul { in0 = w->o; };\nnode r560 math::mul { in0 = w->o; };\nnode r561 math::mul { in0 = w->o; };\nnode r562 math::mul { in0 = w->o; };\nnode r563 math::mul { in0 = w->o; };\nnode r564 math::mul { in0 = w->o; };\nnode r565 math::mul { in0 = w->o; };\nnode r566 math::mul { in0 = w->o; };\nnode r567 math::mul { in0 = w->o; };\nnode r568 math::mul { in0 = w->o; };\nnode r569 math::mul { in0 = w->o; };\nnode r570 math::mul { in0 = w->o; };\nnode r571 math::mul { in0 = w->o; };\nnode r572 math::mul { in0 = w->o; };\nnode r573 math::mul { in0 = w->o; };\nnode r574 math::mul { in0 = w->o; };\nnode r575 math::mul { in0 = w->o; };\nnode r576 math::mul { in0 = w->o; };\nnode r577 math::mul { in0 = w->o; };\nnode r578 math::mul { in0 = w->o; };\nnode r579 math::mul { in0 = w->o; };\nnode r580 math::mul { in0 = w->o; };\nnode r581 math::mul { in0 = w->o; };\nnode r582 math::mul { in0 = w->o; };\nnode r583 math::mul { in0 = w->o; };\nnode r584 math::mul { in0 = w->o; };\nnode r585 math::mul { in0 = w->o; };\nnode r586 math::mul { in0 = w->o; };\nnode r587 math::mul { in0 = w->o; };\nnode r588 math::mul { in0 = w->o; };\nnode r589 math::mul { in0 = w->o; };\nnode r590 math::mul { in0 = w->o; };\nnode r591 math::mul { in0 = w->o; };\nnode r592 math::mul { in0 = w->o; };\nnode r593 math::mul { in0 = w->o; };\nnode r594 math::mul { in0 = w->o; };\nnode r595 math::mul { in0 = w->o; };\nnode r596 math::mul { in0 = w->o; };\nnode r597 math::mul { in0 = w->o; };\nnode r598 math::mul { in0 = w->o; };\nnode r599 math::mul { in0 = w->o; };\nnode r600 math::mul { in0 = w->o; };\nnode r601 math::mul { in0 = w->o; };\nnode r602 math::mul { in0 = w->o; };\nnode r603 math::mul { in0 = w->o; };\nnode r604 math::mul { in0 = w->o; };\nnode r605 math::mul { in0 = w->o; };\nnode r606 math::mul { in0 = w->o; };\nnode r607 math::mul { in0 = w->o; };\nnode r608 math::mul { in0 = w->o; };\nnode r609 math::mul { in0 = w->o; };\nnode r610 math::mul { in0 = w->o; };\nnode r611 math::mul { in0 = w->o; };\nnode r612 math::mul { in0 = w->o; };\nnode r613 math::mul { in0 = w->o; };\nnode r614 math::mul { in0 = w->o; };\nnode r615 math::mul { in0 = w->o; };\nnode r616 math::mul { in0 = w->o; };\nnode r617 math::mul { in0 = w->o; };\nnode r618 math::mul { in0 = w->o; };\nnode r619 math::mul { in0 = w->o; };\nnode r620 math::mul { in0 = w->o; };\nnode r621 math::mul { in0 = w->o; };\nnode r622 math::mul { in0 = w->o; };\nnode r623 math::mul { in0 = w->o; };\nnode r624 math::mul { in0 = w->o; };\nnode r625 math::mul { in0 = w->o; };\nnode r626 math::mul { in0 = w->o; };\nnode r627 math::mul { in0 = w->o; };\nnode r628 math::mul { in0 = w->o; };\nnode r629 math::mul { in0 = w->o; };\nnode r630 math::mul { in0 = w->o; };\nnode r631 math::mul { in0 = w->o; };\nnode r632 math::mul { in0 = w->o; };\nnode r633 math::mul { in0 = w->o; };\nnode r634 math::mul { in0 = w->o; };\nnode r635 math::mul { in0 = w->o; };\nnode r636 math::mul { in0 = w->o; };\nnode r637 math::mul { in0 = w->o; };\nnode r638 math::mul { in0 = w->o; };\nnode r639 math::mul { in0 = w->o; };\nnode r640 math::mul { in0 = w->o; };\nnode r641 math::mul { in0 = w->o; };\nnode r642 math::mul { in0 = w->o; };\nnode r643 math::mul { in0 = w->o; };\nnode r644 math::mul { in0 = w->o; };\nnode r645 math::mul { in0 = w->o; };\nnode r646 math::mul { in0 = w->o; };\nnode r647 math::mul { in0 = w->o; };\nnode r648 math::mul { in0 = w->o; };\nnode r649 math::mul { in0 = w->o; };\nnode r650 math::mul { in0 = w->o; };\nnode r651 math::mul { in0 = w->o; };\nnode r652 math::mul { in0 = w->o; };\nnode r653 math::mul { in0 = w->o; };\nnode r654 math::mul { in0 = w->o; };\nnode r655 math::mul { in0 = w->o; };\nnode r656 math::mul { in0 = w->o; };\nnode r657 math::mul { in0 = w->o; };\nnode r658 math::mul { in0 = w->o; };\nnode r659 math::mul { in0 = w->o; };\nnode r660 math::mul { in0 = w->o; };\nnode r661 math::mul { in0 = w->o; };\nnode r662 math::mul { in0 = w->o; };\nnode r663 math::mul { in0 = w->o; };\nnode r664 math::mul { in0 = w->o; };\nnode r665 math::mul { in0 = w->o; };\nnode r666 math::mul { in0 = w->o; };\nnode r667 math::mul { in0 = w->o; };\nnode r668 math::mul { in0 = w->o; };\nnode r669 math::mul { in0 = w->o; };\nnode r670 math::mul { in0 = w->o; };\nnode r671 math::mul { in0 = w->o; };\nnode r672 math::mul { in0 = w->o; };\nnode r673 math::mul { in0 = w->o; };\nnode r674 math::mul { in0 = w->o; };\nnode r675 math::mul { in0 = w->o; };\nnode r676 math::mul { in0 = w->o; };\nnode r677 math::mul { in0 = w->o; };\nnode r678 math::mul { in0 = w->o; };\nnode r679 math::mul { in0 = w->o; };\nnode r680 math::mul { in0 = w->o; };\nnode r681 math::mul { in0 = w->o; };\nnode r682 math::mul { in0 = w->o; };\nnode r683 math::mul { in0 = w->o; };\nnode r684 math::mul { in0 = w->o; };\nnode r685 math::mul { in0 = w->o; };\nnode r686 math::mul { in0 = w->o; };\nnode r687 math::mul { in0 = w->o; };\nnode r688 math::mul { in0 = w->o; };\nnode r689 math::mul { in0 = w->o; };\nnode r690 math::mul { in0 = w->o; };\nnode r691 math::mul { in0 = w->o; };\nnode r692 math::mul { in0 = w->o; };\nnode r693 math::mul { in0 = w->o; };\nnode r694 math::mul { in0 = w->o; };\nnode r695 math::mul { in0 = w->o; };\nnode r696 math::mul { in0 = w->o; };\nnode r697 math::mul { in0 = w->o; };\nnode r698 math::mul { in0 = w->o; };\nnode r699 math::mul { in0 = w->o; };\nnode r700 math::mul { in0 = w->o; };\nnode r701 math::mul { in0 = w->o; };\nnode r702 math::mul { in0 = w->o; };\nnode r703 math::mul { in0 = w->o; };\nnode r704 math::mul { in0 = w->o; };\nnode r705 math::mul { in0 = w->o; };\nnode r706 math::mul { in0 = w->o; };\nnode r707 math::mul { in0 = w->o; };\nnode r708 math::mul { in0 = w->o; };\nnode r709 math::mul { in0 = w->o; };\nnode r710 math::mul { in0 = w->o; };\nnode r711 math::mul { in0 = w->o; };\nnode r712 math::mul { in0 = w->o; };\nnode r713 math::mul { in0 = w->o; };\nnode r714 math::mul { in0 = w->o; };\nnode r715 math::mul { in0 = w->o; };\nnode r716 math::mul { in0 = w->o; };\nnode r717 math::mul { in0 = w->o; };\nnode r718 math::mul { in0 = w->o; };\nnode r719 math::mul { in0 = w->o; };\nnode r720 math::mul { in0 = w->o; };\nnode r721 math::mul { in0 = w->o; };\nnode r722 math::mul { in0 = w->o; };\nnode r723 math::mul { in0 = w->o; };\nnode r724 math::mul { in0 = w->o; };\nnode r725 math::mul { in0 = w->o; };\nnode r726 math::mul { in0 = w->o; };\nnode r727 math::mul { in0 = w->o; };\nnode r728 math::mul { in0 = w->o; };\nnode r729 math::mul { in0 = w->o; };\nnode r730 math::mul { in0 = w->o; };\nnode r731 math::mul { in0 = w->o; };\nnode r732 math::mul { in0 = w->o; };\nnode r733 math::mul { in0 = w->o; };\nnode r734 math::mul { in0 = w->o; };\nnode r735 math::mul { in0 = w->o; };\nnode r736 math::mul { in0 = w->o; };\nnode r737 math::mul { in0 = w->o; };\nnode r738 math::mul { in0 = w->o; };\nnode r739 math::mul { in0 = w->o; };\nnode r740 math::mul { in0 = w->o; };\nnode r741 math::mul { in0 = w->o; };\nnode r742 math::mul { in0 = w->o; };\nnode r743 math::mul { in0 = w->o; };\nnode r744 math::mul { in0 = w->o; };\nnode r745 math::mul { in0 = w->o; };\nnode r746 math::mul { in0 = w->o; };\nnode r747 math::mul { in0 = w->o; };\nnode r748 math::mul { in0 = w->o; };\nnode r749 math::mul { in0 = w->o; };\nnode r750 math::mul { in0 = w->o; };\nnode r751 math::mul { in0 = w->o; };\nnode r752 math::mul { in0 = w->o; };\nnode r753 math::mul { in0 = w->o; };\nnode r754 math::mul { in0 = w->o; };\nnode r755 math::mul { in0 = w->o; };\nnode r756 math::mul { in0 = w->o; };\nnode r757 math::mul { in0 = w->o; };\nnode r758 math::mul { in0 = w->o; };\nnode r759 math::mul { in0 = w->o; };\nnode r760 math::mul { in0 = w->o; };\nnode r761 math::mul { in0 = w->o; };\nnode r762 math::mul { in0 = w->o; };\nnode r763 math::mul { in0 = w->o; };\nnode r764 math::mul { in0 = w->o; };\nnode r765 math::mul { in0 = w->o; };\nnode r766 math::mul { in0 = w->o; };\nnode r767 math::mul { in0 = w->o; };\nnode r768 math::mul { in0 = w->o; };\nnode r769 math::mul { in0 = w->o; };\nnode r770 math::mul { in0 = w->o; };\nnode r771 math::mul { in0 = w->o; };\nnode r772 math::mul { in0 = w->o; };\nnode r773 math::mul { in0 = w->o; };\nnode r774 math::mul { in0 = w->o; };\nnode r775 math::mul { in0 = w->o; };\nnode r776 math::mul { in0 = w->o; };\nnode r777 math::mul { in0 = w->o; };\nnode r778 math::mul { in0 = w->o; };\nnode r779 math::mul { in0 = w->o; };\nnode r780 math::mul { in0 = w->o; };\nnode r781 math::mul { in0 = w->o; };\nnode r782 math::mul { in0 = w->o; };\nnode r783 math::mul { in0 = w->o; };\nnode r784 math::mul { in0 = w->o; };\nnode r785 math::mul { in0 = w->o; };\nnode r786 math::mul { in0 = w->o; };\nnode r787 math::mul { in0 = w->o; };\nnode r788 math::mul { in0 = w->o; };\nnode r789 math::mul { in0 = w->o; };\nnode r790 math::mul { in0 = w->o; };\nnode r791 math::mul { in0 = w->o; };\nnode r792 math::mul { in0 = w->o; };\nnode r793 math::mul { in0 = w->o; };\nnode r794 math::mul { in0 = w->o; };\nnode r795 math::mul { in0 = w->o; };\nnode r796 math::mul { in0 = w->o; };\nnode r797 math::mul { in0 = w->o; };\nnode r798 math::mul { in0 = w->o; };\nnode r799 math::mul { in0 = w->o; };\n",
      "the patch written out is more than 200000 tokens", 488 },
    { "a wide port read many times in one node",
      "template wide { node m math::mul { in0 = 1; }; port o = m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out; };\nnode w wide { };\nnode r math::mul { in0 = w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o; };\n",
      "the patch written out is more than 200000 tokens", 3 },
    { "`template' with no block, before an array",
      "template t;\nnode o[2] osc::simple { freq = 440; };\n"
      "node m math::mul { in0 = o[0]->out; in1 = 1; };\n",
      "a template is `template NAME", 1 },
    { "a port with a bracket that is no element",
      "template t { node m math::mul { in0 = 1; }; port p = [] + ; };\nnode u t { };\n",
      "`[]' is outside an array node", 1 },
    { "an error in an expansion names the use",
      "node v voice { note = 1; trigger = 1; attack = 5 + ; };\n",
      "in `v', a use of template `voice'", 1 },
};

static void
refusalsSay (void)
{
    for (const Refusal &r : refusals)
    {
        const string head = string("name \"t\";") + VOICE;
        const int base = (int)std::count(head.begin(), head.end(), '\n');
        const string text = head + r.text +
                            "node ionode { channels = 1; out0 = 0; };\nio ionode;\n";
        vector<thLexToken> tokens;
        vector<std::pair<int, string>> said;

        thLexString(text, tokens);

        const bool parsed = thDspCheck(tokens, [&](int line, const string &msg) {
            said.push_back(std::make_pair(line, msg));
        });
        bool found = false;
        string all;

        for (const auto &s : said)
        {
            found = found || (s.second.find(r.says) != string::npos && s.first == base + r.line);
            all += "line " + std::to_string(s.first) + ": " + s.second + "; ";
        }

        report(!parsed && found, string("refused: ") + r.what,
               found ? "" : "want line " + std::to_string(base + r.line) + " `" + r.says +
                            "', got " + (all.empty() ? "nothing" : all));
    }
}

typedef vector<thLexToken> Tokens;

static bool
punct (const thLexToken &t, const char *p)
{
    return t.kind == thLexToken::PUNCT && t.text == p;
}

/* Each top-level statement's [b, e). */
static vector<std::pair<size_t, size_t> >
statementsOf (const Tokens &t)
{
    vector<std::pair<size_t, size_t> > out;
    int depth = 0;
    size_t b = 0;

    for (size_t k = 0; k < t.size() && t[k].kind != thLexToken::END; k++)
    {
        if (punct(t[k], "{"))
            depth++;
        else if (punct(t[k], "}"))
            depth--;
        else if (punct(t[k], ";") && depth == 0)
        {
            out.push_back(std::make_pair(b, k + 1));
            b = k + 1;
        }
    }

    return out;
}

/* A patch's top-level node names, arrays' too. */
static std::set<string>
nodeNames (const Tokens &t)
{
    std::set<string> names;

    for (const auto &st : statementsOf(t))
        if (t[st.first].kind == thLexToken::WORD && t[st.first].text == "node" &&
            st.first + 1 < st.second)
            names.insert(t[st.first + 1].text);

    return names;
}

/* Every node renamed, its name written backwards, so the order names sort
   in changes too. */
static string
renamed (const Tokens &t)
{
    const std::set<string> names = nodeNames(t);
    Tokens out(t);

    for (size_t k = 0; k < out.size(); k++)
    {
        if (out[k].kind != thLexToken::WORD || !names.count(out[k].text))
            continue;

        const bool named = k > 0 && out[k - 1].kind == thLexToken::WORD &&
                           (out[k - 1].text == "node" || out[k - 1].text == "io");
        const bool read = k + 1 < out.size() &&
                          (punct(out[k + 1], "->") || punct(out[k + 1], "["));

        if (named || read)
            out[k].text = "r_" + string(out[k].text.rbegin(), out[k].text.rend());
    }

    return dspSpell(out, false);
}

static string librariesPasted (const string &text);

/* `pick' pulled out of `t' into a template, used once as `xt'; empty if
   the pieces cannot go into one. With `knobs', each control the pieces
   read goes into the template with them, its declaration the knob's, and
   the use leaves it unbound; else each is bound to the patch's. One that
   another template declares too stays: the patch's line is what settles
   which of them holds. */
static string
extracted (const Tokens &t, const std::set<string> &pick, bool knobs, string &use)
{
    const auto sts = statementsOf(t);
    vector<string> params;
    std::map<string, string> bindOf;      /* binding text -> parameter      */
    vector<std::pair<string, Tokens> > binds;
    vector<std::pair<string, Tokens> > ports;
    std::map<string, string> portOf;      /* `X->a' -> port                 */
    Tokens body, rest;
    bool placed = false;
    std::set<string> taken;

    use = "xt";
    while (nodeNames(t).count(use))
        use += "x";

    /* A read's parameter is named apart from every control the patch has. */
    for (size_t k = 0; k + 1 < t.size(); k++)
        if (punct(t[k], "@") && t[k + 1].kind == thLexToken::WORD)
            taken.insert(t[k + 1].text);

    const auto bind = [&](const Tokens &v, const string &name) {
        string key;

        for (const thLexToken &x : v)
            key += x.text + " ";
        if (!bindOf.count(key))
        {
            bindOf[key] = name;
            binds.push_back(std::make_pair(name, v));
        }
        return bindOf[key];
    };

    for (const auto &st : sts)
    {
        const bool mine = t[st.first].text == "node" && st.first + 1 < st.second &&
                          pick.count(t[st.first + 1].text);

        for (size_t k = st.first; k < st.second; k++)
        {
            const thLexToken &x = t[k];

            if (mine)
            {
                if (punct(x, "@") && k + 1 < st.second &&
                    t[k + 1].kind == thLexToken::WORD)
                {
                    const string c = t[k + 1].text;

                    if (k + 2 < st.second && t[k + 2].kind == thLexToken::WORD &&
                        (t[k + 2].text == "ms" || thUnitWord(t[k + 2].text)))
                        return "";

                    Tokens v(t.begin() + k, t.begin() + k + 2);
                    const string p = bind(v, c);

                    body.push_back(x);
                    body.push_back(t[k + 1]);
                    body.back().text = p;
                    k++;
                    continue;
                }

                /* A read of a node outside: a binding. */
                size_t span = 0;

                if (x.kind == thLexToken::WORD && k + 2 < st.second &&
                    punct(t[k + 1], "->") && !pick.count(x.text))
                    span = 3;
                else if (x.kind == thLexToken::WORD && k + 5 < st.second &&
                         punct(t[k + 1], "[") && punct(t[k + 4], "->"))
                    span = 6;

                if (span)
                {
                    Tokens v(t.begin() + k, t.begin() + k + span);
                    thLexToken at = x, ref = x;
                    string name = "read" + std::to_string(binds.size());

                    while (taken.count(name))
                        name += "_x";
                    taken.insert(name);

                    const string p = bind(v, name);

                    at.kind = thLexToken::PUNCT;
                    at.text = "@";
                    ref.text = p;
                    body.push_back(at);
                    body.push_back(ref);
                    k += span - 1;
                    continue;
                }

                body.push_back(x);
                continue;
            }

            /* A read of a picked node from outside: a port. */
            if (x.kind == thLexToken::WORD && pick.count(x.text) && k + 2 < st.second &&
                punct(t[k + 1], "->") && !(k > 0 && t[k - 1].text == "node"))
            {
                const string key = x.text + "->" + t[k + 2].text;

                if (!portOf.count(key))
                {
                    portOf[key] = "p" + std::to_string(ports.size());
                    ports.push_back(std::make_pair(portOf[key],
                                                   Tokens(t.begin() + k, t.begin() + k + 3)));
                }

                thLexToken u = x, port = t[k + 2];

                u.text = use;
                port.text = portOf[key];
                rest.push_back(u);
                rest.push_back(t[k + 1]);
                rest.push_back(port);
                k += 2;
                continue;
            }

            rest.push_back(x);
        }

        if (mine && !placed)
        {
            placed = true;
            thLexToken mark;

            mark.kind = thLexToken::WORD;
            mark.text = "\x01use";
            rest.push_back(mark);
        }
    }

    /* A control's declaration, `@c = ...;' and `@c.f = ...;', as statements. */
    std::map<string, vector<Tokens> > declared;

    for (const auto &st : sts)
        if (punct(t[st.first], "@") && st.first + 1 < st.second)
            declared[t[st.first + 1].text].push_back(
                Tokens(t.begin() + st.first, t.begin() + st.second));

    std::set<string> moved, templates;

    if (knobs)
    {
        Tokens all;
        int depth = 0;

        thLexString(librariesPasted(dspSpell(t, false)), all);
        for (size_t k = 0; k + 2 < all.size(); k++)
        {
            depth += punct(all[k], "{") - punct(all[k], "}");
            if (depth > 0 && punct(all[k], "@") && punct(all[k + 2], "="))
                templates.insert(all[k + 1].text);
        }

        for (const auto &b : binds)
            if (b.second.size() == 2 && punct(b.second[0], "@") &&
                b.second[1].text == b.first && declared.count(b.first) &&
                !templates.count(b.first) && punct(declared[b.first][0][2], "="))
                moved.insert(b.first);
    }

    string tpl = "template xt_t {\n";

    for (const auto &b : binds)
        if (moved.count(b.first))
            for (const Tokens &d : declared[b.first])
                tpl += dspSpell(d, false);
        else
            tpl += "@" + b.first + ";\n";
    tpl += dspSpell(body, false);
    for (const auto &p : ports)
        tpl += "port " + p.first + " = " + dspSpell(p.second, false) + ";\n";
    tpl += "};\n";

    string u = "node " + use + " xt_t {\n";

    for (const auto &b : binds)
    {
        if (moved.count(b.first))
            continue;

        string v = dspSpell(b.second, false);

        v.pop_back();
        u += b.first + " = " + v + ";\n";
    }
    u += "};\n";

    /* The moved controls' own lines go with them. */
    Tokens kept;

    for (size_t k = 0; k < rest.size();)
    {
        size_t e = k;

        while (e < rest.size() && !punct(rest[e], ";") && !(rest[e].text == "\x01use"))
            e++;
        if (e < rest.size() && punct(rest[e], ";"))
            e++;
        if (!(punct(rest[k], "@") && k + 1 < rest.size() && moved.count(rest[k + 1].text) &&
              (k == 0 || punct(rest[k - 1], ";") || punct(rest[k - 1], "}"))))
            kept.insert(kept.end(), rest.begin() + k, rest.begin() + std::max(e, k + 1));
        k = std::max(e, k + 1);
    }

    /* The template after the file's `use' lines, which come before it. */
    size_t cut = 0;
    int depth = 0;

    for (size_t k = 0; k < kept.size(); k++)
    {
        if (depth == 0 && kept[k].kind == thLexToken::WORD && kept[k].text == "use" &&
            (k == 0 || punct(kept[k - 1], ";") || punct(kept[k - 1], "}")))
        {
            size_t e = k;

            while (e < kept.size() && !punct(kept[e], ";"))
                e++;
            cut = std::min(e + 1, kept.size());
        }
        depth += punct(kept[k], "{") - punct(kept[k], "}");
    }

    const string head = dspSpell(Tokens(kept.begin(), kept.begin() + cut), false);
    const string out = dspSpell(Tokens(kept.begin() + cut, kept.end()), false);
    const size_t at = out.find("\x01use");

    if (at == string::npos)
        return "";

    return head + tpl + out.substr(0, at) + u + out.substr(at + 4);
}

static bool
readText (const char *file, string &out)
{
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;

    text << in.rdbuf();
    out = text.str();

    return in.good() || in.eof();
}

static bool
isEffect (const string &plugins, const string &text)
{
    thSynth synth(plugins, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
    thSynthTree *tree = synth.parseTreeText("templatecheck.dsp", text);
    const bool effect = tree == NULL || tree->takesInput();

    delete tree;

    return effect;
}

static string pasted (const string &text, const string &name, const string &lib);
static string warnings (const string &plugins, const string &text, bool placed);

/* The `use' statements of `t', each a span of the text, in order. */
static vector<std::pair<size_t, size_t> >
useSpans (const Tokens &t)
{
    vector<std::pair<size_t, size_t> > out;

    for (size_t k = 0; k + 2 < t.size(); k++)
        if (t[k].kind == thLexToken::WORD && t[k].text == "use" &&
            t[k + 1].kind == thLexToken::STRING && punct(t[k + 2], ";") &&
            (k == 0 || punct(t[k - 1], ";")))
            out.push_back(std::make_pair(t[k].off, t[k + 2].end));
    return out;
}

/* `text' with its libraries pasted in place of its first `use', each
   after the ones it uses and each once, as the loader loads them, and
   every `use' gone. */
static string
librariesPasted (const string &text)
{
    std::set<string> pasted;
    std::function<string (const string &)> paste = [&](const string &name) {
        string lib, why, out;
        Tokens t;

        if (!pasted.insert(name).second || !thTemplateLibrary(name, lib, why) ||
            !thLexString(lib, t))
            return out;
        for (const string &dep : thTemplateUses(t))
            out += paste(dep);

        const auto spans = useSpans(t);

        for (size_t k = spans.size(); k-- > 0;)
            lib.erase(spans[k].first, spans[k].second - spans[k].first);
        return out + lib + "\n";
    };
    Tokens t;

    thLexString(text, t);

    const auto spans = useSpans(t);
    string all, out = text;

    for (const string &name : thTemplateUses(t))
        all += paste(name);
    for (size_t k = spans.size(); k-- > 0;)
        out.replace(spans[k].first, spans[k].second - spans[k].first, k == 0 ? all : "");
    return out;
}

/* The corpus: renaming and extraction against each file as written, and
   each one using a library against it pasted in. */
static void
corpus (const string &plugins, int argc, char **argv, int first)
{
    int files = 0, extractions = 0, skipped = 0, pastedTwins = 0;

    for (int i = first; i < argc; i++)
    {
        string text;
        Tokens tokens;
        uint64_t want = 0, got = 0;

        if (!readText(argv[i], text) || text.empty() || !thLexString(text, tokens))
        {
            report(false, argv[i], "does not read");
            continue;
        }
        if (isEffect(plugins, text) || !render(plugins, text, want))
            continue;

        files++;

        const string spelled = dspSpell(tokens, false);
        const string ownControls = controls(plugins, text);

        if (!render(plugins, spelled, got) || got != want)
        {
            report(false, string(argv[i]) + ": written back out", "plays differently");
            continue;
        }

        /* As dspexpand prints it: a patch of its own, playing the same. */
        {
            Tokens expanded = tokens;
            string why;
            thLexToken bad;

            if (!thExpandTemplates(expanded, why, bad) ||
                !render(plugins, dspSpell(expanded, true), got) || got != want)
                report(false, string(argv[i]) + ": expanded and printed",
                       why.empty() ? "plays differently" : why);
        }

        /* A patch using a library is the patch with it pasted in. */
        if (!thTemplateUses(tokens).empty())
        {
            const string twin = librariesPasted(text);
            Tokens again;

            thLexString(twin, again);
            if (!thTemplateUses(again).empty())
                report(false, string(argv[i]) + ": its libraries pasted in",
                       "a `use' is left in the twin");
            else if (!render(plugins, twin, got) || got != want ||
                controls(plugins, twin) != ownControls ||
                warnings(plugins, twin, false) != warnings(plugins, text, false))
                report(false, string(argv[i]) + ": its libraries pasted in",
                       "plays or shows differently");
            else
                pastedTwins++;
        }

        const string r = renamed(tokens);

        if (!render(plugins, r, got) || got != want)
            report(false, string(argv[i]) + ": every node renamed", "plays differently");
        else if (controls(plugins, r) != ownControls)
            report(false, string(argv[i]) + ": every node renamed",
                   "shows differently:\n" + controls(plugins, r) + "  against\n" +
                   ownControls);

        /* Candidates: plugin nodes outside arrays, with no `[' of their own;
           not a use of a template, which a template cannot hold. */
        const auto sts = statementsOf(tokens);
        vector<string> nodes;
        std::map<string, std::set<string> > near;

        for (const auto &st : sts)
        {
            if (tokens[st.first].text != "node" || st.first + 3 >= st.second ||
                punct(tokens[st.first + 2], "[") || punct(tokens[st.first + 2], "{") ||
                !punct(tokens[st.first + 3], "::"))
                continue;

            bool bracket = false;

            for (size_t k = st.first; k < st.second; k++)
                bracket = bracket || punct(tokens[k], "[");
            if (!bracket)
                nodes.push_back(tokens[st.first + 1].text);
        }

        for (const auto &st : sts)
            if (tokens[st.first].text == "node" && st.first + 1 < st.second)
                for (size_t k = st.first; k + 1 < st.second; k++)
                    if (tokens[k].kind == thLexToken::WORD && punct(tokens[k + 1], "->"))
                    {
                        near[tokens[st.first + 1].text].insert(tokens[k].text);
                        near[tokens[k].text].insert(tokens[st.first + 1].text);
                    }

        if (nodes.empty())
            continue;

        /* The same picks wherever the tree is. */
        const string path = argv[i];
        std::mt19937 dice((uint32_t)std::hash<string>()(path.substr(path.rfind('/') + 1)));

        for (int n = 0; n < 4; n++)
        {
            std::set<string> pick;
            const size_t size = 1 + dice() % 4;

            pick.insert(nodes[dice() % nodes.size()]);
            for (int tries = 0; pick.size() < size && tries < 20; tries++)
            {
                vector<string> grow;

                for (const string &p : pick)
                    for (const string &q : near[p])
                        if (!pick.count(q) &&
                            std::find(nodes.begin(), nodes.end(), q) != nodes.end())
                            grow.push_back(q);
                if (grow.empty())
                    break;
                pick.insert(grow[dice() % grow.size()]);
            }

            string use;
            const string x = extracted(tokens, pick, n % 2 == 1, use);

            if (x.empty())
            {
                skipped++;
                continue;
            }

            extractions++;

            string names;

            for (const string &p : pick)
                names += " " + p;

            if (!render(plugins, x, got) || got != want ||
                controls(plugins, x) != ownControls ||
                graph(plugins, x, use + ".") != graph(plugins, text))
                report(false, string(argv[i]) + ": pulled into a template:" + names,
                       "plays or shows differently\n" + x);
        }
    }

    report(files > 0 && extractions > 0, "the corpus",
           std::to_string(files) + " patches renamed, " + std::to_string(extractions) +
           " extractions, " + std::to_string(skipped) + " skipped, " +
           std::to_string(pastedTwins) + " against their libraries pasted in");
}

static const char *const LFO = R"(
template lfo {
    @depth = 0.5;
    @depth.widget = 1;
    @depth.min = 0;
    @depth.max = 1;
    @depth.label = "Depth";
    @rate = 5;
    @rate.widget = 1;
    @rate.min = 0.1;
    @rate.max = 20;
    @rate.label = "Rate";
    node w osc::simple { freq = @rate; amp = @depth; waveform = 0; };
    node d math::mul { in0 = w->out; in1 = 1; };
    port o = d->out;
};
)";

static const char *const EDITED = R"(
@attack = 50 ms;
@attack.label = "Atk";
@gain = 0.5;
@gain.widget = 1;
@gain.min = 0;
@gain.max = 1;
@gain.label = "Gain";
node v voice { note = ionode->note; trigger = ionode->trigger; };
node m lfo { };
node g math::mul { in0 = v->out; in1 = @gain; };
node h math::add { in0 = g->out; in1 = m->o; };
node env math::mul { in0 = h->out; in1 = 1; };
node ionode { channels = 1; out0 = env->out; play = v->play; };
io ionode;
)";

/* The lines of graph() for the nodes inside uses. */
static string
inner (const string &g)
{
    std::istringstream in(g);
    string line, out;

    while (std::getline(in, line))
        if (line.compare(0, 2, "v_") == 0 || line.compare(0, 2, "m_") == 0)
            out += line + "\n";

    return out;
}

/* Every edit the editor makes, at everything a patch with templates has
   a name for and some things it has not: either refused with no byte
   changed, or the templates as they were, byte for byte, the patch still
   loading, and no use's nodes changed but by an edit of the use. */
/* EDITED with VOICE and LFO written out by hand, laid out as a patch is,
   so the editor reads it as it reads any. */
static const char *const EDITED_TWIN = R"(name "e";
@attack = 50 ms;
@attack.widget = 1;
@attack.min = 1 ms;
@attack.max = 1000 ms;
@attack.label = "Atk";
@gain = 0.5;
@gain.widget = 1;
@gain.min = 0;
@gain.max = 1;
@gain.label = "Gain";
@depth = 0.5;
@depth.widget = 1;
@depth.min = 0;
@depth.max = 1;
@depth.label = "Depth";
@rate = 5;
@rate.widget = 1;
@rate.min = 0.1;
@rate.max = 20;
@rate.label = "Rate";
node v_freq misc::midi2freq { note = ionode->note; };
node v_osc osc::simple { freq = v_freq->out; waveform = 1; };
node v_env env::adsr { a = @attack; d = 200 ms; s = 0.5; r = 100 ms; p = 1;
                       trigger = ionode->trigger; };
node v_amp math::mul { in0 = v_osc->out; in1 = v_env->out; };
node m_w osc::simple { freq = @rate; amp = @depth; waveform = 0; };
node m_d math::mul { in0 = m_w->out; in1 = 1; };
node g math::mul { in0 = v_amp->out; in1 = @gain; };
node h math::add { in0 = g->out; in1 = m_d->out; };
node env math::mul { in0 = h->out; in1 = 1; };
node ionode { channels = 1; out0 = env->out; play = v_env->play; };
io ionode;
)";

typedef std::function<NodeEdit::Result (string &, string &)> Edit;

static const vector<string> editNodes = { "g", "h", "v", "m", "ionode", "v.env", "env",
                                          "freq", "d", "zz" };

/* Every edit the editor makes, at each of EDITED's names and some it has
   not. */
static vector<std::pair<string, Edit> >
everyEdit (void)
{
    const vector<string> &nodes = editNodes;
    const vector<string> args = { "in0", "in1", "note", "trigger", "a", "out0",
                                  "depth", "attack" };
    const vector<string> knobs = { "attack", "gain", "depth", "note", "trigger", "zz" };
    vector<std::pair<string, Edit> > edits;

    for (const string &n : nodes)
    {
        for (const string &a : args)
        {
            const string at = n + "." + a;

            edits.push_back({ "setValue " + at, [=](string &s, string &w) {
                return NodeEdit::Text::setValue(s, n, a, 0.25, w); } });
            edits.push_back({ "connect " + at + " to g->out", [=](string &s, string &w) {
                return NodeEdit::Text::connect(s, n, a, "g", "out", w); } });
            edits.push_back({ "connect " + at + " to v->out", [=](string &s, string &w) {
                return NodeEdit::Text::connect(s, n, a, "v", "out", w); } });
            edits.push_back({ "connect " + at + " to v.amp->out", [=](string &s, string &w) {
                return NodeEdit::Text::connect(s, n, a, "v.amp", "out", w); } });
            edits.push_back({ "connectControl " + at, [=](string &s, string &w) {
                return NodeEdit::Text::connectControl(s, n, a, "gain", w); } });
            edits.push_back({ "disconnect " + at, [=](string &s, string &w) {
                return NodeEdit::Text::disconnect(s, n, a, 0, w); } });
            edits.push_back({ "setExpression " + at, [=](string &s, string &w) {
                return NodeEdit::Text::setExpression(s, n, a, "1 + 2", w); } });
            for (const bool b : { true, false })
                edits.push_back({ string(b ? "setBound " : "unbind ") + at, [=](string &s, string &w) {
                    return NodeEdit::Text::setBound(s, n, a, b, 0.25, w); } });
        }

        edits.push_back({ "removeNode " + n, [=](string &s, string &w) {
            int removed = 0;
            return NodeEdit::Text::removeNode(s, n, removed, w); } });
        for (const string &to : { "zz", "env", "w" })
            edits.push_back({ "renameNode " + n + " to " + to, [=](string &s, string &w) {
                return NodeEdit::Text::renameNode(s, n, to, w); } });
        edits.push_back({ "addNode " + n, [=](string &s, string &w) {
            return NodeEdit::Text::addNode(s, n, "math::mul", w); } });
    }

    for (const string &k : knobs)
    {
        edits.push_back({ "setChanArg " + k, [=](string &s, string &w) {
            return NodeEdit::Text::setChanArg(s, k, 0.3, w); } });
        edits.push_back({ "setControlMeta " + k, [=](string &s, string &w) {
            return NodeEdit::Text::setControlMeta(s, k, 0, 2, "Lab", "", w); } });
        edits.push_back({ "removeControl " + k, [=](string &s, string &w) {
            int removed = 0;
            return NodeEdit::Text::removeControl(s, k, removed, w); } });
        edits.push_back({ "renameControl " + k, [=](string &s, string &w) {
            return NodeEdit::Text::renameControl(s, k, "zz2", w); } });
        edits.push_back({ "addControl " + k, [=](string &s, string &w) {
            return NodeEdit::Text::addControl(s, k, 0.5, 0, 1, "K", "", w); } });
    }
    edits.push_back({ "setInfo name", [](string &s, string &w) {
        return NodeEdit::Text::setInfo(s, "name", "x", w); } });

    return edits;
}

static void
editsStayOut (const string &plugins, const string &layout, const string &base,
              const vector<string> &blocks)
{
    const string before = graph(plugins, base);
    const string twin = EDITED_TWIN;

    report(graph(plugins, twin) == before, layout + "the editor's twin is the patch",
           graph(plugins, twin) + "  against\n" + before);
    const vector<string> &nodes = editNodes;
    int refused = 0, written = 0;

    for (const auto &e : everyEdit())
    {
        string text = base, why;

        const NodeEdit::Result r = e.second(text, why);

        /* The same edit on the twin, for what the templates do not touch:
           the patch's own nodes and controls, from its own nodes. */
        const bool own = e.first.find(" v") == string::npos &&
                         e.first.find(" m") == string::npos &&
                         e.first.find("attack") == string::npos &&
                         e.first.find("depth") == string::npos &&
                         e.first.find("rate") == string::npos &&
                         e.first.find("v->") == string::npos &&
                         e.first.find("v.amp") == string::npos &&
                         e.first.find("to w") == string::npos &&
                         e.first.find("to env") == string::npos &&
                         e.first.find("addNode freq") == string::npos &&
                         e.first.find("addNode d") == string::npos &&
                         e.first.find("addNode env") == string::npos;

        if (own)
        {
            string other = twin, whyOther;
            const NodeEdit::Result o = e.second(other, whyOther);

            if ((o == NodeEdit::OK) != (r == NodeEdit::OK) ||
                (r == NodeEdit::OK && graph(plugins, other) != graph(plugins, text)))
                report(false, layout + "edit: " + e.first,
                       r != NodeEdit::OK ? "refused, where the twin writes it: " + why
                       : o != NodeEdit::OK ? "written, where the twin refuses it"
                       : "written otherwise than on the twin");
        }

        if (r != NodeEdit::OK)
        {
            refused++;
            if (text != base)
                report(false, layout + "edit: " + e.first, "refused, and changed the file");
            continue;
        }

        written++;

        bool templates = true;

        for (const string &b : blocks)
            templates = templates && text.find(b) != string::npos;
        string after = graph(plugins, text);

        /* A rename renames what bindings read, so it is undone here before
           the uses' nodes are compared. */
        for (const string &n : nodes)
            for (const string &to : { "zz", "env", "w" })
                if (e.first == "renameNode " + n + " to " + to)
                {
                    string was = n;

                    std::replace(was.begin(), was.end(), '.', '_');
                    for (size_t at = 0;
                         (at = after.find("=" + to + "->", at)) != string::npos;
                         at += was.size())
                        after.replace(at + 1, to.size(), was);
                }
        const bool ofUse = e.first.find(" v.") != string::npos ||
                           e.first.find(" v ") != string::npos ||
                           e.first.find(" m.") != string::npos ||
                           e.first.find(" m ") != string::npos ||
                           e.first.compare(0, 13, "removeNode v") == 0 ||
                           e.first.compare(0, 13, "removeNode m") == 0;

        /* Without its io node no patch loads, templates or not. */
        const bool io = e.first == "removeNode ionode";
        const bool loads = after.compare(0, 4, "(doe") != 0;

        if (!templates || (!io && !loads) ||
            (!io && !ofUse && inner(after) != inner(before)))
            report(false, layout + "edit: " + e.first,
                   !templates ? "wrote into a template"
                   : after.compare(0, 4, "(doe") == 0 ? "the patch no longer loads"
                   : "changed a use's nodes:\n" + inner(after) + "  against\n" + inner(before));
    }

    report(written > 0 && refused > 0, layout + "every edit stays out of the templates",
           std::to_string(written) + " written, " + std::to_string(refused) + " refused");
}

static void
editsStayOut (const string &plugins)
{
    const string top = string("name \"e\";\n") + VOICE + LFO + EDITED;
    const string edited = EDITED, lfo = LFO;
    const size_t mid = edited.find("node m lfo");
    const string middle = string("name \"e\";\n") + VOICE + edited.substr(0, mid) +
                          "# the lfo, here\n" + lfo.substr(1) + edited.substr(mid);
    string crlf;

    for (char c : top)
        crlf += c == '\n' ? string("\r\n") : string(1, c);

    string voiceCrlf, lfoCrlf;

    for (char c : string(VOICE))
        voiceCrlf += c == '\n' ? string("\r\n") : string(1, c);
    for (char c : string(LFO))
        lfoCrlf += c == '\n' ? string("\r\n") : string(1, c);

    editsStayOut(plugins, "", top, { VOICE, LFO });
    editsStayOut(plugins, "a template mid-file: ", middle, { VOICE, lfo.substr(1) });
    editsStayOut(plugins, "CRLF: ", crlf, { voiceCrlf, lfoCrlf });

    /* A slider on a template's knob the patch has no line for: the patch
       gets one, before its first node, the template keeps its own, and the
       control its fields. */
    string text = top, why;
    NodeEdit::Result r = NodeEdit::Text::setChanArg(text, "depth", 0.3, why);
    const string shown = controls(plugins, text);
    const size_t line = text.find("@depth = 0.3;\n");

    report(r == NodeEdit::OK && text.find(LFO) != string::npos &&
           shown.find("depth = 0.3 [0, 1] label 'Depth'") != string::npos &&
           line != string::npos && line < text.find("node v voice") &&
           line > text.find(LFO),
           "a template's knob moved is written to the patch, before its nodes",
           r != NodeEdit::OK ? why : text);

    /* A label changed: only the label is the patch's. */
    text = top;
    r = NodeEdit::Text::setControlMeta(text, "depth", 0, 1, "Wobble", "", why);
    report(r == NodeEdit::OK && text.find("@depth.label = \"Wobble\";") != string::npos &&
           text.find("@depth = 0.5;\n@") == string::npos &&
           std::count(text.begin(), text.end(), '@') ==
               std::count(top.begin(), top.end(), '@') + 1,
           "a template's knob relabeled writes the label alone", r != NodeEdit::OK ? why : text);

    /* A name a knob has is not another control's to take. */
    for (const auto &e : vector<std::pair<string, std::function<NodeEdit::Result (string &, string &)> > >{
             { "renamed onto a knob's name", [](string &s, string &w) {
                 return NodeEdit::Text::renameControl(s, "gain", "attack", w); } },
             { "added with a knob's name", [](string &s, string &w) {
                 return NodeEdit::Text::addControl(s, "depth", 0.5, 0, 1, "D", "", w); } } })
    {
        text = top;
        r = e.second(text, why);
        report(r == NodeEdit::REFUSED && text == top, "a control " + e.first + " is refused",
               r == NodeEdit::OK ? "written" : "");
    }

    /* A template's parameter every use binds is no knob: the patch's own
       control of its name is the patch's to rename. */
    const string bound = string("name \"e\";\n") + LFO + R"(
@depth = 0.25;
@depth.widget = 1;
@depth.min = 0;
@depth.max = 1;
node m lfo { depth = @depth; rate = 2; };
node ionode { channels = 1; out0 = m->o; play = 1; };
io ionode;
)";
    text = bound;
    r = NodeEdit::Text::renameControl(text, "depth", "amount", why);
    report(r == NodeEdit::OK && text.find("depth = @amount") != string::npos,
           "a control named like a parameter every use binds is the patch's", why);

    /* A patch with no name: its header goes above its templates. */
    text = string(VOICE).substr(1) + LFO + EDITED;
    r = NodeEdit::Text::setInfo(text, "name", "x", why);
    report(r == NodeEdit::OK && text.find("name \"x\";") < text.find("template voice") &&
           graph(plugins, text).compare(0, 4, "(doe") != 0,
           "a header added goes above the templates", r != NodeEdit::OK ? why : text);

    /* A file that mentions a template and does not lex: no edit. */
    text = top + "\"unclosed\n";
    r = NodeEdit::Text::setValue(text, "g", "in1", 0.25, why);
    report(r == NodeEdit::REFUSED && text == top + "\"unclosed\n",
           "a file with a template that does not lex is not edited", why);

    /* Nor one whose template does not close. */
    text = "template T {\n@p = 0.3;\n";
    r = NodeEdit::Text::renameControl(text, "p", "q", why);
    report(r == NodeEdit::REFUSED && text == "template T {\n@p = 0.3;\n",
           "a file with a template that does not close is not edited", why);

    /* A knob's declaration is copied from the template its uses leave it
       to, not from another that declares one too. */
    const string twoDecls = string("name \"e\";\n") +
        "template unused {\n    @depth = 0.9;\n    node q math::mul { in0 = @depth; };\n"
        "    port o = q->out;\n};\n" + VOICE + LFO + EDITED;
    text = twoDecls;
    r = NodeEdit::Text::setControlMeta(text, "depth", 0, 0.8, "Depth", "", why);
    report(r == NodeEdit::OK && controls(plugins, text).find("depth = 0.5 [0, 0.8]") != string::npos,
           "a knob's declaration comes from the template its use takes it from",
           r != NodeEdit::OK ? why : controls(plugins, text));

    /* A library's other template declaring the knob with another range
       has no say in the range of the one used: set back to it, the
       patch is as it was. */
    for (const auto &used : vector<std::pair<string, string> >{ { "first", "2" }, { "second", "3" } })
    {
        const string start = "name \"e\";\nuse \"twodecl\";\n@x = 1;\nnode a " + used.first +
            " { };\nnode ionode { channels = 1; out0 = a->o; play = 1; };\nio ionode;\n";
        string wide = start;

        r = NodeEdit::Text::setControlMeta(wide, "x", 0, 5, "", "", why);
        text = wide;
        if (r == NodeEdit::OK)
            r = NodeEdit::Text::setControlMeta(text, "x", 0, atof(used.second.c_str()), "", "", why);
        report(r == NodeEdit::OK && wide != start && text == start &&
               controls(plugins, text).find("x = 1 [0, " + used.second + "]") != string::npos,
               "a knob set back to the range of the library template it is used from, " +
               used.first + ", is the template's",
               r != NodeEdit::OK ? why : text + controls(plugins, text));
    }

    /* Lines laid out with tabs, and no last newline. */
    string tabbed = top;

    for (size_t at; (at = tabbed.find("node ")) != string::npos;)
        tabbed.replace(at, 5, "node\t");
    for (size_t at; (at = tabbed.find("io ionode")) != string::npos;)
        tabbed.replace(at, 9, "io\tionode");
    tabbed.pop_back();
    text = tabbed;
    r = NodeEdit::Text::setChanArg(text, "depth", 0.3, why);
    report(r == NodeEdit::OK && controls(plugins, text).find("depth = 0.3") != string::npos,
           "a knob moved in a file laid out with tabs", r != NodeEdit::OK ? why : text);

    /* A template's label taken off is the patch's empty label, whether the
       patch had a line for the knob or not. */
    for (const string &start : { top, top.substr(0, top.find("@attack = 50 ms;")) +
                                      "@depth = 0.3;\n" +
                                      top.substr(top.find("@attack = 50 ms;")),
                                 top.substr(0, top.find("@attack = 50 ms;")) +
                                      "# @depth.label is the template's\n" +
                                      top.substr(top.find("@attack = 50 ms;")) })
    {
        text = start;
        r = NodeEdit::Text::setControlMeta(text, "depth", 0, 1, "", "", why);
        report(r == NodeEdit::OK && controls(plugins, text).find("[0, 1] label ''") != string::npos &&
               controls(plugins, text).find("label 'Depth'") == string::npos,
               string("a template's label cleared stays cleared") +
               (start == top ? "" : start.find("# @depth") != string::npos
                                    ? ", a comment naming its line"
                                    : ", the patch having a line for the knob"),
               r != NodeEdit::OK ? why : controls(plugins, text));
    }

    /* A template knob's own range and label written back over it, by a
       patch with a value line for it only: no byte moves. */
    {
        const string start = top.substr(0, top.find("@attack = 50 ms;")) + "@depth = 0.3;\n" +
                             top.substr(top.find("@attack = 50 ms;"));

        text = start;
        r = NodeEdit::Text::setControlMeta(text, "depth", 0, 1, "Depth", "", why);
        report(r == NodeEdit::OK && text == start,
               "a template knob's own metadata written back over it moves no byte",
               r != NodeEdit::OK ? why : text);
    }

    /* Widened, its field goes beside the patch's value line; set back, the
       file is as it was; an override with a comment of its own keeps it. */
    {
        const string start = top.substr(0, top.find("@attack = 50 ms;")) + "@depth = 0.3;\n" +
                             top.substr(top.find("@attack = 50 ms;"));
        string wide = start;

        r = NodeEdit::Text::setControlMeta(wide, "depth", 0, 2, "Depth", "", why);
        report(r == NodeEdit::OK && wide.find("@depth = 0.3;\n@depth.max = 2;\n") != string::npos,
               "a template knob widened has the field beside its value line",
               r != NodeEdit::OK ? why : wide);

        text = wide;
        r = NodeEdit::Text::setControlMeta(text, "depth", 0, 1, "Depth", "", why);
        report(r == NodeEdit::OK && text == start,
               "and set back to the template's, the file is as it was",
               r != NodeEdit::OK ? why : text);

        const string noted = top.substr(0, top.find("@attack = 50 ms;")) +
                             "@depth = 0.3;\n@depth.max = 3;  # wide\n" +
                             top.substr(top.find("@attack = 50 ms;"));

        text = noted;
        r = NodeEdit::Text::setControlMeta(text, "depth", 0, 1, "Depth", "", why);
        report(r == NodeEdit::OK && text.find("# wide") != string::npos,
               "an override set back to the template's keeps a comment of its own",
               r != NodeEdit::OK ? why : text);
    }

    /* Two templates that declare a field differently: the patch's line is
       what settles them, and is never taken for either one's. */
    {
        const string two = "name \"e\";\n"
            "template first {\n    @x = 1;\n    @x.widget = 1;\n    @x.max = 1;\n"
            "    node m math::mul { in0 = @x; };\n    port o = m->out;\n};\n"
            "template second {\n    @x = 1;\n    @x.widget = 1;\n    @x.max = 2;\n"
            "    node m math::mul { in0 = @x; };\n    port o = m->out;\n};\n"
            "@x = 1;\n@x.max = 3;\n"
            "node a first { };\nnode b second { };\n"
            "node ionode { channels = 1; out0 = a->o + b->o; play = 1; };\nio ionode;\n";

        text = two;
        r = NodeEdit::Text::setControlMeta(text, "x", 0, 2, "", "", why);
        report(r == NodeEdit::OK && controls(plugins, text).find("x = 1 [0, 2]") != string::npos,
               "a field two templates declare differently is the patch's to keep",
               r != NodeEdit::OK ? why : controls(plugins, text));
    }

    /* And when only a second template using the knob gives the label. */
    {
        const string two = "name \"e\";\n"
            "template first {\n    @k = 1;\n    @k.widget = 1;\n    @k.min = 0;\n"
            "    @k.max = 1;\n    node m math::mul { in0 = @k; };\n    port o = m->out;\n};\n"
            "template second {\n    @k = 1;\n    @k.widget = 1;\n    @k.min = 0;\n"
            "    @k.max = 1;\n    @k.label = \"K\";\n    node m math::mul { in0 = @k; };\n"
            "    port o = m->out;\n};\n"
            "@k.label = \"Patch\";\n"
            "node a first { };\nnode b second { };\n"
            "node ionode { channels = 1; out0 = a->o + b->o; play = 1; };\nio ionode;\n";

        text = two;
        r = NodeEdit::Text::setControlMeta(text, "k", 0, 1, "", "", why);
        report(r == NodeEdit::OK && controls(plugins, text).find("k = 1 [0, 1] label ''") != string::npos,
               "a label cleared stays cleared when another template using the knob gives one",
               r != NodeEdit::OK ? why : controls(plugins, text));
    }

    /* No line a knob's could go before: it goes at the end, on a line of
       its own. */
    string oneLine = string("name \"e\";\n") + VOICE + LFO;
    string patchPart = EDITED;

    std::replace(patchPart.begin(), patchPart.end(), '\n', ' ');
    oneLine += patchPart;
    while (!oneLine.empty() && oneLine.back() == ' ')
        oneLine.pop_back();
    text = oneLine;
    r = NodeEdit::Text::setChanArg(text, "depth", 0.3, why);
    report(r == NodeEdit::OK && controls(plugins, text).find("depth = 0.3") != string::npos,
           "a knob moved in a patch with no line to go before", r != NodeEdit::OK ? why : text);
}

/* Docs change nothing a patch plays or shows, and the catalog says them. */
static void
docsSay (const string &plugins)
{
    const string documented = R"(name "t";
template voice {
    description "A plain voice: a sawtooth under an envelope.";
    tags "voice, plain";
    @note;
    @note.description = "The key, as MIDI";
    @trigger;
    @attack = 5 ms;
    @attack.widget = 1;
    @attack.min = 1 ms;
    @attack.max = 1000 ms;
    @attack.label = "Attack";
    @attack.description = "How long the envelope takes to rise";
    node freq misc::midi2freq { note = @note; };
    node osc osc::simple { freq = freq->out; waveform = 1; };
    node env env::adsr { a = @attack; d = 200 ms; s = 0.5; r = 100 ms; p = 1;
                         trigger = @trigger; };
    node amp math::mul { in0 = osc->out; in1 = env->out; };
    port out = amp->out;
    port out.min = -1;
    port out.max = 1;
    port out.description = "The voice";
    port hz = freq->out;
    port hz.units = "Hz";
    port play = env->play;
};
node a voice { note = ionode->note; trigger = ionode->trigger; };
node b voice { note = ionode->note + 12; trigger = ionode->trigger; };
node mix math::add { in0 = a->out; in1 = b->out; };
node ionode { channels = 1; out0 = mix->out; play = a->play; };
io ionode;
)";
    string plain = documented;

    for (const char *docs : { "    description \"A plain voice: a sawtooth under an envelope.\";\n",
                              "    tags \"voice, plain\";\n",
                              "    @note.description = \"The key, as MIDI\";\n",
                              "    @attack.description = \"How long the envelope takes to rise\";\n",
                              "    port out.min = -1;\n", "    port out.max = 1;\n",
                              "    port out.description = \"The voice\";\n",
                              "    port hz.units = \"Hz\";\n" })
    {
        const size_t at = plain.find(docs);

        if (at != string::npos)
            plain.erase(at, strlen(docs));
    }

    uint64_t a = 0, b = 0;
    const bool same = render(plugins, documented, a) && render(plugins, plain, b) &&
                      a == b && controls(plugins, documented) == controls(plugins, plain) &&
                      graph(plugins, documented) == graph(plugins, plain) &&
                      plain != documented;

    report(same, "a template's docs change nothing it plays or shows", "");

    vector<thLexToken> tokens;
    string json, why;
    thLexToken bad;

    thLexString(documented, tokens);

    const bool read = thTemplateCatalog(tokens, json, why, bad);
    bool says = read;

    for (const char *want : { "\"description\": \"A plain voice: a sawtooth under an envelope.\"",
                              "\"tags\": \"voice, plain\"",
                              "{ \"name\": \"note\", \"description\": \"The key, as MIDI\" }",
                              "\"name\": \"attack\", \"default\": \"5 ms\"",
                              "\"label\": \"Attack\"",
                              "\"name\": \"hz\", \"reads\": \"freq -> out\", \"units\": \"Hz\"",
                              "\"min\": \"-1\", \"max\": \"1\", \"description\": \"The voice\"",
                              "\"shared\": { \"attack\": [\"a\", \"b\"] }" })
        says = says && json.find(want) != string::npos;

    report(says, "the catalog says a template's docs and its shared knobs",
           read ? (says ? "" : json) : why);

    /* A port that does not read is refused by the catalog as by loading. */
    thLexString("name \"b\";\ntemplate t { node m math::mul { in0 = 1; }; port p = 1 + ; };\n"
                "node u t { };\nnode ionode { channels = 1; out0 = 0; };\nio ionode;\n", tokens);
    report(!thTemplateCatalog(tokens, json, why, bad) && why.find("does not read") != string::npos,
           "the catalog refuses a port that does not read", why);

    /* Left open at the end of the file, its last node an array whose `};'
       is the node's, not the template's. */
    {
        vector<thLexToken> open;

        why.clear();
        thLexString("node ionode { channels = 1; out0 = 0; };\nio ionode;\ntemplate t {\n"
                    "    node o[2] osc::simple { freq = 440; waveform = 1; };\n", open);
        report(!thExpandTemplates(open, why, bad) && why.find("does not close") != string::npos,
               "a template left open, its last node an array, is refused", why);
    }

    /* A wide port read many times in one node is refused at the read that
       passes the cap, as it is written out, not once the node is whole. */
    {
        const string wide = string("template wide { node m math::mul { in0 = 1; }; port o = ") +
                            "m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out; };\nnode w wide { };\nnode r math::mul { in0 = w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o + w->o; };\n";
        vector<thLexToken> t;

        why.clear();
        thLexString(wide, t);

        const bool refused = !thExpandTemplates(t, why, bad);

        report(refused && bad.line == 3 && bad.col > 1 &&
               why.find("200000 tokens") != string::npos,
               "a port read many times in one node is refused as it is written out",
               "line " + std::to_string(bad.line) + " col " + std::to_string(bad.col) +
               ": " + why);
    }

    /* So is a template's node reading a parameter many times, bound to a
       wide port: at the read, as the use's nodes are written out. */
    {
        const string wide = string("template wide { node m math::mul { in0 = 1; }; port o = ") +
                            "m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out + m->out; };\ntemplate t { @p; node n math::mul { in0 = @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p + @p; }; port o = n->out; };\n"
                            "node w wide { };\nnode u t { p = w->o; };\n";
        vector<thLexToken> t;

        why.clear();
        thLexString(wide, t);

        const bool refused = !thExpandTemplates(t, why, bad);

        report(refused && bad.line == 2 && bad.col > 1 &&
               why.find("200000 tokens") != string::npos,
               "a bound parameter read many times is refused as it is written out",
               "line " + std::to_string(bad.line) + " col " + std::to_string(bad.col) +
               ": " + why);
    }

    /* Nested deep, refused at the first: not a reader's stack's worth. */
    {
        vector<thLexToken> deep;
        string text;

        for (int k = 0; k < 20000; k++)
            text += "template a { ";
        for (int k = 0; k < 20000; k++)
            text += "}; ";
        why.clear();
        thLexString(text + "\nnode ionode { channels = 1; out0 = 0; };\nio ionode;\n", deep);
        report(!thExpandTemplates(deep, why, bad) &&
               why.find("a template holds") != string::npos,
               "templates nested deep are refused at the first", why);
    }

    /* A tab in a description is JSON's `\t', not a raw one. */
    string tabbed = documented;

    tabbed.replace(tabbed.find("A plain voice:"), 14, "A plain\tvoice:");
    thLexString(tabbed, tokens);
    report(thTemplateCatalog(tokens, json, why, bad) &&
           json.find("A plain\\u0009voice:") != string::npos && json.find('\t') == string::npos,
           "the catalog's JSON escapes a control character", "");

    /* `port' as a controller's device name, the hardware's, in a file with
       no template. */
    thLexString("node ionode { channels = 1; out0 = 0; };\nio ionode;\n"
                "controller port { };\n", tokens);

    string said;

    report(thDspCheck(tokens, [&](int, const string &m) { said += m; }),
           "`port' may name a controller", said);

    /* And in a file with one. */
    thLexString(documented + "controller port { };\n", tokens);
    said.clear();
    report(thDspCheck(tokens, [&](int, const string &m) { said += m; }),
           "`port' may name a controller beside a template", said);
}

/* What the panel and the chooser draw of a patch with templates: a knob
   fed by a node inside a use headed by the node and the use; the header
   the patch's, not a template's, and a template's node named like the io
   node no sign of an effect. */
static void
namesShown (const string &plugins)
{
    const string base = string("name \"e\";\n") + VOICE + LFO + EDITED;
    ArgPanel panel;
    thPanel drawn;

    /* The panel reads thSynth::instance(), the first synth made. */
    parser(plugins).loadTreeText("templatecheck.dsp", base, 0, 100);
    panel.setChannel(0);
    panel.build(drawn);

    const thPanelRow *depth = drawn.find("depth");

    report(depth != NULL && depth->group == "w (m)",
           "a knob a use's node feeds is headed by the node and the use",
           depth == NULL ? "no row" : "headed '" + depth->group + "'");

    /* An expression's node, `g.in0#1', is no use's. */
    const string sums = R"(name "s";
@a = 1;
@a.widget = 1;
@a.min = 0;
@a.max = 2;
@b = 1;
@b.widget = 1;
@b.min = 0;
@b.max = 2;
node g math::mul { in0 = @a * @b; in1 = 1; };
node ionode { channels = 1; out0 = g->out; play = 1; };
io ionode;
)";
    thPanel summed;

    parser(plugins).loadTreeText("templatecheck.dsp", sums, 0, 100);
    panel.build(summed);

    const thPanelRow *a = summed.find("a");

    report(a != NULL && a->group.find('#') != string::npos &&
           a->group.find(" (") == string::npos,
           "a knob an expression feeds is headed by the expression's node",
           a == NULL ? "no row" : "headed '" + a->group + "'");

    const string text = R"(name "outer";
template t {
    description "inner";
    @x;
    node ionode math::mul { in0 = @x; };
    port o = ionode->out;
};
description "the patch's";
node u t { x = 1; };
node ionode { channels = 1; out0 = u->o; };
io ionode;
)";
    DspCatalog cat;
    const bool took = cat.take("t.dsp", text);
    const DspCatalog::Entry *e = cat.find("t.dsp");

    report(took && e != NULL && e->desc == "the patch's" && !e->isEffect,
           "the chooser reads the patch's header, not a template's",
           e == NULL ? "not read" : "description '" + e->desc + "', effect " +
                                    std::to_string(e->isEffect));

    /* A template's own `ionode->note', read by a node it names `ionode', is
       not the patch's io node read. */
    const string pitchless = R"(name "drum";
template t {
    node ionode math::mul { in0 = 1; };
    node m math::mul { in0 = ionode->note; };
    port o = m->out;
};
node u t { };
node ionode { channels = 1; out0 = u->o; };
io ionode;
)";
    DspCatalog drums;
    const bool tookDrum = drums.take("d.dsp", pitchless);
    const DspCatalog::Entry *d = drums.find("d.dsp");

    report(tookDrum && d != NULL && !d->readsNote,
           "the chooser reads the patch's use of the note, not a template's",
           d == NULL ? "not read" : "reads the note " + std::to_string(d->readsNote));
}

/* A warning from a template's own line is said once for each use, naming
   it: two uses are two places a misspelling plays as 0. */
static void
warningsSay (const string &plugins)
{
    const string text = R"(name "t";
template t { @x; node m math::mul { in0 = @x; bogus = 1; }; port o = m->out; };
node a t { x = 1; };
node b t { x = 2; };
node ionode { channels = 1; out0 = a->o; play = 1; };
io ionode;
)";
    thSynth synth(plugins, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
    thSynthTree *tree = synth.parseTreeText("templatecheck.dsp", text);
    int a = 0, b = 0;
    string all;

    for (const string &w : tree ? tree->warnings() : vector<string>())
    {
        a += w.find("bogus") != string::npos && w.find("in `a'") != string::npos;
        b += w.find("bogus") != string::npos && w.find("in `b'") != string::npos;
        all += w + "; ";
    }
    delete tree;

    report(a == 1 && b == 1, "a warning in a template, once for each use, naming it",
           a == 1 && b == 1 ? "" : all);
}


/* Libraries, registered as a host registers a graph's text, under the
   name `use' finds them by. */
static vector<thUtil::GraphHold> held;

/* Each starts with ten lines of comment, so a line of its own said as a
   patch's is past the end of any patch here. */
static void
library (const string &name, const string &text)
{
    held.push_back(thUtil::addGraphText("templates/" + name + ".dspt",
                                        "#\n#\n#\n#\n#\n#\n#\n#\n#\n#\n" + text));
}

static void
libraries (void)
{
    library("tlib", "template t2 {\n    @x = 1;\n    node m math::mul { in0 = @x; };\n"
                    "    port o = m->out;\n};\n");
    library("tlib2", "template t2 {\n    node m math::mul { in0 = 2; };\n"
                     "    port o = m->out;\n};\n");
    library("uses", "use \"tlib\";\n"
                    "template u { node a t2 { }; port o = a->o; };\n");
    library("self", "use \"self\";\n");
    library("cyca", "use \"cycb\";\n");
    library("cycb", "use \"cyca\";\n");
    library("late", "template z { node m math::mul { in0 = 1; }; port o = m->out; };\n"
                    "use \"tlib\";\n");
    library("nest", "use \"nolib\";\n");
    library("lleak", "template lk { node a t2 { }; port o = a->o; };\n");
    library("notonly", "node x math::mul { in0 = 1; };\n");
    library("badlex", "template q {\n    description \"no end\n};\n");
    library("broken", "template b {\n    node m math::mul { in0 = zz->out; };\n"
                      "    port o = m->out;\n};\n");
    library("noread", "template q { @x; node m math::mul { in0 = @x; }; "
                      "port o = m->out; port p = 1 + ; };\n");
    library("edlib", string(VOICE) + LFO);
    library("noend", "template q { node m math::mul { in0 = 1; }; port o = m->out; }\n");
    library("wlib", "template t {\n    @x;\n"
                    "    node m math::mul { in0 = @x; bogus = 1; bogus2 = 2; };\n"
                    "    port o = m->out;\n};\n");
    library("twodecl", "template first {\n    @x = 1;\n    @x.widget = 1;\n    @x.min = 0;\n"
                       "    @x.max = 2;\n    node m math::mul { in0 = @x; };\n"
                       "    port o = m->out;\n};\n"
                       "template second {\n    @x = 1;\n    @x.widget = 1;\n    @x.min = 0;\n"
                       "    @x.max = 3;\n    node m math::mul { in0 = @x; };\n"
                       "    port o = m->out;\n};\n");
}

/* What is refused of a library and where: each after `name "t";', its
   line the patch's, counted from its own first, 1; `also' what else the
   message says, the library's own line and column where the fault is in
   it. */
struct LibraryRefusal
{
    const char *what, *text, *says, *also;
    int line;
};

static const LibraryRefusal libraryRefusals[] = {
    { "a library named by a word", "use tlib;\n",
      "a library is used as `use \"name\";'", "", 1 },
    { "a library named by a path", "use \"../tlib\";\n",
      "a library's name is letters, digits and `_'", "", 1 },
    { "a library there is none of", "use \"nolib\";\n",
      "no template library `nolib'", "", 1 },
    { "a library used twice", "use \"tlib\";\nuse \"tlib\";\n",
      "library `tlib' is used twice", "", 2 },
    { "a library used after a node", "node a math::mul { in0 = 1; };\nuse \"tlib\";\n",
      "`use' comes before the file's templates and nodes", "", 2 },
    { "a library used after a template",
      "template x { node m math::mul { in0 = 1; }; port o = m->out; };\nuse \"tlib\";\n",
      "`use' comes before the file's templates and nodes", "", 2 },
    { "a library using itself", "use \"self\";\n",
      "libraries using each other: self uses self", "", 1 },
    { "two libraries using each other", "use \"cyca\";\n",
      "libraries using each other: cyca uses cycb uses cyca", "", 1 },
    { "a library's `use' after its templates", "use \"late\";\n",
      "`use' comes before the library's templates", "templates/late.dspt 12:1", 1 },
    { "a library using one there is none of", "use \"nest\";\n",
      "templates/nest.dspt, using `nolib'", "no template library `nolib'", 1 },
    { "a template of a library reached only through another",
      "use \"uses\";\nnode a t2 { };\n",
      "template `t2' is in library `tlib', which this file does not name: "
      "add `use \"tlib\";'", "", 2 },
    { "a template of the file's own using one of a library reached through another",
      "use \"uses\";\ntemplate own { node a t2 { }; port o = a->o; };\n",
      "template `t2' is in library `tlib', which this file does not name", "", 2 },
    { "a library's template using one of a library it does not name",
      "use \"tlib\";\nuse \"lleak\";\n",
      "template `t2' is in library `tlib', which library `lleak' does not name", "", 2 },
    { "a template of the file's own named like one a library loads for another",
      "use \"uses\";\ntemplate t2 { node m math::mul { in0 = 1; }; port o = m->out; };\n",
      "template `t2' is already defined, by templates/tlib.dspt 11:10, which a "
      "library this file uses loads", "", 2 },
    { "a library holding a node", "use \"notonly\";\n",
      "a library holds templates only", "templates/notonly.dspt 11:1", 1 },
    { "a library that does not lex", "use \"badlex\";\n",
      "templates/badlex.dspt 12:", "", 1 },
    { "a library's template that does not check", "use \"broken\";\n",
      "`zz'", "templates/broken.dspt 12:", 1 },
    { "a template two libraries define", "use \"tlib\";\nuse \"tlib2\";\n",
      "template `t2' is already defined, by templates/tlib.dspt 11:10",
      "templates/tlib2.dspt 11:10", 2 },
    { "a template a library and the file define",
      "use \"tlib\";\ntemplate t2 { node m math::mul { in0 = 1; }; port o = m->out; };\n",
      "template `t2' is already defined, by templates/tlib.dspt 11:10", "", 2 },
    { "a library's template with no `;' after it", "use \"noend\";\n;\n",
      "a template in a library ends with `};'", "templates/noend.dspt 11:", 1 },
    { "a library's port that does not read, said at its use",
      "use \"noread\";\nnode u q { x = 1; };\n",
      "port `p' does not read", "in `u', a use of template `q' (templates/noread.dspt 11:", 2 },
};

/* And every line said is one of the patch's: a library's are in the
   message, never a line a host would point into the patch with. */
static void
libraryRefusalsSay (const string &plugins)
{
    for (const LibraryRefusal &r : libraryRefusals)
    {
        const string text = string("name \"t\";\n") + r.text +
                            "node ionode { channels = 1; out0 = 0; };\nio ionode;\n";
        const int lines = (int)std::count(text.begin(), text.end(), '\n');
        vector<thLexToken> tokens;
        vector<std::pair<int, string>> said;

        thLexString(text, tokens);

        const bool parsed = thDspCheck(tokens, [&](int line, const string &msg) {
            said.push_back(std::make_pair(line, msg));
        });
        bool found = false, inside = true;
        string all;

        for (const auto &s : said)
        {
            found = found || (s.second.find(r.says) != string::npos &&
                              s.second.find(r.also) != string::npos && s.first == 1 + r.line);
            inside = inside && s.first >= 1 && s.first <= lines;
            all += "line " + std::to_string(s.first) + ": " + s.second + "; ";
        }

        report(!parsed && found && inside, string("refused: ") + r.what,
               found && inside ? "" : "want line " + std::to_string(1 + r.line) + " `" +
                                      r.says + "' `" + r.also + "', got " +
                                      (all.empty() ? "nothing" : all));
    }

    /* A library's template built on one it uses, and one library reached
       both ways, in either order. */
    for (const char *uses : { "use \"uses\";\nnode a u { };\n",
                              "use \"uses\";\nuse \"tlib\";\nnode a t2 { };\nnode b u { };\n",
                              "use \"tlib\";\nuse \"uses\";\nnode a t2 { };\nnode b u { };\n" })
    {
        const string text = string("name \"t\";\n") + uses +
                            "node ionode { channels = 1; out0 = a->o; };\nio ionode;\n";
        vector<thLexToken> tokens;
        string first;

        thLexString(text, tokens);
        report(thDspCheck(tokens, [&](int line, const string &msg) {
                   if (first.empty())
                       first = "line " + std::to_string(line) + ": " + msg;
               }),
               string("loads: ") + uses, first);

        /* Pasted in, as the corpus check pastes a library, it is the same. */
        const string twin = librariesPasted(text);
        Tokens again;

        thLexString(twin, again);
        report(thTemplateUses(again).empty() && graph(plugins, twin) == graph(plugins, text),
               string("pasted in, the same: ") + uses, twin);
    }

    string text, why;

    report(!thTemplateLibrary("../tlib", text, why) &&
           why.find("letters, digits and `_'") != string::npos,
           "a library's name is checked wherever one is read", why);
}

/* `text' with each `use "NAME";' line the library's text. */
static string
pasted (const string &text, const string &name, const string &lib)
{
    string out = text;
    const string line = "use \"" + name + "\";\n";
    const size_t at = out.find(line);

    if (at != string::npos)
        out.replace(at, line.size(), lib);
    return out;
}

/* `text''s warnings, with where each is said, its line and column and a
   library's place, left out unless `placed'. */
static string
warnings (const string &plugins, const string &text, bool placed = false)
{
    thSynth synth(plugins, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
    thSynthTree *tree = synth.parseTreeText("templatecheck.dsp", text);
    string all;

    for (const string &w : tree ? tree->warnings() : vector<string>())
    {
        string v = w;
        size_t at;

        while (!placed && (at = v.find(" (templates/")) != string::npos)
            v.erase(at, v.find(')', at) + 1 - at);
        for (const char *what : { "line ", "col " })
            for (size_t k = 0; !placed && (k = v.find(what, k)) != string::npos; k++)
                while (k + strlen(what) < v.size() && isdigit((unsigned char)v[k + strlen(what)]))
                    v.erase(k + strlen(what), 1);
        all += v + "\n";
    }
    delete tree;

    return all;
}

static string
catalog (const string &text)
{
    vector<thLexToken> t;
    string json, why;
    thLexToken bad;

    thLexString(text, t);
    if (!thTemplateCatalog(t, json, why, bad))
        return "refused: " + why;
    for (size_t k = 0; (k = json.find("\"line\": ", k)) != string::npos; k += 8)
        while (k + 8 < json.size() && isdigit((unsigned char)json[k + 8]))
            json.erase(k + 8, 1);
    return json;
}

/* A patch using a library is the patch with the library pasted in: the
   same graph, controls, warnings and catalog, and every edit taken or
   refused alike and writing the same bytes. */
static void
libraryIsPasted (const string &plugins)
{
    struct Fixture { const char *lib; string text; };
    const vector<Fixture> fixtures = {
        { "edlib", string("name \"e\";\nuse \"edlib\";\n") + (EDITED + 1) },
        { "wlib", "name \"w\";\nuse \"wlib\";\nnode a t { x = 1; };\nnode b t { x = 2; };\n"
                  "node ionode { channels = 1; out0 = a->o; play = 1; };\nio ionode;\n" },
    };

    for (const Fixture &f : fixtures)
    {
        string lib;

        thUtil::findGraphText(string("templates/") + f.lib + ".dspt", lib);

        const string twin = pasted(f.text, f.lib, lib);
        const string what = string(" (") + f.lib + ")";

        report(twin != f.text, "the twin is pasted" + what, "");
        report(graph(plugins, f.text) == graph(plugins, twin) &&
               graph(plugins, f.text).compare(0, 4, "(doe") != 0,
               "a patch using a library plays as the library pasted in" + what,
               graph(plugins, f.text) + "  against\n" + graph(plugins, twin));
        report(controls(plugins, f.text) == controls(plugins, twin),
               "a patch using a library has the pasted controls" + what,
               controls(plugins, f.text) + "  against\n" + controls(plugins, twin));
        report(warnings(plugins, f.text) == warnings(plugins, twin),
               "a patch using a library warns as the pasted one" + what,
               warnings(plugins, f.text) + "  against\n" + warnings(plugins, twin));
        report(catalog(f.text) == catalog(twin),
               "a patch using a library has the pasted catalog" + what,
               catalog(f.text) + "  against\n" + catalog(twin));

        int written = 0;

        for (const auto &e : everyEdit())
        {
            string a = f.text, b = twin, whyA, whyB;
            const NodeEdit::Result ra = e.second(a, whyA), rb = e.second(b, whyB);

            written += ra == NodeEdit::OK;
            if (ra != rb || (ra == NodeEdit::OK ? pasted(a, f.lib, lib) != b : a != f.text))
                report(false, "edit with a library" + what + ": " + e.first,
                       ra != rb ? "result " + std::to_string(ra) + " (" + whyA +
                                  "), the pasted twin's " + std::to_string(rb) + " (" + whyB + ")"
                       : ra == NodeEdit::OK ? "wrote\n" + pasted(a, f.lib, lib) +
                                              "where the pasted twin wrote\n" + b
                       : "refused, and changed the file");
        }
        report(written > 0, "edits with a library are made as on the pasted twin" + what,
               std::to_string(written) + " written");
    }

    const string said = warnings(plugins, fixtures[1].text, true);
    const int lines = (int)std::count(fixtures[1].text.begin(), fixtures[1].text.end(), '\n');
    bool inside = true;

    for (size_t k = 0; (k = said.find("line ", k)) != string::npos; k++)
        inside = inside && atoi(said.c_str() + k + 5) >= 1 && atoi(said.c_str() + k + 5) <= lines;

    report(said.find("bogus2") != string::npos && inside &&
           said.find("in `a', a use of template `t' (templates/wlib.dspt 13:") != string::npos,
           "two warnings of one library line, both said, at the patch's line and the "
           "library's", said);

    /* A file using a library that does not lex, or a library there is
       none of: no edit, since none could be checked. */
    for (const string &text : { string("name \"e\";\nuse \"edlib\";\n") + (EDITED + 1) +
                                    "node bad math::mul { in0 = \"oops; };\n",
                                string("name \"e\";\nuse \"badlex\";\n") + (EDITED + 1),
                                string("name \"e\";\nuse \"nosuch\";\n") + (EDITED + 1),
                                string("name \"e\";\nuse\t\"nosuch\";\n") + (EDITED + 1) })
    {
        int taken = 0;

        for (const auto &e : everyEdit())
        {
            string t = text, why;

            taken += e.second(t, why) != NodeEdit::REFUSED || t != text;
        }
        report(taken == 0, text.find("\t") != string::npos
                           ? "no edit of a patch whose library is not there, its `use' tabbed"
                           : text.find("nosuch") != string::npos
                           ? "no edit of a patch whose library is not there"
                           : text.find("badlex") != string::npos
                           ? "no edit of a patch whose library does not lex"
                           : "no edit of a patch using a library that does not lex itself",
               std::to_string(taken) + " taken");
    }
}

/* Found as samples are: a shipped library first, the user's data dir's
   last, so a user's file of a shipped name is never read. XDG_DATA_HOME
   says where the user's is on Linux only. */
static void
librariesFound (const string &plugins)
{
#if !defined(_WIN32) && !defined(__APPLE__)
    namespace fs = std::filesystem;
    const fs::path top = fs::temp_directory_path() /
                         ("templatecheck-" + std::to_string(getpid()));
    const fs::path shipped = top / "dsp" / "templates";
    const fs::path user = top / "user" / "thinksynth" / "dsp" / "templates";
    const auto write = [](const fs::path &p, const string &text) {
        std::ofstream(p) << text;
    };
    const char *was[2] = { getenv("THINK_DSP_PATH"), getenv("XDG_DATA_HOME") };
    const string keep[2] = { was[0] ? was[0] : "", was[1] ? was[1] : "" };
    const string sf = "template sf { @k = %; node m math::mul { in0 = @k; }; "
                      "port o = m->out; };\n";

    fs::create_directories(shipped);
    fs::create_directories(user);
    write(shipped / "sf.dspt", string(sf).replace(sf.find('%'), 1, "1"));
    write(user / "sf.dspt", string(sf).replace(sf.find('%'), 1, "2"));
    write(user / "ul.dspt", "template ul { @j = 3; node m math::mul { in0 = @j; }; "
                            "port o = m->out; };\n");
    setenv("THINK_DSP_PATH", (top / "dsp").c_str(), 1);
    setenv("XDG_DATA_HOME", (top / "user").c_str(), 1);

    const auto patch = [](const string &lib, const string &t) {
        return "name \"f\";\nuse \"" + lib + "\";\nnode a " + t + " { };\n"
               "node ionode { channels = 1; out0 = a->o; play = 1; };\nio ionode;\n";
    };
    const string shippedOne = controls(plugins, patch("sf", "sf"));
    const string userOne = controls(plugins, patch("ul", "ul"));
    vector<thLexToken> t;
    string said;

    thLexString(patch("sff", "sf"), t);
    thDspCheck(t, [&](int, const string &m) { said += m; });

    report(shippedOne.find("k = 1") != string::npos && shippedOne.find("k = 2") == string::npos,
           "a shipped library is read before the user's of its name", shippedOne);
    report(userOne.find("j = 3") != string::npos, "a library only the user has is found",
           userOne);
    report(said.find("did you mean 'sf'") != string::npos &&
           said.find("libraries: sf, ul") != string::npos,
           "a library there is none of is answered with the nearest and the list", said);

    /* Bounded in the read itself: a library of 1 MB is read, one a byte
       over is not. */
    {
        string text, why;

        write(shipped / "exact.dspt", string((1 << 20) - 1, '#') + "\n");
        write(shipped / "over.dspt", string(1 << 20, '#') + "\n");
        report(thTemplateLibrary("exact", text, why) && text.size() == (1u << 20),
               "a library of 1 MB is read", why);
        report(!thTemplateLibrary("over", text, why) &&
               why.find("over 1 MB") != string::npos,
               "a library over 1 MB is not", why);
    }

    keep[0].empty() ? unsetenv("THINK_DSP_PATH") : setenv("THINK_DSP_PATH", keep[0].c_str(), 1);
    keep[1].empty() ? unsetenv("XDG_DATA_HOME") : setenv("XDG_DATA_HOME", keep[1].c_str(), 1);
    fs::remove_all(top);
#else
    (void)plugins;
#endif
}

/* A library changed, as a host re-registers its text or a person saves its
   file, is what the next expansion of a patch using it reads. Each change
   keeps the text's length and every template token where it was, so no
   size, place or token of the templates tells the two apart. And one
   unchanged, used from another line, declares its knobs at that line. */
static void
librariesChange (void)
{
#ifndef _WIN32
    namespace fs = std::filesystem;
    const fs::path top = fs::temp_directory_path() /
                         ("templatecheck-change-" + std::to_string(getpid()));
    const char *was = getenv("THINK_DSP_PATH");
    const string keep = was ? was : "";
    const string tc = "template tc { @k = %; node m math::mul { in0 = @k; }; "
                      "port o = m->out; };\n";
    const auto with = [&](const string &k) { return string(tc).replace(tc.find('%'), 1, k); };
    const string tn = "template tn { node a tc { }; port o = a->o; };\n";
    const auto expanded = [](const string &uses, const string &t) {
        vector<thLexToken> tokens;
        string why;
        thLexToken bad;

        thLexString("name \"f\";\n" + uses + "node a " + t + " { };\n"
                    "node ionode { channels = 1; out0 = a->o; play = 1; };\n"
                    "io ionode;\n", tokens);
        if (!thExpandTemplates(tokens, why, bad))
            return "refused: " + why;
        for (const thLexToken &k : tokens)
            if (k.text == "k")
                return dspSpell(tokens, false) + "k declared at line " + std::to_string(k.line);
        return dspSpell(tokens, false);
    };

    fs::create_directories(top / "dsp" / "templates");
    setenv("THINK_DSP_PATH", (top / "dsp").c_str(), 1);

    const struct
    {
        const char *what, *uses[2], *use;
        std::function<void(bool)> write;     /* false: before, true: after */
        const char *before, *after;
    } changes[] = {
        { "re-registered", { "use \"chr\";\n", "use \"chr\";\n" }, "tc",
          [&](bool after) { library("chr", with(after ? "2" : "1")); },
          "k = 1", "k = 2" },
        { "rewritten on disk", { "use \"chf\";\n", "use \"chf\";\n" }, "tc",
          [&](bool after) {
              std::ofstream(top / "dsp" / "templates" / "chf.dspt") << with(after ? "2" : "1");
          },
          "k = 1", "k = 2" },
        { "re-registered with its `use' line gone",
          { "use \"chb\";\nuse \"chn\";\n", "use \"chb\";\nuse \"chn\";\n" }, "tn",
          [&](bool after) {
              library("chb", with("1"));
              library("chn", (after ? "#se \"chb\";\n" : "use \"chb\";\n") + tn);
          },
          "k = 1", "does not name" },
        { "used a line further down", { "use \"chm\";\n", "\nuse \"chm\";\n" }, "tc",
          [&](bool) { library("chm", with("1")); },
          "k declared at line 2", "k declared at line 3" },
    };

    for (const auto &c : changes)
    {
        c.write(false);

        const string before = expanded(c.uses[0], c.use);

        c.write(true);

        const string after = expanded(c.uses[1], c.use);

        report(before.find(c.before) != string::npos && after.find(c.after) != string::npos &&
               after.find(c.before) == string::npos,
               string("the next expansion reads a library ") + c.what,
               before + "\n -> " + after);
    }

    keep.empty() ? unsetenv("THINK_DSP_PATH") : setenv("THINK_DSP_PATH", keep.c_str(), 1);
    fs::remove_all(top);
#endif
}

/* Every shipped library alone: a patch holding only its `use' reads, and
   the catalog has its templates. At least one, or this checks nothing. */
static void
librariesStandAlone (void)
{
    namespace fs = std::filesystem;
    const string dir = thUtil::findDataDir("dsp", "THINK_DSP_PATH", DSP_PATH);
    std::error_code ec;
    int swept = 0;

    for (fs::directory_iterator f(fs::path(dir) / "templates", ec), end;
         !ec && f != end; f.increment(ec))
    {
        if (f->path().extension() != ".dspt")
            continue;

        const string name = f->path().stem().string();
        const string text = "name \"s\";\nuse \"" + name + "\";\n"
                            "node ionode { channels = 1; out0 = 0; play = 1; };\nio ionode;\n";
        vector<thLexToken> t;
        string said, json, why;
        thLexToken bad;

        thLexString(text, t);
        swept++;
        report(thDspCheck(t, [&](int, const string &m) { said += m; }) &&
               thTemplateCatalog(t, json, why, bad) &&
               json.find("\"name\": \"") != string::npos,
               "the shipped library " + name + " reads alone",
               said + why);
    }
    report(swept > 0, "the shipped libraries, swept", std::to_string(swept) + " in " + dir);
}

/* No string parameter is ever a control, under its own name or any: in
   every fixture written out, no `@name = ...' declares a string. */
static void
stringsNeverControls (void)
{
    int fixtures = 0, strings = 0, bad = 0;
    string example;

    for (const Twin &t : twins)
    {
        Tokens tk;
        string why;
        thLexToken where;

        thLexString(string("name \"t\";\n") + VOICE + t.templated, tk);
        strings += strstr(t.templated, "= \"") != NULL;
        if (!thExpandTemplates(tk, why, where))
            continue;
        fixtures++;
        for (size_t k = 0; k + 3 < tk.size(); k++)
            if (punct(tk[k], "@") && tk[k + 1].kind == thLexToken::WORD &&
                punct(tk[k + 2], "=") && tk[k + 3].kind == thLexToken::STRING)
            {
                bad++;
                example = string(t.what) + ": @" + tk[k + 1].text;
            }
    }
    report(bad == 0 && fixtures > 0 && strings > 0,
           "no string parameter is a control, under any name",
           std::to_string(fixtures) + " written out, " + std::to_string(bad) +
           " declaring a string" + (example.empty() ? "" : ", as " + example));
}

/* A use's own knobs, named by its prefix: the patch's to move and to
   relabel, as any template knob is, and not its to remove or rename. */
static void
prefixedKnobsEdit (const string &plugins)
{
    const Twin *pre = NULL;

    for (const Twin &t : twins)
        if (strstr(t.templated, "knobs \"a\""))
            pre = &t;

    const string start = string("name \"t\";\n") + VOICE + pre->templated;
    string text = start, why;
    int refs = 0;
    NodeEdit::Result r = NodeEdit::Text::setChanArg(text, "alevel", 0.3, why);

    report(r == NodeEdit::OK && controls(plugins, text).find("alevel = 0.3") != string::npos &&
           controls(plugins, text).find("group 'Op A'") != string::npos,
           "a prefixed knob moved keeps the template's fields",
           r != NodeEdit::OK ? why : controls(plugins, text));

    text = start;
    r = NodeEdit::Text::setControlMeta(text, "blevel", 0, 1, "Level", "Op B", why);
    report(r == NodeEdit::OK && text == start,
           "a prefixed knob's own metadata written back moves no byte",
           r != NodeEdit::OK ? why : text);

    /* A knob two uses bind by one bare name, the patch settling the group
       their strings disagree on: its metadata written is the patch's. */
    {
        const string shared = string("name \"t\";\n") +
            "template op {\n    @name = \"Op\";\n    @level = 0.5;\n    @level.widget = 1;\n"
            "    @level.group = @name;\n    node o osc::simple { freq = 220; amp = @level; "
            "waveform = 0; };\n    port out = o->out;\n};\n"
            "@both.group = \"X\";\n"
            "node a op { name = \"A\"; level = @both; };\nnode b op { name = \"B\"; level = @both; };\n"
            "node m math::add { in0 = a->out; in1 = b->out; };\n"
            "node ionode { channels = 1; out0 = m->out; play = 1; };\nio ionode;\n";

        text = shared;
        r = NodeEdit::Text::setControlMeta(text, "both", 0, 1, "Level", "A", why);
        report(r == NodeEdit::OK && controls(plugins, text).find("group 'A'") != string::npos,
               "a knob two uses share by a bare name takes its metadata as the patch's",
               r != NodeEdit::OK ? why : controls(plugins, text));

        text = shared;
        r = NodeEdit::Text::setControlMeta(text, "both", 0, 1, "Level", "", why);
        report(r == NodeEdit::OK && controls(plugins, text).find("group ''") != string::npos,
               "and its group cleared stays cleared, though its uses' groups differ",
               r != NodeEdit::OK ? why : controls(plugins, text));
    }

    /* A bare-bound knob moved: the patch's now, its fields with it, under
       its parameter's name or another. */
    for (const string knob : { "louder", "level" })
    {
        const Twin *bare = NULL;

        for (const Twin &t : twins)
            if (strstr(t.templated, "level = @louder;"))
                bare = &t;

        string templated = bare->templated;

        templated.replace(templated.find("@louder;"), 8, "@" + knob + ";");
        text = string("name \"t\";\n") + VOICE + templated;
        r = NodeEdit::Text::setChanArg(text, knob, 0.3, why);
        report(r == NodeEdit::OK &&
               controls(plugins, text).find(knob + " = 0.3 [0, 1] label 'Level'") != string::npos &&
               controls(plugins, text).find("widget 1") != string::npos,
               "a knob a bare binding declared keeps its fields once moved: @" + knob,
               r != NodeEdit::OK ? why : controls(plugins, text));
    }

    /* A template written without spaces: its string field still the use's. */
    {
        const string tight = string("name \"t\";\n") +
            "template op {\n    @name = \"Op\";\n    @level = 0.5;\n    @level.widget = 1;\n"
            "    @level.min=0;\n    @level.max=1;\n"
            "    @level.label=\"Level\";\n    @level.group=@name;\n"
            "    node o osc::simple { freq = 220; amp = @level; waveform = 0; };\n"
            "    port out = o->out;\n};\n"
            "node a op knobs \"a\" { name = \"Op A\"; };\n"
            "node ionode { channels = 1; out0 = a->out; play = 1; };\nio ionode;\n";

        text = tight;
        r = NodeEdit::Text::setControlMeta(text, "alevel", 0, 1, "Level", "Op A", why);
        report(r == NodeEdit::OK && text == tight,
               "a prefixed knob's metadata written back moves no byte, its template unspaced",
               r != NodeEdit::OK ? why : text);
    }

    /* Prefixed uses share nothing; two uses binding one bare name do. */
    {
        Tokens t;
        std::map<string, vector<string> > sh;
        thLexToken bad;

        thLexString(start, t);
        thTemplateSharedKnobs(t, sh, why, bad);
        report(sh.empty(), "prefixed uses share no knob", std::to_string(sh.size()));

        thLexString(string("name \"t\";\n") +
                    "template lv { @level = 0.5; node o osc::simple { freq = 220; amp = @level; }; "
                    "port out = o->out; };\n"
                    "node a lv { level = @both; };\nnode b lv { level = @both; };\n"
                    "node ionode { channels = 1; out0 = a->out + b->out; play = 1; };\nio ionode;\n", t);
        sh.clear();
        thTemplateSharedKnobs(t, sh, why, bad);
        report(sh.count("both") && sh["both"].size() == 2,
               "two uses binding one bare name share it", why);
    }

    for (const char *k : { "alevel", "blevel" })
    {
        string a = start, b = start;

        report(NodeEdit::Text::removeControl(a, k, refs, why) == NodeEdit::REFUSED &&
               a == start &&
               NodeEdit::Text::renameControl(b, k, "zz", why) == NodeEdit::REFUSED &&
               b == start,
               string("a prefixed knob is not the patch's to remove or rename: ") + k, why);
    }
}

/* Every fixture's text, for the fuzz. */
static vector<string>
fixtures (void)
{
    vector<string> out;

    for (const Twin &t : twins)
        out.push_back(string("name \"t\";\n") + VOICE + t.templated);
    /* All but the chains of ports, slow to refuse by design. */
    for (const Refusal &r : refusals)
        if (strstr(r.says, "tokens") == NULL && strstr(r.says, "256 ports") == NULL)
            out.push_back(string("name \"t\";") + VOICE + r.text +
                          "node ionode { channels = 1; out0 = 0; };\nio ionode;\n");
    out.push_back(string("name \"e\";\n") + VOICE + LFO + EDITED);
    out.push_back(string("name \"e\";\nuse \"edlib\";\n") + (EDITED + 1));

    return out;
}

typedef std::map<string, std::map<string, string> > Knobs;

/* To six places, as a file spells it: a bound through `ms' and back is
   no other bound. */
static string
num (double v)
{
    char s[32];

    snprintf(s, sizeof s, "%.6g", v);

    return s;
}

/* One note of `text', A4, for `seconds': each side. False if it does not
   load. */
static bool
sides (const string &plugins, const string &text, double seconds,
       vector<float> &left, vector<float> &right)
{
    thSynth synth(plugins, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    if (synth.loadTreeText("templatecheck.dsp", text, 0, 100) == NULL)
        return false;

    const int window = synth.getWindowlen();

    left.clear();
    right.clear();
    synth.addNote(0, 69, 100);
    while (left.size() < seconds * TH_DEFAULT_SAMPLES)
    {
        synth.process();

        const float *out = synth.getOutput();

        left.insert(left.end(), out, out + window);
        right.insert(right.end(), out + window, out + 2 * window);
    }

    return true;
}

/* A patch of one stereo io node over `nodes', its sides `out0' and `out1'. */
static string
stereoPatch (const string &use, const string &nodes, const string &out0,
             const string &out1)
{
    return "name \"w\";\nuse \"" + use + "\";\n" + nodes +
           "node ionode { channels = 2; out0 = " + out0 + "; out1 = " + out1 +
           "; play = 1; };\nio ionode;\n";
}

/* The level of `hz' in `n' samples from `from', through a Hann window. */
static double
level (const vector<float> &v, size_t from, size_t n, double hz)
{
    double re = 0, im = 0;

    for (size_t i = 0; i < n && from + i < v.size(); i++)
    {
        const double w = 2 * M_PI * hz * (double)i / TH_DEFAULT_SAMPLES;
        const double hann = 0.5 - 0.5 * cos(2 * M_PI * (double)i / (double)n);

        re += hann * v[from + i] * cos(w);
        im -= hann * v[from + i] * sin(w);
    }

    return 4 * sqrt(re * re + im * im) / (double)n;
}

/* The RMS of a - b, or of a alone with b empty. */
static double
rmsOf (const vector<float> &a, const vector<float> &b = vector<float>())
{
    double sum = 0;

    for (size_t i = 0; i < a.size(); i++)
    {
        const double d = a[i] - (b.empty() ? 0 : b[i]);

        sum += d * d;
    }

    return a.empty() ? 0 : sqrt(sum / (double)a.size());
}

static double
meanOf (const vector<float> &v)
{
    double sum = 0;

    for (float x : v)
        sum += x;

    return v.empty() ? 0 : sum / (double)v.size();
}

/* The synth library's unison: its outer copies Detune cents either side
   of the note and none further, and the sides apart by Spread. */
static void
unisonSounds (const string &plugins)
{
    for (double cents : { 40.0, 100.0 })
    {
        const string at = num(cents);
        vector<float> l, r;

        if (!sides(plugins, stereoPatch("synth", "node u unison { pitch = 880; detuneCents = " +
                                        at + "; };\n", "u->out0", "u->out1"),
                   2, l, r))
        {
            report(false, "unison at " + at + " cents plays", "it does not load");
            continue;
        }

        vector<float> mono(l.size());

        for (size_t i = 0; i < l.size(); i++)
            mono[i] = l[i] + r[i];

        const size_t from = TH_DEFAULT_SAMPLES / 10, n = TH_DEFAULT_SAMPLES * 3 / 2;
        const auto at880 = [&](double c) {
            return level(mono, from, n, 880 * exp2(c / 1200));
        };
        const double low = at880(-cents), high = at880(cents);
        const double past = std::max(at880(-cents * 1.5), at880(cents * 1.5));

        report(low > 0.05 && high > 0.05 && past < 0.01 * std::min(low, high),
               "unison at " + at + " cents rings that far either side of the note "
               "and no further",
               "at -" + at + " " + num(low) + ", at +" + at + " " +
               num(high) + ", at half again " + num(past));
    }

    for (double spread : { 0.0, 1.0 })
    {
        vector<float> l, r;
        const bool ok = sides(plugins, stereoPatch("synth", "node u unison { pitch = 220; spread = " +
                                                   num(spread) + "; };\n",
                                                   "u->out0", "u->out1"), 1, l, r);
        const double apart = rmsOf(l, r) / std::max(rmsOf(l), 1e-30);

        report(ok && rmsOf(l) > 0.1 && (spread == 0 ? apart < 1e-5 : apart > 0.3),
               spread == 0 ? "unison at Spread 0 is the same on both sides"
                           : "unison at Spread 1 is two different sides",
               "the sides differ by " + num(apart) + " of the left");
    }
}

/* The perc library's modalBank: the material named rings at its own
   second ratio and not at another's, and its lowest partial falls 60 dB
   in Decay (s), so 30 in half of it. */
static void
modalBankSounds (const string &plugins)
{
    struct { const char *material; double second, other; } rows[] = {
        { "bar", 2.756539, 2.8284 },
        { "glass", 2.8284, 2.756539 },
        { "tine", 6.266893, 5.403918 },
        { "bell", 1.2, 2.756539 },
    };

    for (const auto &row : rows)
    {
        vector<float> l, r;
        const string m = row.material;
        const bool ok = sides(plugins, stereoPatch("perc",
            "node click env::ad { a = 0; d = 1; };\n"
            "node ring modalBank { input = click->out; pitch = 440; material = \"" + m +
            "\"; decaySeconds = 1; };\n", "ring->out", "ring->out"), 1, l, r);
        const size_t block = TH_DEFAULT_SAMPLES / 50;
        const double second = level(l, block, 4 * block, 440 * row.second);
        const double other = level(l, block, 4 * block, 440 * row.other);
        const double low = ok ? level(l, TH_DEFAULT_SAMPLES / 10, block, 440) : 0;
        const double later = ok ? level(l, TH_DEFAULT_SAMPLES * 6 / 10, block, 440) : 0;
        const double fallDb = 20 * log10(low / std::max(later, 1e-30));

        report(ok && second > 10 * other,
               "modalBank's \"" + m + "\" rings at its own second ratio",
               num(second) + " there, " + num(other) +
               " at another material's");
        if (m != "bell")
            report(ok && fabs(fallDb - 30) < 3,
                   "modalBank's \"" + m + "\" lowest partial falls 30 dB in half of "
                   "Decay (s)", num(fallDb) + " dB");
    }
}

/* The effects library's words: each changes a sound and makes its two
   sides differ, adds no DC, and at its no-effect setting passes the sound
   untouched. */
static void
effectsSound (const string &plugins)
{
    struct { const char *word, *wet, *dry; } rows[] = {
        { "chorus", "", "chorusMix = 0;" },
        { "ensemble", "", "ensembleMix = 0;" },
        { "tremolo", "tremoloPan = 1;", "tremoloDepth = 0;" },
        { "rotary", "", "rotaryMix = 0;" },
    };
    const string src = "node src osc::simple { freq = 440; waveform = 3; };\n";
    vector<float> dl, dr;

    if (!sides(plugins, stereoPatch("effects", src, "src->out", "src->out"), 1, dl, dr))
    {
        report(false, "the effects library's input plays", "it does not load");
        return;
    }

    for (const auto &row : rows)
    {
        const string word = row.word;
        const auto use = [&](const string &set) {
            return stereoPatch("effects", src + "node fx " + word +
                               " { in0 = src->out; in1 = src->out; " + set + " };\n",
                               "fx->out0", "fx->out1");
        };
        vector<float> l, r, ul, ur;
        const bool wet = sides(plugins, use(row.wet), 1, l, r);
        const bool dry = sides(plugins, use(row.dry), 1, ul, ur);
        const double d = rmsOf(dl);

        report(wet && rmsOf(l, dl) > 0.05 * d && rmsOf(l, r) > 0.05 * d,
               word + " changes the sound and makes its sides differ",
               "changed by " + num(rmsOf(l, dl) / d) + ", sides apart by " +
               num(rmsOf(l, r) / d));
        const double dc = std::max(fabs(meanOf(l) - meanOf(dl)), fabs(meanOf(r) - meanOf(dr)));

        report(wet && dc < 1e-3 * d, word + " adds no DC to a sound with none",
               "the mean moved by " + num(dc / d) + " of the sound's RMS");
        report(dry && rmsOf(ul, dl) < 1e-6 * d && rmsOf(ur, dr) < 1e-6 * d,
               word + " with " + row.dry + " passes the sound untouched",
               "changed by " + num(rmsOf(ul, dl) / d));
    }
}

/* Each control's fields by name, as the patch shows them. */
static Knobs
knobFields (const string &plugins, const string &text)
{
    thSynthTree *tree = parser(plugins).parseTreeText("templatecheck.dsp", text);
    Knobs out;

    if (tree == NULL)
        return out;
    for (const auto &c : tree->chanArgs())
    {
        thArg *a = c.second;
        std::map<string, string> &f = out[c.first];
        for (unsigned i = 0; i < a->len(); i++)
            f["value"] += (i ? "," : "") + num(a->values()[i]);
        f["min"] = num(a->min());
        f["max"] = num(a->max());
        f["label"] = a->label();
        f["units"] = a->units();
        f["group"] = a->group();
        f["widget"] = std::to_string((int)a->widgetType());
        f["step"] = std::to_string(a->step());
        f["text"] = a->text();
        for (const string &n : a->valueNames())
            f["names"] += n + ",";
    }
    delete tree;

    return out;
}

static string
spell (const Knobs &k)
{
    string out;

    for (const auto &c : k)
    {
        out += c.first + ":";
        for (const auto &f : c.second)
            out += " " + f.first + "=" + f.second;
        out += "\n";
    }

    return out;
}

/* One edit of a knob and what it says the knob becomes. */
struct KnobEdit
{
    string what;
    std::function<NodeEdit::Result (string &, string &)> edit;
    std::function<void (Knobs &)> says;
};

static vector<KnobEdit>
knobEdits (const string &k, const std::map<string, string> &f)
{
    const double min = atof(f.at("min").c_str()), max = atof(f.at("max").c_str());
    const string label = f.at("label"), group = f.at("group");
    const auto meta = [=](const string &what, double lo, double hi, const string &l,
                          const string &g) {
        return KnobEdit{ what + " @" + k,
                         [=](string &s, string &w) {
                             return NodeEdit::Text::setControlMeta(s, k, lo, hi, l, g, w); },
                         [=](Knobs &o) {
                             o[k]["min"] = num(lo);
                             o[k]["max"] = num(hi);
                             o[k]["label"] = l;
                             o[k]["group"] = g; } };
    };
    const double to = min + (max - min) * 0.375;

    return {
        { "moved @" + k,
          [=](string &s, string &w) { return NodeEdit::Text::setChanArg(s, k, to, w); },
          [=](Knobs &o) { o[k]["value"] = num(to); } },
        meta("widened", min, max + 1, label, group),
        meta("lowered", min - 1, max, label, group),
        meta("relabeled", min, max, "Mine", group),
        meta("unlabeled", min, max, "", group),
        meta("regrouped", min, max, label, "Mine"),
        meta("ungrouped", min, max, label, ""),
        { "renamed @" + k,
          [=](string &s, string &w) { return NodeEdit::Text::renameControl(s, k, k + "zz", w); },
          [=](Knobs &o) { o[k + "zz"] = o[k]; o.erase(k); } },
    };
}

/* The entry of `node', an element `base[k]' of the patch's own array,
   where its block writes `arg' as a list and nothing else: read from the
   tokens, owing nothing to the editor. False for anything else. */
static bool
listEntryOf (const string &text, const string &node, const string &arg,
             Tokens &entry)
{
    const string::size_type b = node.find('[');
    Tokens t;

    if (b == string::npos || node.find('.') != string::npos || !thLexString(text, t))
        return false;

    const string base = node.substr(0, b);
    const int k = atoi(node.c_str() + b + 1);

    for (size_t n = 0; n + 4 < t.size(); n++)
    {
        if (!(t[n].kind == thLexToken::WORD && t[n].text == "node" &&
              t[n + 1].text == base && punct(t[n + 2], "[")))
            continue;

        int depth = 0;

        for (size_t a = n; a + 2 < t.size(); a++)
        {
            if (punct(t[a], "{"))
                depth++;
            else if (punct(t[a], "}") && --depth == 0)
                return false;
            if (depth != 1 || t[a].text != arg || !punct(t[a + 1], "=") ||
                !punct(t[a + 2], "[") || !(punct(t[a - 1], "{") || punct(t[a - 1], ";")))
                continue;

            vector<Tokens> entries(1);
            int d = 0;
            size_t e = a + 3;

            for (; e < t.size() && t[e].kind != thLexToken::END; e++)
            {
                if (d == 0 && punct(t[e], "]"))
                    break;
                if (punct(t[e], "(") || punct(t[e], "["))
                    d++;
                else if (punct(t[e], ")") || punct(t[e], "]"))
                    d--;
                if (d == 0 && punct(t[e], ","))
                    entries.emplace_back();
                else
                    entries.back().push_back(t[e]);
            }
            if (e + 1 >= t.size() || !punct(t[e + 1], ";") || k >= (int)entries.size())
                return false;
            entry = entries[k];
            return true;
        }
    }

    return false;
}

/* Every arg of every node of every fixture with arrays, set, disconnected
   and given arithmetic: refused with no byte changed, or the graph as it
   was but for that arg -- of that element where its block writes a list,
   of every element where the block writes one line for all -- holding
   what the edit says. A plain number in a list is always its element's
   to set. */
static void
arrayEditsSayOnly (const string &plugins)
{
    vector<string> texts;

    for (const Twin &t : twins)
        if (strchr(t.templated, '[') != NULL)
            texts.push_back(string("name \"t\";\n") + VOICE + t.templated);

    const string lists =
        "name \"t\";\n@a1 = 0.3;\n"
        "node ionode {\n    channels = 2;\n    out[] = [sum(osc[]->out), osc[0]->out];\n"
        "    play = 1;\n};\n"
        "node osc[3] osc::simple {\n"
        "    freq = [110,   # low\n            220 * 2,\n            330];  # high\n"
        "    amp = 0.5 * [1, 2, 3];\n    phase = [@a1, 0, 0];\n    waveform = 1;\n};\n"
        "node m math::mul { in0 = osc[1]->out; in1 = 2; };\n"
        "io ionode;\n";
    string crlf;

    texts.push_back(lists);
    for (const char *p = lists.c_str(); *p; p++)
        crlf += *p == '\n' ? string("\r\n") : string(1, *p);
    texts.push_back(crlf);

    const double v = 0.375;
    int written = 0, wrong = 0, entries = 0;
    string example;

    for (const string &text : texts)
    {
        thSynthTree *tree = parser(plugins).parseTreeText("templatecheck.dsp", text);

        if (tree == NULL)
        {
            wrong++;
            example = "a fixture does not load:\n" + text;
            continue;
        }

        vector<std::pair<string, string> > args;

        for (const auto &n : tree->nodes())
            for (const auto &a : n.second->args())
                args.push_back(std::make_pair(n.first, a.first));
        delete tree;

        GraphArgs before;

        graphArgs(plugins, text, before);

        for (const auto &na : args)
            for (int kind = 0; kind < 3; kind++)
            {
                const string &node = na.first, &arg = na.second;
                Tokens entry;
                const bool own = listEntryOf(text, node, arg, entry);
                const bool number = own && !entry.empty() &&
                                    entry[0].kind == thLexToken::NUMBER &&
                                    (entry.size() == 1 ||
                                     (entry.size() == 2 && entry[1].kind == thLexToken::WORD));
                string after = text, why;
                const NodeEdit::Result r =
                    kind == 0 ? NodeEdit::Text::setValue(after, node, arg, v, why)
                    : kind == 1 ? NodeEdit::Text::disconnect(after, node, arg, v, why)
                                : NodeEdit::Text::setExpression(after, node, arg,
                                                                "1 + 1", why);
                const string what = string(kind == 0 ? "set" : kind == 1
                                           ? "disconnected" : "given arithmetic") +
                                    " " + node + "." + arg;
                string bad;
                GraphArgs got;

                if (r != NodeEdit::OK)
                {
                    if (after != text)
                        bad = "refused and changed the file";
                    else if (kind == 0 && number)
                        bad = "refused a plain number in its list: " + why;
                }
                else if (!graphArgs(plugins, after, got))
                    bad = "the edited file does not parse";
                else
                {
                    const string::size_type b = node.find('[');
                    const string base = dspSpellName(node.substr(0, b)) + "_";
                    const auto addressed = [&](const string &n) {
                        return n == dspSpellName(node) ||
                               (b != string::npos && !own &&
                                n.compare(0, base.size(), base) == 0 &&
                                n.find_first_not_of("0123456789", base.size()) ==
                                    string::npos);
                    };

                    written++;
                    entries += kind == 0 && own;

                    /* A node nothing reads any more is not built, so one
                       may go; none may come. */
                    for (const auto &n : got)
                    {
                        const auto w = before.find(n.first);

                        if (w == before.end() && bad.empty())
                            bad = n.first + " came";
                        for (const auto &a : n.second)
                            if (w != before.end() && !w->second.count(a.first) &&
                                bad.empty())
                                bad = n.first + "." + a.first + " came";
                    }
                    for (const auto &n : before)
                        for (const auto &a : n.second)
                        {
                            const auto g = got.find(n.first);

                            if (g == got.end())
                                continue;

                            const string now = !g->second.count(a.first)
                                               ? "(gone)" : g->second.at(a.first);
                            const bool mine = addressed(n.first) && a.first == arg;
                            const bool wired = a.second.find("->") != string::npos ||
                                               a.second[0] == '@';
                            const double want = kind == 2 ? 2 : v;

                            if (now != a.second && !mine && bad.empty())
                                bad = n.first + "." + a.first + " changed too";
                            if (mine && (kind != 1 || wired) && bad.empty() &&
                                fabs(atof(now.c_str()) - want) > 1e-4)
                                bad = n.first + "." + a.first + " is " + now;
                        }
                }

                if (!bad.empty())
                {
                    wrong++;
                    if (example.empty())
                        example = what + ": " + bad + ", in\n" + text + "\ngiving\n" + after;
                }
            }
    }

    report(written > 0 && entries > 0 && wrong == 0,
           "an edit of an array's element changes what it says, on the elements "
           "it says, and nothing else",
           std::to_string(written) + " written, " + std::to_string(entries) +
           " of them entries, " + std::to_string(wrong) + " wrong" +
           (example.empty() ? "" : ", as " + example));
}

/* A knob's heading names the use its node is in, the innermost; where two
   such would head alike, each takes its whole path. Two knobs a node, so
   no heading is a group of one, which the panel dissolves. */
static void
nestedHeadings (const string &plugins)
{
    const string text =
        "name \"t\";\n"
        "template oa { @ag = 0.5; @ag.widget = 1; @af = 330; @af.widget = 1;\n"
        "              node o osc::simple { freq = @af; amp = @ag; waveform = 1; };\n"
        "              port out = o->out; };\n"
        "template ob { @bg = 0.5; @bg.widget = 1; @bf = 330; @bf.widget = 1;\n"
        "              node o osc::simple { freq = @bf; amp = @bg; waveform = 1; };\n"
        "              port out = o->out; };\n"
        "template od { @dg = 0.5; @dg.widget = 1; @df = 330; @df.widget = 1;\n"
        "              node o osc::simple { freq = @df; amp = @dg; waveform = 1; };\n"
        "              port out = o->out; };\n"
        "template wa { node w oa { }; port out = w->out; };\n"
        "template wb { node w ob { }; port out = w->out; };\n"
        "template vd { node v od { }; port out = v->out; };\n"
        "node b1 wa { };\n"
        "node b2 wb { };\n"
        "node d vd { };\n"
        "node m math::add { in0 = b1->out + b2->out; in1 = d->out; };\n"
        "node ionode { channels = 1; out0 = m->out; play = 1; };\n"
        "io ionode;\n";
    ArgPanel panel;
    thPanel drawn;
    std::map<string, string> got;

    /* The panel reads thSynth::instance(), the first synth made. */
    parser(plugins).loadTreeText("templatecheck.dsp", text, 0, 100);
    panel.setChannel(0);
    panel.build(drawn);
    for (const char *k : { "ag", "bg", "dg" })
        if (const thPanelRow *row = drawn.find(k))
            got[k] = row->group;

    report(got["ag"] == "o (b1.w)" && got["bg"] == "o (b2.w)" && got["dg"] == "o (v)",
           "a knob inside a use inside a use is headed by the innermost use, or "
           "the whole path where two would head alike",
           "ag `" + got["ag"] + "', bg `" + got["bg"] + "', dg `" + got["dg"] + "'");
}

/* A knob a chain of templates passes down, each using the one before
   twice, stands for one declaration however long the chain. */
static void
originsOnce (void)
{
    string text = "name \"t\";\n"
                  "template c0 { @g = 1; port o = @g; };\n";

    /* Under the most uses a file may hold, and long enough that an
       origin kept per path would be kept 2^14 times. */
    for (int i = 1; i <= 14; i++)
        text += "template c" + std::to_string(i) + " { node a c" + std::to_string(i - 1) +
                " { }; node b c" + std::to_string(i - 1) + " { }; port o = a->o; };\n";
    text += "node x c14 { };\nnode ionode { channels = 1; out0 = x->o; };\nio ionode;\n";

    Tokens tokens;
    std::map<string, thTemplateKnob> sources;

    thLexString(text, tokens);

    const bool read = thTemplateKnobSources(tokens, sources);

    report(read && sources.count("g") && sources["g"].from.size() == 1,
           "a knob passed down a chain of templates has one declaration",
           sources.count("g") ? std::to_string(sources["g"].from.size()) + " sources"
                              : string("no knob"));
}

/* What the expander leaves of each use, at every level, and of each read
   of a use's port: what an editor draws a use from. A knob a use inside
   passes up is a parameter of each template above it, as any is. */
static void
useRecords (void)
{
    const string text = R"(name "t";
template l1 {
    @g = 0.5;
    @g.widget = 1;
    node o osc::simple { freq = 330; amp = @g; waveform = 1; };
    port out = o->out;
};
template l2 {
    node p l1 knobs "p" { };
    port out = p->out * 0.5;
};
template l3 {
    @h = 2;
    node q l2 { };
    node r math::mul { in0 = q->out; in1 = @h; };
    port out = r->out;
};
node z l3 { };
node ionode { channels = 1; out0 = z->out; play = 1; };
io ionode;
)";
    Tokens t;
    string why;
    thLexToken bad;
    thTemplateRecord rec;
    string got;

    thLexString(text, t);
    if (!thExpandTemplates(t, why, bad, rec))
        got = "does not expand: " + why;
    for (const thUseBox &u : rec.uses)
    {
        got += u.name + "(" + u.templ + " in '" + u.parent + "')";
        for (const thUseParam &p : u.params)
            got += " @" + p.name + (p.bound ? "=" + p.binding.text : " knob " + p.knob);
        for (const thUsePort &p : u.ports)
            got += " ->" + p.name + " '" + p.reads.text + "' " + p.wire;
        for (const thUseNode &n : u.nodes)
        {
            got += " [" + n.name + " " + n.type;
            for (const auto &a : n.args)
                got += " " + a.first + "=" + a.second.text;
            got += "]";
        }
        got += " made";
        for (const string &m : u.made)
            got += " " + m;
        got += "\n";
    }
    for (const thPortRead &r : rec.reads)
        got += "read " + r.node + "." + r.arg + " '" + r.reads.text + "'\n";

    const string want =
        "z(l3 in '') @h knob h @pg knob pg ->out 'r->out' z.r->out "
        "[z.r math::mul in0=q->out in1=@h] made z.q.p.o z.r\n"
        "z.q(l2 in 'z') @pg knob pg ->out 'p->out * 0.5'  made z.q.p.o\n"
        "z.q.p(l1 in 'z.q') @g knob pg ->out 'o->out' z.q.p.o->out "
        "[z.q.p.o osc::simple freq=330 amp=@g waveform=1] made z.q.p.o\n"
        "read ionode.out0 'z->out'\n";

    report(got == want, "each use, at every level, and each read of a port, as written",
           got == want ? "" : "\n" + got + "against\n" + want);

    /* A read the same arg's later line replaces is no read. */
    Tokens again;
    thTemplateRecord over;

    thLexString(text.substr(0, text.find("node ionode")) +
                "node ionode { channels = 1; out0 = z->out; out0 = 0; play = 1; };\n"
                "io ionode;\n", again);
    const bool expanded = thExpandTemplates(again, why, bad, over);

    report(expanded && over.reads.empty(), "a port read a later line replaces is not recorded",
           why + " " + std::to_string(over.reads.size()) + " reads");
}

/* A use's parameter set here or given back to its template: a line of the
   use's block written or removed, nothing else, and only where the
   template has a default to give it back to. */
static void
bindHere (void)
{
    const string base = string("name \"e\";\n") + VOICE + LFO + EDITED;
    const string wired = [&] {
        string s = base;
        s.replace(s.find("trigger = ionode->trigger; }"), 28,
                  "trigger = ionode->trigger; attack = @gain; }");
        return s;
    }();
    struct Row {
        const char *what;
        const string &from;
        const char *node, *arg;
        bool bound;
        const char *after;      /* the use's line after, or NULL: refused */
    };
    const Row rows[] = {
        { "a knob set here, in the unit its declaration has", base, "v", "attack", true,
          "node v voice { note = ionode->note; trigger = ionode->trigger; attack = 50 ms; };" },
        { "a knob set here in an empty block", base, "m", "depth", true,
          "node m lfo { depth = 2205; };" },
        { "a wire given back", wired, "v", "attack", false,
          "node v voice { note = ionode->note; trigger = ionode->trigger; };" },
        { "a first line given back", base, "v", "note", false, NULL },
        { "a knob given back", base, "v", "attack", false, NULL },
        { "a bound one set here", wired, "v", "attack", true, NULL },
        { "a node's arg", base, "g", "in0", true, NULL },
        { "a node's arg given back", base, "g", "in0", false, NULL },
        { "a use's unknown parameter", base, "v", "zz", true, NULL },
        { "no such node", base, "zz", "attack", true, NULL },
    };

    for (const Row &r : rows)
    {
        string text = r.from, why;
        /* 50 ms in samples, as the panel holds a knob's value. */
        const NodeEdit::Result got = NodeEdit::Text::setBound(text, r.node, r.arg, r.bound, 2205, why);
        const string line = "node " + string(r.node) + " ";
        const size_t at = text.find(line);
        const string after = at == string::npos ? "" : text.substr(at, text.find('\n', at) - at);
        string rest = text;

        if (r.after != NULL && at != string::npos)
            rest.replace(at, after.size(), r.from.substr(at, r.from.find('\n', at) - at));
        if (r.after == NULL)
            report(got != NodeEdit::OK && text == r.from, string("set here: ") + r.what + ", refused",
                   got == NodeEdit::OK ? "written" : "changed the file");
        else
            report(got == NodeEdit::OK && after == r.after && rest == r.from,
                   string("set here: ") + r.what,
                   got != NodeEdit::OK ? "refused: " + why : "\n" + text);
    }

    /* Set here and given back is the file it was, byte for byte. */
    string text = base, why;

    NodeEdit::Text::setBound(text, "v", "attack", true, 0.25, why);
    const bool set = text != base;

    NodeEdit::Text::setBound(text, "v", "attack", false, 0, why);
    report(set && text == base, "set here, then given back, is the file as it was", "\n" + text);

    /* Disconnecting a wire into a parameter with a default gives it back,
       its knob in its place; one with none is set to 0, as a node's is. */
    text = wired;
    NodeEdit::Text::disconnect(text, "v", "attack", 0, why);
    report(text == base, "a wire into a use cut gives the parameter back", "\n" + text);
    text = base;
    NodeEdit::Text::disconnect(text, "v", "note", 0, why);
    report(text.find("node v voice { note = 0;") != string::npos,
           "a wire into a use's required parameter cut leaves 0", "\n" + text);
}

/* A use deleted takes with it the patch's lines for a knob it left
   unbound, unless another use leaves it so too or the patch reads it. */
static void
deleteKnobs (void)
{
    const string base = string("name \"e\";\n") + VOICE + LFO + EDITED;
    const auto with = [&] (const string &line) {
        string s = base;
        return s.insert(s.find("node g math::mul"), line + "\n");
    };
    const struct {
        const char *what;
        string from;
        bool kept;
    } rows[] = {
        { "only it", base, false },
        { "only it, its value line never written", [&] {
              string t = base;
              return t.erase(t.find("@attack = 50 ms;\n"), 17);
          }(), false },
        { "another use leaving it unbound too",
          with("node v2 voice { note = 60; trigger = 0; };"), true },
        { "the patch reading it", with("node k math::mul { in0 = @attack; };"), true },
    };

    for (const auto &r : rows)
    {
        string text = r.from, why;
        int removed = 0;
        const NodeEdit::Result got = NodeEdit::Text::removeNode(text, "v", removed, why);
        const bool gone = text.find("node v voice") == string::npos;
        const bool kept = r.kept ? text.find("@attack = 50 ms;\n@attack.label = \"Atk\";\n") != string::npos
                                 : text.find("\n@attack") != string::npos;

        report(got == NodeEdit::OK && gone && kept == r.kept &&
                   text.find("node g math::mul { in0 = 0;") != string::npos,
               string("a use deleted, its knob's lines ") + (r.kept ? "kept: " : "with it: ") + r.what,
               why + "\n" + text);
    }
}

/* A use's place is saved under its own name; a line a file kept for one
   of its nodes, from before uses were drawn as one box, places nothing and
   is gone at the next save. */
static void
layoutKeys (const string &plugins)
{
    string text = string("name \"e\";\n") + VOICE + LFO + EDITED +
                  "# @layout v.env 10 20\n# @layout v 30 40\n";
    thSynthTree *tree = parser(plugins).parseTreeText("templatecheck.dsp", text);
    NodeGraph g;
    NodeLayout::PosMap pos;

    if (tree == NULL || !g.build(tree))
    {
        report(false, "a use's place is saved under its name", "does not build");
        delete tree;
        return;
    }
    delete tree;
    g.layout();
    NodeLayout::Text::read(text, pos);

    NodeGraph placed = g;
    const int v = g.boxByName("v");

    NodeLayout::apply(g, pos, placed);
    NodeLayout::Text::write(text, placed);
    report(v >= 0 && placed.boxes()[v].x == 30 && placed.boxes()[v].y == 40 &&
               text.find("# @layout v 30 40\n") != string::npos &&
               text.find("v.env") == string::npos,
           "a use's place is saved under its name, a line for its node dropped",
           "\n" + text.substr(text.find("# @layout")));
}

/* The view inside a use, at each level: the template's own nodes and its
   inner uses folded, wired as the template writes it, from its parameters
   and into its ports. */
static void
insideViews (const string &plugins)
{
    const string text = R"(name "t";
template l1 {
    @g = 0.5;
    @g.widget = 1;
    node o osc::simple { freq = 330; amp = @g; waveform = 1; };
    port out = o->out;
};
template l2 {
    @f;
    node p l1 knobs "p" { };
    node s math::mul { in0 = p->out; in1 = @f; };
    port out = s->out * 0.5;
};
template l3 {
    @h = 2;
    node q l2 { f = @h * 3; };
    node r math::mul { in0 = q->out; in1 = @h; };
    port out = r->out;
};
node z l3 { h = ionode->velocity; };
node ionode { channels = 1; out0 = z->out; play = 1; };
io ionode;
)";
    thSynthTree *tree = parser(plugins).parseTreeText("templatecheck.dsp", text);

    const struct { const char *path, *want; } rows[] = {
        { "z", "[parameters] [ports] [z.q l2 use] [z.q.f expression] [z.r math::mul]"
               " | z.q.out>z.r.in0 parameters.h>z.r.in1 parameters.h>z.q.f.@h"
               " z.q.f.out>z.q.f parameters.pg>z.q.pg z.r.out>ports.out"
               " | h: ionode->velocity pg: @pg" },
        { "z.q", "[parameters] [ports] [ports.out expression] [z.q.p l1 use]"
                 " [z.q.s math::mul]"
                 " | z.q.p.out>z.q.s.in0 parameters.f>z.q.s.in1 parameters.pg>z.q.p.g"
                 " z.q.s.out>ports.out.s->out ports.out.out>ports.out"
                 " | f: @h * 3 pg: @pg" },
        { "z.q.p", "[parameters] [ports] [z.q.p.o osc::simple]"
                   " | parameters.g>z.q.p.o.amp z.q.p.o.out>ports.out"
                   " | g: @pg" },
    };

    for (const auto &r : rows)
    {
        NodeGraph g;
        string got;

        if (tree == NULL || !g.buildInside(tree, r.path))
            got = "(no view)";
        else
        {
            vector<string> boxes;

            for (const NodeGraph::Box &b : g.boxes())
                boxes.push_back("[" + b.name + (b.plugin.empty() ? "" : " " + b.plugin) +
                                (b.isUse ? " use" : "") + "]");
            std::sort(boxes.begin() + 2, boxes.end());
            for (const string &b : boxes)
                got += (got.empty() ? "" : " ") + b;
            got += " |";
            for (const NodeGraph::Edge &e : g.edges())
                got += " " + g.boxes()[e.fromBox].name + "." +
                       g.boxes()[e.fromBox].ports[e.fromPort].name + ">" +
                       g.boxes()[e.toBox].name + "." + g.boxes()[e.toBox].ports[e.toPort].name;
            got += " |";
            for (const NodeGraph::Param &p : g.boxes()[0].params)
                got += " " + p.name + ": " + p.source;
        }
        report(got == r.want, string("inside ") + r.path + ", the template's own nodes and wires",
               "\n" + got + "\nagainst\n" + r.want);
    }
    report(tree != NULL && !NodeGraph().buildInside(tree, "z.r") &&
               !NodeGraph().buildInside(tree, "zz"),
           "inside a node or nothing, no view", "");
    delete tree;
}

/* A wire drawn as feedback closes a loop the signal goes round. A use is
   one box, but its port reading only some of its parameters is no loop
   back into the others. */
static void
feedbackWires (const string &plugins)
{
    const string head = "name \"t\";\nuse \"synth\";\n"
                        "template w { @x; @t; node a vca { input = @x; trigger = @t; velocity = 1; };\n"
                        "    port e = a->env; port o = a->out; };\n";
    const string io = "node ionode { channels = 1; out0 = f->out; play = 1; };\nio ionode;\n";
    const struct {
        const char *what, *patch;
        int want;
    } rows[] = {
        { "a use's envelope read back into its input",
          "node amp vca { input = f->out; trigger = ionode->trigger; velocity = 1; };\n"
          "node f math::mul { in0 = amp->env; in1 = 0.5; };\n", 0 },
        { "a use's output read back into its input",
          "node amp vca { input = f->out; trigger = ionode->trigger; velocity = 1; };\n"
          "node f math::mul { in0 = amp->out; in1 = 0.5; };\n", 1 },
        { "an inner use's envelope read back into the outer use's input",
          "node amp w { x = f->out; t = ionode->trigger; };\n"
          "node f math::mul { in0 = amp->e; in1 = 0.5; };\n", 0 },
        { "an inner use's output read back into the outer use's input",
          "node amp w { x = f->out; t = ionode->trigger; };\n"
          "node f math::mul { in0 = amp->o; in1 = 0.5; };\n", 1 },
        { "a use's output read back into its input through an array's elements",
          "template bk { @x; node t[3] math::mul { in0 = @x * ([] + 1); in1 = 0.5; };\n"
          "    node s math::add { in0 = t[0]->out; in1 = t[2]->out; }; port o = s->out; };\n"
          "node amp bk { x = f->out; };\n"
          "node f math::mul { in0 = amp->o; in1 = 0.5; };\n", 1 },
        { "two nodes reading each other",
          "node g math::mul { in0 = f->out; in1 = 0.5; };\n"
          "node f math::mul { in0 = g->out; in1 = 0.5; };\n", 1 },
    };

    for (const auto &r : rows)
    {
        thSynthTree *tree = parser(plugins).parseTreeText("templatecheck.dsp",
                                                          head + r.patch + io);
        NodeGraph g;
        int got = -1;

        if (tree != NULL && g.build(tree))
        {
            g.layout();
            got = g.feedbackCount();
        }
        delete tree;
        report(got == r.want, string("feedback wires: ") + r.what,
               std::to_string(got) + " against " + std::to_string(r.want));
    }
}

/* A knob a use inside a template leaves unbound is the patch's knob like
   any other: moved and relabeled, and the rest of it as its template
   declares it. Refused would pass the general check, so it is held to
   taking the edit here. */
static void
nestedKnobsEdit (const string &plugins)
{
    int edited = 0, wrong = 0;
    string example;

    for (const Twin &t : twins)
    {
        const string text = string("name \"t\";\n") + VOICE + t.templated;

        if (strstr(t.what, "a template using a template") == NULL &&
            strstr(t.what, "three levels") == NULL)
            continue;

        const Knobs before = knobFields(plugins, text);
        std::map<string, string> made;
        Tokens tk;

        thLexString(text, tk);
        thTemplateKnobs(tk, made);

        for (const auto &k : before)
            for (const KnobEdit &e : knobEdits(k.first, k.second))
            {
                if (!made.count(k.first) || e.what.compare(0, 7, "renamed") == 0)
                    continue;

                string after = text, why;
                Knobs says = before;

                e.says(says);
                edited++;
                if (e.edit(after, why) != NodeEdit::OK ||
                    knobFields(plugins, after) != says)
                {
                    wrong++;
                    if (example.empty())
                        example = e.what + ": " + why + "\n" + after;
                }
            }
    }

    report(edited > 0 && wrong == 0,
           "a knob a use inside a template leaves unbound takes every edit",
           std::to_string(edited) + " edits, " + std::to_string(wrong) + " wrong" +
           (example.empty() ? "" : ", as " + example));
}

/* Every knob of every fixture, edited once and twice in each way the
   editor edits one: refused with no byte changed, or every control just
   as it was but for what the edits say. */
static void
knobEditsSayOnly (const string &plugins)
{
    const string op = "template op {\n    @name = \"Op\";\n    @level = 0.5;\n"
        "    @level.widget = 1;\n    @level.max = 2;\n    @level.label = \"Level\";\n"
        "    @level.group = @name;\n    @tone = 0.1;\n    @tone.widget = 1;\n"
        "    node o osc::simple { freq = 220; amp = @level; waveform = @tone; };\n"
        "    port out = o->out;\n};\n"
        "template lv {\n    @level = 0.5;\n    @level.widget = 1;\n    @level.units = \"dB\";\n"
        "    node o osc::simple { freq = 220; amp = @level; };\n    port out = o->out;\n};\n";
    vector<string> texts = fixtures();

    for (const char *uses : {
             "node a op { name = \"A\"; level = @both; };\nnode b lv { level = @both; };\n",
             "@both.group = \"X\";\nnode a op { name = \"A\"; level = @both; tone = @both; };\n"
             "node b op { name = \"B\"; level = @both; };\n",
             "node a op knobs \"a\" { name = \"A\"; };\nnode b lv { };\n",
             "@both .units = \"Hz\";\nnode a lv { level = @both; };\n"
             "node b op knobs \"b\" { name = \"B\"; };\n" })
        texts.push_back("name \"t\";\n" + op + string(uses) +
                        "node ionode { channels = 1; out0 = a->out + b->out; play = 1; };\n"
                        "io ionode;\n");
    {
        string spaced = op;

        for (size_t at = 0; (at = spaced.find("@level.", at)) != string::npos; at += 8)
            spaced.insert(at + 6, " ");
        texts.push_back("name \"t\";\n" + spaced +
                        "node a lv { };\nnode b op knobs \"b\" { name = \"B\"; };\n"
                        "node ionode { channels = 1; out0 = a->out + b->out; play = 1; };\n"
                        "io ionode;\n");
    }

    int written = 0, wrong = 0;
    string example;

    const auto tryEdit = [&](const string &text, const Knobs &before, const KnobEdit &e,
                             const string &path) {
        string after = text, why;
        const NodeEdit::Result r = e.edit(after, why);

        if (r != NodeEdit::OK)
        {
            if (after != text && example.empty())
                example = path + ": refused and changed the file";
            wrong += after != text;
            return string();
        }

        Knobs says = before;
        e.says(says);
        const Knobs got = knobFields(plugins, after);

        written++;
        if (got != says)
        {
            wrong++;
            if (example.empty())
                example = path + ", in\n" + text + "\nis\n" + spell(got) + "not\n" + spell(says);
            return string();
        }
        return after;
    };

    for (const string &text : texts)
    {
        const Knobs before = knobFields(plugins, text);

        for (const auto &k : before)
            for (const KnobEdit &first : knobEdits(k.first, k.second))
            {
                const string once = tryEdit(text, before, first, first.what);

                if (once.empty())
                    continue;

                const Knobs mid = knobFields(plugins, once);

                for (const auto &k2 : mid)
                    for (const KnobEdit &then : knobEdits(k2.first, k2.second))
                        tryEdit(once, mid, then, first.what + ", then " + then.what);
            }
    }

    report(written > 0 && wrong == 0,
           "a knob edited changes that knob as the edit says and nothing else",
           std::to_string(written) + " written, " + std::to_string(wrong) + " wrong" +
           (example.empty() ? "" : ", as " + example));
}

static void
fuzz (int n)
{
    std::mt19937 dice(17);
    int read = 0, refused = 0, silent = 0;
    string example;

    const auto mutated = [&](const Tokens &base) {
        Tokens t(base);

        for (int m = 1 + dice() % 3; m > 0 && t.size() > 2; m--)
        {
            const size_t k = dice() % (t.size() - 1), j = dice() % (base.size() - 1);
            size_t e = k;

            switch (dice() % 5)
            {
            case 0: t.erase(t.begin() + k); break;
            case 1: t.insert(t.begin() + k, t[k]); break;
            case 2: if (k + 2 < t.size()) std::swap(t[k], t[k + 1]); break;
            case 3: t[k] = base[j]; break;
            case 4:
                /* A statement's tail, up to its `;'. */
                while (e + 1 < t.size() && !punct(t[e], ";"))
                    e++;
                t.erase(t.begin() + k, t.begin() + e);
                break;
            }
        }
        return t;
    };

    /* A library mutated under a patch using it: a peer in a room can
       hand one to every instrument. */
    {
        const string patch = string("name \"e\";\nuse \"fz\";\n") + (EDITED + 1);
        Tokens base, t;

        thLexString(string(VOICE) + LFO, base);
        thLexString(patch, t);
        for (int i = 0; i < n; i++)
        {
            const thUtil::GraphHold h =
                thUtil::addGraphText("templates/fz.dspt", dspSpell(mutated(base), false));
            vector<string> said;
            const int lines = (int)std::count(patch.begin(), patch.end(), '\n');
            const bool ok = thDspCheck(t, [&](int line, const string &msg) {
                said.push_back(msg);
                if (line < 1 || line > lines)
                {
                    silent++;
                    if (example.empty())
                        example = "line " + std::to_string(line) + " said of a patch of " +
                                  std::to_string(lines) + ": " + msg;
                }
            });

            ok ? read++ : refused++;
            if (!ok && said.empty())
            {
                silent++;
                if (example.empty())
                    example = "under " + patch;
            }
        }
    }

    for (const string &text : fixtures())
    {
        Tokens base;

        thLexString(text, base);

        for (int i = 0; i < n; i++)
        {
            Tokens t = mutated(base);

            vector<string> said;
            const bool ok = thDspCheck(t, [&](int, const string &msg) {
                said.push_back(msg);
            });

            ok ? read++ : refused++;
            if (!ok && said.empty())
            {
                silent++;
                if (example.empty())
                    example = dspSpell(t, false);
            }

            string json, why, spelled = dspSpell(t, false);
            thLexToken bad;
            std::map<string, vector<string> > shared;
            std::map<string, string> knobs;
            int removed = 0;

            if (!thTemplateCatalog(t, json, why, bad) && why.empty())
                silent++;
            thTemplateSharedKnobs(t, shared, why, bad);
            thTemplateKnobs(t, knobs);

            string a = spelled, b = spelled;

            if (NodeEdit::Text::setValue(a, "g", "in0", 0.5, why) != NodeEdit::OK && a != spelled)
                silent++;
            if (NodeEdit::Text::removeNode(b, "v", removed, why) != NodeEdit::OK && b != spelled)
                silent++;
        }
    }

    report(silent == 0 && read > 0 && refused > 0, "mutated fixtures are read or refused "
           "with a reason, an edit refused changes nothing, and nothing falls over",
           std::to_string(read) + " read, " + std::to_string(refused) + " refused" +
           (silent ? ", " + std::to_string(silent) + " refused silently, as:\n" + example : ""));
}

int
main (int argc, char *argv[])
{
    string plugins = PLUGIN_PATH;
    bool sweep = false;
    int first = argc, mutations = 0;

    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-p") && i + 1 < argc)
            plugins = argv[++i];
        else if (!strcmp(argv[i], "--corpus"))
            sweep = true;
        else if (!strcmp(argv[i], "--fuzz") && i + 1 < argc)
            mutations = atoi(argv[++i]);
        else
        {
            first = i;
            break;
        }

    if (plugins.back() != '/')
        plugins += '/';

    libraries();

    if (sweep)
        corpus(plugins, argc, argv, first);
    else if (mutations > 0)
        fuzz(mutations);
    else
    {
        twinsAgree(plugins);
        refusalsSay();
        libraryRefusalsSay(plugins);
        libraryIsPasted(plugins);
        librariesFound(plugins);
        librariesChange();
        librariesStandAlone();
        unisonSounds(plugins);
        modalBankSounds(plugins);
        effectsSound(plugins);
        stringsNeverControls();
        prefixedKnobsEdit(plugins);
        warningsSay(plugins);
        docsSay(plugins);
        namesShown(plugins);
        editsStayOut(plugins);
        knobEditsSayOnly(plugins);
        nestedKnobsEdit(plugins);
        nestedHeadings(plugins);
        useRecords();
        bindHere();
        deleteKnobs();
        layoutKeys(plugins);
        insideViews(plugins);
        feedbackWires(plugins);
        originsOnce();
        arrayEditsSayOnly(plugins);
    }

    /* Its plugins clean up with it. */
    for (auto &p : parsers)
        delete p.second;

    return failed;
}
