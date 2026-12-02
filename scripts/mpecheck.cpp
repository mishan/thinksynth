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
 * mpecheck -- MIDI's pitch bend, and an MPE controller's per-note bend,
 * pressure and timbre, reaching the notes they are for; and without MPE,
 * channel pressure, the mod wheel and expression on the channel's chanargs.
 *
 * Each row plays MIDI bytes into gthMidiPlay on a real synth and reads back
 * what each held note's voice says its note and aux values are now, or
 * what the channel's chanargs hold.
 */

#include "config.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "think.h"
#include "gthMidiPlay.h"

namespace fs = std::filesystem;
using std::string;

static int failed = 0;

static const char GRAPH[] =
    "node ionode { channels = 1; out0 = osc->out; play = env->play; };\n"
    "node freq misc::midi2freq { note = ionode->note; };\n"
    "node env env::adsr { a = 0; d = 0; s = th_max; r = 1 ms;\n"
    "                     trigger = ionode->trigger; };\n"
    "node osc osc::simple { freq = freq->out; waveform = 0;\n"
    "                       amp = 0.5 + ionode->aux0 * 0 + ionode->aux1 * 0; };\n"
    "io ionode;\n";

/* "note=<n> a0=<x> a1=<y>" for a held note on a synth channel, or "gone". */
static string
voice (thSynth &synth, int chan, int note)
{
    thMidiNote *v = synth.getChannel(chan)->getNote(note);
    char s[64];

    if (!v)
        return "gone";

    thNode *io = v->synthTree()->IONode();

    /* Two places: a 14-bit bend doesn't land on a semitone exactly. */
    snprintf(s, sizeof(s), "note=%.2f a0=%.2f a1=%.2f", (*io->getArg("note"))[0],
             (*io->getArg("aux0"))[0], (*io->getArg("aux1"))[0]);
    return s;
}

struct Row
{
    const char *name;
    int         mpe;        /* the synth channel MPE folds to, or -1 */
    const char *midi;       /* hex messages, three bytes each */
    int         chan, note; /* the voice to read */
    const char *want;
};

static const Row ROWS[] = {
    { "a bend wheel bends what its channel holds", -1,
      "90 3c 64  e0 7f 7f", 0, 60, "note=62.00 a0=0.00 a1=0.00" },
    { "a bend wheel at rest is the note", -1,
      "90 3c 64  e0 00 40", 0, 60, "note=60.00 a0=0.00 a1=0.00" },
    { "a note played while bent starts bent", -1,
      "e0 00 60  90 3c 64", 0, 60, "note=61.00 a0=0.00 a1=0.00" },
    { "another channel's bend is its own", -1,
      "90 3c 64  e1 7f 7f", 0, 60, "note=60.00 a0=0.00 a1=0.00" },
    { "a bent note still ends", -1,
      "90 3c 64  e0 7f 7f  80 3c 00", 0, 60, "gone" },
    { "MPE plays every member channel on one synth channel", 2,
      "93 3c 64", 2, 60, "note=60.00 a0=0.00 a1=0.00" },
    { "a member's bend is its own note's, 48 semitones", 2,
      "92 3c 64  93 40 64  e2 00 50", 2, 60, "note=72.00 a0=0.00 a1=0.00" },
    { "...and not the other's", 2,
      "92 3c 64  93 40 64  e2 00 50", 2, 64, "note=64.00 a0=0.00 a1=0.00" },
    { "the master's bend bends every note, two semitones", 2,
      "92 3c 64  93 40 64  e0 7f 7f", 2, 64, "note=66.00 a0=0.00 a1=0.00" },
    { "a member's and the master's add", 2,
      "92 3c 64  e2 00 50  e0 00 60", 2, 60, "note=73.00 a0=0.00 a1=0.00" },
    { "pressure is aux0 and CC 74 aux1", 2,
      "92 3c 64  d2 40 00  b2 4a 7f", 2, 60, "note=60.00 a0=0.50 a1=1.00" },
    { "RPN 0 sets a member's bend range", 2,
      "b2 65 00  b2 64 00  b2 06 0c  92 3c 64  e2 7f 7f", 2, 60,
      "note=72.00 a0=0.00 a1=0.00" },
    { "two members on one pitch: the later owns it, and the earlier's bend "
      "doesn't move it", 2,
      "92 3c 64  93 3c 64  e2 00 50", 2, 60, "note=60.00 a0=0.00 a1=0.00" },
    { "...nor its off end it", 2,
      "92 3c 64  93 3c 64  82 3c 00", 2, 60, "note=60.00 a0=0.00 a1=0.00" },
    { "RPN 0 on one member is every member's range", 2,
      "b2 65 00  b2 64 00  b2 06 0c  93 3c 64  e3 7f 7f", 2, 60,
      "note=72.00 a0=0.00 a1=0.00" },
    { "MPE's configuration message puts the ranges back", 2,
      "b2 65 00  b2 64 00  b2 06 0c  b0 65 00  b0 64 06  b0 06 0f  "
      "92 3c 64  e2 00 50", 2, 60, "note=72.00 a0=0.00 a1=0.00" },
    { "a velocity of 0 is an off", 2,
      "92 3c 64  92 3c 00", 2, 60, "gone" },
    { "MPE folds onto an engine channel past 16", 20,
      "93 3c 64  e3 00 50", 20, 60, "note=72.00 a0=0.00 a1=0.00" },
};

/* "Pressure=<x> Expression=<y> ModWheel=<z>" on a synth channel, each
   "-" where the channel has no such arg. */
static string
controllers (thSynth &synth, int chan)
{
    string s;

    for (const char *name : { TH_CHANARG_PRESSURE, TH_CHANARG_EXPRESSION,
                              TH_CHANARG_MODWHEEL })
    {
        thArg *a = synth.getChanArg(chan, name);
        char v[48];

        snprintf(v, sizeof(v), "%s%s=%s", s.empty() ? "" : " ", name,
                 a ? std::to_string((int)(*a)[0]).c_str() : "-");
        s += v;
    }

    return s;
}

struct ControlRow
{
    const char *name;
    int         mpe;
    int         bound;      /* a MIDI Map binding of this controller, or -1 */
    const char *midi;
    int         chan;
    const char *want;
};

static const ControlRow CONTROL_ROWS[] = {
    { "channel pressure is the channel's Pressure", -1, -1,
      "90 3c 64  d0 40 00", 0, "Pressure=64 Expression=- ModWheel=-" },
    { "CC 11 is its Expression and CC 1 its ModWheel", -1, -1,
      "b0 0b 7f  b0 01 20", 0, "Pressure=- Expression=127 ModWheel=32" },
    { "another channel's are its own", -1, -1,
      "b1 0b 7f  d1 40 00", 0, "Pressure=- Expression=- ModWheel=-" },
    { "under MPE pressure is the note's aux0, not the channel's", 2, -1,
      "92 3c 64  d2 40 00", 2, "Pressure=- Expression=- ModWheel=-" },
    { "a MIDI Map binding of CC 11 takes it instead", -1, 11,
      "b0 0b 7f  b0 01 20", 0, "Pressure=- Expression=- ModWheel=32" },
};

int
main (int argc, char *argv[])
{
    string plugins = PLUGIN_PATH;

    if (argc > 2 && !strcmp(argv[1], "-p"))
        plugins = argv[2];
    if (plugins.back() != '/')
        plugins += '/';

    const fs::path file = fs::temp_directory_path() / "mpecheck.dsp";

    std::ofstream(file) << GRAPH;

    for (size_t r = 0; r < sizeof(ROWS) / sizeof(ROWS[0]); r++)
    {
        const Row &row = ROWS[r];
        thSynth synth(plugins, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
        gthMidiPlay midi(&synth);
        std::istringstream bytes(row.midi);
        std::vector<unsigned> b;
        unsigned x;

        for (int c = 0; c < 3; c++)
            synth.loadTree(file.string(), c, 100);
        synth.loadTree(file.string(), row.chan, 100);
        midi.setMpe(row.mpe);
        while (bytes >> std::hex >> x)
            b.push_back(x);
        for (size_t i = 0; i + 2 < b.size(); i += 3)
        {
            midi.play(b[i], b[i + 1], b[i + 2]);
            synth.process();
        }
        for (int i = 0; i < 200; i++)
            synth.process();

        const string got = voice(synth, row.chan, row.note);

        if (got == row.want)
            printf("ok    %s\n", row.name);
        else
        {
            printf("FAIL  %s\n  read %s, wanted %s\n", row.name, got.c_str(),
                   row.want);
            failed++;
        }
    }

    for (const ControlRow &row : CONTROL_ROWS)
    {
        thSynth synth(plugins, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
        gthMidiPlay midi(&synth);
        std::istringstream bytes(row.midi);
        thMidiControllerConnection *link = NULL;
        unsigned b[3];

        for (int c = 0; c < 3; c++)
            synth.loadTree(file.string(), c, 100);
        midi.setMpe(row.mpe);
        if (row.bound >= 0)
        {
            link = new thMidiControllerConnection(0, 1,
                thMidiControllerConnection::LINEAR, row.chan, row.bound,
                row.chan, "bound");
            synth.newMidiControllerConnection(row.chan, row.bound, link);
        }
        while (bytes >> std::hex >> b[0] >> b[1] >> b[2])
        {
            midi.play(b[0], b[1], b[2]);
            synth.process();
        }

        const string got = controllers(synth, row.chan);

        if (got == row.want)
            printf("ok    %s\n", row.name);
        else
        {
            printf("FAIL  %s\n  read %s, wanted %s\n", row.name, got.c_str(),
                   row.want);
            failed++;
        }

        if (link)
        {
            synth.newMidiControllerConnection(row.chan, row.bound, NULL);
            delete link;
        }
    }

    fs::remove(file);
    printf("\n%d failure%s\n", failed, failed == 1 ? "" : "s");

    return failed;
}
