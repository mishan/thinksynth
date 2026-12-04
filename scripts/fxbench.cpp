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
 * fxbench -- what one window of a channel effect costs.
 *
 *   build/scripts/fxbench build/plugins/ dsp/fx/echo.dsp [--installed]
 *
 * The effect runs on two sines, 128 frames a window at 48 kHz: 128 windows
 * to warm up, then 1024 timed. Prints the first window's time, the mean
 * and p99 of the timed ones in microseconds, and the output's energy, as
 * CSV. Input generation is outside the timing. --installed adds the
 * build's compiled graphs, the shipped ones and the check fixtures, and
 * fails unless the effect runs compiled; without it, unless it runs on its
 * nodes. One effect a process, so each run starts cold.
 */

#include "config.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "think.h"
#include "thChanEffect.h"
#include "thCompiled.h"

/* The check fixtures' compiled graphs, which the build writes. */
void thCheckInstall (void);

int main (int argc, char **argv)
{
    const bool installed = argc == 4 && !strcmp(argv[3], "--installed");
    if (argc != 3 && !installed)
    {
        fprintf(stderr, "usage: fxbench plugins/ effect.dsp [--installed]\n");
        return 2;
    }
    constexpr int frames = 128, rate = 48000, warmup = 128, blocks = 1024;
    if (installed)
    {
        thCompiledInstall();
        thCheckInstall();
    }
    thSynth synth(argv[1], frames, rate);
    thSynthTree *tree = synth.parseTree(argv[2]);
    if (!tree || !tree->takesInput())
    {
        delete tree;
        return 1;
    }
    tree->reserveWindow(frames);
    tree->prepare(true);
    thChanEffect effect(tree, 2, frames);
    if (tree->compiled() != installed)
    {
        fprintf(stderr, "%s runs %s\n", argv[2], tree->compiled() ? "compiled" : "on its nodes");
        return 1;
    }

    std::vector<double> windowUs;
    windowUs.reserve(blocks);
    double firstUs = 0, timedSeconds = 0, energy = 0;
    float samples[frames * 2];
    for (int w = 0; w < blocks + warmup; ++w)
    {
        for (int i = 0; i < frames; ++i)
        {
            const double t = double(w * frames + i) / rate;
            samples[2*i] = 0.25f * std::sin(1382.3 * t);
            samples[2*i+1] = 0.25f * std::sin(1866.1 * t);
        }
        auto begin = std::chrono::steady_clock::now();
        if (!effect.process(samples, 2, frames))
            return 1;
        const double elapsedSeconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        if (w == 0) firstUs = elapsedSeconds * 1e6;
        if (w < warmup) continue;
        timedSeconds += elapsedSeconds;
        windowUs.push_back(elapsedSeconds * 1e6);
        for (float sample : samples) energy += double(sample) * sample;
    }
    if (!(energy > 0) || !std::isfinite(energy)) return 1;
    std::sort(windowUs.begin(), windowUs.end());
    puts("first_us,mean_us,p99_us,energy");
    printf("%.3f,%.3f,%.3f,%.9g\n", firstUs, timedSeconds * 1e6 / blocks,
           windowUs[(99 * blocks + 99) / 100 - 1], energy);
    return 0;
}
