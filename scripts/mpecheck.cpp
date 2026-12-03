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
 * what the channel's chanargs hold. And the bowed string patches named on
 * the line, played two ways a row, for what each controller does to them,
 * and slurred, for what the bow arm does at a new note on the same bow.
 *
 *     scripts/mpecheck -p build/plugins/ dsp/violin.dsp dsp/cello.dsp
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
    int         route;      /* the engine channel MIDI channel 1 is routed to, or -1 */
    const char *midi;
    int         chan;
    const char *want;
};

static const ControlRow CONTROL_ROWS[] = {
    { "channel pressure is the channel's Pressure", -1, -1, -1,
      "90 3c 64  d0 40 00", 0, "Pressure=64 Expression=- ModWheel=-" },
    { "CC 11 is its Expression and CC 1 its ModWheel", -1, -1, -1,
      "b0 0b 7f  b0 01 20", 0, "Pressure=- Expression=127 ModWheel=32" },
    { "another channel's are its own", -1, -1, -1,
      "b1 0b 7f  d1 40 00", 0, "Pressure=- Expression=- ModWheel=-" },
    { "under MPE pressure is the note's aux0, not the channel's", 2, -1, -1,
      "92 3c 64  d2 40 00", 2, "Pressure=- Expression=- ModWheel=-" },
    { "a MIDI Map binding of CC 11 takes it instead", -1, 11, -1,
      "b0 0b 7f  b0 01 20", 0, "Pressure=- Expression=- ModWheel=32" },
    { "routed, they go where the MIDI channel's notes go", -1, -1, 2,
      "b0 0b 7f  b0 01 20  d0 40 00", 2, "Pressure=64 Expression=127 ModWheel=32" },
    { "...and not to the channel of its number", -1, -1, 2,
      "b0 0b 7f  b0 01 20  d0 40 00", 0, "Pressure=- Expression=- ModWheel=-" },
};

/* Two ways to play one note on a bowed string patch, as MIDI bytes before
   the note on, and how loud the first is to be against the second: over
   `more' times as loud, or within 10% of it when `more' is 0. The note's
   velocity is the last two hex digits of each; channel pressure, two bytes
   on the wire, is padded to three here. */
struct BowRow
{
    const char *name;
    const char *a, *b;
    double      more;
};

static const BowRow BOW_ROWS[] = {
    { "with no controller a harder key bows louder", "7f", "20", 1.5 },
    { "expression is the bow's speed once it has moved",
      "b0 0b 7f  40", "b0 0b 20  40", 2 },
    { "...and then the key's velocity is not", "b0 0b 60  7f", "b0 0b 60  20", 0 },
    { "the mod wheel is, while expression has not moved",
      "b0 01 7f  40", "b0 01 20  40", 2 },
    { "...and expression comes before it", "b0 0b 60  b0 01 7f  40",
      "b0 0b 60  b0 01 10  40", 0 },
    { "channel pressure is the bow's force, a heavier bow louder",
      "d0 60 00  60", "d0 08 00  60", 1.1 },
};

/* A bowed patch's note held for SLUR_HELD_MS, then a whole tone above it
   while the first is still down -- a slur -- or after it is let go, a new
   stroke. What the bow arm gives the string, sample by sample: the pitch
   with its vibrato, and how hard it bows against its level before. */
struct Slur
{
    std::vector<float> hz, eased, out;
    size_t change;
};

static const int SLUR_HELD_MS = 1200;

static bool
slur (const string &plugins, const string &patch, int note, const char *settings,
      bool detached, Slur &got)
{
    thSynth synth(plugins, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
    gthMidiPlay midi(&synth);
    std::istringstream words(settings);
    string word;

    if (!synth.loadTree(patch, 0, 100))
        return false;
    while (words >> word)
    {
        const size_t eq = word.find('=');

        synth.setChanArg(0, new thArg(word.substr(0, eq), std::stof(word.substr(eq + 1))));
    }

    const int window = synth.getWindowlen();
    const int windows = TH_DEFAULT_SAMPLES * (SLUR_HELD_MS + 1500) / 1000 / window;
    const int change = TH_DEFAULT_SAMPLES * SLUR_HELD_MS / 1000 / window;

    got = Slur();
    got.change = (size_t)change * window;
    midi.play(0x90, note, 0x50);
    for (int w = 0; w < windows; w++)
    {
        if (w == change)
        {
            if (detached)
                midi.play(0x80, note, 0);
            midi.play(0x90, note + 2, 0x50);
            if (!detached)
                midi.play(0x80, note, 0);
        }
        synth.process();

        thMidiNote *v = synth.getChannel(0)->getNote(w < change ? note : note + 2);
        thNode *vib = v ? v->synthTree()->findNode("player.arm.vib") : NULL;
        thNode *eased = v ? v->synthTree()->findNode("player.arm.eased") : NULL;

        if (!vib || !eased)
            return false;
        for (int k = 0; k < window; k++)
        {
            got.hz.push_back((*vib->getArg("out"))[k]);
            got.eased.push_back((*eased->getArg("out"))[k]);
            got.out.push_back(synth.getOutput()[k]);
        }
    }

    return true;
}

/* The patch's channel 0 for a second and a half after `before' and a note
   on at its middle, `note': the last half second's RMS. */
static double
bowed (const string &plugins, const string &patch, const string &before,
       int note)
{
    thSynth synth(plugins, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
    gthMidiPlay midi(&synth);
    std::istringstream bytes(before);
    std::vector<unsigned> b;
    unsigned x;

    if (!synth.loadTree(patch, 0, 100))
        return -1;
    while (bytes >> std::hex >> x)
        b.push_back(x);

    size_t i = 0;

    for (; i + 2 < b.size(); i += 3)
        midi.play(b[i], b[i + 1], b[i + 2]);
    midi.play(0x90, note, b[i]);

    const int windows = TH_DEFAULT_SAMPLES * 3 / 2 / synth.getWindowlen();
    double sum = 0;
    long n = 0;

    for (int w = 0; w < windows; w++)
    {
        synth.process();
        if (w < windows * 2 / 3)
            continue;

        const float *out = synth.getOutput();

        for (int k = 0; k < synth.getWindowlen(); k++, n++)
            sum += (double)out[k] * out[k];
    }

    return n ? sqrt(sum / n) : 0;
}

int
main (int argc, char *argv[])
{
    string plugins = PLUGIN_PATH;

    int first = 1;

    if (argc > 2 && !strcmp(argv[1], "-p"))
    {
        plugins = argv[2];
        first = 3;
    }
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
        if (row.route >= 0)
            midi.routes().set(thMidiRoutes::MACHINE, { thMidiRoute{ 0, row.route } });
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

    for (int a = first; a < argc; a++)
    {
        const string patch = argv[a];
        const string name = fs::path(patch).stem().string();
        /* Each member's middle: a violin's A4, a viola's D4, a cello's D3,
           a bass's D2. */
        const int note = name == "violin" ? 69 : name == "viola" ? 62
                       : name == "cello" ? 50 : 38;

        for (const BowRow &row : BOW_ROWS)
        {
            const double ra = bowed(plugins, patch, row.a, note);
            const double rb = bowed(plugins, patch, row.b, note);
            const bool good = ra > 0 && rb > 0 &&
                (row.more > 0 ? ra > row.more * rb : fabs(ra / rb - 1) < 0.1);

            if (good)
                printf("ok    %s: %s\n", name.c_str(), row.name);
            else
            {
                printf("FAIL  %s: %s\n  RMS %g against %g\n", name.c_str(),
                       row.name, ra, rb);
                failed++;
            }
        }

        /* A slur up a whole tone. */
        const double whole = 440 * pow(2.0, (note + 2 - 69) / 12.0);
        Slur on, off, still, plain, apart, apart0;

        if (!slur(plugins, patch, note, "", false, on) ||
            !slur(plugins, patch, note, "slur=0", false, off) ||
            !slur(plugins, patch, note, "vibrato=0", false, still) ||
            !slur(plugins, patch, note, "slur=0 vibrato=0", false, plain) ||
            !slur(plugins, patch, note, "", true, apart) ||
            !slur(plugins, patch, note, "slur=0", true, apart0))
        {
            printf("FAIL  %s: a slur plays\n", name.c_str());
            failed++;
            continue;
        }

        const size_t ms = TH_DEFAULT_SAMPLES / 1000, c = on.change;
        auto cents = [&] (const Slur &s, size_t at)
        {
            return 1200 * log2(s.hz[c + at * ms] / whole);
        };
        /* How far the pitch goes, top to bottom, between two times after
           the change, in cents. */
        auto swing = [&] (const Slur &s, size_t from, size_t to)
        {
            double lo = 1e9, hi = -1e9;

            for (size_t i = c + from * ms; i < c + to * ms; i++)
            {
                lo = fmin(lo, 1200 * log2(s.hz[i] / whole));
                hi = fmax(hi, 1200 * log2(s.hz[i] / whole));
            }
            return hi - lo;
        };
        const double before = on.eased[c - 1];
        const struct { const char *what; bool good; string said; } rows[] = {
            { "a slurred note lands past the note and is on it within 200 ms",
              cents(still, 1) > 5 && fabs(cents(still, 200)) < 1 && fabs(cents(plain, 1)) < 0.1,
              "at 1 ms " + std::to_string(cents(still, 1)) + " cents, at 200 ms " +
              std::to_string(cents(still, 200)) + ", at Slur 0 " + std::to_string(cents(plain, 1)) },
            { "a slur holds the vibrato off, and it comes back",
              swing(on, 250, 450) < 1 && swing(off, 250, 450) > 10 && swing(on, 800, 1300) > 10,
              "swings " + std::to_string(swing(on, 250, 450)) + " cents, at Slur 0 " +
              std::to_string(swing(off, 250, 450)) + ", later " + std::to_string(swing(on, 800, 1300)) },
            { "the bow eases at a slurred note and is back by 300 ms",
              on.eased[c + 5 * ms] < 0.95 * before && fabs(on.eased[c + 300 * ms] / before - 1) < 0.01,
              "at 5 ms " + std::to_string(on.eased[c + 5 * ms] / before) + " of before, at 300 ms " +
              std::to_string(on.eased[c + 300 * ms] / before) },
            { "a new stroke is the same at any Slur", apart.out == apart0.out && apart.out != on.out, "" },
        };

        for (const auto &row : rows)
        {
            if (row.good)
                printf("ok    %s: %s\n", name.c_str(), row.what);
            else
            {
                printf("FAIL  %s: %s\n  %s\n", name.c_str(), row.what, row.said.c_str());
                failed++;
            }
        }
    }

    fs::remove(file);
    printf("\n%d failure%s\n", failed, failed == 1 ? "" : "s");

    return failed;
}
