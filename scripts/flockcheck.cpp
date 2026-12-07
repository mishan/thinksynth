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
 * flockcheck -- a population of instruments, bred (src/NodeBreed.h).
 *
 * A saw with its filter taken out, bred toward itself as written, comes
 * nearer it; the same dice breed the same flock, through a save and
 * a load on the way; with no target the champion keeps changing and keeps
 * its level; and no member goes past the depth allowed.
 *
 *   flockcheck -p build/plugins/
 */

#include "config.h"

#include <stdio.h>
#include <math.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

#include "think.h"
#include "NodeBreed.h"
#include "NodeEvolve.h"

using std::string;
using std::vector;

static int failed = 0;

static void okOrFail (bool good, const string &what, const string &detail)
{
    if (good)
        printf("ok    %s\n", what.c_str());
    else
    {
        printf("FAIL  %s%s%s\n", what.c_str(), detail.empty() ? "" : ": ",
               detail.c_str());
        failed++;
    }

    fflush(stdout);
}

int main (int argc, char **argv)
{
    string pluginPath = PLUGIN_PATH;

    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-p") && i + 1 < argc)
            pluginPath = argv[++i];

    /* An enveloped saw through a filter, and the same with the filter
       taken out: small, so a generation is seconds. */
    const string filtered =
        "node ionode { channels = 1; out0 = vca->out; play = env->play; };\n"
        "io ionode;\n"
        "node freq misc::midi2freq { note = ionode->note; };\n"
        "node osc osc::simple { freq = freq->out; amp = ionode->velocity; "
        "waveform = 1; };\n"
        "node filt filt::svf { in = osc->out; cutoff = 700; res = 0.3; };\n"
        "node env env::adsr { a = 5 ms; d = 200 ms; s = 0.7; r = 100 ms;\n"
        "    trigger = ionode->trigger; };\n"
        "node vca mixer::mul { in0 = filt->out_low; in1 = env->out; };\n";
    const string svf = "node filt filt::svf { in = osc->out; cutoff = 700; "
                       "res = 0.3; };\n";
    string bare = filtered;

    bare.erase(bare.find(svf), svf.size());
    bare.replace(bare.find("in0 = filt->out_low"),
                 strlen("in0 = filt->out_low"), "in0 = osc->out");

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
    NodeBreed::Params params;
    string champion, why;
    size_t depth = 0;

    /* Five members, each edit tuned for one generation: enough to find a
       filter on the way to the target, and quick under the sanitizers. */
    params.population = 5;
    params.tune = 1;
    params.kinds = "splice";

    /* Toward the graph with the filter. */
    {
        const NodeBreed::Ear ear = NodeBreed::localEar(pluginPath, bare,
                                                       filtered, "");
        const double from = ear.target(bare);
        NodeBreed::Flock flock, loaded;
        double nearest = from;
        bool bred = NodeBreed::generation(&synth, bare, flock, params, 1, ear,
                                          champion, depth, why);

        nearest = std::min(nearest, ear.target(champion));

        /* Kept, and carried through text to an ear that has heard
           nothing: the distances and the tuning it holds come back. */
        const bool carried =
            bred && NodeBreed::load(NodeBreed::save(flock), loaded);
        const NodeBreed::Ear fresh = NodeBreed::localEar(pluginPath, bare,
                                                         filtered, "");
        string again;
        size_t depthAgain = 0;

        bred = bred && NodeBreed::generation(&synth, bare, flock, params, 2,
                                             ear, champion, depth, why);
        nearest = std::min(nearest, ear.target(champion));

        char said[96];

        snprintf(said, sizeof said, "%.2f dB -> %.2f dB", from, nearest);
        okOrFail(bred && nearest < from - 1, "a flock bred toward a target "
                 "comes nearer it", bred ? said : why);
        okOrFail(carried &&
                     NodeBreed::generation(&synth, bare, loaded, params, 2,
                                           fresh, again, depthAgain, why) &&
                     again == champion && depthAgain == depth &&
                     NodeBreed::save(loaded) == NodeBreed::save(flock),
                 "a flock bred toward a target, saved and loaded, breeds on "
                 "as it would have", why);

        /* Toward another target now: what each member carried is how near
           it is to that one. */
        const NodeBreed::Ear other = NodeBreed::localEar(pluginPath, bare,
                                                         bare, "");
        NodeBreed::Params toward = params;
        bool rescored = true;

        toward.heard = "the bare graph";
        /* Nothing bred, so every member comes through with the distance
           it was scored at, and every one is checked. */
        toward.mutation = 0;
        toward.crossover = 0;
        rescored = NodeBreed::generation(&synth, bare, flock, toward, 3,
                                         other, again, depthAgain, why);

        for (const NodeBreed::Member &m : flock.members)
        {
            string text;

            if (m.near >= 0)
                rescored &= NodeMutate::replay(&synth, bare, m.ops, text) &&
                            m.near == other.target(text);
        }

        okOrFail(rescored, "a flock heard against another target is "
                 "scored against it", why);
    }

    /* The same dice, the same flock -- one of them saved and loaded
       between every generation and heard by an ear that has heard nothing
       before, as a host that has just joined would hear it, on a graph with
       noise in it. Each child of two parents of one edit has to come back
       to one. */
    {
        string noisy = bare;

        noisy.replace(noisy.find("in0 = osc->out"), strlen("in0 = osc->out"),
                      "in0 = mix->out");
        noisy += "node hiss osc::noise { color = 0; amp = 0.05; };\n"
                 "node mix math::add { in0 = osc->out; in1 = hiss->out; };\n";

        const NodeBreed::Ear ear = NodeBreed::localEar(pluginPath, noisy, "",
                                                       "");

        /* What an ear measures is the graph's, not what it heard before. */
        {
            const NodeBreed::Ear other = NodeBreed::localEar(pluginPath,
                                                             noisy, "", "");
            double r[3], p[3];

            ear.level(noisy, r[0], p[0]);
            ear.level(noisy, r[1], p[1]);
            other.level(noisy, r[2], p[2]);

            const double a0 = ear.apart(noisy, bare),
                         a1 = ear.apart(noisy, bare),
                         a2 = other.apart(noisy, bare);

            okOrFail(r[0] == r[1] && r[0] == r[2] && p[0] == p[1] &&
                         p[0] == p[2] && a0 == a1 && a0 == a2,
                     "a graph with noise in it measures the same however "
                     "often its ear has listened", "");
        }
        NodeBreed::Flock kept, carried;
        bool same = true, changed = false, level = true, deep = true,
             sounds = true;
        double baseBright = 0, baseLow = 0, r0, p0;
        string heardAs;
        size_t da0 = 0;
        string last;
        double rms, peak, baseRms = 0, basePeak = 0;

        params.depth = 1;
        params.crossover = 1;
        params.kinds = "";
        ear.level(noisy, baseRms, basePeak);
        ear.tone(noisy, r0, p0, baseBright, baseLow);

        for (unsigned int g = 1; same && g <= 4; g++)
        {
            string a, b;
            size_t da, db;

            same = NodeBreed::generation(&synth, noisy, kept, params, 100 + g,
                                         ear, a, da, why);

            NodeBreed::Flock loaded;

            same &= NodeBreed::load(NodeBreed::save(carried), loaded) &&
                    NodeBreed::generation(&synth, noisy, loaded, params,
                                          100 + g,
                                          NodeBreed::localEar(pluginPath,
                                                              noisy, "", ""),
                                          b, db, why) &&
                    a == b && da == db &&
                    NodeBreed::save(loaded) == NodeBreed::save(kept);
            carried = loaded;

            changed |= g > 1 && a != last;
            last = a;
            level &= ear.level(a, rms, peak) &&
                     NodeMutate::keepsLevel(rms, peak, baseRms, basePeak);

            /* Its brightness within the octaves allowed, with one to
               spare for a flock with nothing better, and its low end. */
            double bright, low;
            char said[96];

            sounds &= ear.tone(a, rms, peak, bright, low) &&
                      std::fabs(std::log2(bright / baseBright)) < 2.5 &&
                      low > baseLow / 3;
            snprintf(said, sizeof said, " %.0f Hz %.2f", bright, low);
            heardAs += said;

            for (const NodeBreed::Member &m : kept.members)
                deep &= m.ops.size() <= params.depth;
        }

        okOrFail(same, "the same dice breed the same flock, saved and "
                 "loaded between generations or not", why);
        okOrFail(changed && level, "with no target the champion keeps "
                 "changing, and keeps its level", "");
        okOrFail(sounds && baseBright > 0, "with no target the champion "
                 "keeps near the declared graph's brightness and its low end",
                 std::to_string((int)baseBright) + " Hz " +
                 std::to_string(baseLow) + " declared;" + heardAs);
        /* And a depth that comes down holds every member to it, the
           carried ones too. */
        params.depth = 0;
        deep &= NodeBreed::generation(&synth, noisy, kept, params, 200, ear,
                                      last, da0, why);

        for (const NodeBreed::Member &m : kept.members)
            deep &= m.ops.empty();

        okOrFail(deep, "no member is more edits from the declared graph "
                 "than the depth allowed, nor once it comes down", why);
    }

    /* With no target, an edit that takes most of a real low end away is
       no champion however new it sounds: the bass is what makes the
       instrument the one it came from. Heard by an ear for which every
       edit is as new as an edit can be, a little quieter, and leaves a
       hundredth of the low end, so no dice can save it. */
    {
        double rms, peak;
        const NodeBreed::Ear real = NodeBreed::localEar(pluginPath, bare, "", "");

        real.level(bare, rms, peak);

        NodeBreed::Ear deaf;
        NodeBreed::Params p;

        deaf.level = [&] (const string &text, double &r, double &pk) {
            r = text == bare ? rms : rms * 0.9;
            pk = peak;
            return true;
        };
        deaf.tone = [&] (const string &text, double &r, double &pk, double &c,
                         double &low) {
            r = text == bare ? rms : rms * 0.9;
            pk = peak;
            c = 1000;
            low = text == bare ? 0.6 : 0.006;
            return true;
        };
        deaf.apart = [] (const string &text, const string &from) {
            return text == from ? 0.0 : 60.0;
        };
        p.population = 6;
        p.kinds = "";
        /* These ears hear no constant, so tuning has nothing to find. */
        p.tune = 0;

        NodeBreed::Flock flock;
        bool kept = true;
        string heard;

        for (unsigned int g = 1; kept && g <= 3; g++)
        {
            string a;
            size_t da;

            kept = NodeBreed::generation(&synth, bare, flock, p, 900 + g, deaf,
                                         a, da, why) && a == bare;
            heard = a;

            /* Not a member either: one would hold a place a sound edit
               could have. */
            for (const NodeBreed::Member &m : flock.members)
                kept &= m.ops.empty();
        }
        okOrFail(kept, "with no target an edit that loses most of the low "
                 "end is no champion, however new it sounds",
                 why.empty() ? heard : why);

        /* And a flock that already holds only such edits -- bred by an ear
           that let them in, a target since taken away -- plays the
           declared graph rather than one of them. */
        NodeBreed::Ear lenient = deaf;
        NodeBreed::Flock full;
        string a;
        size_t da;
        bool onlyEdits = true;

        lenient.tone = [&] (const string &text, double &r, double &pk,
                            double &c, double &low) {
            r = text == bare ? rms : rms * 0.9;
            pk = peak;
            c = 1000;
            low = 0.6;
            return true;
        };
        NodeBreed::generation(&synth, bare, full, p, 950, lenient, a, da, why);
        for (const NodeBreed::Member &m : full.members)
            onlyEdits &= !m.ops.empty();

        const bool played = NodeBreed::generation(&synth, bare, full, p, 951,
                                                  deaf, a, da, why);
        bool cleared = true;

        /* And keeps none of them: one carried would hold a place. */
        for (const NodeBreed::Member &m : full.members)
            cleared &= m.ops.empty();

        okOrFail(onlyEdits && played && a == bare && cleared, "a flock of "
                 "nothing but edits that lose the low end plays the declared "
                 "graph, and keeps none of them",
                 !onlyEdits ? "the flock still held the declared graph"
                 : !cleared ? "an edit it turned away is still a member"
                            : why.empty() ? a : why);
    }

    /* One mutate's tries find an edit to hear, however many edits the
       graph turns away or cannot tell from itself. With a population of
       two the one member past the declared graph is one mutate's tries,
       and any edit heard outbids the declared graph, so the champion is the
       declared graph only when no try found one. */
    {
        double rms, peak;
        const NodeBreed::Ear real = NodeBreed::localEar(pluginPath, bare, "", "");

        real.level(bare, rms, peak);

        NodeBreed::Params p;

        p.population = 2;
        p.depth = 1;
        p.kinds = "splice";
        p.tune = 0;

        const auto starved = [&] (const NodeBreed::Ear &ear)
        {
            string out;

            for (unsigned int dice = 1; dice <= 16; dice++)
            {
                NodeBreed::Flock flock;
                string a;
                size_t da;

                if (!NodeBreed::generation(&synth, bare, flock, p, dice, ear,
                                           a, da, why) || a == bare)
                    out += " " + std::to_string(dice);
            }

            return out;
        };

        /* Every edit on one signal wire turned away -- an envelope a
           filter cannot go into -- and every other heard a little
           quieter. */
        for (const string wired : { "in0 = osc->out", "in1 = env->out",
                                    "out0 = vca->out" })
        {
            NodeBreed::Ear picky;

            picky.level = [&] (const string &text, double &r, double &pk) {
                r = text == bare ? rms : rms * 0.9;
                pk = peak;
                return text.find(wired) != string::npos;
            };
            picky.apart = [] (const string &text, const string &from) {
                return text == from ? 0.0 : NodeBreed::NOVELTY_DB;
            };

            const string dice = starved(picky);

            okOrFail(dice.empty(), "every edit on `" + wired + "' turned "
                     "away, the breeder finds another", "dice" + dice);
        }

        /* Every edit but a filter's sounding as the declared graph does --
           an EQ left flat, an echo with a ring of no length. */
        const auto filtered = [] (const string &text)
        {
            return text.find("filt::") != string::npos;
        };
        NodeBreed::Ear same;

        same.level = [&] (const string &text, double &r, double &pk) {
            r = filtered(text) ? rms * 0.9 : rms;
            pk = peak;
            return true;
        };
        same.apart = [&] (const string &text, const string &from) {
            return filtered(text) == filtered(from) ? 0.0
                                                    : NodeBreed::NOVELTY_DB;
        };

        const string dice = starved(same);

        okOrFail(dice.empty(), "an edit that sounds as the graph did is no "
                 "edit found", "dice" + dice);
    }

    /* Nothing to grow is a flock of the declared graph. */
    {
        NodeBreed::Flock still;
        bool none = true;

        params.depth = 0;

        for (unsigned int g = 1; none && g <= 2; g++)
            none = NodeBreed::generation(&synth, bare, still, params, g,
                                         NodeBreed::localEar(pluginPath, bare,
                                                             "", ""),
                                         champion, depth, why) &&
                   champion == bare && depth == 0;

        okOrFail(none, "a flock allowed no edits stays the declared graph",
                 why);
    }

    NodeBreed::Flock bad;

    okOrFail(!NodeBreed::load("flock\t0\t5\nab", bad) &&
                 !NodeBreed::load("member\t0\n", bad),
             "a flock that is not one does not load", "");

    printf("\n%d failure(s)\n", failed);

    return failed;
}
