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

/* Chorus: a short delay whose tap keeps moving.
 *
 * One line, `taps' readers on it, each swinging `depth' samples either
 * way around `delay' as its LFO takes it, all at `rate' and spread
 * across half a cycle. A reader that is moving reads at the
 * wrong speed, and reading a recording at the wrong speed is a pitch
 * shift, so each tap is the input a few cents sharp or flat and a few
 * milliseconds late. Two or three of those against the dry signal is
 * more than one player playing: not a copy but a section, which is what
 * an ensemble is and what the name means.
 *
 * HALF A CYCLE, NOT A WHOLE ONE, and that is the one arithmetic detail
 * here worth arguing about. Taps spread evenly around the whole cycle
 * are a set of vectors at equal angles, and a set of vectors at equal
 * angles sums to nothing: two taps half a cycle apart are exact mirrors
 * -- one as sharp as the other is flat at every instant -- and three at
 * a third of a cycle are no better. Summed to one output their pitch
 * shifts cancel *exactly*, leaving a tremolo at a multiple of the rate,
 * which is a real effect and is not this one. (A stereo unit spreads
 * its taps around the whole cycle and gets away with it by sending the
 * mirrors to opposite speakers, where they never meet. This node has
 * one output; a graph that wants stereo instantiates two of it, which
 * is what fx/chorus.dsp does.)
 *
 * Spread across half a cycle instead, the same vectors span at most a
 * hundred and eighty degrees and cannot cancel, at any depth and at any
 * frequency. The gate in statecheck is exactly that: a second tap has to
 * leave the sidebands the first one makes standing rather than take them
 * away.
 *
 * IT IS NOT A VIBRATO, and the difference is the mix. `misc::vibrato'
 * bends a frequency before an oscillator reads it, so what comes out is
 * one voice, in tune with itself, wobbling. This shifts an *output* by
 * moving where it is read from, and then puts the unshifted signal back
 * beside it -- so what comes out is two voices that disagree, which is
 * the beating everybody means by chorus. Neither can do the other's job:
 * a vibrato has no second voice and a chorus cannot bend a note it has
 * not heard yet.
 *
 * INTERPOLATED, because the tap lands between samples and the whole
 * effect is in that fraction. Reading the nearest sample instead would
 * quantize the pitch shift into a staircase of exact-sample delays, and
 * the steps between them are the clicks a cheap chorus makes. Linear
 * here: a cubic would cost four reads a tap to fix a treble loss that a
 * quarter-percent-detuned copy of the signal buries anyway.
 *
 * FEEDBACK MAKES IT A FLANGER, and nothing else has to change. The taps'
 * average goes back into the line's write, so one reflection becomes a
 * resonance: the comb's peaks sharpen, and with `delay' under a couple of
 * hundred samples and `depth' most of it the sweep is the jet-engine sound
 * rather than an ensemble. Negative feedback inverts what is written and
 * moves the peaks to where the notches were -- odd harmonics only, which is
 * the hollow half of the sound and the reason the arg is signed.
 *
 * The loop's gain at a peak is 1/(1 - |feedback|), so the ceiling is short
 * of 1 (see CHORUS_FEEDBACK_MAX) and the output is louder than the input by
 * that much wherever the comb peaks. That is what `mix' is for.
 *
 * SIZED FROM ITS ARGS, so `delay' and `depth' together size the line,
 * and it only ever grows: a line that shrank, or grew by being
 * reallocated empty, would be silence on the wet side for a line's
 * length, and a knob dragged across a window boundary would click once
 * a window. Growing, the history is copied across, newest at the write
 * head, so a reader that reaches further back finds older samples where
 * it used to find the end of the line.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <algorithm>

#include "think.h"
#include "chorus.h"

enum {IN_ARG, IN_RATE, IN_DEPTH, IN_DELAY, IN_MIX, IN_TAPS, IN_PHASE,
      IN_FEEDBACK, OUT_ARG, INOUT_BUFFER, INOUT_STATE};
std::atomic<int> args[INOUT_STATE + 1];

static const char desc[] = "Chorus (moving taps on a short delay)";
thPlugin::State    mystate = thPlugin::ACTIVE;

void module_cleanup (thPlugin *plugin)
{
}

/* A voice reserves a window's worth for each output and state arg, and a
   host's window can be shorter than the line or the state. A voice's line
   is sized for the longest it can grow to, so the audio thread never
   grows it. */
void module_prepare (thNode *node, thSynthTree *mod, unsigned int samples,
                     int voice)
{
    if (voice)
    {
        mod->getArg(node, args[INOUT_BUFFER])->reserve(samples / 2 + 3);
        mod->getArg(node, args[INOUT_STATE])->reserve(CHORUS_STATE);
    }
}

int module_init (thPlugin *plugin)
{
    plugin->setDesc (desc);
    plugin->setState (mystate);

    args[IN_ARG] = plugin->regArg("in", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_ARG], "Signal in");
    plugin->setArgRange(args[IN_ARG], TH_MIN, TH_MAX);
    plugin->setArgUnits(args[IN_ARG], "full scale");
    args[IN_RATE] = plugin->regArg("rate", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_RATE], "How fast the taps move");
    plugin->setArgUnits(args[IN_RATE], "Hz");
    plugin->setArgRange(args[IN_RATE], 0, CHORUS_RATE_MAX);
    args[IN_DEPTH] = plugin->regArg("depth", thPlugin::ARG_IN);
    /* Samples, so a .dsp writes `2 ms'. How far the tap swings either
       way from `delay', which is what sets how far out of tune the
       copies go: the shift is the rate of change of this. */
    plugin->setArgDesc(args[IN_DEPTH],
                       "How far each tap swings either side of `delay'");
    plugin->setArgUnits(args[IN_DEPTH], "samples");
    args[IN_DELAY] = plugin->regArg("delay", thPlugin::ARG_IN);
    plugin->setArgDesc(args[IN_DELAY],
                       "Where the taps sit when their LFO is at zero");
    plugin->setArgUnits(args[IN_DELAY], "samples");
    args[IN_MIX] = plugin->regArg("mix", thPlugin::ARG_IN);
    /* The dry signal is half of the effect and not a courtesy: the
       beating is between the copies and the original. At 1 there is
       nothing to beat against and what is left is a detuned copy. */
    plugin->setArgDesc(args[IN_MIX],
                       "0 is the dry signal, 1 is the moving taps alone");
    plugin->setArgRange(args[IN_MIX], 0, 1);
    args[IN_TAPS] = plugin->regArg("taps", thPlugin::ARG_IN);
    plugin->setArgStep(args[IN_TAPS], 1);
    plugin->setArgDesc(args[IN_TAPS],
                       "How many readers, spread across half the LFO's "
                       "cycle");
    plugin->setArgRange(args[IN_TAPS], 1, CHORUS_TAPS_MAX);
    plugin->setArgDefault(args[IN_TAPS], 2);
    args[IN_PHASE] = plugin->regArg("phase", thPlugin::ARG_IN);
    /* Turns, so half is the far side of the cycle. It is how two of
       these become a stereo pair: one graph, two nodes, one of them
       reading where the other is not. */
    plugin->setArgDesc(args[IN_PHASE],
                       "Where this node's LFO starts, as a fraction of "
                       "its cycle");
    plugin->setArgRange(args[IN_PHASE], 0, 1);
    args[IN_FEEDBACK] = plugin->regArg("feedback", thPlugin::ARG_IN);
    /* The taps' average back into the line's write, which turns the comb
       from one reflection into a resonance -- and turns this node into a
       flanger. Negative inverts what is written, so the comb's peaks land
       where its notches were: the odd-harmonic series, which is the hollow
       half of the sound.

       It raises the level, and that is arithmetic rather than a fault: the
       peaks are 1/(1 - |feedback|) times the input, so 0.9 is ten of them.
       `mix' and the channel's own level are what that is for. */
    plugin->setArgDesc(args[IN_FEEDBACK],
                       "How much of the taps goes back into the line: 0 is a "
                       "chorus, and either end is a flanger");
    plugin->setArgRange(args[IN_FEEDBACK], -CHORUS_FEEDBACK_MAX,
                        CHORUS_FEEDBACK_MAX);

    args[OUT_ARG] = plugin->regArg("out", thPlugin::ARG_OUT);
    plugin->setArgDesc(args[OUT_ARG], "The signal and its moving copies");
    plugin->setArgUnits(args[OUT_ARG], "full scale");

    args[INOUT_BUFFER] = plugin->regArg("buffer", thPlugin::ARG_STATE);
    args[INOUT_STATE] = plugin->regArg("state", thPlugin::ARG_STATE);

    return 0;
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    float *out;
    float *state;
    thArg *in_arg, *in_rate, *in_depth, *in_delay, *in_mix, *in_taps;
    thArg *in_phase, *in_feedback;
    thArg *out_arg;
    thArg *inout_buffer, *inout_state;
    unsigned int i;
    thkChorus chorus;

    in_arg = mod->getArg(node, args[IN_ARG]);
    in_rate = mod->getArg(node, args[IN_RATE]);
    in_depth = mod->getArg(node, args[IN_DEPTH]);
    in_delay = mod->getArg(node, args[IN_DELAY]);
    in_mix = mod->getArg(node, args[IN_MIX]);
    in_taps = mod->getArg(node, args[IN_TAPS]);
    in_phase = mod->getArg(node, args[IN_PHASE]);
    in_feedback = mod->getArg(node, args[IN_FEEDBACK]);

    inout_buffer = mod->getArg(node, args[INOUT_BUFFER]);
    inout_state = mod->getArg(node, args[INOUT_STATE]);

    chorus.at = (unsigned int)(*inout_state)[0];
    /* In float, and stepped in float, so that a window boundary is not an
       event: a running sum kept wider than it is stored comes out
       different at one sample a window than at five hundred. */
    chorus.phase = (*inout_state)[1];

    if (inout_state->len() >= CHORUS_STATE)
    {
        chorus.left = (int)(*inout_state)[2];
        chorus.drawn = (int)(*inout_state)[3];

        for (int t = 0; t < CHORUS_TAPS_MAX; t++)
        {
            chorus.lfo[t] = (*inout_state)[4 + t];
            chorus.slope[t] = (*inout_state)[4 + CHORUS_TAPS_MAX + t];
        }
    }

    state = inout_state->allocate(CHORUS_STATE);

    out_arg = mod->getArg(node, args[OUT_ARG]);
    out = out_arg->allocate(windowlen);

    for (i = 0; i < windowlen; i++)
        out[i] = chorus.step(inout_buffer->values(), inout_buffer->len(),
                             [&](unsigned int n) {
                                 return inout_buffer->resize(n, samples / 2 + 3);
                             },
                             (*in_arg)[i], (*in_rate)[i], (*in_depth)[i],
                             (*in_delay)[i], (*in_mix)[i], (*in_taps)[i],
                             (*in_phase)[i], (*in_feedback)[i], samples);

    state[0] = (float)chorus.at;
    state[1] = chorus.phase;
    state[2] = (float)chorus.left;
    state[3] = (float)chorus.drawn;

    for (int t = 0; t < CHORUS_TAPS_MAX; t++)
    {
        state[4 + t] = chorus.lfo[t];
        state[4 + CHORUS_TAPS_MAX + t] = chorus.slope[t];
    }

    return 0;
}
