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
 * loopargcheck -- a loop's args, resolved once a window, never go stale.
 *
 *   scripts/loopargcheck -p build/plugins/
 *
 * runLoop keeps what each arg of a node on a loop resolves to for the
 * window (thSynthTree::setResolveLoopArgs). A voice whose loop reads two
 * knobs and a node off the loop plays while everything that moves an arg
 * between windows happens:
 *
 *   - the knobs move, and one of them glides, a sample at a time on the
 *     loop;
 *   - a chanarg the loop reads is swapped for a new arg of another length
 *     under a held note, which re-points the voice, and swapped back;
 *   - the patch is loaded again over the channel, a live edit, with the
 *     held note finishing on the graph it started on;
 *   - short notes come and go, so voices are restored from the pool.
 *
 * The render must equal one that resolves every arg at every sample, bit
 * for bit, at each window length. Each of the moves must change the
 * render too, or it showed nothing, and a voice must have been restored.
 *
 * Exit status is the number of failures.
 */

#include "config.h"

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "think.h"

using std::string;
using std::vector;

#define WINDOWS 96

enum Move { KNOB, GLIDE, SWAP, EDIT, MOVES, ALL = MOVES };

static const char *moveName[MOVES] = { "a knob", "a glide", "a chanarg swap",
                                       "a live edit" };

/* On the loop, `damp' reads @c, the chanarg that is swapped, `fb' glides
   @g and `sum' reads `o', off it. */
static string patch (float gain)
{
    return "@g = 0.5;\n@c = 0.6;\n"
           "node freq misc::midi2freq { note = ionode->note; };\n"
           "node o osc::simple { freq = freq->out; };\n"
           "node k math::mul { in0 = 0.8; in1 = " + std::to_string(gain) +
           "; };\n"
           "node sum mixer::add { in0 = o->out; in1 = damp->out; };\n"
           "node fb mixer::mul { in0 = sum->out; in1 = @g; };\n"
           "node damp math::mul { in0 = fb->out; in1 = @c; };\n"
           "node out mixer::mul { in0 = sum->out; in1 = k->out; };\n"
           "node e env::adsr { a = 0; d = 0; s = 1; r = 1 ms;"
           " trigger = ionode->trigger; };\n"
           "node ionode { channels = 1; out0 = out->out;"
           " play = e->play; };\n"
           "io ionode;\n";
}

static bool render (const string &plugins, unsigned int windowlen,
                    bool resolve, Move skip, vector<float> &samples,
                    unsigned long *restarts)
{
    thSynth synth(plugins, windowlen, TH_DEFAULT_SAMPLES);

    if (synth.loadTreeText("loopargcheck", patch(1), 0, 100) == NULL)
        return false;

    synth.setLimiter(false);
    thSynthTree::setResolveLoopArgs(resolve);

    const int frame = synth.audioChannelCount() * synth.getWindowlen();

    samples.clear();

    for (int w = 0; w < WINDOWS; w++)
    {
        if (w == 0)
            synth.addNote(0, 45, 100);
        else if (w == 70)
            synth.delNote(0, 45);

        const int key = 60 + 7 * ((w / 6) % 3);

        if (w % 6 == 1)
            synth.addNote(0, key, 100);
        else if (w % 6 == 4)
            synth.delNote(0, key);

        if (skip != KNOB && w % 5 == 2 && (w < 20 || w >= 40))
            synth.getChanArg(0, "c")->setValue(0.4f + 0.1f * (w % 3));
        if (skip != GLIDE && w % 7 == 3)
            synth.getChanArg(0, "g")->setValue(w % 2 ? 0.3f : 0.7f);
        /* A new length, or setChanArg writes the value into the arg that
           is there instead of swapping it. */
        static const float three[3] = { 0.2f, 0.3f, 0.4f };

        if (skip != SWAP && w == 20)
            synth.setChanArg(0, new thArg(string("c"), three, 3));
        else if (skip != SWAP && w == 40)
            synth.setChanArg(0, new thArg(string("c"), 0.9f));
        if (skip != EDIT && w == 30 &&
            synth.loadTreeText("loopargcheck", patch(0.5f), 0, 100) == NULL)
            return false;

        synth.process();

        const float *buf = synth.getOutput();

        samples.insert(samples.end(), buf, buf + frame);
    }

    *restarts += synth.getChannel(0)->restarts();
    thSynthTree::setResolveLoopArgs(true);

    return true;
}

int main (int argc, char **argv)
{
    string plugins;
    int failed = 0;
    unsigned long restarts = 0;

    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-p") && i + 1 < argc)
            plugins = argv[++i];

    if (plugins.empty())
    {
        fprintf(stderr, "usage: %s -p <plugindir>\n", argv[0]);
        return 2;
    }

    if (plugins[plugins.size() - 1] != '/')
        plugins += '/';

    const unsigned int windowlens[] = { 37, 128 };

    for (unsigned int windowlen : windowlens)
    {
        vector<float> cached, chased, without;

        if (!render(plugins, windowlen, true, ALL, cached, &restarts) ||
            !render(plugins, windowlen, false, ALL, chased, &restarts))
        {
            printf("FAIL  window %u: does not load\n", windowlen);
            return failed + 1;
        }

        for (int m = 0; m < MOVES; m++)
        {
            unsigned long none = 0;

            if (!render(plugins, windowlen, true, (Move)m, without, &none) ||
                without == cached)
            {
                printf("FAIL  window %u: %s changes nothing\n", windowlen,
                       moveName[m]);
                failed++;
            }
        }

        size_t first = 0;

        while (first < cached.size() && first < chased.size() &&
               !memcmp(&cached[first], &chased[first], sizeof(float)))
            first++;

        if (cached.size() != chased.size() || first < cached.size())
        {
            printf("FAIL  window %u: differs from a render resolving every "
                   "sample at sample %zu\n", windowlen, first);
            failed++;
        }
        else
            printf("ok    window %u: %zu samples the same\n", windowlen,
                   cached.size());
    }

    if (restarts == 0)
    {
        printf("FAIL  no voice was restored from the pool\n");
        failed++;
    }

    return failed;
}
