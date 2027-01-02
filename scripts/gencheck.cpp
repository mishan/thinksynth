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
 */

/* gencheck -- the composer framework's gate.
 *
 * Three claims are held down here, because each is the kind that decays
 * silently if nothing is watching:
 *
 * 1. The shared pitch parser is right, at the values people argue about
 *    (middle C, the octave boundary, flats on C).
 *
 * 2. The loader rejects what docs/GEN_FORMAT.md says it rejects, with the
 *    file and line in the message. Each bad file is generated here --
 *    the corpus cannot contain them, for the same reason argtype builds
 *    its own .dsp files.
 *
 * 3. Replay determinism: the same .gen with its pinned seed, rendered
 *    twice through the virtual clock with a reset between, delivers a
 *    byte-identical event stream. This is the framework's foundational
 *    promise ("same file + same seed = same piece") and the reason
 *    every composer draws randomness from its instance seed.
 *
 * Headless on purpose: no display, no audio device, no Glib main loop.
 * The scheduler's stepTransport is the virtual clock; sigDelivered is
 * the tape.
 */

#include "config.h"

#include <stdio.h>
#include <string.h>

#include <cmath>
#include <algorithm>
#include <functional>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "think.h"
#include "thPhoneme.h"

#include "libthink/thDynLib.h"
#include "libthink/thMidiChan.h"
#include "libthink/thSynthCommand.h"
#include "thcPlugin.h"
#include "thcGenDiff.h"
#include "thcScheduler.h"
#include "thcGenFile.h"
#include "thcDrift.h"
#include "thcFreeze.h"
#include "thcGenEdit.h"
#include "SessionModel.h"
#include "thcMidiExport.h"
#include "NodeEvolve.h"
#include "NodeGraft.h"
#include "NodeMutate.h"
#include "thcNodeHost.h"
#include "thcAudition.h"
#include "libthink/thSoundFile.h"
#include "libthink/thTuning.h"
#include "GenCatalog.h"

#include "../plugins/composer/words.h"

static int failures = 0;

static void
fail (const std::string &what)
{
    fprintf(stderr, "gencheck: FAIL: %s\n", what.c_str());
    failures++;
}

/* The synth every check shares, and the one thing this harness has to do
 * with it besides hand it to a scheduler: empty its command queue.
 *
 * Every delivered note posts a command for the audio thread, and nothing
 * here is an audio thread -- so the ring filled after the first few
 * thousand events and stayed full, printing "command queue full" for the
 * rest of the run and dropping everything queued after it.
 *
 * That was noise while the only thing in the ring was notes nobody was
 * listening to. It stopped being noise when a piece began carrying its
 * own instruments: loading one queues a SET_CHANNEL, and a SET_CHANNEL
 * dropped on the floor is loadTree returning NULL -- an instrument that
 * fails to load because the *previous* check played too many notes,
 * which is a beautifully confusing way to fail.
 *
 * Once per render and once before a load that might carry an instrument,
 * not once per step. drainCommands empties the whole ring in one call,
 * so a single window leaves it clean for whatever comes next. A window
 * per step was tried first and is what a real audio thread does; it also
 * turned a 0.07-second gate into a 28-second one, which is a fine way to
 * teach people to stop running it. */
static thSynth *tapeSynth = NULL;

/* And the one that never renders (thSynth::setSilent), which checkSilent
 * holds up against it. Stepped wherever the rendering one is, because
 * that is what a mirror does with it: a silent synth still queues a
 * SET_CHANNEL per instrument, and a ring nobody drains is the failure
 * the mode exists to remove, not one the gate should reproduce. */
static thSynth *silentSynth = NULL;

static void
drainSynth (void)
{
    if (tapeSynth != NULL)
        tapeSynth->process();

    if (silentSynth != NULL)
        silentSynth->process();
}

/* ---- 1. the pitch parser ---------------------------------------------- */

static void
checkNote (const char *text, int expect)
{
    std::vector<int> out;
    std::string bad;

    if (!thParseNoteList(text, out, bad) || out.size() != 1)
    {
        fail(std::string("thParseNoteList refused '") + text + "'");
        return;
    }

    if (out[0] != expect)
    {
        std::ostringstream s;

        s << "'" << text << "' resolved to " << out[0]
          << ", wanted " << expect;
        fail(s.str());
    }
}

static void
checkNotes (void)
{
    checkNote("C4", 60);        /* middle C, the convention the spec pins */
    checkNote("A4", 69);
    checkNote("C0", 12);
    checkNote("A0", 21);        /* bottom of the piano                    */
    checkNote("G9", 127);       /* top of MIDI                            */
    checkNote("C#4", 61);
    checkNote("Db4", 61);       /* enharmonic agreement                   */
    checkNote("Cb4", 59);       /* a flat can cross the octave boundary   */
    checkNote("B#3", 60);       /* and so can a sharp                     */

    std::vector<int> out;
    std::string bad;

    if (!thParseNoteList("F3 Ab3 C4", out, bad) ||
        out.size() != 3 || out[0] != 53 || out[1] != 56 || out[2] != 60)
        fail("space-separated list did not resolve to 53,56,60");

    if (!thParseNoteList("F3,Ab3,C4", out, bad) ||
        out.size() != 3)
        fail("comma-separated list did not resolve");

    if (thParseNoteList("H3", out, bad))
        fail("'H3' was accepted; H is not a note");

    if (thParseNoteList("C1000000000", out, bad))
        fail("'C1000000000' was accepted");

    if (thParseNoteList("C", out, bad))
        fail("'C' with no octave was accepted");

    if (thParseNoteList("", out, bad))
        fail("an empty note list was accepted");

    /* A rest is an entry, resolved as -1, that takes its turn in a pool
       and is not a pitch anywhere else. */
    if (!thParseNoteList("C4 . E4", out, bad) ||
        out.size() != 3 || out[0] != 60 || out[1] != -1 || out[2] != 64)
        fail("'C4 . E4' did not resolve to 60,-1,64");
}

/* ---- module loading --------------------------------------------------- */

static void
loadComposers (const std::string &pluginDir,
               std::map<std::string, thcPlugin *> &out)
{
    std::filesystem::path root =
        std::filesystem::path(pluginDir) / "composer";
    std::error_code ec;

    if (!std::filesystem::is_directory(root, ec))
        return;

    for (const auto &f : std::filesystem::directory_iterator(root, ec))
    {
        if (ec)
            break;

        if (f.path().extension() != PLUGIN_SUFFIX)
            continue;

        thcPlugin *p = new thcPlugin(f.path().string());

        if (p->state() != thcPlugin::LOADED)
        {
            delete p;
            continue;
        }

        out[p->name()] = p;

        /* Pin the module's mapping -- and, more to the point, its
           dependency closure -- for the life of the process: a second
           dlopen of the same path bumps the loader's reference count,
           and this handle is never closed on purpose.

           Why: on runners where cairo links gobject (cairo >= 1.18 as
           Ubuntu 24.04 ships it), a draw module's dlopen is what first
           loads the glib stack, and the teardown's dlclose -- which
           this harness performs deliberately, so the unload path runs
           under ASan at all -- would drop the last reference. The
           loader then unmaps those libraries and their once-per-process
           init heap, which glib documents as never-freed, turns into
           six LeakSanitizer reports. And they cannot be suppressed by
           library name, because an unmapped library symbolizes as
           "<unknown module>": the name a suppression would match is
           exactly what the unload destroyed.

           So: keep the mapping. dlclose still runs in ~thcPlugin and
           still exercises its path; the reference held here just means
           the count never reaches zero, the libraries stay mapped, and
           their init-once allocations remain reachable at exit --
           which is what they are in every process that links them the
           ordinary way. */
        thDynLib::open(f.path().string());
    }
}

/* ---- 2. loader validation --------------------------------------------- */

/* Write `body' to a scratch .gen, load it, and demand it fails with a
 * message mentioning `expect'. The message contract matters as much as
 * the rejection: "by name and line" is what makes an error actionable. */
static void
expectReject (const std::map<std::string, thcPlugin *> &plugins,
              thSynth *synth, const char *label, const std::string &body,
              const std::string &expect)
{
    /* thUtil::tempFile, not a fixed name under the shared temp dir:
       two gencheck processes (parallel ctest, two build trees) writing
       the same scratch path is a flaky failure nobody can reproduce. */
    std::string path = thUtil::tempFile(
        std::string("gencheck-") + label + "-");

    if (path.empty())
    {
        fail(std::string(label) + ": could not make a scratch file");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;

        if (!out.good())
        {
            fail(std::string(label) + ": could not write " + path);
            std::filesystem::remove(path);
            return;
        }
    }

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    /* A file that declares an instrument queues a SET_CHANNEL, and a
       full command ring would drop it -- so a rejection case would
       "fail" on the wrong error. See drainSynth. */
    drainSynth();

    if (loader.load(path, &sched))
        fail(std::string(label) + ": a file that should not load, loaded");
    else
    {
        bool found = false;

        for (size_t i = 0; i < loader.errors().size(); i++)
            if (loader.errors()[i].find(expect) != std::string::npos)
                found = true;

        if (!found)
        {
            std::string got = loader.errors().empty()
                ? "(no errors recorded)" : loader.errors()[0];

            fail(std::string(label) + ": rejected, but the message was '" +
                 got + "' with no mention of '" + expect + "'");
        }

        if (sched.chainCount() != 0)
            fail(std::string(label) +
                 ": a failed load left chains in the scheduler");
    }

    std::filesystem::remove(path);
}

static void
checkValidation (const std::map<std::string, thcPlugin *> &plugins,
                 thSynth *synth)
{
    /* A duration with no unit: a value carries its unit or it is a load
       error, which is the whole point of the format's time rules. */
    expectReject(plugins, synth, "bare-duration",
        "chain c { stage s gen::eno_line { period = 20; };"
        " sink { channel = 1; }; };",
        "write a unit");

    /* A plugin that does not exist, by name. */
    expectReject(plugins, synth, "no-such-plugin",
        "chain c { stage s gen::no_such_thing { };"
        " sink { channel = 1; }; };",
        "no_such_thing");

    /* A param the plugin never registered, by name. */
    expectReject(plugins, synth, "no-such-param",
        "chain c { stage s gen::eno_line { frobnicate = 3; };"
        " sink { channel = 1; }; };",
        "frobnicate");

    /* gen:: asked of a transformer. */
    expectReject(plugins, synth, "wrong-role",
        "chain c { stage s gen::quantize { };"
        " sink { channel = 1; }; };",
        "cannot be a gen:: stage");

    /* A knob used before it is declared. */
    expectReject(plugins, synth, "undeclared-knob",
        "chain c { stage s gen::eno_line { prob = @nope; };"
        " sink { channel = 1; }; };",
        "@nope");

    /* A chain with no sink has nowhere to deliver. */
    expectReject(plugins, synth, "no-sink",
        "chain c { stage s gen::eno_line { }; };",
        "has no sink");

    /* Textual order is execution order; a stage after a sink is a
       contradiction, not a style choice. */
    expectReject(plugins, synth, "stage-after-sink",
        "chain c { stage s gen::eno_line { }; sink { channel = 1; };"
        " stage t xform::quantize { }; };",
        "stage after sink");

    expectReject(plugins, synth, "stage-named-twice",
        "chain c { stage s gen::eno_line { }; stage h xform::quantize { };"
        " stage h xform::quantize { }; sink { channel = 1; }; };",
        "names stage h twice");

    expectReject(plugins, synth, "chain-named-twice",
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };"
        " chain c { stage s gen::eno_line { }; sink { channel = 2; }; };",
        "two chains are named c");

    /* All transformers and no input: nothing would ever flow. */
    expectReject(plugins, synth, "no-source",
        "chain c { stage s xform::quantize { };"
        " sink { channel = 1; }; };",
        "no generator");

    /* A scale nobody declared, by name. */
    expectReject(plugins, synth, "no-such-scale",
        "chain c { stage s gen::eno_line { notes = ghost; };"
        " sink { channel = 1; }; };",
        "ghost");

    /* A seed after a chain cannot mean what it says. */
    expectReject(plugins, synth, "late-seed",
        "chain c { stage s gen::eno_line { };"
        " sink { channel = 1; }; };\n"
        "seed 42;",
        "before the first chain");
}

/* ---- 3. replay determinism -------------------------------------------- */

/* Render `seconds' of the piece through the virtual clock and tape every
 * delivered event, at full precision -- %.17g is round-trip-exact for a
 * double, so two identical streams compare identical and two different
 * ones cannot collide. */
static std::string
render (thcScheduler &sched, double seconds, double step)
{
    std::string tape;

    /* Every delivered note posts a command for an audio thread that is not
       there. Counting them is how the drain below knows when to run: a
       cadence in *steps* cannot work, because a grammar emits a whole
       phrase in one step and a phrase can be longer than the ring. */
    long posted = 0;

    sigc::connection conn = sched.sigDelivered.connect(
        [&tape, &posted](const thcEvent &ev)
        {
            char buf[512];

            /* The aux only when one is set, as genwav prints them. */
            if (ev.type == THC_EV_NOTE)
            {
                const float *aux = ev.u.note.aux;

                if (aux[0] != 0 || aux[1] != 0 || aux[2] != 0 || aux[3] != 0)
                    snprintf(buf, sizeof(buf),
                             "N %.17g %d %d %d %.17g %.9g %.9g %.9g %.9g "
                             "%.9g\n",
                             ev.at, ev.channel, ev.u.note.note,
                             ev.u.note.velocity, ev.u.note.duration,
                             (double)ev.u.note.level, (double)aux[0],
                             (double)aux[1], (double)aux[2], (double)aux[3]);
                else
                    snprintf(buf, sizeof(buf),
                             "N %.17g %d %d %d %.17g %.9g\n",
                             ev.at, ev.channel, ev.u.note.note,
                             ev.u.note.velocity, ev.u.note.duration,
                             (double)ev.u.note.level);

                if (ev.u.note.say[0])
                {
                    char said[8 * THC_NOTE_SAY];
                    const size_t end = strlen(buf) - 1;

                    thPhonemeSpell(ev.u.note.say, THC_NOTE_SAY - 1, said,
                                   sizeof(said));
                    snprintf(buf + end, sizeof(buf) - end, " say=%s\n",
                             said);
                }
            }
            /* Structure edits are on the tape for the same reason notes
               are: they are what the piece did. A replay gate that
               diffed only the notes would call a piece identical while
               it rebuilt its instrument at different times. */
            else if (ev.type == THC_EV_PATCH)
                snprintf(buf, sizeof(buf), "P %.17g %d %s\n",
                         ev.at, ev.channel,
                         ev.u.patch.name ? ev.u.patch.name : "");
            else if (ev.type == THC_EV_NODEARG)
                snprintf(buf, sizeof(buf), "E %.17g %d %s %s %.17g\n",
                         ev.at, ev.channel,
                         ev.u.nodearg.node ? ev.u.nodearg.node : "",
                         ev.u.nodearg.arg ? ev.u.nodearg.arg : "",
                         (double)ev.u.nodearg.value);
            else if (ev.type == THC_EV_CHANARG)
                snprintf(buf, sizeof(buf), "C %.17g %d %s %.17g\n",
                         ev.at, ev.channel,
                         ev.u.chanarg.name ? ev.u.chanarg.name : "",
                         (double)ev.u.chanarg.value);
            /* Named, not fallen through to. The chanarg case used to be
               the `else', which read u.chanarg.name out of whatever
               arrived -- a THC_EV_NOTEOFF landing there hands printf two
               ints as a char *. Unreachable in a headless run with no
               MIDI in it, and one live-input piece away from not
               being. */
            else
                snprintf(buf, sizeof(buf), "? %.17g %d %d\n",
                         ev.at, ev.channel, (int)ev.type);

            tape += buf;
            posted++;
        });

    sched.start();

    /* Every so often, not every step. The ring holds
       TH_COMMAND_QUEUE_SIZE commands and a minute of a busy piece posts
       tens of thousands, so a render that only drained at the end spent
       most of itself full, printing "command queue full" for every note
       after the first thousand -- 35_000 lines of stderr with this gate's
       nineteen real diagnostics somewhere inside them. Draining on a
       cadence well under the ring's depth keeps it from ever filling; a
       window per step is what a real audio thread does and is also what
       turned a 0.07-second gate into a 28-second one. */
    /* `sched.running()' as well as the clock: a piece that ends itself
       -- `section end;' -- stops the transport, and stepTransport on a
       stopped one does nothing, so the clock would never reach
       `seconds'. */
    while (sched.now() < seconds && sched.running())
    {
        sched.stepTransport(step);

        if (posted >= TH_COMMAND_QUEUE_SIZE / 4)
        {
            drainSynth();
            posted = 0;
        }
    }

    sched.stop();
    conn.disconnect();

    /* After stop(), so the note-offs it flushes are in the ring this
       empties too. */
    drainSynth();

    return tape;
}

/* Where two streams parted, because "different" alone is undebuggable. */
static void
showDivergence (const std::string &a, const std::string &b,
                const char *labelA, const char *labelB)
{
    size_t n = 0;

    while (n < a.size() && n < b.size() && a[n] == b[n])
        n++;

    size_t line0 = a.rfind('\n', n);

    line0 = line0 == std::string::npos ? 0 : line0 + 1;

    fprintf(stderr, "  %s: %.60s\n", labelA, a.c_str() + line0);
    fprintf(stderr, "  %s: %.60s\n", labelB, b.c_str() + line0);
}

/* A rewind replays the load -- and the edits made since.
 *
 * The desktop's editor pokes the live store so a change to the work file
 * is audible without a reload (Composer::applyParam): `prob = 0.5'
 * typed while the piece is playing sets the param there and then. What a
 * rewind owes that is the file as it now stands, because that is what a
 * reload would read. Recording only what happened before the first
 * start, and replaying only that, put the loaded value back and left the
 * editor, the panel and the work file all saying something the piece was
 * not playing -- and dropped a binding made after Play while leaving the
 * knob's signal connected to it.
 *
 * So the store keeps two lists and replays both, in order. This is the
 * gate on the second one.
 */
/* ---- arithmetic over signals (docs/GEN_FORMAT.md 5a) ------------------------
 *
 * `prob = lfo->out * 0.5 + 0.5' is sugar for the math::mul and math::add a
 * chain used to have to spell out three lines at a time. The claim is an
 * equivalence, so what is checked is one: the two spellings must deliver the
 * same tape, event for event.
 */

/* Loads `body' and renders `seconds' of it. Empty on a load failure, which
   the caller reports against its own label. */
static std::string
renderBody (const std::map<std::string, thcPlugin *> &plugins,
            thSynth *synth, const char *label, const std::string &body,
            double seconds)
{
    std::string path = thUtil::tempFile(
        std::string("gencheck-") + label + "-");

    if (path.empty())
    {
        fail(std::string(label) + ": could not make a scratch file");
        return "";
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;
    }

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    drainSynth();

    std::string tape;

    if (!loader.load(path, &sched))
    {
        std::string why = loader.errors().empty() ? "(no errors recorded)"
                                                  : loader.errors()[0];

        fail(std::string(label) + ": did not load -- " + why);
    }
    else
        tape = render(sched, seconds, 0.02);

    std::filesystem::remove(path);

    return tape;
}

static void
checkExpressions (const std::map<std::string, thcPlugin *> &plugins,
                  thSynth *synth)
{
    const std::string head =
        "seed 7;\n"
        "@tide = 0.02;\n";

    /* A stage param. ebb.gen's crossfade, both ways round. */
    {
        const std::string nodes = head +
            "chain c {\n"
            "    stage lfo  osc::simple { freq = @tide; waveform = 0; "
                "amp = 1; };\n"
            "    stage half math::mul   { in0 = lfo->out;  in1 = 0.5; };\n"
            "    stage mid  math::add   { in0 = half->out; in1 = 0.5; };\n"
            "    stage src gen::eno_line { notes = \"A1 A2 E2\"; "
                "period = 2 s; jitter = 0 s; prob = mid->out; hold = 1 s; };\n"
            "    sink { channel = 1; };\n"
            "};\n";

        const std::string sugar = head +
            "chain c {\n"
            "    stage lfo  osc::simple { freq = @tide; waveform = 0; "
                "amp = 1; };\n"
            "    stage src gen::eno_line { notes = \"A1 A2 E2\"; "
                "period = 2 s; jitter = 0 s; "
                "prob = lfo->out * 0.5 + 0.5; hold = 1 s; };\n"
            "    sink { channel = 1; };\n"
            "};\n";

        const std::string a = renderBody(plugins, synth, "expr-nodes", nodes,
                                         30.0);
        const std::string b = renderBody(plugins, synth, "expr-sugar", sugar,
                                         30.0);

        if (a.empty())
            ;   /* renderBody already said why */
        else if (a != b)
        {
            fail("an expression on a stage param does not compose as the "
                 "nodes it replaces");
            showDivergence(a, b, "nodes", "expression");
        }
    }

    /* A node arg, and a chain whose only nodes are the ones the arithmetic
       made -- the host has to be created on demand for that to work at all.
       round.gen's `twice', both ways round. */
    {
        const std::string nodes = head +
            "@pace = 0.25;\n"
            "chain c {\n"
            "    stage twice math::mul { in0 = @pace; in1 = 2; };\n"
            "    stage src gen::lsystem { axiom = \"X\"; "
                "rules = \"X=F+FX\"; depth = 3; notes = \"C3 E3 G3\"; "
                "step = twice->out; hold = 0.5 s; };\n"
            "    sink { channel = 1; };\n"
            "};\n";

        const std::string sugar = head +
            "@pace = 0.25;\n"
            "chain c {\n"
            "    stage src gen::lsystem { axiom = \"X\"; "
                "rules = \"X=F+FX\"; depth = 3; notes = \"C3 E3 G3\"; "
                "step = @pace * 2; hold = 0.5 s; };\n"
            "    sink { channel = 1; };\n"
            "};\n";

        const std::string a = renderBody(plugins, synth, "expr-knob-nodes",
                                         nodes, 20.0);
        const std::string b = renderBody(plugins, synth, "expr-knob-sugar",
                                         sugar, 20.0);

        if (a.empty())
            ;
        else if (a != b)
        {
            fail("an expression over a knob does not compose as the node it "
                 "replaces");
            showDivergence(a, b, "nodes", "expression");
        }
    }

    /* A function, which has no spelling without the sugar at all. */
    {
        const std::string sugar = head +
            "chain c {\n"
            "    stage lfo osc::simple { freq = @tide; waveform = 0; "
                "amp = 1; };\n"
            "    stage src gen::eno_line { notes = \"A1\"; period = 2 s; "
                "jitter = 0 s; prob = clamp(abs(lfo->out), 0.2, 0.8); "
                "hold = 1 s; };\n"
            "    sink { channel = 1; };\n"
            "};\n";

        renderBody(plugins, synth, "expr-call", sugar, 10.0);
    }

    /* And the refusals. */
    expectReject(plugins, synth, "expr-noteset",
        "chain c { stage s gen::eno_line { notes = \"A1\" + 2; "
        "period = 2 s; }; sink { channel = 1; }; };",
        "not numeric");

    expectReject(plugins, synth, "expr-duration",
        "chain c { stage s gen::eno_line { notes = \"A1\"; "
        "period = 2 * 3; }; sink { channel = 1; }; };",
        "write a unit");

    expectReject(plugins, synth, "expr-unknown-knob",
        "chain c { stage s gen::eno_line { notes = \"A1\"; period = 2 s; "
        "prob = @nosuch * 2; }; sink { channel = 1; }; };",
        "not a declared knob");

    /* A unit survives scaling a number, as in a .dsp, and the duration it
       makes is the one the plain literal makes. */
    {
        static const struct { const char *rhs, *plain; } cases[] = {
            { "2 * 0.5 s",       "1 s" },
            { "1500 ms / 3",     "500 ms" },
            { "2 * 0.5 beats",   "1 beats" },
        };

        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            const std::string body = std::string(
                "seed 7;\ntempo 90;\nchain c {\n    stage src gen::eno_line { "
                "notes = \"A3\"; jitter = 0 s; prob = 1; period = ");
            const std::string tail =
                "; };\n    sink { channel = 1; };\n};\n";

            const std::string a = renderBody(plugins, synth, "expr-unit",
                                             body + cases[i].rhs + tail, 4.0);
            const std::string b = renderBody(plugins, synth, "expr-unit-ref",
                                             body + cases[i].plain + tail,
                                             4.0);

            if (a.empty() || a != b)
                fail(std::string("`period = ") + cases[i].rhs +
                     "' is not the same period as `" + cases[i].plain + "'");
        }
    }

    expectReject(plugins, synth, "expr-unit-not-duration",
        "chain c { stage s gen::eno_line { notes = \"A1\"; "
        "period = 1 s; vel = 2 * 3 s; }; sink { channel = 1; }; };",
        "is not a duration");

    expectReject(plugins, synth, "expr-unit-not-time",
        "chain c { stage s gen::eno_line { notes = \"A1\"; "
        "period = 2 * 3 Hz; }; sink { channel = 1; }; };",
        "is not a unit this value can take");

    expectReject(plugins, synth, "expr-unit-sum",
        "chain c { stage s gen::eno_line { notes = \"A1\"; "
        "period = 1 s + 500 ms; }; sink { channel = 1; }; };",
        "cannot be used in arithmetic");

    expectReject(plugins, synth, "expr-no-such-function",
        "chain c { stage s gen::eno_line { notes = \"A1\"; period = 2 s; "
        "prob = wobble(0.5) * 2; }; sink { channel = 1; }; };",
        "is not a function");

    /* And the writer leaves one alone. ebb.gen carries the first shipped
       expression on a param; setParam over it must refuse rather than
       splice a number across the author's arithmetic. */
    {
        std::string path = thUtil::tempFile("gencheck-expr-write-");

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << head
                << "chain c {\n"
                   "    stage lfo osc::simple { freq = @tide; };\n"
                   "    stage src gen::eno_line { notes = \"A1\"; "
                   "period = 2 s; prob = lfo->out * 0.5 + 0.5; };\n"
                   "    sink { channel = 1; };\n"
                   "};\n";
        }

        std::string why;

        if (thcGenEdit::setParam(path, "c", 1, "prob", "0.5", why) ==
                thcGenEdit::OK)
            fail("setParam wrote over an expression");

        std::string after;

        /* In its own scope: thcGenEdit writes a temporary and renames it
           over the target, and Windows refuses a rename onto a file
           something still has open. The edit below is what would fail. */
        {
            std::ifstream in(path.c_str());

            after.assign((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
        }

        if (after.find("lfo->out * 0.5 + 0.5") == std::string::npos)
            fail("a refused setParam changed the expression anyway");

        /* But a param beside it is still editable -- only the expression is
           off limits. */
        if (thcGenEdit::setParam(path, "c", 1, "period", "3 s", why) !=
                thcGenEdit::OK)
            fail(std::string("setParam refused a param beside an "
                             "expression: ") + why);

        std::filesystem::remove(path);
    }

    expectReject(plugins, synth, "expr-arity",
        "chain c { stage s gen::eno_line { notes = \"A1\"; period = 2 s; "
        "prob = exp2(0.5, 2) * 2; }; sink { channel = 1; }; };",
        "takes 1 argument");

    /* ---- and it groups the way a .dsp groups it ------------------------ */

    /* The claim docs/GEN_FORMAT.md 5a makes: one language, whichever file it is
     * written in. The parser is .dsp's, so what this checks is the hand-over:
     * that a .gen value reaches it and comes back as the param. Each is a
     * `vel', which is an integer a tape reports, so a wrong fold shows up as
     * a velocity rather than as a silence.
     *
     * `-60 + 100' pins a sign bound to its operand, `2 + 3 * 4' the
     * precedence and `1 - 2 + 3' the grouping, to the left as in arithmetic.
     */
    {
        static const struct { const char *rhs; int want; } cases[] = {
            { "20 + 2 * 10",    40 },
            { "60 - 10 - 10",   40 },   /* (60 - 10) - 10 */
            { "100 - 80 + 20",  40 },   /* (100 - 80) + 20 */
            { "-60 + 100",      40 },   /* (-60) + 100, not -(60 + 100) */
            { "20 * -1 + 60",   40 },
            { "clamp(10, 40, 90)", 40 },
            { "exp2(2) * 10",   40 },
            { "100 % 60",       40 },
        };

        bool bad = false;

        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]) && !bad; i++)
        {
            char body[512], want[512];

            snprintf(body, sizeof(body),
                     "seed 7;\nchain c {\n"
                     "    stage src gen::eno_line { notes = \"A3\"; "
                     "period = 1 s; jitter = 0 s; prob = 1; hold = 0.2 s; "
                     "vel = %s; };\n    sink { channel = 1; };\n};\n",
                     cases[i].rhs);

            snprintf(want, sizeof(want),
                     "seed 7;\nchain c {\n"
                     "    stage src gen::eno_line { notes = \"A3\"; "
                     "period = 1 s; jitter = 0 s; prob = 1; hold = 0.2 s; "
                     "vel = %d; };\n    sink { channel = 1; };\n};\n",
                     cases[i].want);

            const std::string a =
                renderBody(plugins, synth, "expr-group", body, 4.0);
            const std::string b =
                renderBody(plugins, synth, "expr-group-ref", want, 4.0);

            if (a.empty() || b.empty())
                bad = true;
            else if (a != b)
            {
                fail(std::string("`") + cases[i].rhs + "' folds as a .dsp "
                     "folds it");
                showDivergence(a, b, cases[i].rhs, "the folded value");
                bad = true;
            }
        }
    }

    /* .dsp's vocabulary is not reserved in a .gen name: a knob called `ms'
       in arithmetic, and a stage called `nil' read through `->'. */
    renderBody(plugins, synth, "expr-names",
               "seed 7;\n@ms = 20;\nchain c {\n"
               "    stage nil math::add { in0 = @ms * 1; in1 = 20; };\n"
               "    stage src gen::eno_line { notes = \"A3\"; period = 1 s; "
               "vel = nil->out * 1; };\n    sink { channel = 1; };\n};\n",
               2.0);

    /* A chain is read in a loop but nests in the tree, which is walked by
       recursion; a generated one thousands of terms long is refused rather
       than taking the stack. Over a knob, because a sum of numbers folds as
       it is read and builds no tree at all. */
    {
        std::string sum = "@d";

        for (int i = 0; i < 5000; i++)
            sum += " + 1";

        expectReject(plugins, synth, "expr-chain",
                     "@d = 1;\nchain c {\n    stage src gen::eno_line { notes = "
                     "\"A3\"; period = 1 s; vel = " + sum + "; };\n"
                     "    sink { channel = 1; };\n};\n",
                     "nested too deeply");
    }

    /* ---- and removing a knob one reads leaves a file that loads --------- */

    /* removeKnob rewrites every `@name' to the value the params were
     * hearing, precisely so that deleting a knob cannot leave a dangling
     * reference behind. It compared the whole value, which was every binding
     * there was until a param could be arithmetic: `step = @pace * 2' is not
     * `@pace', so the declaration went and the reference stayed, and
     * round.gen stopped loading while the edit reported success.
     */
    {
        std::string path = thUtil::tempFile("gencheck-expr-knob-");

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << "seed 7;\n@depth = 0.3;\n@warmth = 0.7;\n"
                   "chain c {\n"
                   "    stage src gen::eno_line { notes = \"A1\"; "
                   "period = 2 s; prob = @depth * 2; vel = @warmth; };\n"
                   "    sink { channel = 1; };\n};\n";
        }

        std::string why;
        int rewritten = 0;

        if (thcGenEdit::removeKnob(path, "depth", 0.25, rewritten, why) !=
                thcGenEdit::OK)
            fail(std::string("removeKnob over an expression: ") + why);
        else
        {
            std::string after;

            {
                std::ifstream in(path.c_str());

                after.assign((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
            }

            if (after.find("prob = 0.25 * 2") == std::string::npos)
                fail("removeKnob puts the value inside the arithmetic");
            else if (after.find("@depth") != std::string::npos)
                fail("removeKnob leaves no reference to the knob behind");
            else if (after.find("vel = @warmth") == std::string::npos)
                fail("removeKnob leaves the other knob alone");
            else
            {
                thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
                thcGenLoader loader(plugins);

                drainSynth();

                if (!loader.load(path, &sched))
                    fail("the file no longer loads after its knob was "
                         "removed: " +
                         (loader.errors().empty() ? std::string("(no errors "
                          "recorded)") : loader.errors()[0]));
            }
        }

        std::filesystem::remove(path);
    }
}

static void
checkLiveEdits (const std::map<std::string, thcPlugin *> &plugins,
                thSynth *synth, const std::string &genFile)
{
    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(genFile, &sched))
    {
        fail(genFile + " did not load for the live-edit gate");
        return;
    }

    /* The first stage with a param a number can be set on. */
    thcStage *stage = NULL;
    int idx = -1;

    for (size_t ci = 0; ci < sched.chainCount() && stage == NULL; ci++)
    {
        thcChain *c = sched.chain(ci);

        for (size_t si = 0; si < c->stages.size() && stage == NULL; si++)
        {
            thcStage *s = c->stages[si].get();

            for (int i = 0; i < s->plugin->paramCount(); i++)
            {
                const thcPlugin::ParamInfo *p = s->plugin->paramInfo(i);

                if (p->type != THC_PARAM_FLOAT && p->type != THC_PARAM_INT)
                    continue;

                stage = s;
                idx = i;
                break;
            }
        }
    }

    if (stage == NULL)
    {
        fail(genFile + " has no numeric param to edit; the live-edit gate "
             "needs one");
        return;
    }

    const char *name = stage->plugin->paramInfo(idx)->name.c_str();

    /* Played once, so the store is frozen: everything from here on is an
       edit and not part of the load. */
    render(sched, 1.0, 0.02);

    /* An edit while it is loaded and playing, exactly as the editor
       makes one. A value the file cannot already hold, so "it survived"
       and "it was never set" cannot be told apart by luck. */
    const double edited = stage->plugin->paramInfo(idx)->min +
                          (stage->plugin->paramInfo(idx)->max -
                           stage->plugin->paramInfo(idx)->min) * 0.37 + 0.001;

    stage->params.set(idx, edited);
    sched.reset();

    if (stage->params.get(idx) != edited)
        fail(std::string("a value set after Play did not survive a rewind: ")
             + name + " went back to " +
             std::to_string(stage->params.get(idx)));

    /* A binding made after Play, to a knob the piece declares -- the
       scheduler hands back NULL for a name nobody declared, and binding
       NULL is the unbind. The knob's changed signal is connected once,
       at the bind, and reset() does not disconnect it, so a rewind that
       dropped the binding left a live signal driving a param that no
       longer read through it. */
    if (sched.knobs().empty())
    {
        fail(genFile + " declares no knobs; the live-edit gate needs one");
        return;
    }

    thArg *knob = sched.knobs().begin()->second;

    sched.bindKnob(stage, idx, knob);
    sched.reset();

    if (stage->params.knobBinding(idx) != knob)
        fail(std::string("a knob bound after Play did not survive a "
                         "rewind: ") + name + " is unbound again");

    /* And the unbind, which is an edit like any other. */
    sched.unbindParam(stage, idx);
    sched.reset();

    if (stage->params.knobBinding(idx) != NULL)
        fail(std::string("a param unbound after Play was bound again by a "
                         "rewind: ") + name);

    if (stage->params.get(idx) != edited)
        fail(std::string("the stored value behind an unbound param did not "
                         "survive a rewind: ") + name);
}

static void
checkReplay (const std::map<std::string, thcPlugin *> &plugins,
             thSynth *synth, const std::string &genFile)
{
    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(genFile, &sched))
    {
        for (size_t i = 0; i < loader.errors().size(); i++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

        fail(genFile + " did not load");
        return;
    }

    if (!loader.hasSeed())
        fail(genFile + " pins no seed; the replay gate needs one");

    std::string first = render(sched, 180.0, 0.02);

    /* reset() must announce itself: the piano roll drops its history on
       this signal, and a reset nobody hears about leaves the previous
       piece's notes on screen as a future that already happened. */
    bool announced = false;
    sigc::connection resetConn = sched.sigReset.connect(
        [&announced] { announced = true; });

    sched.reset();

    if (!announced)
        fail("reset() did not emit sigReset");

    resetConn.disconnect();

    std::string second = render(sched, 180.0, 0.02);

    if (first.empty())
        fail("three minutes of the piece delivered nothing at all");

    if (first != second)
    {
        fail("replay diverged: same file, same seed, different stream");
        showDivergence(first, second, "first ", "second");
    }

    /* The piece exercises the whole seam or this gate is weaker than it
       looks: notes from the eno lines, quantized notes from the
       wildcard, and chanarg events from the drift chain. */
    if (first.find("N ") == std::string::npos)
        fail("no note events in the stream");

    if (first.find("C ") == std::string::npos)
        fail("no chanarg events in the stream -- the drift chain is not "
             "flowing");

    if (first.find("fmin") == std::string::npos)
        fail("the chanarg sink's name never reached delivery");

    /* And the same piece however finely the host steps it.
     *
     * The transport's dt is the host's business -- a 1024-frame window at
     * 44.1 kHz on the desktop, 256 frames at whatever rate a browser's
     * device runs at, 20 ms of wall clock from the Glib timer -- and none
     * of it belongs in what a piece composes. It used to: a composer was
     * ticked at the end of the step its wakeup fell in, so every wake was
     * late by up to a step and the next was scheduled from the late one.
     * Two machines with different sound cards composed different pieces
     * from one file and one seed, which is the one failure a jam cannot
     * see happening (docs/JAM.md). This is what stops it coming back, and
     * what every new composer meets. */
    sched.reset();

    const std::string coarse = render(sched, 180.0, 1024.0 / 44100.0);

    sched.reset();

    const std::string fine = render(sched, 180.0, 256.0 / 48000.0);

    if (coarse != first)
    {
        fail("the piece composes differently at a 1024-frame step");
        showDivergence(first, coarse, "20 ms ", "1024fr");
    }

    if (fine != first)
    {
        fail("the piece composes differently at a 256-frame step");
        showDivergence(first, fine, "20 ms ", "256 fr");
    }
}

/* ---- 4. the planners --------------------------------------------------- */

/* lsystem and evolve emit whole phrases into the future -- the first
 * composers that plan. Two claims worth a gate: the pending heap
 * actually holds a scheduled future right after a tick (the piano
 * roll's ghosted half is drawn from it, and a regression here would be
 * invisible until someone looked), and the planning replays exactly --
 * evolve especially, since a GA that drifted off its seed would corrupt
 * the determinism story in the least debuggable way possible. */

static void
checkPlanners (const std::map<std::string, thcPlugin *> &plugins,
               thSynth *synth)
{
    {
        /* Named, so the failure says which module to go and build
           rather than waving at a category. */
        const char *need[] = { "lsystem", "evolve", "markov", "ca",
                               NULL };
        bool missing = false;

        for (int i = 0; need[i] != NULL; i++)
            if (plugins.find(need[i]) == plugins.end())
            {
                fail(std::string("module '") + need[i] +
                     "' is missing; build the plugins first");
                missing = true;
            }

        if (missing)
            return;
    }

    /* Unique for the same reason every other scratch here is. */
    std::string tmp = thUtil::tempFile("gencheck-planners-");

    if (tmp.empty())
    {
        fail("could not make a planners scratch file");
        return;
    }

    {
        std::ofstream out(tmp.c_str(), std::ios::trunc);

        out <<
            "seed 7;\n"
            "chain canopy {\n"
            "    stage src gen::lsystem {\n"
            "        axiom = \"X\"; rules = \"X=F[+X]F[-X]\";\n"
            "        depth = 3; step = 0.15 s; hold = 0.2 s;\n"
            "    };\n"
            "    sink { channel = 1; };\n"
            "};\n"
            "chain roots {\n"
            "    stage src gen::evolve {\n"
            "        length = 8; population = 8;\n"
            "        step = 0.2 s; hold = 0.2 s;\n"
            "    };\n"
            "    sink { channel = 2; };\n"
            "};\n"
            "chain dream {\n"
            "    stage teacher gen::lsystem {\n"
            "        axiom = \"X\"; rules = \"X=F[+X]F[-X]\";\n"
            "        depth = 3; step = 0.15 s; hold = 0.2 s;\n"
            "    };\n"
            "    stage student gen::markov {\n"
            "        pass = 0; period = 0.2 s; hold = 0.2 s;\n"
            "    };\n"
            "    sink { channel = 3; };\n"
            "};\n"
            "chain grid {\n"
            "    stage src gen::ca {\n"
            "        rule = 110; width = 8;\n"
            "        period = 0.2 s; hold = 0.1 s;\n"
            "    };\n"
            "    sink { channel = 4; };\n"
            "};\n";
    }

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(tmp, &sched))
    {
        for (size_t i = 0; i < loader.errors().size(); i++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

        fail("the planners piece did not load");
        std::filesystem::remove(tmp);
        return;
    }

    /* One tick in: both plugins have committed a phrase, and the future
       is sitting in the pending heap where the roll can see it. */
    sched.start();
    sched.stepTransport(0.05);

    if (sched.peekPending().size() < 5)
        fail("planners scheduled almost nothing ahead; the ghosted "
             "future would be empty");

    sched.stop();
    sched.reset();

    std::string first = render(sched, 30.0, 0.02);

    sched.reset();

    std::string second = render(sched, 30.0, 0.02);

    if (first.empty())
        fail("thirty seconds of planners delivered nothing");

    if (first != second)
        fail("planner replay diverged -- evolution is drawing "
             "randomness from somewhere outside its seed");

    /* The learner and the automaton both spoke: the markov's channel
       proves receive() trained it from its upstream teacher (pass = 0,
       so anything on the third channel is the student's own), and the ca's
       proves the ring is advancing. */
    {
        int perChan[4] = { 0, 0, 0, 0 };
        std::istringstream in(first);
        std::string line;
        double at;
        int chan, note;

        while (std::getline(in, line))
            if (sscanf(line.c_str(), "N %lg %d %d", &at, &chan,
                       &note) == 3 && chan >= 0 && chan < 4)
                perChan[chan]++;

        if (perChan[2] < 5)
            fail("the markov student never dreamed -- receive() is not "
                 "training from upstream");

        if (perChan[3] < 5)
            fail("the cellular automaton never fired");
    }

    /* The GA must not freeze. With a static fitness landscape and two
       protected elites it used to: a local optimum inside a minute,
       then the same bars forever. The boredom tax is what keeps the
       optimum moving, and this holds it down -- deterministic, since
       the piece is seeded, so it either passes always or fails always.
       Group the evolve chain's notes into cycle-length windows and
       count distinct phrases across ~18 cycles. The comparisons below
       are against *delivered* channels, which the engine counts from
       zero -- the file's `channel = 2' is this stream's channel 1. */
    {
        std::istringstream in(first);
        std::string line;
        std::map<int, std::string> cycles;

        while (std::getline(in, line))
        {
            double at;
            int chan, note;

            if (sscanf(line.c_str(), "N %lg %d %d", &at, &chan,
                       &note) == 3 && chan == 1)
            {
                char b[16];

                snprintf(b, sizeof(b), "%d,", note);
                cycles[(int)(at / 1.6)] += b;   /* 8 steps * 0.2s      */
            }
        }

        std::map<std::string, int> distinct;

        for (std::map<int, std::string>::iterator i = cycles.begin();
             i != cycles.end(); ++i)
            distinct[i->second]++;

        if (distinct.size() < 4)
            fail("evolve froze: fewer than four distinct phrases in "
                 "thirty seconds -- the boredom tax is not biting");
    }

    std::filesystem::remove(tmp);
}

/* ---- 5. live input ----------------------------------------------------- */

/* The injectMidiEvent path end to end: a chain with `input midi' hears
 * presses and releases, an arp stage turns held keys into steps, a
 * bare input chain passes the performance straight through -- and all
 * of it replays exactly when the same events arrive at the same
 * transport times, which is what makes recorded performances a future
 * feature instead of a rewrite. Also pins the decided open question:
 * keys pressed on a STOPPED transport sound immediately instead of
 * waiting for Play behind a frozen clock. */

static void
checkLiveInput (const std::map<std::string, thcPlugin *> &plugins,
                thSynth *synth)
{
    if (plugins.find("arp") == plugins.end())
    {
        fail("arp module missing; build the plugins first");
        return;
    }

    /* Unique for the same reason every other scratch here is. */
    std::string tmp = thUtil::tempFile("gencheck-live-");

    if (tmp.empty())
    {
        fail("could not make a live-input scratch file");
        return;
    }

    {
        std::ofstream out(tmp.c_str(), std::ios::trunc);

        out <<
            "seed 11;\n"
            "chain hands {\n"
            "    input midi;\n"
            "    stage a gen::arp { period = 0.1 s; hold = 0.08 s; };\n"
            "    sink { channel = 1; };\n"
            "};\n"
            "chain thru {\n"
            "    input midi;\n"
            "    sink { channel = 2; };\n"
            "};\n";
    }

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(tmp, &sched))
    {
        for (size_t i = 0; i < loader.errors().size(); i++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

        fail("the live-input piece did not load");
        std::filesystem::remove(tmp);
        return;
    }

    /* One scripted performance, in virtual time. Routing is by the
       chains' sink channels, and these are the *engine's* numbers: the
       file writes 1 and 2, the loader hands over 0 and 1, and injection
       and delivery both speak the latter. Channel 0 reaches `hands'
       (the arp), channel 1 reaches `thru'. */
    auto press = [&sched](int chan, int note, int vel)
    {
        thcEvent ev = {};

        ev.type = THC_EV_NOTE;
        ev.u.note.level = 1;
        ev.at = sched.now();
        ev.channel = chan;
        ev.u.note.note = note;
        ev.u.note.velocity = vel;
        ev.u.note.duration = 0;
        sched.injectMidiEvent(ev);
    };
    auto release = [&sched](int chan, int note)
    {
        thcEvent ev = {};

        ev.type = THC_EV_NOTEOFF;
        ev.at = sched.now();
        ev.channel = chan;
        ev.u.note.note = note;
        sched.injectMidiEvent(ev);
    };

    auto perform = [&]() -> std::string
    {
        std::string tape;
        sigc::connection conn = sched.sigDelivered.connect(
            [&tape](const thcEvent &ev)
            {
                char b[96];

                if (ev.type == THC_EV_NOTE)
                    snprintf(b, sizeof(b), "N %.17g %d %d %d\n", ev.at,
                             ev.channel, ev.u.note.note,
                             ev.u.note.velocity);
                else if (ev.type == THC_EV_NOTEOFF)
                    snprintf(b, sizeof(b), "O %.17g %d %d\n", ev.at,
                             ev.channel, ev.u.note.note);
                else
                    b[0] = 0;

                tape += b;
            });

        sched.start();

        while (sched.now() < 3.0)
        {
            sched.stepTransport(0.02);

            /* The scripted hands, at exact virtual moments. */
            double t = sched.now();

            if (t >= 0.10 && t < 0.12) { press(0, 60, 90); }
            if (t >= 0.14 && t < 0.16)
            {
                press(0, 64, 70);
                press(0, 67, 50);
            }
            if (t >= 0.50 && t < 0.52) { press(1, 48, 111); }
            if (t >= 1.00 && t < 1.02) { release(1, 48); }
            if (t >= 2.00 && t < 2.02)
            {
                release(0, 60);
                release(0, 64);
                release(0, 67);
            }
        }

        sched.stop();
        conn.disconnect();

        return tape;
    };

    std::string first = perform();

    sched.reset();

    std::string second = perform();

    if (first != second)
        fail("a scripted performance replayed differently");

    /* The arp stepped through exactly the held pitches, inheriting the
       performance's velocities (vel = 0 means as played). */
    int arpNotes = 0;
    bool wrongPitch = false, wrongVel = false, thruOk = false;
    {
        std::istringstream in(first);
        std::string line;
        double at;
        int chan, note, vel;

        while (std::getline(in, line))
            if (sscanf(line.c_str(), "N %lg %d %d %d", &at, &chan, &note,
                       &vel) == 4)
            {
                if (chan == 0)
                {
                    arpNotes++;

                    if (note != 60 && note != 64 && note != 67)
                        wrongPitch = true;

                    if (vel != 90 && vel != 70 && vel != 50)
                        wrongVel = true;
                }

                if (chan == 1 && note == 48 && vel == 111)
                    thruOk = true;
            }
    }

    if (arpNotes < 10)
        fail("the arp barely stepped; held notes are not reaching it");

    if (wrongPitch)
        fail("the arp emitted a pitch nobody held");

    if (wrongVel)
        fail("vel = 0 did not inherit the performance's velocities");

    if (!thruOk)
        fail("the pass-through chain never delivered the raw press");

    /* Keys on a stopped transport sound immediately. */
    {
        sched.reset();

        int now = 0;
        sigc::connection conn = sched.sigDelivered.connect(
            [&now](const thcEvent &ev)
            {
                if (ev.type == THC_EV_NOTE)
                    now++;
            });

        press(1, 72, 100);       /* the bare chain: nothing swallows it */

        if (now < 1)
            fail("a key pressed on a stopped transport made no sound");

        release(1, 72);
        conn.disconnect();
        sched.reset();
    }

    std::filesystem::remove(tmp);
}

/* ---- 6. the editor's splices ------------------------------------------ */

/* thcGenEdit's whole promise is that an edit touches the bytes it names
 * and nothing else -- so every comment in the file survives any sequence
 * of edits, an edit that changes nothing writes nothing, and the file
 * after each edit still loads. Exercised on a scratch copy of the real
 * piece, because the real piece is where the comments are. */

static std::string
slurp (const std::string &path)
{
    std::ifstream in(path.c_str());

    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

static std::vector<std::string>
commentLines (const std::string &text)
{
    std::vector<std::string> out;
    std::istringstream in(text);
    std::string line;

    while (std::getline(in, line))
    {
        size_t sp = line.find_first_not_of(" \t");

        if (sp != std::string::npos && line[sp] == '#')
            out.push_back(line.substr(sp));
    }

    return out;
}

static void
editOk (thcGenEdit::Result r, const std::string &why, const char *what)
{
    if (r != thcGenEdit::OK)
        fail(std::string(what) + ": " + why + " (" +
             thcGenEdit::resultText(r) + ")");
}

static void
checkEdits (const std::map<std::string, thcPlugin *> &plugins,
            thSynth *synth, const std::string &genFile)
{
    /* Unique for the same reason expectReject's scratch is: parallel
       gencheck runs must not edit each other's copy. */
    std::string path = thUtil::tempFile("gencheck-edit-");

    if (path.empty())
    {
        fail("could not make a scratch copy for editing");
        return;
    }

    std::filesystem::copy_file(genFile, path,
        std::filesystem::copy_options::overwrite_existing);
    std::vector<std::string> comments = commentLines(slurp(path));
    std::string why;

    if (comments.empty())
        fail("the shipped piece has no comments; this check needs them");

    /* Reading the structure back. */
    thcGenEdit::Doc doc;

    editOk(thcGenEdit::describe(path, doc, why), why, "describe");

    if (doc.chains.size() != 9)
        fail("describe found the wrong number of chains");

    if (!doc.hasSeed || doc.seed != 1978)
        fail("describe missed the pinned seed");

    if (doc.knobs.size() != 1 || doc.knobs[0].name != "density")
        fail("describe missed the density knob");

    if (doc.chains[0].stages.size() != 1 ||
        doc.chains[0].stages[0].params.size() < 2 ||
        doc.chains[0].stages[0].params[1].valueText != "23.9 s")
        fail("describe did not keep the authored '23.9 s'");

    /* The instrument block, and the sinks that bind to it by name. */
    if (doc.instruments.size() != 1 || doc.instruments[0].name != "pad" ||
        doc.instruments[0].dsp != "amb01.dsp")
        fail("describe missed the pad instrument");
    else
    {
        bool sawAttack = false;

        for (size_t i = 0; i < doc.instruments[0].values.size(); i++)
            if (doc.instruments[0].values[i].name == "a")
            {
                sawAttack = true;

                /* Authored, not folded -- the same promise the stage
                   params get, and the one that makes an instrument
                   block readable at all. */
                if (doc.instruments[0].values[i].valueText != "900 ms")
                    fail("describe did not keep the authored '900 ms': " +
                         doc.instruments[0].values[i].valueText);
            }

        if (!sawAttack)
            fail("describe missed the pad's attack");
    }

    if (doc.chains[0].sinks.size() != 1 ||
        doc.chains[0].sinks[0].instrument != "pad" ||
        doc.chains[0].sinks[0].channel != 0)
        fail("describe did not read the sink's instrument binding");

    /* An edit that changes nothing writes nothing. */
    std::string before = slurp(path);

    editOk(thcGenEdit::setParam(path, "loop_f3", 0, "period", "23.9 s",
                                why), why, "no-op setParam");

    if (slurp(path) != before)
        fail("writing the value already there changed the file");

    /* One of everything, on the scratch copy. */
    editOk(thcGenEdit::setParam(path, "loop_f3", 0, "period", "21.5 s",
                                why), why, "setParam replace");
    editOk(thcGenEdit::setParam(path, "loop_f3", 0, "vel_jitter", "12",
                                why), why, "setParam replace 2");
    editOk(thcGenEdit::setKnobValue(path, "density", 0.7, why), why,
           "setKnobValue");
    editOk(thcGenEdit::setKnobMeta(path, "density", 0, 1, "How often",
                                   why), why, "setKnobMeta");
    editOk(thcGenEdit::setInfo(path, "author", "gencheck", why), why,
           "setInfo");
    editOk(thcGenEdit::setSeed(path, 4242, why), why, "setSeed");
    editOk(thcGenEdit::setTempo(path, 90, why), why, "setTempo");
    editOk(thcGenEdit::addKnob(path, "shimmer", 0.5, 0, 1, "Shimmer",
                               why), why, "addKnob");
    editOk(thcGenEdit::setParam(path, "loop_ab3", 0, "prob", "@shimmer",
                                why), why, "bind to new knob");
    editOk(thcGenEdit::addScale(path, "pent", "C4 D4 E4 G4 A4", why),
           why, "addScale");
    editOk(thcGenEdit::setScale(path, "pent", "C3 D3 E3 G3 A3", why),
           why, "setScale");

    /* An instrument's graph, changed and changed back: the file loads
       again further down, and it is amb01.dsp's `a' the pad sets. */
    editOk(thcGenEdit::setInstrumentDsp(path, "pad", "amb02.dsp", why), why,
           "setInstrumentDsp");

    {
        thcGenEdit::Doc swapped;

        if (thcGenEdit::describe(path, swapped, why) != thcGenEdit::OK ||
            swapped.instruments.size() != 1 ||
            swapped.instruments[0].dsp != "amb02.dsp")
            fail("setInstrumentDsp did not change the pad's dsp line");
        else if (swapped.instruments[0].values.empty() ||
                 swapped.instruments[0].values[0].valueText != "900 ms")
            fail("setInstrumentDsp lost the pad's values");
    }

    editOk(thcGenEdit::setInstrumentDsp(path, "pad", "amb01.dsp", why), why,
           "setInstrumentDsp back");

    if (thcGenEdit::setInstrumentDsp(path, "nobody", "amb01.dsp", why) !=
        thcGenEdit::NOT_FOUND)
        fail("setInstrumentDsp on an instrument the piece does not declare "
             "was not NOT_FOUND");

    if (thcGenEdit::setInstrumentDsp(path, "pad", "a\"b.dsp", why) !=
        thcGenEdit::REFUSED)
        fail("setInstrumentDsp wrote a name with a quote in it");

    {
        std::vector<thcGenEdit::PresetValue> vals;
        thcGenEdit::PresetValue pv;

        pv.name = "res";  pv.value = 0.4;  vals.push_back(pv);
        pv.name = "fmin"; pv.value = 0.1;  vals.push_back(pv);

        editOk(thcGenEdit::addPreset(path, "dim", vals, why), why,
               "addPreset");
    }

    editOk(thcGenEdit::setPresetValue(path, "dim", "res", 0.55, why), why,
           "setPresetValue");
    editOk(thcGenEdit::addPresetValue(path, "dim", "fmax", 0.8, why), why,
           "addPresetValue");
    editOk(thcGenEdit::removePresetValue(path, "dim", "fmin", why), why,
           "removePresetValue");

    /* A preset written on one line, which addPreset never produces and a
       person writes all the time. Its `}' shares a line with its
       `preset', so the start of that line is *before* the block -- an
       insert aimed there puts the new component above the statement it
       belongs to, and the file stops loading. Written by hand here for
       exactly that reason: this editor's own output would never have
       found it. */
    {
        std::string text = slurp(path);

        text += "\npreset flat { one = 1; };\n";

        std::ofstream out(path.c_str(), std::ios::trunc);

        out << text;
    }

    editOk(thcGenEdit::addPresetValue(path, "flat", "two", 0.25, why), why,
           "addPresetValue on a one-liner");

    {
        const std::string after = slurp(path);
        const size_t at = after.find("preset flat");

        if (at == std::string::npos)
            fail("the one-line preset survived at all");
        else
        {
            const size_t eol = after.find('\n', at);
            const std::string line = after.substr(at, eol - at);

            if (line.find("two = 0.25;") == std::string::npos)
                fail("the new component did not land inside the one-line "
                     "block: " + line);
        }
    }

    std::vector<std::pair<std::string, std::string> > params;

    params.push_back(std::make_pair(std::string("notes"),
                                    std::string("pent")));
    params.push_back(std::make_pair(std::string("period"),
                                    std::string("2 beats")));
    params.push_back(std::make_pair(std::string("prob"),
                                    std::string("0.5")));

    editOk(thcGenEdit::addChain(path, "pulse", 2, "", "src", "gen",
                                "eno_line", params, why), why, "addChain");

    /* And one whose sink binds to the piece's own instrument, which is
       what a new chain in an instrument-carrying piece should do -- a
       `channel = 1' here would take the pad's channel and move it.
       Its own params, naming no scale, so that the reference count
       removeScale checks below stays about the chain above. */
    {
        std::vector<std::pair<std::string, std::string> > bparams;

        bparams.push_back(std::make_pair(std::string("notes"),
                                         std::string("\"C4\"")));

        editOk(thcGenEdit::addChain(path, "bound", 1, "pad", "src", "gen",
                                    "eno_line", bparams, why), why,
               "addChain onto an instrument");
    }

    {
        thcGenEdit::Doc mid;

        thcGenEdit::describe(path, mid, why);

        const thcGenEdit::Chain *bound = NULL;

        for (size_t i = 0; i < mid.chains.size(); i++)
            if (mid.chains[i].name == "bound")
                bound = &mid.chains[i];

        if (bound == NULL || bound->sinks.size() != 1 ||
            bound->sinks[0].instrument != "pad")
            fail("addChain did not write the instrument it was given");
    }

    std::vector<std::pair<std::string, std::string> > qparams;

    qparams.push_back(std::make_pair(std::string("scale"),
                                     std::string("pent")));

    editOk(thcGenEdit::addStage(path, "pulse", "q", "xform", "quantize",
                                qparams, why), why, "addStage");
    editOk(thcGenEdit::addSink(path, "pulse", 5, "", "cutoff", why), why,
           "addSink");
    editOk(thcGenEdit::setSink(path, "pulse", 1, 6, "", "", why), why,
           "setSink to note sink");
    editOk(thcGenEdit::setSink(path, "pulse", 0, 2, "", "bright", why), why,
           "setSink add chanarg");

    /* The editor's channels are the loader's: the last one written, one
       past it refused, and the sink put back. */
    editOk(thcGenEdit::setSink(path, "pulse", 0, TH_ENGINE_CHANNELS, "",
                               "bright", why), why,
           "setSink to the last channel");

    if (thcGenEdit::setSink(path, "pulse", 0, TH_ENGINE_CHANNELS + 1, "",
                            "bright", why) != thcGenEdit::REFUSED)
        fail("setSink wrote a channel past the engine's");

    editOk(thcGenEdit::setSink(path, "pulse", 0, 2, "", "bright", why), why,
           "setSink back to channel 2");

    /* Off the piece's own instrument onto a bare channel and back --
       the two spellings of a target, and the one edit that replaces a
       statement rather than a value inside one. */
    editOk(thcGenEdit::setSink(path, "loop_f3", 0, 9, "", "", why), why,
           "setSink instrument -> channel");

    {
        thcGenEdit::Doc mid;

        thcGenEdit::describe(path, mid, why);

        if (mid.chains.empty() || mid.chains[0].sinks.empty() ||
            !mid.chains[0].sinks[0].instrument.empty() ||
            mid.chains[0].sinks[0].channel != 9)
            fail("setSink left the instrument behind when it wrote a "
                 "channel");
    }

    editOk(thcGenEdit::setSink(path, "loop_f3", 0, 9, "pad", "", why), why,
           "setSink channel -> instrument");

    {
        thcGenEdit::Doc mid;

        thcGenEdit::describe(path, mid, why);

        if (mid.chains.empty() || mid.chains[0].sinks.empty() ||
            mid.chains[0].sinks[0].instrument != "pad" ||
            mid.chains[0].sinks[0].channel != 0)
            fail("setSink left the channel behind when it wrote an "
                 "instrument");
    }

    /* A sink cannot be pointed at an instrument nobody declared: every
       state this editor writes has to load. */
    if (thcGenEdit::setSink(path, "loop_f3", 0, 1, "ghost", "", why) ==
        thcGenEdit::OK)
        fail("a sink was pointed at an undeclared instrument");

    /* Nor at one declared *below* it. The loader resolves names in file
       order, so a chain above its instrument cannot name it -- and a
       file is perfectly free to be written that way round. Checking
       only that the name exists somewhere is how this wrote a file it
       could not then load. Its own scratch, because the shape the bug
       needs is not the shape the shipped piece has. */
    {
        std::string below = thUtil::tempFile("gencheck-below-");

        if (below.empty())
            fail("could not make a scratch file for the ordering check");
        else
        {
            {
                std::ofstream out(below.c_str(), std::ios::trunc);

                out << "chain c { stage s gen::eno_line { };"
                       " sink { channel = 9; }; };\n"
                       "instrument late { dsp \"amb01.dsp\"; };\n";
            }

            std::string was = slurp(below);

            if (thcGenEdit::setSink(below, "c", 0, 9, "late", "", why) ==
                thcGenEdit::OK)
                fail("a sink was pointed at an instrument declared below "
                     "it, which is a file that will not load");

            if (slurp(below) != was)
                fail("the refused ordering edit wrote to the file anyway");

            std::filesystem::remove(below);
        }
    }

    /* A block written on one line, which is a shape a hand-written piece
       uses freely and this writer used to break. Both of these append a
       statement to the end of a block, and both found the place by taking
       the start of the line the closing `}' is on -- which, when
       something shares that line, is a point *before* the block's own
       statement. So the sink landed above the chain it belonged to and
       the param above the stage, at top level, and the file came back
       "written" and no longer loaded: `unknown statement 'sink''. What is
       checked is the property, which is that what this writes, loads. */
    {
        std::string one = thUtil::tempFile("gencheck-oneline-");

        if (one.empty())
            fail("could not make a scratch file for the one-liner check");
        else
        {
            {
                std::ofstream out(one.c_str(), std::ios::trunc);

                out << "instrument pad { dsp \"amb01.dsp\"; };\n"
                       "chain c { stage s gen::eno_line { };"
                       " sink { instrument = pad; }; };\n";
            }

            editOk(thcGenEdit::addSink(one, "c", 1, "pad", "res", why), why,
                   "addSink into a chain written on one line");

            editOk(thcGenEdit::setParam(one, "c", 0, "vel", "80", why), why,
                   "setParam into a stage written on one line");

            /* Still one line: a writer that reformatted someone's file
               around its own edit would be an edit nobody asked for. */
            const std::string after = slurp(one);

            if (after.find("\n    sink") != std::string::npos ||
                after.find("\n        vel") != std::string::npos)
                fail("a one-line block was broken across lines: " + after);

            if (after.find("chanarg = \"res\"") == std::string::npos ||
                after.find("vel = 80") == std::string::npos)
                fail("the one-line edits did not land: " + after);

            {
                thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
                thcGenLoader loader(plugins);

                drainSynth();

                if (!loader.load(one, &sched))
                {
                    for (size_t i = 0; i < loader.errors().size(); i++)
                        fprintf(stderr, "gencheck: %s\n",
                                loader.errors()[i].c_str());

                    fail("the file this writer edited on one line no "
                         "longer loads");
                }
            }

            std::filesystem::remove(one);
        }
    }

    /* A graph picked from a list: what amb01.dsp's `fmin' tuned would not
       load on juno.dsp, so it goes with its comment, and so does the level
       set for amb01.dsp; the send stays. */
    {
        std::string picked = thUtil::tempFile("gencheck-graph-");

        if (picked.empty())
            fail("could not make a scratch file for setInstrumentGraph");
        else
        {
            {
                std::ofstream out(picked.c_str(), std::ios::trunc);

                out << "instrument pad {\n"
                       "    dsp \"amb01.dsp\";\n"
                       "    amp = 20;\n"
                       "    fmin = 0.06;    # dark\n"
                       "    send = 0.3;\n"
                       "};\n"
                       "chain c { input midi; sink { instrument = pad; }; };\n";
            }

            editOk(thcGenEdit::setInstrumentGraph(picked, "pad", "juno.dsp",
                                                  why), why,
                   "setInstrumentGraph");

            thcGenEdit::Doc d;

            if (thcGenEdit::describe(picked, d, why) != thcGenEdit::OK ||
                d.instruments.size() != 1 ||
                d.instruments[0].dsp != "juno.dsp" ||
                d.instruments[0].values.size() != 1 ||
                d.instruments[0].values[0].name != "send" ||
                slurp(picked).find('#') != std::string::npos)
                fail("setInstrumentGraph did not leave juno.dsp with the "
                     "send alone: " + slurp(picked));

            thcScheduler sched(synth);
            thcGenLoader loader(plugins);

            drainSynth();

            if (!loader.load(picked, &sched))
            {
                for (size_t i = 0; i < loader.errors().size(); i++)
                    fprintf(stderr, "gencheck: %s\n",
                            loader.errors()[i].c_str());

                fail("the piece setInstrumentGraph wrote does not load");
            }

            std::filesystem::remove(picked);
        }
    }

    /* A level written over what the instrument says, or where it says none,
       and the rest of the text as it was. */
    {
        const std::string levelled = thUtil::tempFile("gencheck-level-");
        const std::string chain =
            "chain c { input midi; sink { instrument = pad; }; };\n";
        const struct { const char *was, *now; thcGenEdit::Result r; } rows[] = {
            { "instrument pad {\n    dsp \"amb01.dsp\";\n    amp = 20;  # low\n};\n",
              "instrument pad {\n    dsp \"amb01.dsp\";\n    amp = 33;  # low\n};\n",
              thcGenEdit::OK },
            { "instrument pad { dsp \"amb01.dsp\"; amp = -12 dB; };\n",
              "instrument pad { dsp \"amb01.dsp\"; amp = -11.71 dB; };\n",
              thcGenEdit::OK },
            { "instrument pad {\n    dsp \"amb01.dsp\";\n};\n",
              "instrument pad {\n    dsp \"amb01.dsp\";\n    amp = 33;\n};\n",
              thcGenEdit::OK },
            { "instrument pad { dsp \"amb01.dsp\"; };\n",
              "instrument pad { dsp \"amb01.dsp\";  amp = 33; };\n",
              thcGenEdit::OK },
            { "knob k = 5;\ninstrument pad { dsp \"amb01.dsp\"; amp = @k; };\n",
              NULL, thcGenEdit::REFUSED },
            { "instrument other { dsp \"amb01.dsp\"; };\n"
              "instrument pad2 { dsp \"amb01.dsp\"; };\n",
              NULL, thcGenEdit::NOT_FOUND },
        };

        for (const auto &row : rows)
        {
            const std::string tail = row.r == thcGenEdit::NOT_FOUND ? "" : chain;
            const std::string was = row.was + tail;

            std::ofstream(levelled.c_str(), std::ios::trunc) << was;

            const thcGenEdit::Result r =
                thcGenEdit::setInstrumentLevel(levelled, "pad", 33, why);
            const std::string want = row.now ? row.now + tail : was;

            if (r != row.r || slurp(levelled) != want)
                fail("setInstrumentLevel made of " + was + " (" +
                     thcGenEdit::resultText(r) + "): " + slurp(levelled));

            thcScheduler sched(synth);
            thcGenLoader loader(plugins);

            drainSynth();

            if (row.now != NULL && !loader.load(levelled, &sched))
                fail("the piece setInstrumentLevel wrote does not load: " +
                     slurp(levelled));
        }

        std::filesystem::remove(levelled);
    }

    editOk(thcGenEdit::setChainInput(path, "pulse", true, why), why,
           "setChainInput on");
    editOk(thcGenEdit::setChainInput(path, "pulse", false, why), why,
           "setChainInput off");
    editOk(thcGenEdit::renameChain(path, "pulse", "pulse2", why), why,
           "renameChain");
    editOk(thcGenEdit::moveStage(path, "wildcard", 0, 1, why), why,
           "moveStage");
    editOk(thcGenEdit::moveStage(path, "wildcard", 1, 0, why), why,
           "moveStage back");

    int rewritten = 0;

    editOk(thcGenEdit::removeKnob(path, "shimmer", 0.5, rewritten, why),
           why, "removeKnob");

    if (rewritten != 1)
        fail("removeKnob did not rewrite the one binding to it");

    /* A knob read from inside an instrument is a binding too, and a
       removal that walked only the stages left a dangling `@name' and a
       file that no longer loaded -- the exact failure the rewriting is
       for, in the half of the language that grew after it. The unit
       comes along, because a bare number on a folded chanarg is refused.
       Its own scratch: the shipped piece has no such binding, which is
       the point. */
    {
        std::string bound = thUtil::tempFile("gencheck-knobinst-");

        if (bound.empty())
            fail("could not make a scratch file for the knob removal");
        else
        {
            {
                std::ofstream out(bound.c_str(), std::ios::trunc);

                out << "@tail = 1800;\n@tail.min = 200;\n@tail.max = 5000;\n"
                       "instrument pad {\n"
                       "    dsp \"amb01.dsp\";\n"
                       "    r = @tail ms;\n"
                       "    fmin = @tail;\n"
                       "};\n"
                       "chain c { stage s gen::eno_line { };"
                       " sink { instrument = pad; }; };\n";
            }

            /* Before removing it: a sink cannot be pointed at an arg
               that knob already drives, because the loader refuses that
               and every state this editor writes has to load. Both
               writers, since addSink and setSink share the check but
               not the call site. */
            if (thcGenEdit::addSink(bound, "c", 1, "pad", "fmin", why) ==
                thcGenEdit::OK)
                fail("addSink wrote a sink that fights a knob");

            if (thcGenEdit::setSink(bound, "c", 0, 1, "pad", "r", why) ==
                thcGenEdit::OK)
                fail("setSink wrote a sink that fights a knob");

            /* An arg the instrument leaves alone is still fair game. */
            editOk(thcGenEdit::addSink(bound, "c", 1, "pad", "res", why),
                   why, "addSink onto an arg no knob drives");

            int n = 0;

            editOk(thcGenEdit::removeKnob(bound, "tail", 1800, n, why), why,
                   "removeKnob bound into an instrument");

            if (n != 2)
            {
                std::ostringstream s;

                s << "removeKnob rewrote " << n
                  << " instrument bindings, not 2";
                fail(s.str());
            }

            const std::string after = slurp(bound);

            if (after.find("@tail") != std::string::npos)
                fail("removeKnob left a dangling knob reference behind");

            if (after.find("r = 1800 ms;") == std::string::npos)
                fail("removeKnob dropped the unit off a binding it "
                     "rewrote: " + after);

            thcGenEdit::Doc back;

            if (thcGenEdit::describe(bound, back, why) != thcGenEdit::OK)
                fail("the file after removeKnob no longer reads");

            std::filesystem::remove(bound);
        }
    }

    editOk(thcGenEdit::removeScale(path, "pent", rewritten, why), why,
           "removeScale");

    if (rewritten != 2)
        fail("removeScale did not inline its two references");

    editOk(thcGenEdit::removeStage(path, "pulse2", 1, why), why,
           "removeStage");
    editOk(thcGenEdit::removeSink(path, "pulse2", 1, why), why,
           "removeSink");
    editOk(thcGenEdit::clearSeed(path, why), why, "clearSeed");
    editOk(thcGenEdit::clearTempo(path, why), why, "clearTempo");
    editOk(thcGenEdit::removeChain(path, "pulse2", why), why,
           "removeChain");

    /* Guard rails. */
    if (thcGenEdit::removeSink(path, "drift", 0, why) !=
        thcGenEdit::REFUSED)
        fail("removing a chain's last sink was not refused");

    if (thcGenEdit::setParam(path, "loop_f3", 0, "period", "20 furlongs",
                             why) != thcGenEdit::UNWRITABLE)
        fail("a unit the lexer does not know was accepted");

    /* A legal channel, so what this refuses is the duplicate name and
       not the target -- the check used to pass channel 0 and was
       answered by the range check before it ever reached the name. */
    if (thcGenEdit::addChain(path, "loop_f3", 1, "", "s", "gen", "eno_line",
            std::vector<std::pair<std::string, std::string> >(), why) !=
        thcGenEdit::REFUSED)
        fail("a duplicate chain name was accepted");

    /* The preset guard rails, all three of which exist because the state
       they would leave behind does not load. */
    if (thcGenEdit::addPreset(path, "empty",
            std::vector<thcGenEdit::PresetValue>(), why) !=
        thcGenEdit::REFUSED)
        fail("a preset that sets nothing was accepted");

    {
        std::vector<thcGenEdit::PresetValue> one;
        thcGenEdit::PresetValue pv;

        pv.name = "res"; pv.value = 0.1; one.push_back(pv);

        if (thcGenEdit::addPreset(path, "dim", one, why) !=
            thcGenEdit::REFUSED)
            fail("a duplicate preset name was accepted");
    }

    /* Unlike a scale, a preset reference cannot be inlined on the way
       out: the format has no literal form for a chanarg vector. So a
       preset something still names is refused, and the message says
       which stage -- "it is used" without "by what" sends the reader
       through the file. */
    {
        std::vector<thcGenEdit::PresetValue> vals;
        thcGenEdit::PresetValue pv;

        pv.name = "res"; pv.value = 0.9; vals.push_back(pv);

        editOk(thcGenEdit::addPreset(path, "held", vals, why), why,
               "addPreset held");

        /* `held' sets one thing, so removing it would leave a preset
           that sets nothing -- which does not load, and every state this
           editor writes has to. */
        if (thcGenEdit::removePresetValue(path, "held", "res", why) !=
            thcGenEdit::REFUSED)
            fail("removing a preset's last value was not refused");

        std::vector<std::pair<std::string, std::string> > mparams;

        mparams.push_back(std::make_pair(std::string("from"),
                                         std::string("held")));
        mparams.push_back(std::make_pair(std::string("to"),
                                         std::string("dim")));

        editOk(thcGenEdit::addChain(path, "sweep", 4, "", "m", "gen", "morph",
                                    mparams, why), why, "addChain morph");

        if (thcGenEdit::removePreset(path, "held", why) !=
            thcGenEdit::REFUSED)
            fail("removing a preset a stage still names was not refused");
        else if (why.find("sweep's stage m") == std::string::npos)
            fail("the refusal did not say which stage still names it: " +
                 why);

        editOk(thcGenEdit::removeChain(path, "sweep", why), why,
               "removeChain sweep");
        editOk(thcGenEdit::removePreset(path, "held", why), why,
               "removePreset");
    }

    /* After all of that: every comment intact, and the file loads. */
    std::string after = slurp(path);
    std::vector<std::string> commentsAfter = commentLines(after);

    for (size_t i = 0; i < comments.size(); i++)
    {
        bool found = false;

        for (size_t j = 0; j < commentsAfter.size(); j++)
            if (commentsAfter[j] == comments[i])
                found = true;

        if (!found)
            fail("a comment was lost in editing: " + comments[i]);
    }

    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched))
        {
            for (size_t i = 0; i < loader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n",
                        loader.errors()[i].c_str());

            fail("the edited file no longer loads");
        }

        if (loader.hasSeed())
            fail("clearSeed left a seed behind");
    }

    /* The edits round-trip through describe: the changed period reads
       back as authored. */
    editOk(thcGenEdit::describe(path, doc, why), why, "describe after");

    if (doc.chains[0].stages[0].params[1].valueText != "21.5 s")
        fail("the edited period did not read back as '21.5 s'");

    if (doc.author != "gencheck")
        fail("the edited author did not read back");

    /* The preset reads back as the vector it now is, in order: `res'
       edited, `fmin' removed, `fmax' appended at the end rather than in
       some canonical slot -- a preset's order is its author's. */
    {
        const thcGenEdit::Preset *dim = NULL;

        for (size_t i = 0; i < doc.presets.size(); i++)
            if (doc.presets[i].name == "dim")
                dim = &doc.presets[i];

        if (dim == NULL)
            fail("describe did not read the preset back");
        else if (dim->values.size() != 2 ||
                 dim->values[0].name != "res" ||
                 dim->values[0].value != 0.55 ||
                 dim->values[1].name != "fmax")
            fail("the edited preset did not read back as edited");
    }

    std::filesystem::remove(path);
}

/* ---- 6. presets, the wildcard sink, and morph -------------------------- */

/* The piece composes the instrument as well as the notes.
 * Three things have to hold together for that, and none of them is
 * provable from any other section here.
 *
 * A preset has to arrive at the plugin resolved -- the same bargain
 * NOTESET made, and the reason no composer has ever parsed a note name.
 * The `*' sink has to deliver each component under its own name, because
 * a vector routed through a sink that renames everything arrives as one
 * knob taking three values in turn. And a morph has to replay exactly:
 * it draws no randomness at all, so if this one ever diverges the cause
 * is the scheduler and not the plugin, which makes it a sharper tripwire
 * than a seeded composer would be.
 */
static void
checkPresets (const std::map<std::string, thcPlugin *> &plugins,
              thSynth *synth)
{
    if (plugins.find("morph") == plugins.end())
    {
        fail("the 'morph' module is missing; build the plugins first");
        return;
    }

    /* --- the rejections the format promises --- */

    expectReject(plugins, synth, "no-such-preset",
        "chain c { stage s gen::morph { from = ghost; to = ghost; };"
        " sink { channel = 1; chanarg = \"*\"; }; };",
        "no preset called 'ghost'");

    expectReject(plugins, synth, "duplicate-preset",
        "preset a { x = 1; };\npreset a { x = 2; };\n"
        "chain c { stage s gen::morph { }; sink { channel = 1; }; };",
        "already declared");

    expectReject(plugins, synth, "empty-preset",
        "preset a { };\n"
        "chain c { stage s gen::morph { }; sink { channel = 1; }; };",
        "sets nothing");

    /* A preset is a vector or it is nothing: interpolating towards a
       component whose value depends on where a slider happens to be is
       not a preset, it is an expression with a value right now. */
    expectReject(plugins, synth, "knob-in-preset",
        "@k = 1;\npreset a { x = @k; };\n"
        "chain c { stage s gen::morph { }; sink { channel = 1; }; };",
        "cannot be a knob");

    expectReject(plugins, synth, "preset-set-twice",
        "preset a { x = 1; x = 2; };\n"
        "chain c { stage s gen::morph { }; sink { channel = 1; }; };",
        "sets 'x' twice");

    /* A preset param takes a name, not the resolved text: a vector
       spelled inline cannot be morphed towards or saved under a name,
       which is the whole reason the noun exists. */
    expectReject(plugins, synth, "preset-as-string",
        "chain c { stage s gen::morph { from = \"x=1\"; };"
        " sink { channel = 1; }; };",
        "declare it with `preset'");

    expectReject(plugins, synth, "preset-as-number",
        "chain c { stage s gen::morph { from = 3; };"
        " sink { channel = 1; }; };",
        "wants a preset name");

    /* A sink pointed at a name no .dsp could declare would fail silently
       at delivery, which is a long way from the typo. */
    /* The bottom of the old range. A file written when channels counted
       from zero is indistinguishable from one written for 1-16 *except*
       here, so this is the only place the change can be caught rather
       than silently transposing a piece -- and the message says what
       happened rather than only that a number was out of range. */
    expectReject(plugins, synth, "channel-zero",
        "chain c { stage s gen::eno_line { };"
        " sink { channel = 0; }; };",
        "channel is 1-" + std::to_string(TH_ENGINE_CHANNELS) + " now");

    expectReject(plugins, synth, "channel-past-the-engine",
        "chain c { stage s gen::eno_line { };"
        " sink { channel = " + std::to_string(TH_ENGINE_CHANNELS + 1) +
        "; }; };",
        "whole number, 1-" + std::to_string(TH_ENGINE_CHANNELS));

    expectReject(plugins, synth, "bad-sink-name",
        "chain c { stage s gen::eno_line { };"
        " sink { channel = 1; chanarg = \"cut off\"; }; };",
        "is not a chanarg name");

    /* `fx.' is a prefix and not punctuation a name may contain: what
       follows it still has to be something a .dsp could declare. */
    expectReject(plugins, synth, "bad-sink-name-fx",
        "chain c { stage s gen::eno_line { };"
        " sink { channel = 1; chanarg = \"fx.cut off\"; }; };",
        "is not a chanarg name");

    expectReject(plugins, synth, "bare-fx-prefix",
        "chain c { stage s gen::eno_line { };"
        " sink { channel = 1; chanarg = \"fx.\"; }; };",
        "is not a chanarg name");

    /* And `fx.*' is not a form. A `*' sink keeps the name the event
       arrived with, so there is nothing here for a prefix to go in
       front of -- a composer that wants an effect writes `fx.' on the
       event itself. */
    expectReject(plugins, synth, "fx-wildcard",
        "chain c { stage s gen::eno_line { };"
        " sink { channel = 1; chanarg = \"fx.*\"; }; };",
        "is not a chanarg name");

    /* --- what it does when it is right --- */

    std::string tmp = thUtil::tempFile("gencheck-presets-");

    if (tmp.empty())
    {
        fail("could not make a presets scratch file");
        return;
    }

    {
        std::ofstream out(tmp.c_str(), std::ios::trunc);

        /* `arrive' names only what moves. A component one preset
           mentions and the other does not must hold still, which is what
           lets a target be a correction rather than a restatement. */
        out <<
            "seed 11;\n"
            "preset depart { res = 0.2; fmin = 0.10; fmax = 0.30; };\n"
            "preset arrive { fmax = 0.90; };\n"
            "chain sweep {\n"
            "    stage m gen::morph {\n"
            "        from = depart; to = arrive;\n"
            "        time = 4 s; steps = 9; curve = 1; mode = 0;\n"
            "    };\n"
            "    sink { channel = 6; chanarg = \"*\"; };\n"
            "};\n";
    }

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(tmp, &sched))
    {
        for (size_t i = 0; i < loader.errors().size(); i++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

        fail("the presets piece did not load");
        std::filesystem::remove(tmp);
        return;
    }

    const std::string first = render(sched, 6.0, 0.02);

    sched.reset();

    const std::string second = render(sched, 6.0, 0.02);

    if (first != second)
        fail("a morph replayed differently; it draws no randomness at "
             "all, so this is the scheduler");

    /* Each component under its own name. Without the `*' sink all three
       would arrive as whatever one name the sink carried. */
    if (first.find(" res ") == std::string::npos ||
        first.find(" fmin ") == std::string::npos ||
        first.find(" fmax ") == std::string::npos)
        fail("the wildcard sink did not deliver each component under its "
             "own name");

    /* Routing still belongs to the piece: the sink's channel overwrites
       whatever the plugin put in the event. */
    if (first.find("C ") != std::string::npos &&
        first.find(" 5 ") == std::string::npos)
        fail("the sink's channel did not reach delivery");

    /* The endpoints, exactly. A sweep that stopped at 0.98 of the way
       would leave the instrument almost at the preset the file named,
       forever -- and 0.9 is the only value `arrive' asks for. */
    if (first.find("fmax 0.30000001192092896") == std::string::npos)
        fail("the morph did not start at the preset it departs from");

    if (first.find("fmax 0.89999997615814209") == std::string::npos)
        fail("the morph did not arrive exactly at the preset it names");

    /* `res' is in `depart' and not in `arrive', so it must be emitted
       and must never move. */
    if (first.find("res 0.20000000298023224") == std::string::npos)
        fail("a component only one preset names was not emitted");

    /* ...and must never move, on any of the nine steps. Counted rather
       than spot-checked: "it was 0.2 at the start" and "it was 0.2
       throughout" are different claims and only the second one is the
       rule being stated. */
    {
        size_t seen = 0, held = 0;

        for (size_t at = first.find("res "); at != std::string::npos;
             at = first.find("res ", at + 1))
        {
            seen++;

            if (first.compare(at, strlen("res 0.20000000298023224"),
                              "res 0.20000000298023224") == 0)
                held++;
        }

        if (seen == 0 || seen != held)
            fail("a component only one preset names did not hold still: " +
                 std::to_string(held) + " of " + std::to_string(seen) +
                 " emissions were the value it was given");
    }

    std::filesystem::remove(tmp);

    /* --- the GA over the same vectors --- */

    if (plugins.find("breed") == plugins.end())
    {
        fail("the 'breed' module is missing; build the plugins first");
        return;
    }

    tmp = thUtil::tempFile("gencheck-breed-");

    if (tmp.empty())
    {
        fail("could not make a breed scratch file");
        return;
    }

    {
        /* spread = 0, so the corridor is exactly the interval the two
           presets span and the bound below is an equality rather than an
           estimate. `hum' is named by one preset only: it has nowhere to
           travel and must still be emitted, held at the value it was
           given. */
        std::ofstream out(tmp.c_str(), std::ios::trunc);

        out <<
            "seed 91;\n"
            "preset shut { res = 0.9; fmin = 0.05; hum = 0.4; };\n"
            "preset wide { res = 0.3; fmin = 0.25; };\n"
            "chain search {\n"
            "    stage g gen::breed {\n"
            "        from = shut; toward = wide;\n"
            "        population = 12; mutation = 0.2; elites = 2;\n"
            "        spread = 0; aim = 1; drift = 0.5; reach = 0.25;\n"
            "        period = 0.5 s;\n"
            "    };\n"
            "    sink { channel = 8; chanarg = \"*\"; };\n"
            "};\n";
    }

    thcScheduler bsched(synth);
    thcGenLoader bloader(plugins);

    if (!bloader.load(tmp, &bsched))
    {
        for (size_t i = 0; i < bloader.errors().size(); i++)
            fprintf(stderr, "gencheck: %s\n", bloader.errors()[i].c_str());

        fail("the breed piece did not load");
        std::filesystem::remove(tmp);
        return;
    }

    const std::string bfirst = render(bsched, 20.0, 0.02);

    bsched.reset();

    const std::string bsecond = render(bsched, 20.0, 0.02);

    /* A GA drifting off its seed would be the least debuggable
       corruption of the replay story, which is why evolve has this gate
       and why this one does too. */
    if (bfirst != bsecond)
        fail("a breed replayed differently; same file, same seed");

    if (bfirst.find("C ") == std::string::npos)
        fail("the breed emitted nothing at all");

    /* The first thing played is `from', exactly.
     *
     * `from' is documented as where the population starts, and a piece
     * that names a starting timbre should hear it before it hears what
     * became of it. This was the corridor's midpoint, which whenever a
     * target is named is neither `from' nor near it -- and nothing said
     * so, because nothing looked at the first event. */
    {
        std::istringstream lines(bfirst);
        std::string line;
        bool checked = false, wrong = false;

        while (std::getline(lines, line) && !checked)
        {
            if (line.empty() || line[0] != 'C')
                continue;

            std::istringstream f(line);
            std::string kind, name;
            double at = 0, value = 0;
            int chan = 0;

            f >> kind >> at >> chan >> name >> value;

            if (name != "res")
                continue;

            checked = true;

            /* shut sets res = 0.9; wide sets it to 0.3. The midpoint
               this used to play is 0.6. */
            if (fabs(value - 0.9) > 1e-5)
                wrong = true;
        }

        if (!checked)
            fail("the breed never emitted the component to check");
        else if (wrong)
            fail("the breed did not start at the preset `from' names");
    }

    /* The corridor, which is the whole "declared surface is consent"
     * argument stated as arithmetic: a gene may travel between what the
     * two presets give it and no further, and no component neither
     * preset names can appear. This is the property that stops a search
     * reaching past what an instrument was offered for. */
    {
        bool strayed = false, unknown = false, sawHum = false, humMoved = false;

        std::istringstream lines(bfirst);
        std::string line;

        while (std::getline(lines, line))
        {
            if (line.empty() || line[0] != 'C')
                continue;

            std::istringstream f(line);
            std::string kind, name;
            double at = 0, value = 0;
            int chan = 0;

            f >> kind >> at >> chan >> name >> value;

            double lo = 0, hi = 0;

            if (name == "res")       { lo = 0.3;  hi = 0.9;  }
            else if (name == "fmin") { lo = 0.05; hi = 0.25; }
            else if (name == "hum")
            {
                sawHum = true;

                if (fabs(value - 0.4) > 1e-6)
                    humMoved = true;

                continue;
            }
            else { unknown = true; continue; }

            if (value < lo - 1e-6 || value > hi + 1e-6)
                strayed = true;
        }

        if (unknown)
            fail("the breed emitted a component neither preset names");

        if (strayed)
            fail("a gene travelled outside the corridor the presets "
                 "declared");

        if (!sawHum)
            fail("a component only one preset names was never emitted");

        if (humMoved)
            fail("a component with nowhere to travel moved anyway");
    }

    std::filesystem::remove(tmp);

    /* --- the same GA, judged by ear --- */

    /* `voice' and `goal' are one patch twice. The breed drives `voice',
       hears `goal', and starts at a preset a long way from where `goal'
       sits; if the host's ear works, the champion's cutoff and resonance
       end nearer `goal' 's than they began. Judged as a direction rather
       than a value: forty generations of eight is a coarse search, and
       what is checked is that the ear points it the right way. aim,
       drift and reach are zero, so the ear is the whole of the fitness.
       The ear answers inside the tick here, so two renders must agree. */
    tmp = thUtil::tempFile("gencheck-listen-");

    if (tmp.empty())
    {
        fail("could not make a listening scratch file");
        return;
    }

    {
        std::ofstream out(tmp.c_str(), std::ios::trunc);

        out <<
            "seed 7;\n"
            "instrument goal  { dsp \"bass.dsp\"; cutoff = 220; res = 0.8; };\n"
            "instrument voice { dsp \"bass.dsp\"; };\n"
            "preset dull   { cutoff = 60;   res = 0.1;  };\n"
            "preset bright { cutoff = 3000; res = 0.95; };\n"
            "chain search {\n"
            "    stage g gen::breed {\n"
            "        from = dull; toward = bright;\n"
            "        population = 8; mutation = 0.3; elites = 2; spread = 0;\n"
            "        aim = 0; drift = 0; reach = 0;\n"
            "        target = \"goal\"; listen = 1;\n"
            "        period = 0.5 s;\n"
            "    };\n"
            "    sink { instrument = voice; chanarg = \"*\"; };\n"
            "};\n";
    }

    {
        thcScheduler lsched(synth);

        lsched.setAuditionSynchronous(true);

        thcGenLoader lloader(plugins);

        if (!lloader.load(tmp, &lsched))
        {
            for (size_t i = 0; i < lloader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n", lloader.errors()[i].c_str());

            fail("the listening piece did not load");
            std::filesystem::remove(tmp);
            return;
        }

        const std::string lfirst = render(lsched, 20.0, 0.02);

        lsched.reset();

        const std::string lsecond = render(lsched, 20.0, 0.02);

        if (lfirst != lsecond)
            fail("a breed that listens replayed differently with the ear "
                 "answering inside the tick");

        if (lsched.auditioner() == NULL)
            fail("the scheduler offered no ear on a host that has one");
        else if (lsched.auditioner()->answered() < 8 * 10)
            fail("the ear answered " +
                 std::to_string(lsched.auditioner()->answered()) +
                 " times in forty generations of eight");

        double firstCutoff = 0, lastCutoff = 0, firstRes = 0, lastRes = 0;
        bool sawCutoff = false, sawRes = false;

        std::istringstream lines(lfirst);
        std::string line;

        while (std::getline(lines, line))
        {
            if (line.empty() || line[0] != 'C')
                continue;

            std::istringstream f(line);
            std::string kind, name;
            double at = 0, value = 0;
            int chan = 0;

            f >> kind >> at >> chan >> name >> value;

            if (name == "cutoff")
            {
                if (!sawCutoff) firstCutoff = value;
                lastCutoff = value;
                sawCutoff = true;
            }
            else if (name == "res")
            {
                if (!sawRes) firstRes = value;
                lastRes = value;
                sawRes = true;
            }
        }

        if (!sawCutoff || !sawRes)
            fail("the listening breed never emitted its components");
        else
        {
            if (fabs(lastCutoff - 220) >= fabs(firstCutoff - 220))
                fail("listening did not bring the cutoff nearer the target: " +
                     std::to_string(firstCutoff) + " -> " +
                     std::to_string(lastCutoff) + " against 220");

            if (fabs(lastRes - 0.8) >= fabs(firstRes - 0.8))
                fail("listening did not bring the resonance nearer the target: " +
                     std::to_string(firstRes) + " -> " +
                     std::to_string(lastRes) + " against 0.8");
        }
    }

    std::filesystem::remove(tmp);

    /* A target that is neither an instrument nor a file: the ear refuses
       on the spot and the breed goes on, judged by its arithmetic. */
    tmp = thUtil::tempFile("gencheck-deaf-");

    {
        std::ofstream out(tmp.c_str(), std::ios::trunc);

        out <<
            "seed 7;\n"
            "instrument voice { dsp \"bass.dsp\"; };\n"
            "preset dull   { cutoff = 60;   res = 0.1;  };\n"
            "preset bright { cutoff = 3000; res = 0.95; };\n"
            "chain search {\n"
            "    stage g gen::breed {\n"
            "        from = dull; toward = bright; population = 6;\n"
            "        target = \"nosuchthing\"; period = 0.5 s;\n"
            "    };\n"
            "    sink { instrument = voice; chanarg = \"*\"; };\n"
            "};\n";
    }

    {
        thcScheduler dsched(synth);

        dsched.setAuditionSynchronous(true);

        thcGenLoader dloader(plugins);

        if (!dloader.load(tmp, &dsched))
            fail("the deaf piece did not load");
        else
        {
            const std::string tape = render(dsched, 5.0, 0.02);

            if (tape.find(" cutoff ") == std::string::npos)
                fail("a breed whose target names nothing stopped emitting");

            if (dsched.auditioner() != NULL && dsched.auditioner()->answered() != 0)
                fail("the ear answered about a target that names nothing");
        }
    }

    std::filesystem::remove(tmp);

    /* A chanarg sink that names its knob: the gene is `x', and live it
       lands on `cutoff'. The ear has to hear it there too, or every
       genome sounds like the patch's default and listening points the
       search nowhere. */
    tmp = thUtil::tempFile("gencheck-rename-");

    {
        std::ofstream out(tmp.c_str(), std::ios::trunc);

        out <<
            "seed 7;\n"
            "instrument goal  { dsp \"bass.dsp\"; cutoff = 220; };\n"
            "instrument voice { dsp \"bass.dsp\"; };\n"
            "preset dull   { x = 60;   };\n"
            "preset bright { x = 3000; };\n"
            "chain search {\n"
            "    stage g gen::breed {\n"
            "        from = dull; toward = bright;\n"
            "        population = 8; mutation = 0.3; elites = 2; spread = 0;\n"
            "        aim = 0; drift = 0; reach = 0;\n"
            "        target = \"goal\"; listen = 1;\n"
            "        period = 0.5 s;\n"
            "    };\n"
            "    sink { instrument = voice; chanarg = \"cutoff\"; };\n"
            "};\n";
    }

    {
        thcScheduler rsched(synth);

        rsched.setAuditionSynchronous(true);

        thcGenLoader rloader(plugins);

        if (!rloader.load(tmp, &rsched))
            fail("the renaming piece did not load");
        else
        {
            std::istringstream lines(render(rsched, 20.0, 0.02));
            std::string line;
            double first = 0, last = 0;
            bool saw = false;

            while (std::getline(lines, line))
            {
                if (line.empty() || line[0] != 'C')
                    continue;

                std::istringstream f(line);
                std::string kind, name;
                double at = 0, value = 0;
                int chan = 0;

                f >> kind >> at >> chan >> name >> value;

                if (name != "cutoff")
                    continue;

                if (!saw)
                    first = value;

                last = value;
                saw = true;
            }

            if (!saw)
                fail("the renaming sink never delivered a cutoff");
            else if (fabs(last - 220) >= fabs(first - 220))
                fail("listening through a renaming sink did not bring the "
                     "cutoff nearer the target: " + std::to_string(first) +
                     " -> " + std::to_string(last) + " against 220");
        }
    }

    std::filesystem::remove(tmp);

    /* A forgotten ticket is neither rendered for nobody nor kept: after
       a drain the one still wanted has its answer and the rest have
       none to collect. */
    if (synth->getPluginManager() != NULL)
    {
        thcAuditioner ear(synth->getPluginManager()->pluginPath(),
                          (double)synth->getSampleRate());
        thcAuditioner::Instrument bass;

        bass.dsp = thUtil::findDataFile("bass.dsp", "dsp", "THINK_DSP_PATH",
                                        DSP_PATH);

        const int kept = ear.hear(bass, "instrument:bass", &bass, "");
        int dropped[4];

        for (int i = 0; i < 4; i++)
            dropped[i] = ear.hear(bass, "instrument:bass", &bass, "");

        for (int i = 0; i < 4; i++)
            ear.forget(dropped[i]);

        ear.drain();

        double d = 0;

        if (ear.heard(kept, &d) != 1)
            fail("the ticket nobody forgot has no answer after a drain");

        for (int i = 0; i < 4; i++)
            if (ear.heard(dropped[i], &d) != 0)
                fail("a forgotten ticket still had an answer to collect");
    }

    /* A patch with noise in it is one distance however often it is heard,
       and a target heard again once it has changed. */
    if (synth->getPluginManager() != NULL)
    {
        thcAuditioner ear(synth->getPluginManager()->pluginPath(),
                          (double)synth->getSampleRate());
        thcAuditioner::Instrument clap, dark, bright;

        ear.setSynchronous(true);

        clap.dsp = thUtil::findDataFile("clap.dsp", "dsp", "THINK_DSP_PATH",
                                        DSP_PATH);
        dark.dsp = thUtil::findDataFile("bass.dsp", "dsp", "THINK_DSP_PATH",
                                        DSP_PATH);
        dark.chanargs.push_back(std::make_pair(std::string("cutoff"), 220.0f));
        bright = dark;
        bright.chanargs[0].second = 3000.0f;

        double first = -1, second = -2;

        ear.heard(ear.hear(clap, "instrument:bass", &dark, ""), &first);
        ear.heard(ear.hear(clap, "instrument:bass", &dark, ""), &second);

        if (first != second)
            fail("a noise patch heard twice was two distances: " +
                 std::to_string(first) + " and " + std::to_string(second));

        double same = -1, moved = -1;

        ear.heard(ear.hear(dark, "instrument:bass", &dark, ""), &same);
        ear.heard(ear.hear(dark, "instrument:bass", &bright, ""), &moved);

        if (!(moved > same + 1.0))
            fail("a target whose cutoff moved was still heard as it was: " +
                 std::to_string(same) + " dB, then " + std::to_string(moved));
    }

    /* Resampling keeps the level: a constant stays the constant. */
    {
        std::vector<float> dc(48000, 0.5f);

        thsound::resample(dc, 48000, 44100);

        if (dc.empty() || fabs(dc[dc.size() / 2] - 0.5) > 1e-3)
            fail("resampling 48 kHz to 44.1 kHz changed a constant's level: "
                 "0.5 -> " + std::to_string(dc.empty() ? 0.0 : dc[dc.size() / 2]));
    }
}

/* ---- 6b. a picture that is also a control ------------------------------ */

/* composer_input, and what it costs.
 *
 * `gen::life' is the first module whose draw is touchable, and the
 * property worth pinning is the one the canvas cannot show: a click goes
 * to the plugin's own state, changes what is played from the next
 * generation on, and does *not* change the file. Everything else here
 * follows from that -- a board nobody clicked replays from the piece
 * alone, and a board somebody clicked replays given the same clicks,
 * which is the boundary live MIDI already has.
 *
 * The clicks are scripted rather than real, for the same reason a learned
 * composer is driven by its params: a gate that needed a mouse would not
 * be a gate. What is driven is the ABI, not the widget -- composercheck is
 * where the widget gets pressed.
 */
static void
checkInput (const std::map<std::string, thcPlugin *> &plugins,
            thSynth *synth)
{
    std::map<std::string, thcPlugin *>::const_iterator it =
        plugins.find("life");

    if (it == plugins.end())
    {
        fail("the 'life' module is missing; build the plugins first");
        return;
    }

    thcPlugin *life = it->second;

    if (!life->hasInput())
        fail("gen::life does not export composer_input");

    if (!life->hasCapture())
        fail("gen::life does not export composer_capture");

    const std::string tmp = thUtil::tempFile("gencheck-life-");

    if (tmp.empty())
    {
        fail("could not make a life scratch file");
        return;
    }

    /* A blinker: three in a row, which oscillates with period two. Small
       enough that every assertion below can be reasoned about by hand. */
    {
        std::ofstream out(tmp.c_str(), std::ios::trunc);

        out <<
            "chain c {\n"
            "    stage b gen::life {\n"
            "        board = \"...../.OOO./...../...../.....\";\n"
            "        width = 5; height = 5;\n"
            "        scatter = 0; trigger = 1; wrap = 1;\n"
            "        notes = \"C4 D4 E4 F4 G4\";\n"
            "        period = 0.5 s; hold = 0.2 s; vel = 90;\n"
            "    };\n"
            "    sink { channel = 1; };\n"
            "};\n";
    }

    /* A click, in the coordinate space composer_draw is given. The board
       is square and centred, so a cell's middle is arithmetic the test
       can do as well as the plugin can -- deliberately, because a test
       that asked the plugin where its cells were would be checking the
       plugin against itself. */
    struct Clicker {
        thcPlugin *plugin;
        void      *state;
        double     w, h;

        void at (int col, int row, thcInputType type) const
        {
            at(col, row, type, 1);
        }

        void at (int col, int row, thcInputType type, int button) const
        {
            const double cell = (w / 5 < h / 5) ? w / 5 : h / 5;
            const double ox = (w - cell * 5) / 2;
            const double oy = (h - cell * 5) / 2;

            thcInputEvent ev;

            ev.type = type;
            ev.x = ox + (col + 0.5) * cell;
            ev.y = oy + (row + 0.5) * cell;
            ev.w = w;
            ev.h = h;
            ev.button = button;

            plugin->input(state, &ev);
        }
    };

    /* --- untouched, the piece replays from itself --- */
    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(tmp, &sched))
        {
            for (size_t i = 0; i < loader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n",
                        loader.errors()[i].c_str());

            fail("the life piece did not load");
            std::filesystem::remove(tmp);
            return;
        }

        const std::string first = render(sched, 6.0, 0.02);

        sched.reset();

        const std::string second = render(sched, 6.0, 0.02);

        if (first.empty())
            fail("gen::life delivered nothing");

        if (first != second)
            fail("gen::life replayed differently with nobody touching it");
    }

    /* --- the same clicks give the same music --- */
    std::string tapes[2];

    for (int pass = 0; pass < 2; pass++)
    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(tmp, &sched))
        {
            fail("the life piece did not load on pass two");
            std::filesystem::remove(tmp);
            return;
        }

        thcChain *c = sched.chain(0);

        if (c == NULL || c->stages.empty())
        {
            fail("the life piece has no stage to click");
            std::filesystem::remove(tmp);
            return;
        }

        thcStage *st = c->stages[0].get();
        Clicker click = { st->plugin, st->state, 100.0, 100.0 };

        /* Kill one end of the blinker and add a cell elsewhere. Pressed
           and released, because that is the pair the canvas sends and a
           plugin is entitled to keep state between them. */
        click.at(1, 1, THC_IN_PRESS);
        click.at(1, 1, THC_IN_RELEASE);
        click.at(4, 4, THC_IN_PRESS);
        click.at(4, 4, THC_IN_RELEASE);

        tapes[pass] = render(sched, 6.0, 0.02);
    }

    if (tapes[0].empty())
        fail("a clicked board delivered nothing");

    if (tapes[0] != tapes[1])
        fail("the same clicks gave a different piece -- input is the "
             "only thing that changed");

    /* --- and the clicks actually did something --- */
    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        loader.load(tmp, &sched);

        const std::string untouched = render(sched, 6.0, 0.02);

        if (untouched == tapes[0])
            fail("clicking the board changed nothing about what it plays");
    }

    /* --- capture hands back what was clicked, as text --- */
    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        loader.load(tmp, &sched);

        thcChain *c = sched.chain(0);
        thcStage *st = c->stages[0].get();

        const int idx = st->plugin->paramIndex("board");

        if (idx < 0)
            fail("gen::life has no 'board' param to capture");
        else
        {
            const std::string before = st->plugin->capture(st->state, idx);

            Clicker click = { st->plugin, st->state, 100.0, 100.0 };

            click.at(0, 0, THC_IN_PRESS);
            click.at(0, 0, THC_IN_RELEASE);

            const std::string after = st->plugin->capture(st->state, idx);

            if (before.empty() || after.empty())
                fail("capture returned nothing for the board param");
            else if (before == after)
                fail("capture did not see the click");
            else if (after.find('O') == std::string::npos ||
                     after.find('.') == std::string::npos ||
                     after.find('/') == std::string::npos)
                fail("captured board is not in the format the file "
                     "writes: " + after);

            /* The round trip, which is the whole reason a board is a
               string: capture, write it back the way the host does, and
               capture again. Anything but equality means the writer and
               the reader of this format disagree, and a piece saved
               through the panel would come back as a different board. */
            st->params.setString(idx, after);

            if (st->plugin->capture(st->state, idx) != after)
                fail("a captured board did not survive a round trip "
                     "through the param");

            /* ...but a board stated in the file or typed in the panel
               outranks a click, or a pattern nobody could correct would
               be one click away. */
            st->params.setString(idx, "OOOOO/...../...../...../.....");

            const std::string typed = st->plugin->capture(st->state, idx);

            if (typed.compare(0, 5, "OOOOO") != 0)
                fail("a board written after a click was ignored: " + typed);

            /* The secondary button erases rather than toggling, which
               is the whole reason thcInputEvent carries a button. Two
               right-clicks on one cell must leave it dead; two left
               clicks put it back where it started. */
            st->params.setString(idx, "OOOOO/OOOOO/OOOOO/OOOOO/OOOOO");

            Clicker erase = { st->plugin, st->state, 100.0, 100.0 };

            erase.at(2, 2, THC_IN_PRESS, 3);
            erase.at(2, 2, THC_IN_RELEASE, 3);

            const std::string once = st->plugin->capture(st->state, idx);

            erase.at(2, 2, THC_IN_PRESS, 3);
            erase.at(2, 2, THC_IN_RELEASE, 3);

            const std::string twice = st->plugin->capture(st->state, idx);

            if (once == "OOOOO/OOOOO/OOOOO/OOOOO/OOOOO")
                fail("a secondary click did not erase a cell");
            else if (once != twice)
                fail("a secondary click toggled rather than erasing");

            erase.at(2, 2, THC_IN_PRESS, 1);
            erase.at(2, 2, THC_IN_RELEASE, 1);

            if (st->plugin->capture(st->state, idx) != 
                "OOOOO/OOOOO/OOOOO/OOOOO/OOOOO")
                fail("the primary button did not put the cell back");

            /* A param the plugin cannot capture says so, rather than
               handing back something a host would then write. */
            const int other = st->plugin->paramIndex("period");

            if (other >= 0 && !st->plugin->capture(st->state, other).empty())
                fail("capture answered for a param it has nothing to say "
                     "about");
        }
    }

    std::filesystem::remove(tmp);
}

/* ---- 6b2. the grid, driven a step at a time ---------------------------- */

/* `gen::grid' is the one composer a person edits while it plays, and the
 * three things that makes true are all invisible to a note tape.
 *
 * WHERE A PLAYED NOTE LANDS. With `listen = 1' the grid is a recorder:
 * an arriving note lights the cell it names, the ladder run backwards
 * for the row and the playhead run backwards for the column. The column
 * is the part that can be wrong by one and still look right -- the
 * pattern is there, it is a pattern, it loops, and every phrase anybody
 * recorded sat a step to the right of where they played it. So the
 * receive is driven here directly, at times this test chooses, and both
 * ways round: a note that arrives before the tick of the step it belongs
 * to and one that arrives after must land in the same cell.
 *
 * WHAT A GESTURE IS. The canvas sends a press, some drags and a release;
 * the plugin decides what they meant. A click on a note is a cycle and a
 * drag from one is a length, and telling them apart is the pointer
 * having left the cell -- not having moved at all, which every pointer
 * does. And a drag whose press went somewhere else is not this stage's
 * gesture, which the desktop canvas enforces on its side and the page's
 * tracks did not.
 *
 * WHERE THE LADDER STOPS. A grid taller than its scale climbs in
 * octaves, and `rows = 32' over a short one climbs off the end of MIDI.
 *
 * Driven through the ABI rather than through the scheduler on purpose:
 * what is being pinned is the order tick and receive happen in, and a
 * test that let the scheduler choose would be pinning the scheduler.
 */
static void
checkGrid (const std::map<std::string, thcPlugin *> &plugins,
           thSynth *synth)
{
    std::map<std::string, thcPlugin *>::const_iterator it =
        plugins.find("grid");

    if (it == plugins.end())
    {
        fail("the 'grid' module is missing; build the plugins first");
        return;
    }

    if (!it->second->hasInput() || !it->second->hasCapture() ||
        !it->second->hasReceive())
        fail("gen::grid does not export input, capture and receive");

    /* What a tick emitted. The scheduler's sink does a great deal more
       than this and none of it is what is under test. */
    struct Heard {
        std::vector<int> notes;

        static void emit (void *ctx, const thcEvent *ev)
        {
            if (ev->type == THC_EV_NOTE)
                static_cast<Heard *>(ctx)->notes.push_back(ev->u.note.note);
        }
    };

    /* One grid, loaded from text the way a piece would state it, with
       the stage handed back to be driven by hand. */
    struct Rig {
        thcScheduler sched;
        thcGenLoader loader;
        std::string  path;
        thcStage    *stage;
        int          cellsIdx;

        Rig (thSynth *synth, const std::map<std::string, thcPlugin *> &p)
            : sched(synth), loader(p), stage(NULL), cellsIdx(-1) {}

        ~Rig ()
        {
            if (!path.empty())
                std::filesystem::remove(path);
        }

        bool build (const std::string &body, const std::string &preamble = "",
                    const char *pattern = "cells")
        {
            path = thUtil::tempFile("gencheck-grid-");

            if (path.empty())
                return false;

            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << preamble << "chain c {\n" << body
                    << "    sink { channel = 1; };\n" << "};\n";
            }

            if (!loader.load(path, &sched))
                return false;

            thcChain *c = sched.chain(0);

            if (c == NULL || c->stages.empty())
                return false;

            stage = c->stages[0].get();
            cellsIdx = stage->plugin->paramIndex(pattern);

            return cellsIdx >= 0;
        }

        /* The step at `now', played. The return is the sleep, which
           nothing here needs: the caller says when the next step is. */
        void tick (double now, Heard *heard)
        {
            thcTransport t = { now, 120.0, now * 2, 1 };
            thcEventSink sink = { heard, Heard::emit };

            stage->plugin->tick(stage->state, &t, &sink);
        }

        /* A note played into it, at a transport time of its own. */
        void play (double at, int note, Heard *heard)
        {
            thcEvent ev;
            thcEventSink sink = { heard, Heard::emit };

            memset(&ev, 0, sizeof(ev));

            ev.type = THC_EV_NOTE;
            ev.at = at;
            ev.channel = 0;
            ev.u.note.note = note;
            ev.u.note.velocity = 90;
            ev.u.note.duration = 0.2;

            stage->plugin->receive(stage->state, &ev, &sink);
        }

        std::string cells ()
        {
            return stage->plugin->capture(stage->state, cellsIdx);
        }

        /* A numeric param set as a knob or a panel sets one. */
        void set (const char *name, double value)
        {
            const int i = stage->plugin->paramIndex(name);

            stage->params.set(i, value);
            stage->plugin->paramChanged(stage->state, i);
        }

        /* What the host would write for `name', "-" for nothing. */
        std::string captured (const char *name)
        {
            std::string out;

            return stage->plugin->capture(
                       stage->state, stage->plugin->paramIndex(name), out)
                       ? out : "-";
        }
    };

    /* A note played into a board in a mode lights the row that plays it:
       the capture says which row, the tick what it plays. A key that is
       no row's, off the mode or off the keyboard, draws nothing. */
    const std::string edo =
        "tuning t { edo = 19; }; scale m degrees t \"0 3 6 8 11 14 17\";\n";
    struct BoardCase {
        std::string tuning;
        const char *anchor;
        int key, row, miss;
    };
    const BoardCase boardCases[] = {
        { edo, "C#4", 79, 7, 72 },
        { "tuning t { scale = \"5/4 3/2 3/1\"; }; scale m degrees t \"0 2\";\n",
          "C4", 63, 2, 61 },
        { edo, "G9", 125, 0, 127 },
    };

    for (bool life : { false, true })
        for (const BoardCase &test : boardCases)
        {
            Rig rig(synth, plugins);
            const std::string board = life
                ? "life { width = 3; height = 8; board = \"...\"; "
                : "grid { steps = 3; rows = 8; cells = \"...\"; ";
            const std::string lit = life ? "O.." : "x..";

            if (!rig.build("    stage b gen::" + board + "notes = \"" +
                           test.anchor + "\"; mode = m; listen = 1; "
                           "pass = 0; };\n", test.tuning,
                           life ? "board" : "cells"))
            {
                fail("could not load the degree board " + board);
                return;
            }

            Heard heard;

            rig.play(0, test.miss, &heard);
            rig.play(0, test.key, &heard);

            std::string want;

            for (int y = 7; y >= 0; --y)
                want += std::string(y < 7 ? "/" : "") +
                        (y == test.row ? lit : "...");

            if (rig.cells() != want)
                fail(board + "in a mode drew " + rig.cells() + " for key " +
                     std::to_string(test.key) + ", wanted " + want);

            rig.tick(0, &heard);

            if (heard.notes != std::vector<int>{ test.key })
                fail(board + "in a mode did not play key " +
                     std::to_string(test.key) + " from the row it drew");

            /* Without the mode, the ladder is the note's octaves again:
               73 is row 1, and the row already drawn stays. */
            if (test.row == 7)
            {
                rig.stage->params.setString("mode", "");
                rig.play(0, 73, &heard);
                want.replace(6 * 4, 3, lit);

                if (rig.cells() != want)
                    fail(board + "dropping its mode drew " + rig.cells() +
                         ", wanted " + want);
            }
        }

    /* A gesture, in the coordinates composer_draw is given. The grid
       fills the whole area it is handed -- cells are not square, which
       is the difference between this and a Life board -- so a cell's
       middle is arithmetic this test can do without asking the plugin
       where it put anything. */
    struct Gesture {
        thcStage *stage;
        int       steps, rows;
        double    w, h;

        void at (int col, int row, thcInputType type, int button = 1) const
        {
            thcInputEvent ev;

            ev.type = type;
            ev.x = (col + 0.5) * (w / steps);
            ev.y = (row + 0.5) * (h / rows);
            ev.w = w;
            ev.h = h;
            ev.button = button;

            stage->plugin->input(stage->state, &ev);
        }
    };

    /* ---- four patterns ---- */

    /* Two rows of four steps over C4 and D4. Pattern 3 is left unwritten. */
    const char *four =
        "    stage g gen::grid { notes = \"C4 D4\"; steps = 4; rows = 2;\n"
        "        period = 1 s; listen = 2; pass = 0;\n"
        "        cells  = \"..../x...\";\n"
        "        cells2 = \"x.../....\";\n"
        "        cells4 = \"xX--/....\"; };\n";
    const char *const cellsNames[] = { "cells", "cells2", "cells3", "cells4" };

    {
        Rig rig(synth, plugins);

        if (!rig.build(four))
        {
            fail("the four-pattern grid piece did not load");
            return;
        }

        /* Each plays its own first step, the unwritten one as `cells'. */
        std::vector<int> played;

        for (int k = 1; k <= 4; k++)
        {
            Heard heard;

            rig.set("pattern", k);

            for (int i = 0; i < 4; i++)
                rig.tick(i, &heard);

            played.push_back(heard.notes.empty() ? -1 : heard.notes[0]);
        }

        if (played != std::vector<int>{ 60, 62, 60, 62 })
            fail("gen::grid's `pattern' did not choose what plays");

        /* A click in the second is written to it and to nothing else. */
        rig.set("pattern", 2);

        const Gesture g = { rig.stage, 4, 2, 400, 100 };

        g.at(2, 1, THC_IN_PRESS);
        g.at(2, 1, THC_IN_RELEASE);

        if (rig.captured("cells2") != "x.../..x." ||
            rig.captured("cells") != "-" || rig.captured("cells3") != "-" ||
            rig.captured("cells4") != "-")
            fail("a click in pattern 2 captured cells=" +
                 rig.captured("cells") + " cells2=" + rig.captured("cells2") +
                 " cells3=" + rig.captured("cells3") + " cells4=" +
                 rig.captured("cells4"));

        /* ...and is there after going away and back, clicked and not yet
           written into the text, through a resize as well. */
        rig.set("pattern", 1);
        rig.set("rows", 3);
        rig.set("pattern", 2);

        if (rig.captured("cells2") != "..../x.../..x.")
            fail("the clicked pattern 2 came back as " +
                 rig.captured("cells2"));
    }

    /* Every gesture, in every pattern, leaves the other three alone. */
    struct Stroke {
        const char *name;
        std::function<void (Rig &, const Gesture &)> make;
    };
    const Stroke strokes[] = {
        { "a painted drag", [] (Rig &, const Gesture &g) {
              g.at(1, 1, THC_IN_PRESS); g.at(3, 1, THC_IN_DRAG);
              g.at(3, 1, THC_IN_RELEASE); } },
        { "an erase", [] (Rig &, const Gesture &g) {
              g.at(0, 0, THC_IN_PRESS, 3); g.at(0, 1, THC_IN_DRAG, 3);
              g.at(0, 1, THC_IN_RELEASE, 3); } },
        { "a tap", [] (Rig &, const Gesture &g) {
              g.at(0, 0, THC_IN_PRESS); g.at(0, 0, THC_IN_RELEASE);
              g.at(0, 1, THC_IN_PRESS); g.at(0, 1, THC_IN_RELEASE); } },
        { "a lengthening drag", [] (Rig &, const Gesture &g) {
              g.at(2, 0, THC_IN_PRESS); g.at(2, 0, THC_IN_RELEASE);
              g.at(2, 0, THC_IN_PRESS); g.at(3, 0, THC_IN_DRAG);
              g.at(3, 0, THC_IN_RELEASE); } },
        { "a played note", [] (Rig &rig, const Gesture &) {
              Heard heard; rig.play(3, 62, &heard); } },
    };

    for (const Stroke &stroke : strokes)
        for (int k = 0; k < 4; k++)
        {
            Rig rig(synth, plugins);

            if (!rig.build(four))
            {
                fail("the four-pattern grid piece did not load");
                return;
            }

            rig.set("pattern", 3);
            rig.stage->params.setString("cells3", "x.x./.x..");
            rig.stage->plugin->paramChanged(
                rig.stage->state, rig.stage->plugin->paramIndex("cells3"));

            const auto all = [&rig, &cellsNames] ()
            {
                std::vector<std::string> out;

                for (int j = 0; j < 4; j++)
                {
                    rig.set("pattern", j + 1);
                    out.push_back(rig.captured(cellsNames[j]));
                }

                return out;
            };

            const std::vector<std::string> before = all();

            rig.set("pattern", k + 1);
            stroke.make(rig, Gesture { rig.stage, 4, 2, 400, 100 });

            const std::vector<std::string> after = all();

            for (int j = 0; j < 4; j++)
                if ((after[j] != before[j]) != (j == k))
                    fail(std::string(stroke.name) + " in pattern " +
                         std::to_string(k + 1) + " left pattern " +
                         std::to_string(j + 1) + " as " + after[j] +
                         " from " + before[j]);
        }

    /* ---- a length changed while playing ---- */

    /* A row a step, so the note says which step played. Beats are seconds
       times two here, so a half-second step is a beat. */
    std::string diagonal;

    for (int row = 0; row < 8; row++)
        diagonal += std::string(row ? "/" : "") +
                    std::string((size_t)(7 - row), '.') + "x" +
                    std::string((size_t)row, '.');

    for (const auto &change : { std::make_pair(4, 8), std::make_pair(8, 4) })
    {
        Rig rig(synth, plugins);

        if (!rig.build("    stage g gen::grid { notes = \"C4 D4 E4 F4 G4 A4 "
                       "B4 C5\"; rows = 8; steps = " +
                       std::to_string(change.first) + "; period = 0.5 s;\n"
                       "        cells = \"" + diagonal + "\"; };\n"))
        {
            fail("the diagonal grid piece did not load");
            return;
        }

        Heard heard;

        for (int i = 0; i < 6; i++)
            rig.tick(i * 0.5, &heard);

        rig.set("steps", change.second);
        heard.notes.clear();
        rig.tick(3, &heard);

        /* Beat 6: step 6 of eight, step 2 of four. */
        const int want = change.second == 8 ? 71 : 64;

        if (heard.notes != std::vector<int>{ want })
            fail("steps " + std::to_string(change.first) + " to " +
                 std::to_string(change.second) + " while playing played " +
                 (heard.notes.empty() ? "nothing"
                                      : std::to_string(heard.notes[0])) +
                 ", wanted " + std::to_string(want));
    }

    /* ---- a played note lands in the step it was played in ---- */

    /* Eight steps of a second each on a one-note ladder, so the only
       thing a capture can say is *which column*. Notes at 0, 2, 4 and 6
       seconds are steps 0, 2, 4 and 6, and the answer is the same
       whichever side of the step's tick they arrive on -- a scheduler is
       entitled to either order and both used to give a different
       pattern, one of them a step out.
     *
     * `pass = 0' because nothing downstream is listening, and
     * `vel`/`hold' are left at their defaults: what is being read is the
     * cells param, not a tape. */
    const char *recorder =
        "    stage g gen::grid {\n"
        "        cells = \"........\";\n"
        "        steps = 8; rows = 1; notes = \"C4\";\n"
        "        period = 1 s; hold = 0.5 s; listen = 1; pass = 0;\n"
        "    };\n";

    for (int order = 0; order < 2; order++)
    {
        Rig rig(synth, plugins);

        if (!rig.build(recorder))
        {
            fail("the grid recorder piece did not load");
            return;
        }

        Heard heard;

        for (int step = 0; step < 8; step++)
        {
            const double now = step;

            if (order == 0)
            {
                rig.tick(now, &heard);

                if (step % 2 == 0)
                    rig.play(now, 60, &heard);
            }
            else
            {
                if (step % 2 == 0)
                    rig.play(now, 60, &heard);

                rig.tick(now, &heard);
            }
        }

        const std::string drew = rig.cells();
        const char *when = order == 0 ? "after the step's tick"
                                      : "before the step's tick";

        if (drew != "x.x.x.x.")
            fail(std::string("a phrase played into gen::grid ") + when +
                 " was recorded in the wrong steps: " + drew +
                 ", wanted x.x.x.x.");
    }

    /* And a pitch the ladder cannot spell draws nothing, rather than
       landing on the nearest row it can find -- the rule gen::life
       follows and for the same reason. */
    {
        Rig rig(synth, plugins);

        if (!rig.build(recorder))
        {
            fail("the grid recorder piece did not load for C#4");
            return;
        }

        Heard heard;

        rig.tick(0, &heard);
        rig.play(0, 61, &heard);

        if (rig.cells() != "........")
            fail("gen::grid drew a cell for a pitch its ladder cannot "
                 "spell: " + rig.cells());
    }

    /* ---- a click on a tied note keeps its tail ---- */

    /* A note four steps long, clicked once. The click is a press, a
     * drag that never leaves the cell it was pressed in, and a release
     * -- which is what a real pointer sends, because a hand holding a
     * button still moves a pixel or two.
     *
     * That drag is not a length. Treating it as one set the note back to
     * a single step, so clicking a held note to accent it rubbed out the
     * tail -- and only when the pointer happened to twitch, which is the
     * kind of bug that gets reported as "sometimes".
     */
    {
        Rig rig(synth, plugins);

        const char *held =
            "    stage g gen::grid {\n"
            "        cells = \"x---....\";\n"
            "        steps = 8; rows = 1; notes = \"C4\";\n"
            "        period = 1 s; listen = 0;\n"
            "    };\n";

        if (!rig.build(held))
        {
            fail("the tied-note grid piece did not load");
            return;
        }

        Gesture g = { rig.stage, 8, 1, 800.0, 100.0 };

        g.at(0, 0, THC_IN_PRESS);
        g.at(0, 0, THC_IN_DRAG);
        g.at(0, 0, THC_IN_RELEASE);

        if (rig.cells() != "X---....")
            fail("a click on a tied note did not accent it and keep its "
                 "tail: " + rig.cells());

        /* A drag that does leave is a length, and coming back to the
           note is a shortening -- which is the edit the twitch above
           must not be mistaken for. */
        g.at(0, 0, THC_IN_PRESS);
        g.at(2, 0, THC_IN_DRAG);
        g.at(0, 0, THC_IN_DRAG);
        g.at(0, 0, THC_IN_RELEASE);

        if (rig.cells() != "X.......")
            fail("a drag out from a note and back did not shorten it: " +
                 rig.cells());
    }

    /* ---- a drag no press here began is not an edit ---- */

    /* The composer canvas feeds the plugin only between a press it took
       and the release that ends it. Nothing made that a property of the
       plugin, and a second sender arrived -- the page's sequencer sends
       a gesture per track -- that had a drag begun on one track crossing
       the next one and painting it. */
    {
        Rig rig(synth, plugins);

        const char *empty =
            "    stage g gen::grid {\n"
            "        cells = \"........\";\n"
            "        steps = 8; rows = 1; notes = \"C4\";\n"
            "        period = 1 s; listen = 0;\n"
            "    };\n";

        if (!rig.build(empty))
        {
            fail("the empty grid piece did not load");
            return;
        }

        Gesture g = { rig.stage, 8, 1, 800.0, 100.0 };

        /* A real gesture first, and it has to be a painting one: what a
           stray drag writes is whatever the last gesture was writing, so
           a grid that had never been drawn on would have it writing
           empty over empty and this would pass either way. */
        g.at(1, 0, THC_IN_PRESS);
        g.at(2, 0, THC_IN_DRAG);
        g.at(2, 0, THC_IN_RELEASE);

        if (rig.cells() != ".xx.....")
            fail("a drag across empty cells did not draw a run: " +
                 rig.cells());

        g.at(5, 0, THC_IN_DRAG);
        g.at(6, 0, THC_IN_DRAG);
        g.at(6, 0, THC_IN_RELEASE);

        if (rig.cells() != ".xx.....")
            fail("a drag gen::grid saw no press for painted cells: " +
                 rig.cells());

        /* And the release above left nothing behind: the press after it
           is an ordinary one. */
        g.at(4, 0, THC_IN_PRESS);
        g.at(4, 0, THC_IN_RELEASE);

        if (rig.cells() != ".xx.x...")
            fail("a press after a stray drag did not put a note down: " +
                 rig.cells());

        /* A gesture that ended outside the picture ended.
         *
         * A drag holds a pointer capture, so its coordinates leave the
         * canvas as soon as the hand does, and the release often lands
         * out there too. Measuring the cell first and giving up when
         * there is not one left the gesture standing -- and the next
         * stray drag across this stage went on painting, which is the
         * hole the gate above is supposed to have closed. */
        thcInputEvent away;

        away.w = 800.0;
        away.h = 100.0;
        away.x = 900.0;                  /* past the right-hand edge    */
        away.y = 50.0;
        away.button = 1;

        g.at(0, 0, THC_IN_PRESS);

        away.type = THC_IN_DRAG;
        rig.stage->plugin->input(rig.stage->state, &away);

        away.type = THC_IN_RELEASE;
        rig.stage->plugin->input(rig.stage->state, &away);

        g.at(7, 0, THC_IN_DRAG);

        if (rig.cells() != "xxx.x...")
            fail("a drag after a gesture that was released off the "
                 "picture went on painting: " + rig.cells());
    }

    /* ---- a resize keeps what somebody drew ---- */

    /* `rows' is a param, and it moves on its own: the page sets it to 1
     * when the instrument under a track turns out to ignore the note it
     * is sent, and back when it does not. That is a reshaping of the
     * picture and must not be a discarding of it -- reparsing on every
     * size change meant a grid taken to one row and back came back as
     * the pattern the *file* shipped, throwing away everything clicked
     * since.
     *
     * What fits is kept, from the bottom-left: row 0 is the lowest note
     * and a shorter ladder is the bottom of the one that was there.
     */
    {
        Rig rig(synth, plugins);

        const char *four =
            "    stage g gen::grid {\n"
            "        cells = \"..../..../..../....\";\n"
            "        steps = 4; rows = 4; notes = \"C4\";\n"
            "        period = 1 s; listen = 0;\n"
            "    };\n";

        if (!rig.build(four))
        {
            fail("the resizable grid piece did not load");
            return;
        }

        const int rowsIdx = rig.stage->plugin->paramIndex("rows");

        if (rowsIdx < 0)
        {
            fail("gen::grid has no 'rows' param to set");
            return;
        }

        Gesture g = { rig.stage, 4, 4, 400.0, 400.0 };

        /* A note on the bottom row and one on the top, drawn rather than
           stated: the file's pattern is empty, so anything that survives
           below survives because it was kept and not because it was
           reparsed. Rows are drawn top-down, so screen row 3 is the
           bottom of the ladder. */
        g.at(0, 3, THC_IN_PRESS);
        g.at(0, 3, THC_IN_RELEASE);
        g.at(2, 0, THC_IN_PRESS);
        g.at(2, 0, THC_IN_RELEASE);

        if (rig.cells() != "..x./..../..../x...")
            fail("the two clicks did not land where the test put them: " +
                 rig.cells());

        /* Down to one row. The bottom of the ladder is what is left. */
        rig.stage->params.set(rowsIdx, 1);
        rig.stage->plugin->paramChanged(rig.stage->state, rowsIdx);

        if (rig.cells() != "x...")
            fail("a grid taken to one row did not keep the bottom row "
                 "somebody drew: " + rig.cells());

        /* And back up. The row that was kept is still there and the ones
           that were not are empty -- not the file's pattern, which is
           what reparsing would have given back. */
        rig.stage->params.set(rowsIdx, 4);
        rig.stage->plugin->paramChanged(rig.stage->state, rowsIdx);

        if (rig.cells() != "..../..../..../x...")
            fail("a grid taken back up did not keep what fitted: " +
                 rig.cells());
    }

    /* But a pattern nobody touched is the file's, at whatever size: a
     * resize is not an edit, and there is nothing to preserve that
     * reparsing would not give back.
     *
     * And the two paths drop different rows, which is not an oversight.
     * Reading a text shorter than the grid is parseCells' rule -- the
     * written rows are taken in order and the ones past the end are
     * dropped, so a four-row pattern read into two rows is its first two
     * written rows, which are its top two degrees. Keeping a drawn
     * pattern is a different question: a cell is at a pitch, `rows' has
     * moved under it, and the cells that still have a row are the ones
     * whose pitch the shorter ladder still reaches -- the bottom.
     */
    {
        Rig rig(synth, plugins);

        const char *stated =
            "    stage g gen::grid {\n"
            "        cells = \"x.x./..../..../.x.x\";\n"
            "        steps = 4; rows = 4; notes = \"C4\";\n"
            "        period = 1 s; listen = 0;\n"
            "    };\n";

        if (!rig.build(stated))
        {
            fail("the stated grid piece did not load");
            return;
        }

        const int rowsIdx = rig.stage->plugin->paramIndex("rows");

        rig.stage->params.set(rowsIdx, 2);
        rig.stage->plugin->paramChanged(rig.stage->state, rowsIdx);

        if (rig.cells() != "x.x./....")
            fail("a resized grid nobody drew on did not come from its "
                 "own text: " + rig.cells());
    }

    /* ---- the ladder stops where MIDI does ---- */

    /* Eight rows over a one-note ladder is eight octaves: rows 0 to 5
     * are 60 to 120 and rows 6 and 7 are 132 and 144, which are not
     * notes. A row past the top is silent, the answer gen::ca and
     * gen::lsystem give; the alternative is what this had, which was an
     * int cast into a MIDI note number and a synth asked for a pitch
     * four octaves above the top of a piano.
     *
     * Every row hit on the first step, so one tick asks the whole
     * question.
     */
    {
        Rig rig(synth, plugins);

        const char *tall =
            "    stage g gen::grid {\n"
            "        cells = \"x.../x.../x.../x.../x.../x.../x.../x...\";\n"
            "        steps = 4; rows = 8; notes = \"C4\";\n"
            "        period = 1 s; listen = 0;\n"
            "    };\n";

        if (!rig.build(tall))
        {
            fail("the tall grid piece did not load");
            return;
        }

        Heard heard;

        rig.tick(0, &heard);

        if (heard.notes.size() != 6)
            fail("a grid eight octaves tall did not play the six rows "
                 "that are notes: " + std::to_string(heard.notes.size()));

        for (size_t i = 0; i < heard.notes.size(); i++)
            if (heard.notes[i] < 0 || heard.notes[i] > 127)
            {
                fail("gen::grid played a pitch that is not MIDI: " +
                     std::to_string(heard.notes[i]));
                break;
            }
    }
}

/* ---- 6c. two things the window asks the scheduler ---------------------- */

/* Does the tempo mean anything to this piece, and can a dead automaton
 * be brought back?
 *
 * Both are here rather than in composercheck because both are questions
 * about the *engine*, and the window only asks them. The tempo control
 * was offered on every piece and did nothing on nine of eleven, because
 * it scales beat-valued durations and most pieces are written in
 * seconds -- and nudging it wrote a `tempo' line into a file that never
 * had one. An empty CA ring is a fixed point for every rule that maps
 * 000 to 0, so the knob that emptied it cannot refill it.
 */
static void
checkTempoAndRevival (const std::map<std::string, thcPlugin *> &plugins,
                      thSynth *synth)
{
    const std::string tmp = thUtil::tempFile("gencheck-beats-");

    if (tmp.empty())
    {
        fail("could not make a beats scratch file");
        return;
    }

    /* Seconds only: the tempo has nothing to scale. */
    {
        std::ofstream out(tmp.c_str(), std::ios::trunc);

        out << "chain c { stage s gen::eno_line { period = 2 s; };"
               " sink { channel = 1; }; };\n";
    }

    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(tmp, &sched))
            fail("the seconds-only piece did not load");
        else if (sched.usesBeats())
            fail("a piece written in seconds claimed the tempo moves it");
    }

    /* The same piece with one duration in beats. */
    {
        std::ofstream out(tmp.c_str(), std::ios::trunc);

        out << "tempo 90;\n"
               "chain c { stage s gen::eno_line { period = 2 beats; };"
               " sink { channel = 1; }; };\n";
    }

    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(tmp, &sched))
            fail("the beats piece did not load");
        else if (!sched.usesBeats())
            fail("a piece written in beats claimed the tempo does not "
                 "move it");
    }

    /* --- a CA emptied by its rule, and clicked back --- */
    if (plugins.find("ca") == plugins.end())
    {
        fail("the 'ca' module is missing; build the plugins first");
        std::filesystem::remove(tmp);
        return;
    }

    {
        /* Rule 0 sends every neighbourhood to 0, so the ring is empty
           after one row and stays empty however the rule is changed --
           which is exactly the state a knob can reach and not leave. */
        std::ofstream out(tmp.c_str(), std::ios::trunc);

        out <<
            "chain c {\n"
            "    stage s gen::ca {\n"
            "        rule = 0; width = 8; scatter = 0; trigger = 1;\n"
            "        notes = \"C4 D4 E4 G4\";\n"
            "        period = 0.25 s; hold = 0.2 s; vel = 90;\n"
            "    };\n"
            "    sink { channel = 1; };\n"
            "};\n";
    }

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(tmp, &sched))
    {
        fail("the dead-ca piece did not load");
        std::filesystem::remove(tmp);
        return;
    }

    thcChain *c = sched.chain(0);

    if (c == NULL || c->stages.empty())
    {
        fail("the dead-ca piece has no stage");
        std::filesystem::remove(tmp);
        return;
    }

    thcStage *st = c->stages[0].get();

    if (!st->plugin->hasInput())
        fail("gen::ca does not export composer_input");

    /* render() runs the transport *to* a time rather than for one, so
       each leg names a later mark than the last. Passing the same bound
       twice renders nothing at all, silently, which is a way to write a
       test that always passes. */

    render(sched, 4.0, 0.02);                    /* run it dead         */

    const std::string silent = render(sched, 8.0, 0.02);

    if (!silent.empty())
        fail("rule 0 did not empty the ring");

    /* Turning the knob does not help, which is the trap.
     *
       The index is checked before it is used. It cannot be -1 today --
       the piece above declares `rule' and the loader accepted it -- but
       paramIndex answers -1 for a name the plugin does not have, and a
       -1 handed to params.set is an out-of-range write that a renamed
       param would introduce silently. The rest of this file guards its
       lookups; this one had been the exception. */
    const int ruleIdx = st->plugin->paramIndex("rule");

    if (ruleIdx < 0)
    {
        fail("gen::ca has no `rule' param to turn");
        std::filesystem::remove(tmp);
        return;
    }

    st->params.set(ruleIdx, 110);

    if (!render(sched, 12.0, 0.02).empty())
        fail("an empty ring came back from a rule change alone -- the "
             "trap this is about does not exist");

    /* A click in the history does not, which is the other half of the
       bargain: the rows above the present one are what happened, and
       what happened is not editable. Checked before the click that
       works, so that "a click revived it" cannot be satisfied by a
       plugin that takes every click anywhere. */
    {
        thcInputEvent ev;

        ev.type = THC_IN_PRESS;
        ev.x = 50;
        ev.y = 50;                  /* halfway up: history              */
        ev.w = 100;
        ev.h = 100;
        ev.button = 1;

        st->plugin->input(st->state, &ev);
    }

    if (!render(sched, 14.0, 0.02).empty())
        fail("a click in the history edited the present row");

    /* A click does. The present row is the bottom band of the draw, and
       the coordinates are the ones composer_draw is given. */
    {
        thcInputEvent ev;

        ev.type = THC_IN_PRESS;
        ev.x = 50;                  /* somewhere along the ring          */
        ev.y = 99;                  /* the bottom row's band             */
        ev.w = 100;
        ev.h = 100;
        ev.button = 1;

        st->plugin->input(st->state, &ev);
    }

    if (render(sched, 18.0, 0.02).empty())
        fail("a clicked cell did not bring the automaton back");

    std::filesystem::remove(tmp);
}

/* ---- 6d. instruments: a piece that carries what it is played on -------- */

/* A piece that carries what it is played on. Four claims, each of which
 * fails silently if nothing watches it:
 *
 * 1. The block parses and the graph actually arrives on a channel. This
 *    is the one that needs a real thSynth with a real plugin path, which
 *    is why main() builds one -- an instrument that "loaded" because
 *    nothing tried is not a test.
 * 2. Channels are allocated in declaration order, lowest free first,
 *    around whatever `channel = N' claimed. That assignment is stable
 *    across loads and a great deal keys off it.
 * 3. Sinks bound by name get the number, so the events go somewhere.
 * 4. The rejections, by name and line. The unit rules especially: a
 *    chanarg written in the wrong unit is a value silently a thousand
 *    times wrong, which is the failure this format exists to refuse.
 */
/* Every channel empty, and the queue that empties them drained.
 *
 * The checks below ask what is on a channel, and a scheduler going out
 * of scope does not unload what its piece loaded -- a patch outlives the
 * file that asked for it, deliberately. So the sub-tests would be
 * answering with the previous one's leftovers. Nothing else in this
 * harness cares, because the harness installs no channelTaken hook and
 * allocation therefore ignores what is loaded. */
static void
clearChannels (thSynth *synth)
{
    for (int i = 0; i < TH_ENGINE_CHANNELS; i++)
        synth->removeChan(i);

    drainSynth();
}

/* A scratch .dsp declaring `name' with no unit at all.
 *
 * amb01 is used throughout above because it is a real instrument with
 * real chanargs; what it cannot be is a *second* graph declaring one of
 * those names differently, and that shape is the one a knob binding has
 * to survive being swapped onto. So it is written here, the way argtype
 * writes the .dsp files whose cases the corpus cannot contain. Built
 * from amb01 rather than from nothing, so it stays a graph that loads
 * and sounds; only the one declaration is rewritten. Returns the path,
 * or "" if it could not be written. */
static std::string
writeUnitlessArg (const std::string &name)
{
    const std::string src =
        thUtil::findDataFile("amb01.dsp", "dsp", "THINK_DSP_PATH", DSP_PATH);

    if (src.empty())
        return "";

    std::ifstream in(src.c_str());
    std::string line, out;

    if (!in)
        return "";

    /* `@r = 100 ms;' -> `@r = 0.5;', and the same for its .max, which
       would otherwise put the unit back: a .dsp takes the unit from
       whichever value site states one first. */
    while (std::getline(in, line))
    {
        const std::string decl = "@" + name + " = ";
        const std::string maxd = "@" + name + ".max = ";
        size_t at = line.find(decl);

        if (at != std::string::npos)
            line = line.substr(0, at) + decl + "0.5;";
        else if ((at = line.find(maxd)) != std::string::npos)
            line = line.substr(0, at) + maxd + "1;";

        out += line + "\n";
    }

    std::string path = thUtil::tempFile("gencheck-plain-");

    if (path.empty())
        return "";

    {
        std::ofstream o(path.c_str(), std::ios::trunc);

        o << out;

        if (!o.good())
        {
            std::filesystem::remove(path);
            return "";
        }
    }

    return path;
}

/* The second graph an instrument can name: the one that runs on the sum
 * of its voices rather than the one that makes them.
 *
 * What is worth holding down here is the seam, not the effect -- fxcheck
 * covers what a thChanEffect does. This is that the clause reaches it: the
 * file is found, the values land in the effect's chanarg map and not the
 * instrument's, and the two are addressed apart.
 */
static void
checkInstrumentEffects (const std::map<std::string, thcPlugin *> &plugins,
                        thSynth *synth)
{
    clearChannels(synth);

    const std::string body =
        "instrument lead {\n"
        "    dsp \"amb01.dsp\";\n"
        "    a = 900 ms;\n"
        "    amp = -6 dB;\n"
        "    effect \"fx/echo.dsp\" {\n"
        "        delay = 0.5 beats;\n"
        "        mix = 0.5;\n"
        "    };\n"
        "};\n"
        "chain a { stage s gen::eno_line { };"
        " sink { instrument = lead; }; };\n";

    std::string path = thUtil::tempFile("gencheck-fx-");

    if (path.empty())
    {
        fail("could not make a scratch file for the effect check");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;
    }

    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        drainSynth();

        if (!loader.load(path, &sched))
        {
            for (size_t i = 0; i < loader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

            fail("a piece whose instrument carries an effect did not load");
        }
        else
        {
            thArg *delay = synth->getChanArg(0, "fx.delay");
            thArg *mix = synth->getChanArg(0, "fx.mix");
            thArg *a = synth->getChanArg(0, "a");

            if (synth->getEffect(0) == NULL)
                fail("the effect did not reach the channel");
            else if (delay == NULL || mix == NULL)
                fail("the effect's chanargs are not reachable under `fx.'");
            else if (a == NULL)
                fail("the instrument's own chanargs went with them");
            else
            {
                /* Half a beat at 120, on an arg echo.dsp writes in ms:
                   the two are both durations, so either lands, folded at
                   the rate the synth was built with. */
                const float want =
                    (float)(250.0 * synth->getSampleRate() / 1000.0);

                if (fabs((*delay)[0] - want) > 1.0)
                    fail("the effect's 0.5 beats did not land as 250 ms at "
                         "the synth's rate");

                /* And, written in beats, it follows the tempo though
                   echo.dsp declares it in ms. */
                synth->setTempo(60);

                if (fabs((*delay)[0] - 2 * want) > 1.0)
                    fail("the effect's 0.5 beats did not follow the tempo "
                         "to 60");

                synth->setTempo(120);

                if (fabs((*mix)[0] - 0.5) > 1e-6)
                    fail("the effect's plain number did not land");

                /* Two maps, not one merged: the effect declares `delay' and
                   the instrument does not, so an unprefixed `delay' has to
                   find nothing. */
                if (synth->getChanArg(0, "delay") != NULL)
                    fail("the effect's chanargs leaked into the "
                         "instrument's map");

                const float wantA =
                    (float)(900.0 * synth->getSampleRate() / 1000.0);

                if (fabs((*a)[0] - wantA) > 1.0)
                    fail("the instrument's own value did not survive its "
                         "effect");

                /* The level in dB of gain, 0 dB being MIDIVALMAX. */
                thArg *amp = synth->getChanArg(0, "amp");

                if (amp == NULL ||
                    fabs((*amp)[0] - MIDIVALMAX * pow(10.0, -6.0 / 20)) > 1e-3)
                    fail("`amp = -6 dB' is not half the voltage of unity");
            }
        }
    }

    std::filesystem::remove(path);

    clearChannels(synth);

    /* ---- and what the clause refuses ---------------------------------- */

    expectReject(plugins, synth, "two-effects",
        "instrument i { dsp \"amb01.dsp\"; effect \"fx/echo.dsp\";"
        " effect \"fx/echo.dsp\"; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = i; }; };",
        "names two effects");

    expectReject(plugins, synth, "effect-no-file",
        "instrument i { dsp \"amb01.dsp\"; effect; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = i; }; };",
        "effect wants a quoted filename");

    /* The message has to name the *effect*, not the instrument's graph:
       sending the reader to amb01.dsp to look for a `nonesuch' the echo
       does not declare is one file too many. */
    expectReject(plugins, synth, "effect-bad-arg",
        "instrument i { dsp \"amb01.dsp\";"
        " effect \"fx/echo.dsp\" { nonesuch = 1; }; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = i; }; };",
        "'fx/echo.dsp' declares no chanarg called 'nonesuch'");

    /* And the writer steps over the clause rather than choking on it.
     *
     * thcGenEdit indexes an instrument block statement by statement, and a
     * statement it cannot read drops the whole block out of the index -- so
     * an instrument carrying an effect would be one describe() never
     * mentioned and whose own values could not be edited. What is checked is
     * that the instrument is still there with its own value in it; the
     * effect's values are not indexed, which is the GUI half's business. */
    {
        std::string path = thUtil::tempFile("gencheck-fxedit-");

        if (path.empty())
            fail("could not make a scratch file for the effect edit check");
        else
        {
            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << "instrument lead {\n"
                       "    dsp \"amb01.dsp\";\n"
                       "    a = 900 ms;\n"
                       "    effect \"fx/echo.dsp\" {\n"
                       "        delay = 375 ms;\n"
                       "    };\n"
                       "    r = 40 ms;\n"
                       "};\n"
                       "chain c { stage s gen::eno_line { };"
                       " sink { instrument = lead; }; };\n";
            }

            thcGenEdit::Doc doc;
            std::string why;

            if (thcGenEdit::describe(path, doc, why) != thcGenEdit::OK)
                fail("describe refused a piece with an effect in it: " + why);
            else if (doc.instruments.size() != 1)
                fail("an instrument carrying an effect fell out of the "
                     "index");
            else
            {
                bool sawA = false, sawR = false;

                for (size_t i = 0; i < doc.instruments[0].values.size(); i++)
                {
                    const std::string &n = doc.instruments[0].values[i].name;

                    if (n == "a") sawA = true;
                    if (n == "r") sawR = true;
                }

                if (!sawA || !sawR)
                    fail("the values on either side of an effect clause did "
                         "not both survive the scan");
            }

            std::filesystem::remove(path);
        }
    }

    expectReject(plugins, synth, "effect-missing",
        "instrument i { dsp \"amb01.dsp\";"
        " effect \"no-such-effect.dsp\"; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = i; }; };",
        "did not load as an effect");

    clearChannels(synth);
}

/* `side = carrier;' inside an effect block: the other channel that effect
 * hears.
 *
 * The seam again rather than the sound -- fxcheck measures what side0
 * carries. What is held down here is the turn from a name into a number: the
 * file names an instrument, channels are allocated after the whole file has
 * been read, and what reaches the engine has to be the channel that
 * instrument landed on.
 */
static void
checkEffectSide (const std::map<std::string, thcPlugin *> &plugins,
                 thSynth *synth)
{
    clearChannels(synth);

    const std::string body =
        "instrument carrier {\n"
        "    dsp \"amb01.dsp\";\n"
        "};\n"
        "instrument voice {\n"
        "    dsp \"amb01.dsp\";\n"
        "    effect \"fx/echo.dsp\" {\n"
        "        side = carrier;\n"
        "        mix = 0.5;\n"
        "    };\n"
        "};\n"
        "chain a { stage s gen::eno_line { };"
        " sink { instrument = carrier; }; };\n"
        "chain b { stage t gen::eno_line { };"
        " sink { instrument = voice; }; };\n";

    std::string path = thUtil::tempFile("gencheck-side-");

    if (path.empty())
    {
        fail("could not make a scratch file for the side check");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;
    }

    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        drainSynth();

        if (!loader.load(path, &sched))
        {
            for (size_t i = 0; i < loader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

            fail("a piece whose effect names a side did not load");
        }
        else if (sched.instruments().size() != 2)
            fail("the side piece did not declare two instruments");
        else
        {
            const thcInstrument &carrier = sched.instruments()[0];
            const thcInstrument &voice = sched.instruments()[1];
            thChanEffect *fx = synth->getEffect(voice.channel);

            if (voice.side != "carrier")
                fail("the effect's `side' did not survive the parse");
            else if (voice.sideChannel != carrier.channel)
                fail("the side was not resolved to the carrier's channel");
            else if (fx == NULL)
                fail("the effect did not reach the channel");
            else if (fx->sideChan() != carrier.channel)
                fail("the channel the engine heard is not the one the file "
                     "named");

            /* And the carrier keeps its own effect -- which is none. A side
               is a listener, not a routing change. */
            if (synth->getEffect(carrier.channel) != NULL)
                fail("naming a channel as a side put an effect on it");
        }
    }

    std::filesystem::remove(path);

    clearChannels(synth);

    /* ---- and what the clause refuses ---------------------------------- */

    /* Declared before it is named, like a scale or a preset -- which is what
       makes a ring impossible to write here, since an instrument is not
       declared until its own block is closed. */
    expectReject(plugins, synth, "side-unknown",
        "instrument i { dsp \"amb01.dsp\";"
        " effect \"fx/echo.dsp\" { side = nobody; }; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = i; }; };",
        "is not a declared instrument");

    expectReject(plugins, synth, "side-self",
        "instrument i { dsp \"amb01.dsp\";"
        " effect \"fx/echo.dsp\" { side = i; }; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = i; }; };",
        "is not a declared instrument");

    expectReject(plugins, synth, "side-twice",
        "instrument a { dsp \"amb01.dsp\"; };\n"
        "instrument i { dsp \"amb01.dsp\";"
        " effect \"fx/echo.dsp\" { side = a; side = a; }; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = i; }; };",
        "names two sides");

    expectReject(plugins, synth, "side-number",
        "instrument a { dsp \"amb01.dsp\"; };\n"
        "instrument i { dsp \"amb01.dsp\";"
        " effect \"fx/echo.dsp\" { side = 2; }; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = i; }; };",
        "wants the name of an instrument");

    /* The mix hears every channel already; there is no second one to name. */
    expectReject(plugins, synth, "side-on-master",
        "instrument a { dsp \"amb01.dsp\"; };\n"
        "effect \"fx/echo.dsp\" { side = a; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = a; }; };",
        "cannot name a side");

    clearChannels(synth);
}

/* ---- a chain driving a piece knob --------------------------------------
 *
 * `sink { knob = @runs; };' sets the knob from a chain's values, and
 * everything bound to it follows: a stage param through its live binding,
 * an instrument chanarg through its push. A rewind puts the knob back where
 * it stood when the transport started, so a replay is a replay. A stage
 * reading a knob its own chain writes is refused at load, naming both. */
static void
checkKnobSink (const std::map<std::string, thcPlugin *> &plugins,
               thSynth *synth)
{
    clearChannels(synth);

    const std::string body =
        "@runs = 0.25;\n"
        "@runs.min = 0;\n"
        "@runs.max = 1;\n"
        "instrument lead { dsp \"amb01.dsp\"; fmin = @runs; };\n"
        "chain a { stage s gen::eno_line { notes = \"C4\"; period = 0.5 s;"
        " prob = @runs; }; sink { instrument = lead; }; };\n"
        "chain m {\n"
        "    stage w gen::walk { min = 1.2; max = 1.4; step = 0.1;"
        " period = 0.25 s; };\n"
        "    sink { knob = @runs; };\n"
        "};\n";

    std::string path = thUtil::tempFile("gencheck-knobsink-");

    if (path.empty())
    {
        fail("could not make a scratch file for the knob sink check");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;
    }

    {
        thcScheduler sched(synth);

        sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        drainSynth();

        if (!loader.load(path, &sched))
        {
            for (size_t i = 0; i < loader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

            fail("a sink aimed at a knob did not load");
        }
        else
        {
            thArg *runs = sched.knob("runs");
            thArg *fmin = synth->getChanArg(0, "fmin");

            if (runs == NULL || fmin == NULL)
                fail("the knob or the chanarg it drives is missing");
            else
            {
                const std::string first = render(sched, 4.0, 0.02);

                /* The walk runs 1.2 to 1.4, past the knob's .max: a range
                   is the slider's travel, and the chain's value stands. */
                if ((*runs)[0] < 1.2f || (*runs)[0] > 1.4f)
                    fail("the knob did not follow the chain: it reads " +
                         std::to_string((*runs)[0]));

                if ((*fmin)[0] != (*runs)[0])
                    fail("the instrument's `fmin' did not follow the knob a "
                         "chain moved: " + std::to_string((*fmin)[0]) +
                         " against " + std::to_string((*runs)[0]));

                sched.reset();

                if ((*runs)[0] != 0.25f || (*fmin)[0] != 0.25f)
                    fail("a rewind left the knob where the chain put it: " +
                         std::to_string((*runs)[0]));

                if (render(sched, 4.0, 0.02) != first)
                    fail("a piece whose chain drives a knob did not replay "
                         "the same after a rewind");
            }
        }
    }

    std::filesystem::remove(path);

    /* A sleeper woken by another chain's knob write: gen::morph, arrived
       and asleep on THC_NEVER, ticks again when its `time' moves. It is
       woken at the write's time, whatever the step, and a rewind that
       puts the knob back wakes it once. */
    const std::string sleeper =
        "seed 5;\n"
        "@t = 0.5;\n"
        "preset lo { fmin = 0.1; };\n"
        "preset hi { fmin = 0.9; };\n"
        "chain s { stage m gen::morph { from = lo; to = hi; time = @t;"
        " steps = 3; mode = 0; }; sink { channel = 2; chanarg = \"*\"; };"
        " };\n"
        "chain w { stage w gen::walk { min = 0.6; max = 1.4; step = 0.2;"
        " period = 1.5 s; }; sink { knob = @t; }; };\n";

    path = thUtil::tempFile("gencheck-knobsink-sleeper-");
    std::ofstream(path.c_str(), std::ios::trunc) << sleeper;

    std::string coarse;

    for (double step : { 0.02, 0.0123 })
    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        drainSynth();

        if (!loader.load(path, &sched))
        {
            fail("a sleeper bound to a knob a chain writes did not load");
            break;
        }

        const std::string tape = render(sched, 5.0, step);

        if (coarse.empty())
        {
            coarse = tape;
            sched.reset();

            if (render(sched, 5.0, step) != coarse)
                fail("a rewind woke a sleeper bound to a knob a chain "
                     "writes twice");
        }
        else if (tape != coarse)
        {
            fail("a sleeper woken by a knob a chain writes was woken by "
                 "the step, not the write");
            showDivergence(coarse, tape, "0.02", "0.0123");
        }
    }

    std::filesystem::remove(path);

    expectReject(plugins, synth, "knobsink-cycle",
        "@runs = 0.5;\n"
        "chain m { stage w gen::walk { min = 0; max = @runs; step = 0.1;"
        " period = 0.25 s; }; sink { knob = @runs; }; };\n",
        "chain m writes '@runs', and its stage 'w' reads it");

    expectReject(plugins, synth, "knobsink-cycle-expr",
        "@runs = 0.5;\n"
        "chain m { stage w gen::walk { min = 0; max = @runs * 2;"
        " step = 0.1; period = 0.25 s; }; sink { knob = @runs; }; };\n",
        "its stage 'w' reads it");

    expectReject(plugins, synth, "knobsink-undeclared",
        "chain m { stage w gen::walk { }; sink { knob = @ghost; }; };\n",
        "'@ghost' is not a declared knob");

    expectReject(plugins, synth, "knobsink-two-targets",
        "@runs = 0.5;\n"
        "chain m { stage w gen::walk { };"
        " sink { knob = @runs; channel = 2; }; };\n",
        "a knob sink names the knob and nothing else");

    /* Another chain reading it is the point, and loads. And the writer:
       the sink is described, and the knob it writes cannot be deleted out
       from under it. */
    std::string ok = thUtil::tempFile("gencheck-knobsink-ok-");

    if (ok.empty())
    {
        fail("could not make a scratch file for the knob sink edit check");
        return;
    }

    std::ofstream(ok.c_str(), std::ios::trunc) <<
        "@runs = 0.5;\n"
        "chain a { stage s gen::eno_line { prob = @runs; };"
        " sink { channel = 1; }; };\n"
        "chain m { stage w gen::walk { }; sink { knob = @runs; }; };\n";

    /* The editor and a live bind say what the loader says: the writer's
       own stage cannot be bound to it, another chain's can. */
    struct
    {
        const char *chain, *param;
        size_t ci;
        bool bound;
    } binds[] = {
        { "m", "max", 1, false },
        { "a", "jitter", 0, true },
    };

    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        drainSynth();

        if (!loader.load(ok, &sched))
            fail("another chain reading a knob a chain writes was refused");
        else
            for (const auto &b : binds)
            {
                thcStage *st = sched.chain(b.ci)->stages[0].get();
                const int idx = st->plugin->paramIndex(b.param);

                sched.bindKnob(st, idx, sched.knob("runs"));

                if ((st->params.knobBinding(idx) != NULL) != b.bound)
                    fail(std::string("binding @runs live to chain ") +
                         b.chain + "'s `" + b.param + "' was " +
                         (b.bound ? "refused" : "allowed"));
            }
    }

    for (const auto &b : binds)
    {
        std::string why;
        const thcGenEdit::Result r =
            thcGenEdit::setParam(ok, b.chain, 0, b.param, "@runs", why);

        if ((r == thcGenEdit::OK) != b.bound ||
            (!b.bound && why.find("its stage 'w' reads it") ==
                             std::string::npos))
            fail(std::string("writing `") + b.param + " = @runs' into "
                 "chain " + b.chain + " gave " + std::to_string(r) + ": " +
                 why);
    }

    thcGenEdit::Doc doc;
    std::string why;
    int rewritten = 0;

    if (thcGenEdit::describe(ok, doc, why) != thcGenEdit::OK ||
        doc.chains.size() != 2 || doc.chains[1].sinks.size() != 1 ||
        doc.chains[1].sinks[0].knob != "runs")
        fail("the editor does not describe a knob sink" +
             (why.empty() ? std::string() : ": " + why));

    /* A chain added to write a knob: refused for one the piece does not
       declare, and for @runs a chain that loads and writes it. */
    {
        const std::vector<std::pair<std::string, std::string> > row = {
            { "values", "\"0.2 _ 0.9 _\"" }, { "period", "1 beats" } };
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        if (thcGenEdit::addKnobChain(ok, "shape", "nothing", "src", "gen",
                                     "steps", row, why) !=
            thcGenEdit::REFUSED)
            fail("a chain writing a knob nobody declared was written");

        editOk(thcGenEdit::addKnobChain(ok, "shape", "runs", "src", "gen",
                                        "steps", row, why), why,
               "addKnobChain");
        drainSynth();

        if (thcGenEdit::describe(ok, doc, why) != thcGenEdit::OK ||
            doc.chains.size() != 3 || doc.chains[2].sinks.size() != 1 ||
            doc.chains[2].sinks[0].knob != "runs" || !loader.load(ok, &sched))
            fail("addKnobChain did not write a chain that loads and writes "
                 "@runs" + (loader.errors().empty()
                                ? std::string() : ": " + loader.errors()[0]));
    }

    /* Arithmetic on a knob is written as a param, as the loader reads
       it; half of some is not. */
    {
        const std::string sum = thUtil::tempFile("gencheck-sum-");
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        {
            std::ofstream out(sum.c_str(), std::ios::trunc);

            out << "@lift = 0.5;\n"
                   "chain a {\n"
                   "    stage s gen::euclid { notes = \"C4\"; };\n"
                   "    sink { channel = 1; };\n"
                   "};\n";
        }

        editOk(thcGenEdit::addStage(sum, "a", "up", "xform", "level",
                                    { { "gain", "0.5 + @lift * (2 - 1)" } },
                                    why), why, "addStage of arithmetic");
        drainSynth();

        if (!loader.load(sum, &sched))
            fail("a stage written with arithmetic on a knob did not load" +
                 (loader.errors().empty() ? std::string()
                                          : ": " + loader.errors()[0]));

        if (thcGenEdit::addStage(sum, "a", "half", "xform", "level",
                                 { { "gain", "0.5 +" } }, why) ==
            thcGenEdit::OK)
            fail("'gain = 0.5 +' was written");

        /* An instrument's values are a number or a knob, and no sum. */
        if (thcGenEdit::addInstrument(sum, "pad", "rhodes.dsp",
                                      { { "amp", "@lift * 2" } }, why) ==
            thcGenEdit::OK)
            fail("an instrument's 'amp = @lift * 2' was written");

        std::filesystem::remove(sum);
    }

    if (thcGenEdit::removeKnob(ok, "runs", 0.5, rewritten, why) !=
        thcGenEdit::REFUSED)
        fail("a knob a chain writes was deleted from under it");

    std::filesystem::remove(ok);
}

/* And the other half of the seam: a *sink* aimed at an effect's knob.
 *
 * Setting an effect's chanargs in the `effect' block is one thing and
 * moving one while the piece runs is another, and until this was written
 * only the first worked: every layer from thcScheduler down already
 * spoke TH_EFFECT_PREFIX -- thSynth::getChanArg splits on it, the
 * scheduler's refusal message reads it, an `effect' block's values are
 * stored behind it -- and the sink's name check took an identifier and
 * refused the dot. So docs/GEN_FORMAT.md documented `chanarg = "fx.delay"'
 * and the loader rejected the file, and a Leslie's spin-up or a filter
 * sweep on a channel effect was a thing a piece could describe and not
 * perform.
 *
 * What is held down here is the whole path in one go, because the parts
 * were each fine on their own: the file loads, the name survives to
 * delivery with its prefix intact (the tape is what the piano roll and
 * the replay gate both read), and the value lands on the *effect's*
 * `mix' rather than on an instrument chanarg of the same name.
 *
 * `mix' is deliberately a name both graphs could plausibly have. amb01
 * does not declare one, so a value arriving unprefixed would find
 * nothing and this would pass by accident -- which is why the check
 * below is that the effect's own arg moved, and not merely that
 * something did.
 */
static void
checkEffectChanargSink (const std::map<std::string, thcPlugin *> &plugins,
                        thSynth *synth)
{
    clearChannels(synth);

    const std::string body =
        "instrument lead {\n"
        "    dsp \"amb01.dsp\";\n"
        "    effect \"fx/echo.dsp\" {\n"
        "        delay = 250 ms;\n"
        "        mix = 0.1;\n"
        "    };\n"
        "};\n"
        "chain a { stage s gen::eno_line { };"
        " sink { instrument = lead; }; };\n"
        "chain m {\n"
        "    stage w gen::walk { min = 0.6; max = 0.9; step = 0.3;"
        " period = 0.25 s; };\n"
        "    sink { instrument = lead; chanarg = \"fx.mix\"; };\n"
        "};\n";

    std::string path = thUtil::tempFile("gencheck-fxsink-");

    if (path.empty())
    {
        fail("could not make a scratch file for the effect sink check");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;
    }

    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        drainSynth();

        if (!loader.load(path, &sched))
        {
            for (size_t i = 0; i < loader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

            fail("a sink aimed at `fx.mix' did not load");
        }
        else
        {
            thArg *mix = synth->getChanArg(0, "fx.mix");

            if (mix == NULL)
                fail("the effect's `mix' is not reachable under `fx.'");
            else
            {
                const std::string tape = render(sched, 4.0, 0.02);

                if (tape.find("C ") == std::string::npos)
                    fail("the walk delivered no chanarg events at all");
                else if (tape.find("fx.mix") == std::string::npos)
                    fail("a sink's `fx.' prefix was dropped before "
                         "delivery");

                /* The block set 0.1 and the walk runs 0.6 to 0.9, so
                   anything in the walk's range is the walk's doing and
                   nothing else's. */
                if ((*mix)[0] < 0.55f || (*mix)[0] > 0.95f)
                    fail("the effect's `mix' did not move with the walk: "
                         "it reads " + std::to_string((*mix)[0]));

                /* And it went to the effect rather than being invented
                   on the instrument's side of the channel. */
                if (synth->getChanArg(0, "mix") != NULL)
                    fail("an unprefixed `mix' appeared on the "
                         "instrument's map");
            }
        }
    }

    std::filesystem::remove(path);

    /* --- and the name that is not there -----------------------------
     *
     * An instrument carries two graphs, so "declares no chanarg called
     * X" has to say which of them was asked. `fx.mix' is the effect's
     * and the instrument's .dsp was never going to declare it, so a
     * message naming the .dsp sends the author to a file that cannot
     * answer -- the same split thcScheduler::writeValues makes over an
     * `effect' block's own values, and for the same reason.
     *
     * The prefix comes off the quoted name too: what has to be gone and
     * read is `mix' in the effect, and `fx.' is the engine's word for
     * where to look rather than part of anything declared anywhere. */
    expectReject(plugins, synth, "fxsink-unknown",
        "instrument lead {\n"
        "    dsp \"amb01.dsp\";\n"
        "    effect \"fx/echo.dsp\" { mix = 0.1; };\n"
        "};\n"
        "chain m { stage w gen::walk { min = 0; max = 1; step = 0.5;"
        " period = 0.25 s; };"
        " sink { instrument = lead; chanarg = \"fx.nosuch\"; }; };\n",
        "has effect 'fx/echo.dsp', which declares no chanarg called "
        "'nosuch'");

    /* And the instrument's own args keep the message they had, which is
       the half that would go quietly if the split were made the wrong
       way round. */
    expectReject(plugins, synth, "sink-unknown-instrument",
        "instrument lead {\n"
        "    dsp \"amb01.dsp\";\n"
        "    effect \"fx/echo.dsp\" { mix = 0.1; };\n"
        "};\n"
        "chain m { stage w gen::walk { min = 0; max = 1; step = 0.5;"
        " period = 0.25 s; };"
        " sink { instrument = lead; chanarg = \"nosuch\"; }; };\n",
        "is 'amb01.dsp', which declares no chanarg called 'nosuch'");

    /* --- and the writer refuses what the loader refuses --------------
     *
     * A sink onto an arg a knob already drives is refused by the loader:
     * both are pushes, so the walk wins every time it fires and the
     * slider looks dead. thcGenEdit makes the same refusal so that every
     * state it writes loads -- but it reads the instrument's values off
     * the index, and the index steps over the `effect' block. So the one
     * arg a `fx.' sink can name was the one arg the check could not see,
     * and this is the case that holds the two ends together. */
    {
        std::string bound = thUtil::tempFile("gencheck-fxknob-");

        if (bound.empty())
            fail("could not make a scratch file for the effect knob check");
        else
        {
            std::string why;

            {
                std::ofstream out(bound.c_str(), std::ios::trunc);

                out << "@w = 0.4;\n@w.min = 0;\n@w.max = 1;\n"
                       "instrument lead {\n"
                       "    dsp \"amb01.dsp\";\n"
                       "    effect \"fx/echo.dsp\" {\n"
                       "        delay = 250 ms;\n"
                       "        mix = @w;\n"
                       "    };\n"
                       "};\n"
                       "chain c {\n"
                       "    stage s gen::eno_line { };\n"
                       "    sink { instrument = lead; };\n"
                       "};\n";
            }

            /* Both writers, since addSink and setSink share the check but
               not the call site. */
            if (thcGenEdit::addSink(bound, "c", 1, "lead", "fx.mix", why) ==
                thcGenEdit::OK)
                fail("addSink wrote a sink that fights a knob on an "
                     "effect");

            if (thcGenEdit::setSink(bound, "c", 0, 1, "lead", "fx.mix",
                                    why) == thcGenEdit::OK)
                fail("setSink wrote a sink that fights a knob on an "
                     "effect");

            /* An effect arg no knob drives is still fair game, and so is
               an instrument arg of the same bare name: the two maps do
               not see each other, which is the whole reason for the
               prefix. */
            editOk(thcGenEdit::addSink(bound, "c", 1, "lead", "fx.delay",
                                       why), why,
                   "addSink onto an effect arg no knob drives");

            editOk(thcGenEdit::addSink(bound, "c", 1, "lead", "fmin", why),
                   why, "addSink onto an instrument arg beside an effect");

            /* And what it wrote loads, which is the claim the refusals
               above are in aid of. */
            {
                thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
                thcGenLoader loader(plugins);

                drainSynth();

                if (!loader.load(bound, &sched))
                {
                    for (size_t i = 0; i < loader.errors().size(); i++)
                        fprintf(stderr, "gencheck: %s\n",
                                loader.errors()[i].c_str());

                    fail("the file after adding effect sinks no longer "
                         "loads");
                }
            }

            std::filesystem::remove(bound);
        }
    }

    /* The same for `send': written bare in the instrument block, filed
       as `fx.send', and so a knob on it is found under the prefix. */
    {
        std::string bound = thUtil::tempFile("gencheck-sendknob-");

        if (bound.empty())
            fail("could not make a scratch file for the send knob check");
        else
        {
            std::string why;

            {
                std::ofstream out(bound.c_str(), std::ios::trunc);

                out << "@room = 0.3;\n@room.min = 0;\n@room.max = 1;\n"
                       "instrument lead {\n"
                       "    dsp \"amb01.dsp\";\n"
                       "    send = @room;\n"
                       "};\n"
                       "chain c {\n"
                       "    stage s gen::eno_line { };\n"
                       "    sink { instrument = lead; };\n"
                       "};\n";
            }

            if (thcGenEdit::addSink(bound, "c", 1, "lead", "fx.send", why) ==
                thcGenEdit::OK)
                fail("addSink wrote a sink that fights a knob on the send");

            if (thcGenEdit::setSink(bound, "c", 0, 1, "lead", "fx.send",
                                    why) == thcGenEdit::OK)
                fail("setSink wrote a sink that fights a knob on the send");

            {
                thcScheduler sched(synth);
                thcGenLoader loader(plugins);

                drainSynth();

                if (!loader.load(bound, &sched))
                {
                    for (size_t i = 0; i < loader.errors().size(); i++)
                        fprintf(stderr, "gencheck: %s\n",
                                loader.errors()[i].c_str());

                    fail("the file after refusing send sinks no longer "
                         "loads");
                }
            }

            std::filesystem::remove(bound);
        }
    }

    clearChannels(synth);
}

/* How many instruments a piece may have: the engine's channels, or a
 * host's fewer. `count' instruments loaded by a loader limited to
 * `limit' (0 for its default); "" if they loaded, else the first error. */
static std::string
loadInstruments (const std::map<std::string, thcPlugin *> &plugins,
                 thSynth *synth, int count, int limit)
{
    std::string body, path = thUtil::tempFile("gencheck-many-");

    for (int i = 0; i < count; i++)
        body += "instrument i" + std::to_string(i) +
                " { dsp \"amb01.dsp\"; };\n"
                "chain c" + std::to_string(i) + " { stage s gen::eno_line { };"
                " sink { instrument = i" + std::to_string(i) + "; }; };\n";

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;
    }

    std::string got;

    {
        thcScheduler sched(synth);

        sched.setAuditionSynchronous(true);

        thcGenLoader loader(plugins);

        if (limit > 0)
            loader.setChannelLimit(limit);

        clearChannels(synth);

        if (!loader.load(path, &sched))
            got = loader.errors().empty() ? "(no error)" : loader.errors()[0];
        else if ((int)sched.instruments().size() != count ||
                 sched.instruments()[count - 1].channel != count - 1 ||
                 synth->getChannel(count - 1) == NULL)
            got = "the last instrument is not on channel " +
                  std::to_string(count);
    }

    std::filesystem::remove(path);
    clearChannels(synth);
    return got;
}

/* `midiin': live MIDI input onto an instrument. Each valid form as the
 * routes the piece hands its host, each refusal by its message, and the
 * editor keeping the lines byte for byte through an edit of the block. */
static void
checkMidiIn (const std::map<std::string, thcPlugin *> &plugins,
             thSynth *synth)
{
    const std::string piece =
        "instrument strings { dsp \"amb01.dsp\"; midiin = 3; };\n"
        "instrument choir { dsp \"amb01.dsp\"; midiin = 3; };\n"
        "instrument bass { dsp \"amb01.dsp\";\n"
        "    midiin = 1 { high = B3; }; midiin = 2; };\n"
        "instrument piano { dsp \"amb01.dsp\";\n"
        "    midiin = 1 { low = C4; high = 100; }; };\n"
        "instrument ext { midi \"Fake\"; midichannel = 1; midiin = 16; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = strings; }; };\n";
    const std::string path = thUtil::tempFile("gencheck-midiin-");

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << piece;
    }

    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        sched.setAuditionSynchronous(true);
        clearChannels(synth);

        if (!loader.load(path, &sched))
            fail("a piece with midiin lines did not load: " +
                 (loader.errors().empty() ? "" : loader.errors()[0]));
        else
        {
            /* MIDI channel, engine channel, low, high; the engine
               channels are the instruments', strings first. */
            std::string got;

            for (const thMidiRoute &r : sched.midiRoutes())
                got += std::to_string(r.midi) + ">" +
                       std::to_string(r.engine) + " " +
                       std::to_string(r.lo) + "-" + std::to_string(r.hi) +
                       ";";

            const std::string want =
                "2>0 0-127;2>1 0-127;0>2 0-59;1>2 0-127;0>3 60-100;"
                "15>4 0-127;";

            if (got != want)
                fail("midiin made the routes " + got + ", not " + want);
        }
    }

    clearChannels(synth);

    {
        std::string why;
        thcGenEdit::Doc doc;

        if (thcGenEdit::setInstrumentGraph(path, "bass", "organ0.dsp", why) !=
            thcGenEdit::OK)
            fail("the editor would not change bass's graph: " + why);

        const std::string after = slurp(path);

        if (after.find("    midiin = 1 { high = B3; }; midiin = 2; };") ==
                std::string::npos ||
            after.find("midiin = 1 { low = C4; high = 100; };") ==
                std::string::npos ||
            after.find("midiin = 3; };\ninstrument choir") ==
                std::string::npos)
            fail("an edit of the block lost its midiin lines:\n" + after);

        if (thcGenEdit::describe(path, doc, why) != thcGenEdit::OK ||
            doc.instruments.size() != 5 ||
            doc.instruments[2].midiIns !=
                std::vector<std::string>({ "midiin = 1 { high = B3; }",
                                           "midiin = 2" }))
            fail("the editor does not list bass's midiin lines");
    }

    std::filesystem::remove(path);

    const struct
    {
        const char *label, *line, *says;
    } refused[] = {
        { "midiin-zero", "midiin = 0;", "a whole number 1-16" },
        { "midiin-seventeen", "midiin = 17;", "a whole number 1-16" },
        { "midiin-backwards", "midiin = 1 { low = C5; high = C4; };",
          "low is above its high" },
        { "midiin-bad-note", "midiin = 1 { low = H4; };", "not 'H4'" },
        { "midiin-past-127", "midiin = 1 { high = 128; };", "not '128'" },
        { "midiin-unknown-key", "midiin = 1 { top = C4; };",
          "takes low and high, not 'top'" },
        { "midiin-twice", "midiin = 1 { low = C4; low = D4; };",
          "sets low twice" },
    };

    for (const auto &r : refused)
        expectReject(plugins, synth, r.label,
                     std::string("instrument a { dsp \"amb01.dsp\";\n    ") +
                     r.line + " };\n"
                     "chain c { stage s gen::eno_line { };"
                     " sink { instrument = a; }; };\n",
                     r.says);

    /* And on the line the statement is on. */
    expectReject(plugins, synth, "midiin-line",
                 "instrument a { dsp \"amb01.dsp\";\n\n    midiin = 17; };\n"
                 "chain c { stage s gen::eno_line { };"
                 " sink { instrument = a; }; };\n",
                 ":3: instrument a: midiin");
}

static void
checkChannelLimit (const std::map<std::string, thcPlugin *> &plugins,
                   thSynth *synth)
{
    for (int count : { 17, TH_ENGINE_CHANNELS })
    {
        const std::string got = loadInstruments(plugins, synth, count, 0);

        if (!got.empty())
            fail(std::to_string(count) + " instruments did not load: " + got);
    }

    const struct
    {
        int count, limit;
        std::string says;
    } refused[] = {
        { TH_ENGINE_CHANNELS + 1, 0,
          std::to_string(TH_ENGINE_CHANNELS) + " is all there are" },
        { 17, 16, "16 is all there are" },
    };

    for (const auto &r : refused)
    {
        const std::string got = loadInstruments(plugins, synth, r.count,
                                                r.limit);

        if (got.find(r.says) == std::string::npos)
            fail(std::to_string(r.count) + " instruments on a host of " +
                 std::to_string(r.limit) + " were not refused with '" +
                 r.says + "': " + got);
    }

    /* The last channel, by hand. */
    {
        const std::string path = thUtil::tempFile("gencheck-last-");

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << "chain c { stage s gen::eno_line { }; sink { channel = " +
                   std::to_string(TH_ENGINE_CHANNELS) + "; }; };\n";
        }

        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched) || sched.chain(0) == NULL ||
            sched.chain(0)->sinks.size() != 1 ||
            sched.chain(0)->sinks[0].channel != TH_ENGINE_CHANNELS - 1)
            fail("a sink on channel " + std::to_string(TH_ENGINE_CHANNELS) +
                 " did not load: " +
                 (loader.errors().empty() ? "" : loader.errors()[0]));

        std::filesystem::remove(path);
    }
}

static void
checkInstruments (const std::map<std::string, thcPlugin *> &plugins,
                  thSynth *synth)
{
    clearChannels(synth);

    /* Two instruments and a sink that claimed a channel out from under
       them: `pad' takes 1, `bell' skips the claimed 2 and takes 3. */
    const std::string body =
        "instrument pad {\n"
        "    dsp \"amb01.dsp\";\n"
        "    a = 900 ms;\n"
        "    fmin = 0.2;\n"
        "};\n"
        "instrument bell {\n"
        "    dsp \"amb01.dsp\";\n"
        "    r = 40 ms;\n"
        "};\n"
        "chain other { stage s gen::eno_line { };"
        " sink { channel = 2; }; };\n"
        "chain a { stage s gen::eno_line { };"
        " sink { instrument = pad; }; };\n"
        "chain b { stage s gen::walk { };"
        " sink { instrument = bell; chanarg = \"res\"; }; };\n";

    std::string path = thUtil::tempFile("gencheck-instr-");

    if (path.empty())
    {
        fail("could not make a scratch file for the instrument check");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;
    }

    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        drainSynth();

        if (!loader.load(path, &sched))
        {
            for (size_t i = 0; i < loader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

            fail("a piece with instruments did not load");
        }
        else
        {
            if (sched.instruments().size() != 2)
                fail("the instrument table is the wrong size");
            else
            {
                /* Engine numbering here: file 1 and 3 are 0 and 2. */
                if (sched.instruments()[0].channel != 0)
                    fail("pad did not land on the first free channel");

                if (sched.instruments()[1].channel != 2)
                    fail("bell did not skip the channel a sink claimed");

                thArg *a = synth->getChanArg(0, "a");
                thArg *f = synth->getChanArg(0, "fmin");

                if (a == NULL || f == NULL)
                    fail("the instrument's graph did not reach its channel");
                else
                {
                    /* 900 ms folded at the rate the synth was built
                       with -- not the compile-time one, which is the
                       bug thUnits exists to have fixed. */
                    const float want =
                        (float)(900.0 * synth->getSampleRate() / 1000.0);

                    if (fabs((*a)[0] - want) > 1.0)
                        fail("the attack was not folded through its unit");

                    if (fabs((*f)[0] - 0.2) > 1e-5)
                        fail("a unitless value did not arrive as written");
                }
            }

            /* The sinks got the numbers behind the names. */
            const thcChain *ca = sched.chain(1);
            const thcChain *cb = sched.chain(2);

            if (ca == NULL || ca->sinks.size() != 1 ||
                ca->sinks[0].channel != 0)
                fail("the sink bound to pad never got its channel");

            if (cb == NULL || cb->sinks.size() != 1 ||
                cb->sinks[0].channel != 2 || cb->sinks[0].chanarg != "res")
                fail("the chanarg sink bound to bell never got its channel");
        }
    }

    std::filesystem::remove(path);

    /* `%' folds too, and it is the half nothing else here touches --
       every other instrument in this file is amb01, which declares no
       percentages. A fraction of TH_MAX rather than a sample count,
       which is exactly why the diagnostic for a *missing* unit cannot
       talk about samples. */
    {
        std::string path = thUtil::tempFile("gencheck-instr-pct-");

        if (path.empty())
            fail("could not make a scratch file for the percent check");
        else
        {
            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << "instrument fizz { dsp \"aspect2.dsp\"; os = 50%; };\n"
                       "chain c { stage s gen::eno_line { };"
                       " sink { instrument = fizz; }; };\n";
            }

            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            clearChannels(synth);

            if (!loader.load(path, &sched))
            {
                for (size_t i = 0; i < loader.errors().size(); i++)
                    fprintf(stderr, "gencheck: %s\n",
                            loader.errors()[i].c_str());

                fail("a percentage instrument value did not load");
            }
            else
            {
                thArg *os = synth->getChanArg(0, "os");

                if (os == NULL)
                    fail("the percentage instrument did not reach its "
                         "channel");
                else if (fabs((*os)[0] - TH_MAX / 2.0) > 1.0)
                    fail("50% did not fold to half of TH_MAX");
            }

            std::filesystem::remove(path);
        }
    }

    /* ---- knobs reaching into an instrument -------------------------- */

    /* One knob, both sides of the boundary, and the whole of it. A stage
    * param bound to a knob is *read* through * it; a chanarg cannot be,
    because what reads a chanarg is the audio * graph and the only value
    it will ever see is the one in its thArg. * So this binding is a push,
    and the thing to hold down is that the * push happens -- at load, and
    again on every move, through the * unit the binding was written with.
    */ { std::string path = thUtil::tempFile("gencheck-instr-knob-");

        if (path.empty())
            fail("could not make a scratch file for the knob-binding check");
        else
        {
            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << "@warmth = 0.4;\n"
                       "@warmth.min = 0;\n@warmth.max = 1;\n"
                       "@tail = 1800;\n"
                       "@tail.min = 200;\n@tail.max = 5000;\n"
                       "instrument pad {\n"
                       "    dsp \"amb01.dsp\";\n"
                       "    fmin = @warmth;\n"
                       "    r = @tail ms;\n"
                       "};\n"
                       "chain c { stage s gen::eno_line { prob = @warmth; };"
                       " sink { instrument = pad; }; };\n";
            }

            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            clearChannels(synth);

            if (!loader.load(path, &sched))
            {
                for (size_t i = 0; i < loader.errors().size(); i++)
                    fprintf(stderr, "gencheck: %s\n",
                            loader.errors()[i].c_str());

                fail("a knob bound to an instrument chanarg did not load");
            }
            else
            {
                const long rate = synth->getSampleRate();
                thArg *fmin = synth->getChanArg(0, "fmin");
                thArg *r    = synth->getChanArg(0, "r");
                thArg *warmth = sched.knob("warmth");
                thArg *tail = sched.knob("tail");

                if (fmin == NULL || r == NULL || warmth == NULL ||
                    tail == NULL)
                    fail("the knob-bound instrument did not arrive whole");
                else
                {
                    /* Where the knob is, before anybody touches it: a
                       piece has to sound like its file the moment it
                       loads, not one knob-move later. */
                    if (fabs((*fmin)[0] - 0.4) > 1e-5)
                        fail("a knob-bound chanarg did not take the knob's "
                             "value at load");

                    if (fabs((*r)[0] - 1800.0 * rate / 1000.0) > 1.0)
                        fail("a knob binding with a unit was not folded "
                             "through it at load");

                    /* And on every move. */
                    warmth->setValue(0.8f);

                    if (fabs((*fmin)[0] - 0.8) > 1e-5)
                        fail("moving the knob did not move the chanarg");

                    tail->setValue(600.0f);

                    if (fabs((*r)[0] - 600.0 * rate / 1000.0) > 1.0)
                        fail("moving a unit-carrying knob did not fold "
                             "through the unit");

                    /* The same knob, still driving the composer's side.
                       That is the sentence one binding namespace is
                       about. */
                    thcChain *c = sched.chain(0);

                    if (c == NULL || c->stages.empty())
                        fail("the chain did not survive");
                    else
                    {
                        thcStage *st = c->stages[0].get();
                        const int pi = st->plugin->paramIndex("prob");

                        if (pi < 0 || fabs(st->params.get(pi) - 0.8) > 1e-5)
                            fail("one knob did not reach both worlds");
                    }

                    /* And a channel replaced from under the binding.
                     *
                     * The push looks its target up by name every time,
                     * which stops it writing through a freed pointer --
                     * and does nothing at all about that name resolving
                     * to a *different* arg. The Patch Selector replaces
                     * a channel on request, so `r' folded from ms here
                     * beside `r' running 0 to 1 on the next graph is a
                     * knob nudge writing six figures into an arg whose
                     * top is 1. Nothing in the corpus has that shape, so
                     * the .dsp is written here, the way argtype writes
                     * the ones it needs.
                     *
                     * Not hypothetical: without the fold re-check in the
                     * push, `r' below lands at 176400. */
                    const std::string plain = writeUnitlessArg("r");

                    if (plain.empty())
                        fail("could not write a scratch .dsp for the "
                             "channel-replacement check");
                    else
                    {
                        drainSynth();

                        if (synth->loadTree(plain.c_str(), 0,
                                            TH_DEFAULT_CHAN_AMP) == NULL)
                            fail("the scratch .dsp did not load");
                        else
                        {
                            drainSynth();

                            thArg *now = synth->getChanArg(0, "r");

                            if (now == NULL || !now->units().empty())
                                fail("the scratch .dsp did not give 'r' a "
                                     "different shape");
                            else
                            {
                                const float was = (*now)[0];

                                tail->setValue(4000.0f);

                                if (fabs((*now)[0] - was) > 1e-5)
                                    fail("a knob went on driving an arg "
                                         "whose fold had changed under it");
                            }
                        }

                        std::filesystem::remove(plain);
                    }
                }
            }

            std::filesystem::remove(path);
        }
    }

    /* ---- the rejections ---- */

    expectReject(plugins, synth, "instr-no-dsp",
        "instrument pad { fmin = 0.2; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = pad; }; };",
        "names no dsp");

    expectReject(plugins, synth, "instr-missing-file",
        "instrument pad { dsp \"no_such_graph.dsp\"; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = pad; }; };",
        "did not load");

    expectReject(plugins, synth, "instr-twice",
        "instrument pad { dsp \"amb01.dsp\"; };\n"
        "instrument pad { dsp \"amb01.dsp\"; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = pad; }; };",
        "already declared");

    expectReject(plugins, synth, "instr-unknown-arg",
        "instrument pad { dsp \"amb01.dsp\"; frobnicate = 1; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = pad; }; };",
        "frobnicate");

    /* The two halves of the unit rule. A duration written bare is a
       sample count nobody meant; a unit on something that has none is
       a fold that would land a thousand times off. */
    expectReject(plugins, synth, "instr-bare-duration",
        "instrument pad { dsp \"amb01.dsp\"; a = 900; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = pad; }; };",
        "written in ms");

    /* The other fold, and the reason that message cannot say "samples":
       a bare number on a percentage arg is a raw fraction of TH_MAX, not
       a sample count. aspect2.dsp is the one graph in the corpus that
       declares a chanarg in `%'. */
    expectReject(plugins, synth, "instr-bare-percent",
        "instrument fizz { dsp \"aspect2.dsp\"; os = 50; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = fizz; }; };",
        "written in %");

    expectReject(plugins, synth, "instr-spurious-unit",
        "instrument pad { dsp \"amb01.dsp\"; fmin = 50 ms; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = pad; }; };",
        "means nothing to it");

    /* A refused instrument leaves no wiring behind either.
     *
     * Bindings are connected as their values are read, so this one wires
     * `fmin' up and is then refused for an arg amb01 does not declare.
     * The graph comes off the channel; the connections have to go with
     * it, or they push into whatever is loaded onto that channel next --
     * the bug the fold re-check in the push exists for, arriving by a
     * second door. Checked by putting a graph there afterwards and
     * moving the knob, since a surviving connection still names
     * channel 0. */
    {
        const std::string dsp = thUtil::findDataFile(
            "amb01.dsp", "dsp", "THINK_DSP_PATH", DSP_PATH);

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcInstrument inst;
        thcInstrumentArg a;

        clearChannels(synth);

        thArg *knob = sched.addKnob("warmth", 0.4f);

        inst.name = "pad";
        inst.dsp = "amb01.dsp";
        inst.channel = 0;

        a.name = "fmin";      a.value = 0; a.knob = "warmth";
        inst.args.push_back(a);
        a.name = "nosucharg"; a.value = 1; a.knob.clear();
        inst.args.push_back(a);

        sched.addInstrument(inst);

        std::string why;

        /* Driven through applyInstrument rather than through a .gen,
           because the loader calls clearChains on a failed load and
           that disconnects everything anyway -- which would make this
           pass whether or not the contract holds. The contract is
           stated on applyInstrument, so it is asked there. */
        if (sched.applyInstrument(0, why))
            fail("an instrument naming an arg its graph lacks applied "
                 "anyway");

        drainSynth();

        if (dsp.empty() ||
            synth->loadTree(dsp.c_str(), 0, TH_DEFAULT_CHAN_AMP) == NULL)
            fail("could not put a graph back for the wiring check");
        else
        {
            drainSynth();

            thArg *fmin = synth->getChanArg(0, "fmin");

            knob->setValue(0.9f);

            if (fmin != NULL && fabs((*fmin)[0] - 0.9) < 1e-5)
                fail("a refused instrument's knob binding survived and "
                     "drove the next patch on its channel");
        }
    }

    expectReject(plugins, synth, "instr-undeclared-knob",
        "instrument pad { dsp \"amb01.dsp\"; fmin = @nope; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = pad; }; };",
        "@nope");

    /* A knob binding obeys the unit rule a literal obeys, both ways
       round. The number in a knob is as unitless as the number in a
       file, so an envelope on a bare binding would be a slider running
       in samples. */
    expectReject(plugins, synth, "instr-knob-bare-duration",
        "@attack = 500;\n"
        "instrument pad { dsp \"amb01.dsp\"; a = @attack; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = pad; }; };",
        "written in ms");

    expectReject(plugins, synth, "instr-knob-spurious-unit",
        "@warmth = 0.5;\n"
        "instrument pad { dsp \"amb01.dsp\"; fmin = @warmth ms; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = pad; }; };",
        "means nothing to it");

    /* A knob and a sink over one arg are both pushes, so the walk wins
       every time it fires and the slider looks dead a second after you
       let go of it. Invisible from either end, and no reading of the
       file where it was the intention. */
    expectReject(plugins, synth, "knob-and-sink-fight",
        "@warmth = 0.5;\n"
        "instrument pad { dsp \"amb01.dsp\"; fmin = @warmth; };\n"
        "chain c { stage s gen::walk { };"
        " sink { instrument = pad; chanarg = \"fmin\"; }; };",
        "would fight over it");

    expectReject(plugins, synth, "sink-unknown-instrument",
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = ghost; }; };",
        "ghost");

    expectReject(plugins, synth, "sink-both-targets",
        "instrument pad { dsp \"amb01.dsp\"; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = pad; channel = 4; }; };",
        "one or the other");

    expectReject(plugins, synth, "sink-no-target",
        "chain c { stage s gen::eno_line { }; sink { }; };",
        "no instrument and no channel");

    /* A sink bound to an instrument cannot name a knob that instrument
       does not have. Unlike a `channel = N' sink, whose patch is
       somebody else's business, this one is checkable -- and a sink
       that is not checked delivers into getChanArg's NULL forever, in
       silence, a long way from the typo. */
    expectReject(plugins, synth, "sink-unknown-chanarg",
        "instrument pad { dsp \"amb01.dsp\"; };\n"
        "chain c { stage s gen::walk { };"
        " sink { instrument = pad; chanarg = \"nosuchknob\"; }; };",
        "nosuchknob");

    /* One bad instrument stops the rest, and takes back the one that
       already made it.
     *
     * The file is not going to load once the first fails, so every
     * instrument after it would be another graph put on another channel
     * for a piece nobody is going to hear -- and the one before it is a
     * graph on a channel for the same piece, which is the half of "a
     * file with any error loads nothing" that used to be false. */
    {
        std::string path = thUtil::tempFile("gencheck-instr-stop-");

        if (!path.empty())
        {
            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << "instrument first { dsp \"amb01.dsp\"; };\n"
                       "instrument bad { dsp \"amb01.dsp\";"
                       " nosucharg = 1; };\n"
                       "instrument after { dsp \"amb01.dsp\"; };\n"
                       "chain c { stage s gen::eno_line { };"
                       " sink { instrument = bad; }; };\n";
            }

            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            clearChannels(synth);

            if (loader.load(path, &sched))
                fail("an instrument naming an arg its graph does not "
                     "declare loaded anyway");
            else if (loader.errors().size() != 1)
            {
                std::ostringstream s;

                s << "one bad instrument produced "
                  << loader.errors().size() << " errors, not one";
                fail(s.str());
            }

            /* `first' came up before `bad' failed, and must not still be
               there. Drained first, because what unapplyInstrument does
               is queue a command like everything else. */
            drainSynth();

            if (synth->getChanArg(0, "fmin") != NULL)
                fail("a piece that failed to load left an instrument on a "
                     "channel");

            if (synth->getChanArg(2, "fmin") != NULL)
                fail("the instruments after the failure were loaded too");

            /* And `bad' itself, which is the one the first version of
               this check quietly skipped. Its .dsp loads fine and it is
               refused for an arg the graph does not declare -- so its
               graph is on the channel at the moment it fails, and a
               rollback that counted only successes walked straight past
               it. applyInstrument takes it back itself now, which is
               what makes the count above exact. */
            if (synth->getChanArg(1, "fmin") != NULL)
                fail("the instrument that failed was left on its channel");

            std::filesystem::remove(path);
        }
    }

    /* A channel that would not go.
     *
     * Taking an instrument off means telling the audio thread, and the
     * command ring can be full -- it is wedged, or nothing is draining
     * it, which is a harness's normal state. The graph is then still
     * loaded and still sounding while the piece that asked for it is
     * being thrown away, so the scheduler keeps the instrument and tries
     * again on its own clock. Dropping the record instead would leave a
     * graph nothing in the program could name, and headless there is no
     * window keeping a second copy.
     *
     * Driven through apply/unapply rather than a .gen, because a ring
     * full enough to block the unload blocks the *load* too and there
     * would be nothing to strand. */
    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcInstrument inst;

        clearChannels(synth);

        inst.name = "pad";
        inst.dsp = "amb01.dsp";
        inst.channel = 0;

        sched.addInstrument(inst);

        std::string why;

        if (!sched.applyInstrument(0, why))
            fail("the stranding check could not get its instrument up: " +
                 why);
        else
        {
            drainSynth();

            /* Fill the ring, without draining. TH_COMMAND_QUEUE_SIZE
               notes would do it exactly; twice that is slack against the
               size ever changing.

               The "command queue full" flood this prints is the check
               working, and is now the only one in a passing run -- said
               out loud because it used to be one wall of it among
               several, and a reader had no way to tell the deliberate
               one from the accidents. */
            fprintf(stderr, "gencheck: filling the command ring on "
                    "purpose; the next lines are meant to be here\n");

            for (int i = 0; i < TH_COMMAND_QUEUE_SIZE * 2; i++)
                synth->addNote(0, 60, 100);

            if (sched.unapplyInstrument(0))
                fail("an unload succeeded with the command ring full");

            if (sched.strandedCount() != 1)
                fail("a channel that would not go was not remembered");

            /* Asking twice must not remember it twice. */
            sched.unapplyInstrument(0);

            if (sched.strandedCount() != 1)
                fail("the same stranded channel was recorded twice");

            /* And the retry, on the clock the harness has. */
            drainSynth();

            fprintf(stderr, "gencheck: ...and that is the end of them\n");

            sched.stepTransport(0.0);

            if (sched.strandedCount() != 0)
                fail("a stranded channel was never retried");

            drainSynth();

            if (synth->getChanArg(0, "fmin") != NULL)
                fail("the retried channel is still loaded");
        }
    }
}

/* ---- 6e. embedded nodes: dsp plugins as chain stages ------------------- */

/* DSP plugins as chain stages. Four claims:
 *
 * 1. A node's output reaches a composer param, and moves it. The whole
 *    deliverable is "an LFO breathing a chain's density", and a binding
 *    that resolved but never changed anything would look identical from
 *    outside.
 * 2. It replays. Nodes step on transport time, so the same file and the
 *    same seed deliver the same stream twice with a reset between --
 *    which is the promise every composer already keeps and the reason a
 *    node had to be as repeatable as one before it was let in.
 * 3. The refusals: families that mean nothing one sample at a time, the
 *    one plugin that cannot replay, and arrows pointing at nothing.
 * 4. Pause freezes them, because transport time is what they read.
 */
static void
checkNodes (const std::map<std::string, thcPlugin *> &plugins,
            thSynth *synth, const std::string &genFile)
{
    const std::string breath =
        (std::filesystem::path(genFile).parent_path() / "breath.gen").string();

    if (!std::filesystem::exists(breath))
    {
        fail("breath.gen is not beside " + genFile + "; the node checks "
             "have nothing to run");
        return;
    }

    clearChannels(synth);

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(breath, &sched))
    {
        for (size_t i = 0; i < loader.errors().size(); i++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

        fail("breath.gen does not load");
        return;
    }

    /* The binding is live: the param a node drives has to *move*. Read
       straight off the store, because that is where a composer reads it
       and the arithmetic in between is the piece's business. */
    thcChain *c = sched.chain(0);

    if (c == NULL || c->stages.empty() || !c->nodes)
        fail("breath.gen's first chain has no nodes in it");
    else
    {
        thcStage *src = c->stages.back().get();
        const int pi = src->plugin->paramIndex("prob");

        if (pi < 0)
            fail("the node-driven stage has no prob param");
        else
        {
            double lo = 2, hi = -1;

            sched.start();

            for (int i = 0; i < 1200; i++)      /* twenty-four seconds  */
            {
                sched.stepTransport(0.02);

                const double v = src->params.get(pi);

                lo = v < lo ? v : lo;
                hi = v > hi ? v : hi;
            }

            sched.stop();

            /* The piece asks for 0.5 +- 0.45 over a twenty-second
               cycle, so a full swing is most of 0.05..0.95. Loose
               bounds: what is being asked is "did the LFO drive it",
               not "is osc::simple accurate", which hostcheck owns. */
            if (hi - lo < 0.5)
            {
                std::ostringstream s;

                s << "the LFO did not breathe the density: prob stayed "
                  << "between " << lo << " and " << hi;
                fail(s.str());
            }

            /* And it is the *node* doing it, not a stored value that
               happens to vary: nothing else in that chain touches
               prob. */
            if (src->params.nodeBinding(pi) == NULL)
                fail("prob is not bound to a node at all");
        }
    }

    drainSynth();

    /* Replay. Same shape as the gate airports.gen passes, pointed at
       the piece whose values come out of a second interpreter. */
    {
        thcScheduler a(synth);
        thcGenLoader la(plugins);

        clearChannels(synth);

        if (!la.load(breath, &a))
            fail("breath.gen did not load for the replay check");
        else
        {
            const std::string first = render(a, 90.0, 0.02);

            a.reset();

            const std::string second = render(a, 90.0, 0.02);

            if (first.empty())
                fail("breath.gen delivered nothing at all");
            else if (first != second)
            {
                fail("a piece with dsp nodes in it did not replay");

                size_t n = 0;

                while (n < first.size() && n < second.size() &&
                       first[n] == second[n])
                    n++;

                size_t line0 = first.rfind('\n', n);

                line0 = line0 == std::string::npos ? 0 : line0 + 1;

                fprintf(stderr, "  first : %.60s\n", first.c_str() + line0);
                fprintf(stderr, "  second: %.60s\n", second.c_str() + line0);
            }
        }
    }

    drainSynth();

    /* Pause freezes them. The nodes read transport time, and a stopped
       transport does not advance -- so the value a param sees must be
       the same before and after a stretch of wall clock spent stopped.
       Stepping a stopped scheduler is exactly what the app's timer does
       while paused. */
    {
        thcScheduler p(synth);
        thcGenLoader lp(plugins);

        clearChannels(synth);

        if (lp.load(breath, &p))
        {
            thcChain *pc = p.chain(0);
            thcStage *src = pc != NULL && !pc->stages.empty()
                ? pc->stages.back().get() : NULL;
            const int pi = src != NULL
                ? src->plugin->paramIndex("prob") : -1;

            if (src != NULL && pi >= 0)
            {
                p.start();

                for (int i = 0; i < 150; i++)
                    p.stepTransport(0.02);

                p.stop();

                const double held = src->params.get(pi);

                for (int i = 0; i < 500; i++)
                    p.stepTransport(0.02);

                if (src->params.get(pi) != held)
                    fail("a paused transport did not freeze the nodes");
            }
        }
    }

    drainSynth();

    /* A pure function of transport time, and nothing else.
     *
     * The replay above is necessary and not sufficient: the harness
     * drives both renders with the same call pattern, so a host firing
     * one window per *call* rather than per fiftieth of a second would
     * replay perfectly and still be wrong -- wrong in the way that
     * matters, since the application's dt jitters with the frame and a
     * piece would breathe at whatever rate the machine felt like. That
     * mistake was made while writing this, and the replay gate did not
     * notice.
     *
     * So it is asked directly, which is the only place the question is
     * separable from what the composers around it are doing: one graph,
     * one span of transport, reached in a hundred and fifty steps and in
     * a single jump. Same answer, or the clock is not the clock. Three
     * seconds because that is inside the catch-up guard -- a longer jump
     * is deliberately allowed to skip, the way a pause is.
     */
    {
        /* The host's own control-rate synth, made here the way the
           scheduler makes one: a rate and a plugin manager. */
        thSynth control(synth->getPluginManager()->pluginPath(), 1, 50);
        thcNodeHost a(&control, 50);
        thcNodeHost b(&control, 50);
        std::string why;
        bool built = true;

        for (int which = 0; which < 2; which++)
        {
            thcNodeHost &h = which == 0 ? a : b;

            built = built && h.addNode("lfo", "osc/simple", why);
            h.setValue("lfo", "freq", 0.37, why);
            h.setValue("lfo", "waveform", 0, why);
            h.setValue("lfo", "amp", 1, why);
            built = built && h.build(why);
        }

        if (!built)
            fail("the clock check could not build its graph: " + why);
        else
        {
            thArg *ao = a.output("lfo", "out", why);
            thArg *bo = b.output("lfo", "out", why);

            for (int i = 0; i < 150; i++)
                a.stepTo((i + 1) * 0.02);

            b.stepTo(3.0);

            if (ao == NULL || bo == NULL)
                fail("the clock check lost its outputs: " + why);
            else if ((*ao)[0] != (*bo)[0])
            {
                std::ostringstream s;

                s << "a node's value depends on how the transport was "
                  << "reached rather than on where it got to: stepped "
                  << (*ao)[0] << ", jumped " << (*bo)[0];
                fail(s.str());
            }
            else if ((*ao)[0] == 0)
                fail("the clock check watched a signal that never moved");
        }

        /* Past the guard when asked: a chain played again from its start
           steps from one wake to the next, which may be further apart. */
        thcNodeHost c(&control, 50);

        c.addNode("lfo", "osc/simple", why);
        c.setValue("lfo", "freq", 0.37, why);
        c.setValue("lfo", "waveform", 0, why);
        c.setValue("lfo", "amp", 1, why);

        if (c.build(why))
        {
            for (int i = 150; i < 500; i++)
                a.stepTo((i + 1) * 0.02);

            c.stepTo(10.0, false);

            if ((*a.output("lfo", "out", why))[0] !=
                (*c.output("lfo", "out", why))[0])
                fail("an uncapped jump does not land where stepping does");
        }
        else
            fail("the uncapped check could not build its graph: " + why);

        /* A stage ticking at zero reads the node's first window, not the
           zero it was made with. */
        thcNodeHost z(&control, 50);

        z.addNode("sum", "math/add", why);
        z.setValue("sum", "in0", 0.25, why);
        z.setValue("sum", "in1", 0.25, why);

        if (!z.build(why))
            fail("the first-window check could not build its graph: " + why);
        else
        {
            z.stepTo(0);

            if ((*z.output("sum", "out", why))[0] != 0.5f)
                fail("a node read at zero has not run yet");
        }
    }

    /* A literal typed over a node-driven param actually takes.
     *
     * The panel's undo path: somebody selects a stage whose `prob' reads
     * an LFO, types 0.9, and the file, the canvas and the panel all say
     * 0.9 from that moment. Releasing only the knob left the node still
     * shadowing the stored value, so the piece went on breathing while
     * every surface that could show a number showed the new one -- and
     * saving and reopening sounded different from what had just been
     * heard, which is the part that makes it worth a gate rather than a
     * bug report. Driven through the scheduler primitive the panel
     * calls, since gencheck links no widgets.
     */
    {
        clearChannels(synth);

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(breath, &sched))
            fail("breath.gen did not load for the unbind check");
        else
        {
            thcChain *c = sched.chain(0);
            thcStage *src = c != NULL && !c->stages.empty()
                ? c->stages.back().get() : NULL;
            const int idx = src != NULL
                ? src->plugin->paramIndex("prob") : -1;

            if (src == NULL || idx < 0)
                fail("breath.gen's first chain no longer ends in a stage "
                     "with a 'prob' param");
            else if (src->params.nodeBinding(idx) == NULL)
                fail("breath.gen's 'prob' is not node-driven any more, so "
                     "the unbind check is testing nothing");
            else
            {
                /* Somewhere the LFO is not, so "it took" cannot be read
                   off a value the node might have produced anyway. */
                sched.start();

                for (int i = 0; i < 40; i++)
                    sched.stepTransport(0.02);

                sched.unbindParam(src, idx);
                src->params.set(idx, 0.9);

                if (src->params.nodeBinding(idx) != NULL)
                    fail("unbindParam left the node binding in place");

                bool moved = false;

                for (int i = 0; i < 40; i++)
                {
                    sched.stepTransport(0.02);

                    if (fabs(src->params.get(idx) - 0.9) > 1e-6)
                        moved = true;
                }

                if (moved)
                    fail("a value written over a node-driven param was "
                         "still shadowed by the node");

                sched.stop();
            }
        }

        clearChannels(synth);
    }

    /* ---- the refusals ---- */

    expectReject(plugins, synth, "node-bad-family",
        "chain c { stage d dist::clip { };"
        " stage s gen::eno_line { }; sink { channel = 1; }; };",
        "not a family that means anything at control rate");

    expectReject(plugins, synth, "node-samples-family",
        "chain c { stage e delay::echo { };"
        " stage s gen::eno_line { }; sink { channel = 1; }; };",
        "counts in samples");

    expectReject(plugins, synth, "node-not-replayable",
        "chain c { stage n osc::static { };"
        " stage s gen::eno_line { }; sink { channel = 1; }; };",
        "would not replay");

    expectReject(plugins, synth, "node-no-such-module",
        "chain c { stage n osc::nosuchosc { };"
        " stage s gen::eno_line { }; sink { channel = 1; }; };",
        "nosuchosc");

    /* An arrow to a node nobody declared, and to an arg it does not
       have. Both are the composer-side spelling, which is where a
       reader is most likely to get it wrong. */
    expectReject(plugins, synth, "arrow-no-node",
        "chain c { stage s gen::eno_line { prob = ghost->out; };"
        " sink { channel = 1; }; };",
        "no dsp stages");

    expectReject(plugins, synth, "arrow-no-arg",
        "chain c { stage lfo osc::simple { freq = 1; };"
        " stage s gen::eno_line { prob = lfo->nosucharg; };"
        " sink { channel = 1; }; };",
        "nosucharg");

    /* An arg the module does not declare. thNode::setArg invents one,
       which is right for a .dsp and silent here: `frq' for `freq' gave
       an oscillator running at zero and a piece that simply did not
       breathe, with no error anywhere. */
    expectReject(plugins, synth, "node-bad-arg",
        "chain c { stage lfo osc::simple { frq = 0.05; };"
        " stage s gen::eno_line { }; sink { channel = 1; }; };",
        "no arg called 'frq'");

    /* Both ends of a wire, not just the near one. setPointers would
       otherwise create the missing far arg as a permanent zero. */
    expectReject(plugins, synth, "wire-bad-far-arg",
        "chain c { stage lfo osc::simple { freq = 1; };"
        " stage m math::mul { in0 = lfo->nosuch; };"
        " stage s gen::eno_line { }; sink { channel = 1; }; };",
        "no arg called 'nosuch'");

    /* A module's own scratch is not a port. */
    expectReject(plugins, synth, "node-state-arg",
        "chain c { stage lfo osc::simple { freq = 1; };"
        " stage s gen::eno_line { prob = lfo->last; };"
        " sink { channel = 1; }; };",
        "own scratch");

    /* Nor is an input something to read out of. */
    expectReject(plugins, synth, "arrow-at-an-input",
        "chain c { stage lfo osc::simple { freq = 1; };"
        " stage s gen::eno_line { prob = lfo->freq; };"
        " sink { channel = 1; }; };",
        "is an input, not an output");

    /* And an output is not something to write into -- the other end of
       the same arrow, in its three spellings.
     *
       The third one is why these are worth having. A node pointing its
       own output at itself built a thArg whose pointer resolves to
       itself, and thSynthTree::getArg follows a pointer in a loop with
       no exit: the file loaded without a word of complaint and the
       first window hung the GUI thread. The other two were quiet
       instead of fatal -- a value the plugin overwrote every window,
       and a module handed somebody else's buffer to write into -- which
       is the same silence a mistyped arg name used to produce, and the
       reason checkArg exists at all. */
    expectReject(plugins, synth, "value-at-an-output",
        "chain c { stage lfo osc::simple { freq = 1; out = 0.5; };"
        " stage s gen::eno_line { prob = lfo->out; };"
        " sink { channel = 1; }; };",
        "cannot write it");

    expectReject(plugins, synth, "wire-into-an-output",
        "chain c { stage lfo osc::simple { freq = 1; };"
        " stage m math::mul { in0 = lfo->out; in1 = 2; out = lfo->out; };"
        " stage s gen::eno_line { prob = m->out; };"
        " sink { channel = 1; }; };",
        "cannot write it");

    expectReject(plugins, synth, "node-wired-to-itself",
        "chain c { stage m math::mul { in0 = 1; in1 = 2; out = m->out; };"
        " stage s gen::eno_line { prob = m->out; };"
        " sink { channel = 1; }; };",
        "cannot write it");

    /* A knob cannot write one either -- the same end of the arrow,
       reached from the shared binding namespace. */
    expectReject(plugins, synth, "knob-at-an-output",
        "@depth = 0.5;\n@depth.min = 0;\n@depth.max = 1;\n"
        "chain c { stage lfo osc::simple { freq = 1; out = @depth; };"
        " stage s gen::eno_line { prob = lfo->out; };"
        " sink { channel = 1; }; };",
        "cannot write it");

    /* In an allowed family and refused by name: filt:: is admitted
       because a filter is a shape over time, and comb is a delay line
       whose `size' is a raw sample count. Same criterion delay:: and
       fft:: are refused by, arriving one category later. */
    expectReject(plugins, synth, "node-comb-counts-samples",
        "chain c { stage k filt::comb { in = 0.5; size = 4410; };"
        " stage s gen::eno_line { }; sink { channel = 1; }; };",
        "delay line");

    /* The name this host gives the node it invents. */
    expectReject(plugins, synth, "node-called-ionode",
        "chain c { stage ionode osc::simple { freq = 1; };"
        " stage s gen::eno_line { }; sink { channel = 1; }; };",
        "call it something else");

    /* And a wire between nodes pointing at nothing, which is the same
       mistake one level down. */
    expectReject(plugins, synth, "wire-no-node",
        "chain c { stage m math::mul { in0 = ghost->out; };"
        " stage s gen::eno_line { }; sink { channel = 1; }; };",
        "there is no node called 'ghost'");

    /* A node cannot drive something that is not a number, for the same
       reason a knob cannot. */
    expectReject(plugins, synth, "arrow-on-noteset",
        "chain c { stage lfo osc::simple { freq = 1; };"
        " stage s gen::eno_line { notes = lfo->out; };"
        " sink { channel = 1; }; };",
        "a node cannot drive it");

    clearChannels(synth);
}

/* ---- 6f. structure edits: composers reshaping instruments -------------- */

/* Composers reshaping instruments. What has to be true:
 *
 * 1. A swap actually swaps -- the channel is playing a different graph
 *    afterwards, not merely told to.
 * 2. A node-arg edit reaches a constant the patch never declared, which
 *    is the whole of what makes it a different mechanism from a chanarg
 *    rather than a wider one.
 * 3. Both replay. They are events, so they should; a piece full of them
 *    rendered twice with a reset between must be byte-identical.
 * 4. A rewind puts the instruments back as the file declared them,
 *    because after a swap the channels no longer say what the file says.
 * 5. The refusals -- an instrument nobody declared, an arg no node has,
 *    a node arg that is wired rather than constant.
 */
/* `dsp { ... }': a graph written inside the piece rather than named. The
 * graph is amb01.dsp's own text, so whether it reached the channel is a
 * question with an answer -- amb01 declares `fmin' -- and the instrument's
 * value on it says the block's values were applied to the inline graph.
 * The effects, the instrument's and the mix's, are fx/tape.dsp, which is
 * written with node arrays. */
static void
checkInlineGraph (const std::map<std::string, thcPlugin *> &plugins,
                  thSynth *synth)
{
    const std::string amb01 = slurp(thUtil::findDataFile(
        "amb01.dsp", "dsp", "THINK_DSP_PATH", DSP_PATH));

    const std::string tape = slurp(thUtil::findDataFile(
        "fx/tape.dsp", "dsp", "THINK_DSP_PATH", DSP_PATH));

    if (amb01.empty() || tape.empty())
    {
        fail("inline graph: amb01.dsp or fx/tape.dsp is not to be found");
        return;
    }

    const std::string path = thUtil::tempFile("gencheck-inline-");

    {
        /* Binary: the read-back below compares bytes, and text mode on
           Windows would write every newline as two. */
        std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);

        out << "seed 7;\ninstrument pad {\n    dsp {\n" << amb01
            << "\n    };\n    fmin = 0.06;\n    effect {\n        dsp {\n"
            << tape << "\n        };\n        feedback = 0.3;\n    };\n};\n"
               "effect {\n    dsp {\n" << tape << "\n    };\n    wow = 2;\n};\n"
               "chain c {\n"
               "    stage s gen::eno_line { notes = \"A3\"; period = 1 s; };\n"
               "    sink { instrument = pad; };\n};\n";
    }

    clearChannels(synth);

    std::vector<std::string> names;

    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched))
        {
            for (size_t i = 0; i < loader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

            fail("a piece with its graph inline does not load");
        }
        else
        {
            drainSynth();

            const thcInstrument *pad = sched.instrument("pad");
            thArg *fmin = pad != NULL ? synth->getChanArg(pad->channel, "fmin")
                                      : NULL;

            if (fmin == NULL || fabs((*fmin)[0] - 0.06) > 1e-5)
                fail("an inline graph is not on its channel with its values");

            thArg *feedback = pad != NULL
                ? synth->getChanArg(pad->channel, "fx.feedback") : NULL;
            thArg *wow = synth->getMasterArg("wow");

            if (feedback == NULL || fabs((*feedback)[0] - 0.3) > 1e-5)
                fail("an inline effect is not on its channel with its values");

            if (wow == NULL || fabs((*wow)[0] - 2) > 1e-5)
                fail("an inline master effect is not on the mix with its "
                     "values");

            if (pad != NULL)
                names = { pad->dsp, pad->effect,
                          sched.masterEffect().effect };

            thcGenEdit::Doc doc;
            std::string why;

            if (thcGenEdit::describe(path, doc, why) != thcGenEdit::OK ||
                doc.instruments.empty() || pad == NULL ||
                doc.instruments[0].dsp != pad->dsp ||
                doc.masterEffect != sched.masterEffect().effect)
                fail("describe and the loader name an inline graph "
                     "differently: " + why);

            /* Nor by the file it was read from: an edit is reloaded from a
               copy, and a new name there would rebuild an unchanged graph,
               cutting whatever it was playing. */
            const std::string copy = thUtil::tempFile("gencheck-inline-copy-");
            thcGenEdit::Doc copied;

            std::filesystem::copy_file(
                path, copy, std::filesystem::copy_options::overwrite_existing);

            if (thcGenEdit::describe(copy, copied, why) != thcGenEdit::OK ||
                copied.instruments.empty() || pad == NULL ||
                copied.instruments[0].dsp != pad->dsp)
                fail("an inline graph is named after the file it was read "
                     "from: " + why);

            std::remove(copy.c_str());
        }
    }

    synth->removeMasterEffect();
    drainSynth();

    /* Registered while something plays it, and no longer: a session that
       edits a graph a hundred times keeps one text, not a hundred. */
    for (const std::string &name : names)
    {
        std::string text;

        if (thUtil::findGraphText(name, text))
            fail("'" + name + "' is still registered after its piece is "
                 "gone");
    }

    if (names.size() != 3)
        fail("an inline graph's names were not taken");

    /* Read out and written back, as the node editor does: exactly the text
       between the braces, and a piece that names the graph by its new text
       afterwards. */
    {
        std::string why, body;
        thcGenEdit::Doc doc;

        if (thcGenEdit::inlineGraph(path, "pad", body, why) !=
                thcGenEdit::OK ||
            body.compare(0, amb01.size() + 1, "\n" + amb01) != 0)
            fail("an inline graph does not read back as written: " + why);

        const std::string edited = body + "# edited\n    ";

        if (thcGenEdit::setInlineGraph(path, "pad", edited, why) !=
                thcGenEdit::OK ||
            thcGenEdit::describe(path, doc, why) != thcGenEdit::OK ||
            doc.instruments.empty() ||
            doc.instruments[0].dsp !=
                thcGenLoader::inlineGraphName("pad", edited))
            fail("an inline graph written back is not the piece's graph: " +
                 why);
    }

    /* Choosing a file for it replaces the whole block, braces and all. */
    {
        std::string why;
        thcGenEdit::Doc doc;

        if (thcGenEdit::setInstrumentDsp(path, "pad", "amb01.dsp", why) !=
                thcGenEdit::OK ||
            thcGenEdit::describe(path, doc, why) != thcGenEdit::OK ||
            doc.instruments.empty() || doc.instruments[0].dsp != "amb01.dsp")
            fail("an inline graph cannot be swapped for a file: " + why);
    }

    clearChannels(synth);
    std::remove(path.c_str());

    /* A mistake in the graph is the piece's, on the piece's line. */
    expectReject(plugins, synth, "inline-graph-error",
                 "instrument pad {\n    dsp {\n        node o osc::simple "
                 "{ amp = 5 ms + 1; };\n    };\n};\n",
                 ":3: 'ms' cannot be used in arithmetic");

    /* Refused, rather than read as a NULL arg once it plays. */
    expectReject(plugins, synth, "inline-graph-no-node",
                 "instrument pad {\n    dsp {\n        node o osc::simple "
                 "{ freq = gone->out; };\n    };\n};\n",
                 ":3: no node called 'gone'");

    expectReject(plugins, synth, "inline-graph-twice",
                 "instrument pad {\n    dsp {\n        node o osc::simple { };\n"
                 "        node o osc::simple { };\n    };\n};\n",
                 ":4: a node called 'o' is already in this graph");

    expectReject(plugins, synth, "tempo-huge", "tempo 999999999;\n",
                 ":1: tempo must be above 0 and at most 1000");

    expectReject(plugins, synth, "knob-widget", "@k = 1;\n@k.widget = 7;\n",
                 ":2: '@k.widget' is not a widget");

    /* And from a room's transport, which does not go through a file. */
    {
        thcScheduler sched(synth);

        sched.setTempo(999999999);

        if (sched.tempo() == 999999999)
            fail("the scheduler took a tempo of 999999999");
    }

    /* Rules that never match leave the axiom as it is, at any depth. */
    {
        auto piece = [](const char *depth) {
            return std::string("seed 7;\nchain c {\n"
                "    stage src gen::lsystem { axiom = \"F+F\"; "
                "rules = \"X=Y\"; depth = ") + depth + "; notes = \"C3 E3\"; "
                "step = 0.25 s; hold = 0.2 s; };\n"
                "    sink { channel = 1; };\n};\n";
        };
        const std::string a = renderBody(plugins, synth, "lsystem-depth-0",
                                         piece("0"), 2.0);
        const std::string b = renderBody(plugins, synth, "lsystem-depth-huge",
                                         piece("999999999"), 2.0);

        if (!a.empty() && a != b)
        {
            fail("an lsystem whose rules never match plays differently at "
                 "depth 999999999");
            showDivergence(a, b, "depth 0", "depth 999999999");
        }
    }

    /* A param far outside its range, either way, is a piece that plays:
       not one that hangs, runs out of memory or overflows. `V' is the
       value; a note source comes first for the stages that take notes. */
    {
        static const char *const cases[][2] = {
            { "evolve-length", "gen::evolve { length = V; step = 0.05 s; }" },
            { "evolve-pop", "gen::evolve { population = V; step = 0.05 s; }" },
            { "euclid-steps", "gen::euclid { steps = V; period = 0.05 s; }" },
            { "euclid-fills", "gen::euclid { fills = V; rotate = V; "
                              "period = 0.05 s; }" },
            { "euclid-ahead", "gen::euclid { steps = V; ahead = 1; "
                              "period = 0.05 s; }" },
            { "euclid-drift", "gen::euclid { drift = V; most = V; fills = 5; "
                              "changes = \"2>V:V 3>V:V 4>V:V 5>V:V V>1 "
                              "6:-99999999999999999999\"; "
                              "notes = \"C4 . E4\"; period = 0.05 s; }" },
            { "pump-steps", "gen::pump { steps = V; }" },
            { "morph-steps", "gen::morph { from = a; to = b; time = 1 s; "
                             "steps = V; mode = V; }" },
            { "breed-pop", "gen::breed { from = a; toward = b; "
                           "population = V; elites = V; period = 0.5 s; }" },
            { "grid-size", "gen::grid { steps = V; rows = V; vel = V; "
                           "accent = V; }" },
            { "ca-width", "gen::ca { width = V; rule = V; vel = V; }" },
            { "lsystem-vel", "gen::lsystem { axiom = \"F>F<F\"; vel = V; "
                             "accent = V; step = 0.1 s; }" },
            { "progression", "gen::progression { phrase = V; seed = V; }" },
            { "arp-octaves", "gen::arp { octaves = V; pattern = V; "
                             "period = 0.05 s; }" },
            { "echo", "xform::echo { repeats = V; shift = V; decay = V; }" },
            { "cloud", "xform::cloud { count = V; pitch = V; }" },
            { "ratchet", "xform::ratchet { count = V; prob = 1; "
                         "decay = V; }" },
            { "harmonize", "xform::harmonize { voices = V; step = V; "
                           "span = V; lead = 1; taper = V; }" },
            { "bassline", "xform::bassline { octave = V; }" },
            { "humanize", "xform::humanize { vel = V; }" },
            { "transpose", "xform::transpose { semitones = V; }" },
            { "counterpoint", "xform::counterpoint { taper = V; }" },
            { "accent", "xform::accent { pattern = \"x.\"; strong = V; }" },
            { "xmorph-steps", "xform::morph { from = a; to = b; "
                              "retrigger = 1; time = 1 s; steps = V; }" },
        };

        for (const auto &c : cases)
            for (const char *v : { "999999999", "-999999999" })
            {
                std::string stage = c[1];

                static const std::regex value("\\bV\\b");

                stage = std::regex_replace(stage, value, v);

                const bool notes = stage.compare(0, 7, "xform::") == 0 ||
                                   stage.compare(0, 8, "gen::arp") == 0;
                const std::string label = std::string(c[0]) + v;

                renderBody(plugins, synth, label.c_str(),
                    "seed 7;\npreset a { x = 0.1; };\npreset b { x = 0.9; };\n"
                    "chain c {\n" +
                    std::string(notes ? "    stage n gen::eno_line { notes = "
                                        "\"C4 E4\"; period = 0.1 s; "
                                        "hold = 0.05 s; };\n" : "") +
                    "    stage s " + stage + ";\n"
                    "    sink { channel = 1; chanarg = \"*\"; };\n};\n", 2.0);
            }

        /* And a period no stage could mean, which the scheduler holds to
           the step rather than waking it ten million times a second: a
           minute of that is hours, and the test's timeout. */
        renderBody(plugins, synth, "tiny-period",
                   "seed 7;\nchain c {\n    stage s gen::eno_line { "
                   "notes = \"C4\"; period = 0.0000001 s; hold = 0.05 s; };\n"
                   "    sink { channel = 1; };\n};\n", 60.0);
    }
}

/* One mistake, one error. Four here, each inside a block -- an instrument,
 * an effect inside one, a stage -- where skipping on from the mistake
 * rather than past the block used to read the block's tail as statements
 * of its own, and a sink naming the instrument that failed said it was
 * never declared. */
static void
checkOneErrorEach (const std::map<std::string, thcPlugin *> &plugins,
                   thSynth *synth)
{
    const std::string path = thUtil::tempFile("gencheck-errors-");

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << "seed 1;\n"
               "instrument pad {\n    dsp 5;\n    a = 1;\n};\n"
               "instrument keys {\n    dsp \"rhodes.dsp\";\n"
               "    effect { dsp { node o osc::simple { amp = 5 ms + 1; }; }; "
               "mix = 1; };\n    amp = 30;\n};\n"
               "chain c {\n"
               "    stage s gen::eno_line { notes = \"A3\"; period = 2; };\n"
               "    sink { instrument = keys; };\n};\n"
               "chain d {\n"
               "    stage s gen::eno_line { notes = \"A3\"; period = 1 s; "
               "bogus = 3; vel = 4; };\n"
               "    sink { channel = 1; };\n};\n";
    }

    thcScheduler sched(synth);
    thcGenLoader loader(plugins);

    if (loader.load(path, &sched))
        fail("a file with four mistakes loaded");
    else
    {
        static const char *const lines[] = { ":3:", ":8:", ":12:", ":16:" };
        bool each = loader.errors().size() == 4;

        for (size_t i = 0; each && i < 4; i++)
            each = loader.errors()[i].find(lines[i]) != std::string::npos;

        if (!each)
        {
            for (size_t i = 0; i < loader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

            fail("four mistakes are not four errors, one on each line");
        }
    }

    std::remove(path.c_str());
}

/* The nodes on channel `ch''s graph, by name, as one string: what a test
   compares to say two graphs are the same graph. */
static std::string
nodesOn (thSynth *synth, int ch)
{
    thMidiChan *c = synth->getChannel(ch);
    thSynthTree *tree = c != NULL ? c->modnode() : NULL;
    std::string out;

    if (tree != NULL)
        for (const auto &n : tree->nodes())
            out += n.first + " ";

    return out;
}

/* gen::grow, the instrument's graph walking an edit at a time and back.
 * bass.dsp, a melody on it and a grow on its channel every two seconds, to
 * a depth of `depth' edits; the scheduler stepped `seconds' along. Returns
 * the nodes on the channel then, and `declared' gets them as loaded. */
static std::string
grownFor (const std::map<std::string, thcPlugin *> &plugins, thSynth *synth,
          int depth, double seconds, std::string &declared, bool rewind,
          std::string *kept = NULL)
{
    const std::string path = thUtil::tempFile("gencheck-grow-");

    {
        std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);

        out << "seed 11;\ninstrument pad { dsp \"bass.dsp\"; };\n"
               "chain melody {\n    stage s gen::eno_line { notes = "
               "\"A2 C3 E3\"; period = 0.5 s; prob = 1; };\n"
               "    sink { instrument = pad; };\n};\n"
               "chain shape {\n    stage g gen::grow { every = 2 s; depth = "
            << depth << "; shrink = 0; };\n"
               "    sink { instrument = pad; };\n};\n";
    }

    clearChannels(synth);

    std::string grown;

    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        sched.setAuditionSynchronous(true);
        sched.setGrower([synth] (const std::string &text,
                                 const std::string &base, unsigned int choice,
                                 const std::string &kinds, size_t want,
                                 std::vector<std::string> &g,
                                 std::vector<std::string> &w,
                                 std::string &why)
                        { return NodeMutate::grow(synth, text, base, choice,
                                                  kinds, want, g, w, why); });

        if (!loader.load(path, &sched))
            fail("the growing piece does not load");
        else
        {
            const int ch = sched.instrument("pad")->channel;

            drainSynth();
            declared = nodesOn(synth, ch);
            sched.start();

            for (double t = 0; t < seconds; t += 0.05)
            {
                sched.stepTransport(0.05);
                drainSynth();
            }

            grown = nodesOn(synth, ch);

            /* Kept as the Composer's Keep keeps it: the grown text written
               over the instrument's file name, in a copy of the piece. */
            std::string text, why;

            if (kept != NULL && sched.grownText(ch, text))
            {
                *kept = thUtil::tempFile("gencheck-kept-");
                std::filesystem::copy_file(
                    path, *kept,
                    std::filesystem::copy_options::overwrite_existing);

                if (thcGenEdit::setInlineGraph(*kept, "pad", "\n" + text +
                                               "\n", why) != thcGenEdit::OK)
                    fail("a grown graph could not be written into the "
                         "piece: " + why);
            }

            if (rewind)
            {
                sched.reset();
                drainSynth();
                grown = nodesOn(synth, ch);
            }
        }
    }

    clearChannels(synth);
    std::remove(path.c_str());

    return grown;
}

static void
checkGrow (const std::map<std::string, thcPlugin *> &plugins, thSynth *synth)
{
    std::string declared, again;

    /* The first fire arms the clock; the second, at 2 s, grows. */
    const std::string one = grownFor(plugins, synth, 2, 2.5, declared, false);

    if (one.empty() || one == declared)
        fail("gen::grow did not grow the graph: " + one);

    if (grownFor(plugins, synth, 2, 2.5, again, false) != one)
        fail("gen::grow does not replay: the same seed grew another graph");

    /* At its depth, the next step can only go back. */
    if (grownFor(plugins, synth, 1, 4.5, again, false) != declared)
        fail("gen::grow at its depth did not step back to the declared graph");

    if (grownFor(plugins, synth, 2, 2.5, again, true) != declared)
        fail("a rewind did not put the declared graph back after gen::grow");

    /* Kept, the piece opens on the grown graph. */
    std::string kept;
    const std::string grown = grownFor(plugins, synth, 2, 2.5, again, false,
                                       &kept);

    if (!kept.empty())
    {
        clearChannels(synth);

        {
            thcScheduler sched(synth);
            thcGenLoader loader(plugins);

            if (!loader.load(kept, &sched))
                fail("a piece with its grown graph kept does not load");
            else
            {
                drainSynth();

                if (nodesOn(synth, sched.instrument("pad")->channel) != grown)
                    fail("a kept graph is not the graph that grew");
            }
        }

        clearChannels(synth);
        std::remove(kept.c_str());
    }
    else
        fail("there was no grown graph to keep");
}

/* gen::graft, a flock of bass.dsp bred while a melody plays on it, a
 * generation every two seconds, its edits untuned: what is checked here is
 * how the host breeds, and flockcheck how well; the scheduler stepped
 * `seconds' along with
 * `more' in the stage. Returns the nodes on the channel then, and
 * `declared' gets them as loaded, `depth' how many graphs the channel's
 * stack holds, and `kept' a copy of the piece with the champion kept.
 * `threaded', each generation is bred on a GraftWorker's thread as the
 * application breeds it, and its answer taken once the run is over --
 * after the rewind, with `rewind'. */
static std::string
graftedFor (const std::map<std::string, thcPlugin *> &plugins,
            thSynth *synth, double seconds, std::string &declared,
            bool rewind, size_t *stacked = NULL, std::string *kept = NULL,
            const std::string &more = "", bool threaded = false)
{
    const std::string path = thUtil::tempFile("gencheck-graft-");

    {
        std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);

        out << "seed 11;\ninstrument pad { dsp \"bass.dsp\"; };\n"
               "instrument same { dsp \"bass.dsp\"; };\n"
               "chain melody {\n    stage s gen::eno_line { notes = "
               "\"A2 C3 E3\"; period = 0.5 s; prob = 1; };\n"
               "    sink { instrument = pad; };\n};\n"
               "chain flock {\n    stage g gen::graft { every = 2 s; "
               "population = 3; depth = 2; kinds = \"splice\"; tune = 0; "
            << more
            << " };\n    sink { instrument = pad; };\n};\n";
    }

    clearChannels(synth);

    std::string grafted;

    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        GraftWorker worker(synth->getPluginManager()->pluginPath());
        auto answered = [&]
        {
            while (worker.busy())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                worker.deliver(sched);
            }
        };

        sched.setAuditionSynchronous(true);

        if (threaded)
            sched.setGraftRequest(worker.request());
        else
            sched.setGrafter(nodeBreedGrafter(synth));

        if (!loader.load(path, &sched))
            fail("the grafting piece does not load");
        else
        {
            const int ch = sched.instrument("pad")->channel;

            drainSynth();
            declared = nodesOn(synth, ch);
            sched.start();

            for (double t = 0; t < seconds; t += 0.05)
            {
                sched.stepTransport(0.05);
                drainSynth();
            }

            if (!rewind)
            {
                answered();
                drainSynth();
            }

            grafted = nodesOn(synth, ch);

            std::vector<std::string> stack;
            std::vector<thcScheduler::GrowthStep> log;

            if (stacked != NULL)
                *stacked = sched.growth(ch, stack, log) ? stack.size() : 0;

            std::string text, why;

            if (kept != NULL && sched.grownText(ch, text))
            {
                *kept = thUtil::tempFile("gencheck-kept-");
                std::filesystem::copy_file(
                    path, *kept,
                    std::filesystem::copy_options::overwrite_existing);

                if (thcGenEdit::setInlineGraph(*kept, "pad", "\n" + text +
                                               "\n", why) != thcGenEdit::OK)
                    fail("a bred graph could not be written into the "
                         "piece: " + why);
            }

            if (rewind)
            {
                sched.reset();
                answered();
                drainSynth();
                grafted = nodesOn(synth, ch);

                if (sched.flockText(ch, text))
                    fail("a rewind left gen::graft's flock to breed on");
            }
        }
    }

    clearChannels(synth);
    std::remove(path.c_str());

    return grafted;
}

static void
checkGraft (const std::map<std::string, thcPlugin *> &plugins,
            thSynth *synth)
{
    std::string declared, again, kept;
    size_t stacked = 0;

    /* The first fire arms the clock; the second, at 2 s, breeds. */
    const std::string one = graftedFor(plugins, synth, 2.5, declared, false);

    if (one.empty() || one == declared)
        fail("gen::graft did not put a bred graph on: " + one);

    if (graftedFor(plugins, synth, 2.5, again, false) != one)
        fail("gen::graft does not replay: the same seed bred another graph");

    /* Two generations on, the channel holds the declared graph and the
       champion, not a stack of every champion. */
    const std::string two = graftedFor(plugins, synth, 4.5, again, false,
                                       &stacked, &kept);

    if (stacked != 2)
        fail("after two generations of gen::graft the channel's stack holds "
             + std::to_string(stacked) + " graphs, not the declared one and "
             "the champion");

    if (graftedFor(plugins, synth, 4.5, again, true) != declared)
        fail("a rewind did not put the declared graph back after "
             "gen::graft");

    if (!kept.empty())
    {
        clearChannels(synth);

        {
            thcScheduler sched(synth);
            thcGenLoader loader(plugins);

            if (!loader.load(kept, &sched))
                fail("a piece with its bred graph kept does not load");
            else
            {
                drainSynth();

                if (nodesOn(synth, sched.instrument("pad")->channel) != two)
                    fail("a kept graph is not the champion that was bred");
            }
        }

        clearChannels(synth);
        std::remove(kept.c_str());
    }
    else
        fail("there was no bred graph to keep");

    /* Bred on threads, the generations answered after the run: the same
       champion, the second generation having waited for the first. And a
       rewind with one still out takes nothing from its answer. */
    if (graftedFor(plugins, synth, 4.5, again, false, NULL, NULL, "",
                   true) != two)
        fail("gen::graft bred on threads does not breed what it breeds in "
             "the tick");

    if (graftedFor(plugins, synth, 2.5, again, true, NULL, NULL, "",
                   true) != declared)
        fail("a generation answered after a rewind put its champion on");

    /* Bred toward its own graph, the declared one stays the champion and
       nothing goes on; a rewind still leaves no flock to breed on (checked
       in graftedFor). */
    if (graftedFor(plugins, synth, 2.5, again, true, NULL, NULL,
                   "target = \"same\";") != declared)
        fail("a rewind after gen::graft toward its own graph did not leave "
             "the declared graph");

    /* A target that is neither an instrument nor a sound file breeds
       nothing, and says so. */
    if (graftedFor(plugins, synth, 2.5, again, false, NULL, NULL,
                   "target = \"nowhere at all\";") != declared)
        fail("gen::graft toward a target that is not there changed the "
             "graph");
}

/* What happens to a growth while it is being heard. */
enum Interrupt { HEARD_OUT, REWOUND, TO_MIDI };

/* One growth step on bass.dsp, of second voices only, toward `target' --
   empty for none -- hearing up to `listen', with the ear answering in the
   tick or, as live, on a later one, and `interrupt' while it hears. The
   graph it grew to, or empty for the declared one; after TO_MIDI, "kept"
   if the ear's answers were still collected for it. `then', if given,
   sees the scheduler before it goes; `chains' are more of the piece's. */
static std::string
grownToward (const std::map<std::string, thcPlugin *> &plugins,
             thSynth *synth, const std::string &aim, const std::string &target,
             int listen, bool sync, Interrupt interrupt = HEARD_OUT,
             const std::function<void (thcScheduler &, int)> &then = NULL,
             int tune = 0, const std::string &chains = "")
{
    const std::string path = thUtil::tempFile("gencheck-toward-");

    {
        std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);

        out << "seed 11;\ninstrument pad { dsp \"bass.dsp\"; };\n"
               "instrument aim { dsp {\n" << aim << "\n}; };\n"
               "instrument ext { midi \"nowhere\"; midichannel = 1; };\n"
               "chain melody {\n    stage s gen::eno_line { notes = "
               "\"A2 C3 E3\"; period = 0.5 s; prob = 1; };\n"
               "    sink { instrument = pad; };\n};\n"
               "chain shape {\n    stage g gen::grow { every = 2 s; depth = 1; "
               "shrink = 0; kinds = \"voice\"; listen = " << listen
            << "; tune = " << tune << "; target = \"" << target
            << "\"; };\n"
               "    sink { instrument = pad; };\n};\n" << chains;
    }

    clearChannels(synth);

    std::string grown;

    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        sched.setAuditionSynchronous(sync);
        sched.setGrower([synth] (const std::string &text,
                                 const std::string &base, unsigned int choice,
                                 const std::string &kinds, size_t want,
                                 std::vector<std::string> &g,
                                 std::vector<std::string> &w,
                                 std::string &why)
                        { return NodeMutate::grow(synth, text, base, choice,
                                                  kinds, want, g, w, why); });
        sched.setTuner(NodeEvolve::tuneAdded);

        if (!loader.load(path, &sched))
            fail("the piece growing toward a target does not load");
        else
        {
            sched.start();

            for (double t = 0; t < 1.9; t += 0.05)
            {
                sched.stepTransport(0.05);
                drainSynth();
            }

            /* One step over the grow at 2 s: a live ear's answers can be
               taken no sooner than the step after. */
            sched.stepTransportTo(2.02);
            drainSynth();

            const int ch = sched.instrument("pad")->channel;
            std::string why;

            if (interrupt == REWOUND)
            {
                sched.reset();
                sched.start();
            }
            else if (interrupt == TO_MIDI)
                sched.swapInstrument(ch, "ext", why);

            const int answered = sched.auditioner() != NULL
                               ? sched.auditioner()->answered() : 0;

            /* As live: the ear's answers taken tick by tick as its worker
               has them, on steps that move the transport nowhere. */
            for (int i = 0; !sync && sched.auditioner() != NULL &&
                            i < 2000 && !sched.auditioner()->idle(); i++)
            {
                sched.stepTransport(0);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }

            if (!sync)
            {
                sched.stepTransport(0);
                drainSynth();
            }

            if (interrupt == TO_MIDI)
                grown = sched.auditioner() != NULL &&
                        sched.auditioner()->answered() > answered
                      ? "kept" : "";
            else
                sched.grownText(ch, grown);

            if (then)
                then(sched, ch);
        }
    }

    clearChannels(synth);
    std::remove(path.c_str());

    return grown;
}

/* A target one edit away is reached in one step when every edit is heard,
   though the walk alone goes elsewhere. */
/* gen::grow's depth is held to the stack: at it, the next step goes back;
   and a step back from a window is in the stack too, so put back to the
   declared graph it grows again rather than stepping back from where it
   thought it was. */
/* A graph put on a channel and a step back, while a growth step there waits
 * for its answer: they wait too, so a host that grew at once and one that
 * asked end on the same stack. The page's worklet asks and its mirror grows
 * at once, and a room's peers hear whichever they hold. */
static void
checkGrowQueue (const std::map<std::string, thcPlugin *> &plugins,
                thSynth *synth)
{
    const std::string path = thUtil::tempFile("gencheck-growqueue-");

    {
        std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);

        out << "seed 11;\ninstrument pad { dsp \"bass.dsp\"; };\n"
               "chain shape {\n    stage g gen::grow { every = 1 s; "
               "depth = 4; shrink = 0; };\n"
               "    sink { instrument = pad; };\n};\n";
    }

    clearChannels(synth);

    const auto grow = [synth] (const std::string &text,
                               const std::string &base, unsigned int choice,
                               const std::string &kinds, size_t want,
                               std::vector<std::string> &g,
                               std::vector<std::string> &w, std::string &why)
    { return NodeMutate::grow(synth, text, base, choice, kinds, want, g, w,
                              why); };

    struct Asked { unsigned int ticket; std::string text, base, kinds;
                   unsigned int choice; size_t want; };

    std::vector<std::string> stacks[2];
    std::string said[2] = { "-", "-" };

    for (int asks = 0; asks < 2; asks++)
    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);
        std::vector<Asked> asked;
        std::vector<thcScheduler::GrowthStep> log;
        std::string declared, why;

        sched.setAuditionSynchronous(true);

        if (asks)
            sched.setGrowRequest([&asked] (unsigned int ticket,
                                           const std::string &text,
                                           const std::string &base,
                                           unsigned int choice,
                                           const std::string &kinds,
                                           size_t want)
                                 { asked.push_back({ ticket, text, base, kinds,
                                                     choice, want }); });
        else
            sched.setGrower(grow);

        if (!loader.load(path, &sched))
        {
            fail("the piece growing behind a put does not load");
            break;
        }

        const int ch = sched.instrument("pad")->channel;

        sched.graphText(ch, declared);
        sched.start();

        for (double t = 0; t < 1.1; t += 0.05)
        {
            sched.stepTransport(0.05);
            drainSynth();
        }

        sched.putGraph(ch, declared, "", false,
                       [&said, asks] (const std::string &w)
                       { said[asks] = w; });
        sched.growBackTo(ch, 1, why);

        for (const Asked &a : asked)
        {
            std::vector<std::string> g, w;
            std::string no;

            grow(a.text, a.base, a.choice, a.kinds, a.want, g, w, no);
            sched.growthAnswer(a.ticket, g, w, no);
        }

        sched.growth(ch, stacks[asks], log);
    }

    if (stacks[1].size() != 2 || stacks[0] != stacks[1] || said[0] != "" ||
        said[1] != "")
        fail("a put and a step back behind a step awaiting its answer: " +
             std::to_string(stacks[0].size()) + " graphs grown at once, " +
             std::to_string(stacks[1].size()) + " asked for, " +
             (stacks[0] == stacks[1] ? "alike" : "different") + "; put " +
             said[0] + " / " + said[1]);

    clearChannels(synth);
    std::remove(path.c_str());
}

/* An edit that reloads an instrument forgets what grew on its graph, and
   so does one whose new graph goes on and comes off again; one whose
   reload is refused leaves the graph, and what grew on it, playing. */
static void
checkGrowthAcrossEdit (const std::map<std::string, thcPlugin *> &plugins,
                       thSynth *synth)
{
    const std::string path = thUtil::tempFile("gencheck-growedit-");

    {
        std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);

        out << "seed 11;\ninstrument pad { dsp \"bass.dsp\"; };\n"
               "chain shape {\n    stage g gen::grow { every = 0.5 s; "
               "depth = 4; shrink = 0; };\n"
               "    sink { instrument = pad; };\n};\n";
    }

    clearChannels(synth);

    thcScheduler sched(synth);
    thcGenLoader loader(plugins);
    std::string text, why;

    sched.setAuditionSynchronous(true);
    sched.setGrower([synth] (const std::string &t, const std::string &base,
                             unsigned int choice, const std::string &kinds,
                             size_t want, std::vector<std::string> &g,
                             std::vector<std::string> &w, std::string &no)
                    { return NodeMutate::grow(synth, t, base, choice, kinds,
                                              want, g, w, no); });

    const auto edit = [&] () {
        thcScheduler next(synth);
        thcGenLoader staged(plugins);
        thcScheduler::EditPlan plan;

        plan.changedFiles.insert("bass.dsp");
        sched.prepareEdit(next, {});
        if (staged.load(path, &next))
            sched.adopt(next, plan, why);
    };

    if (!loader.load(path, &sched))
        fail("growth across an edit: the piece does not load");
    else
    {
        const int ch = sched.instrument("pad")->channel;

        sched.start();
        for (double t = 0; t < 1.1; t += 0.05)
        {
            sched.stepTransport(0.05);
            drainSynth();
        }

        const bool grew = sched.grownText(ch, text);

        sched.setInstrumentLoader([] (const thcInstrument &, std::string &no)
                                  { no = "refused"; return false; });
        edit();

        const bool kept = sched.grownText(ch, text);

        sched.setInstrumentLoader(nullptr);
        edit();

        const bool forgot = !sched.grownText(ch, text);

        /* Grown again, then a reload whose graph goes on and comes off
           when its effect is refused. */
        for (double t = 0; t < 1.1; t += 0.05)
        {
            sched.stepTransport(0.05);
            drainSynth();
        }

        const bool regrew = sched.grownText(ch, text);

        sched.setEffectLoader([] (int, const std::string &, int, std::string &no)
                              { no = "refused"; return false; });
        edit();

        if (!grew || !kept || !forgot || !regrew || sched.grownText(ch, text))
            fail(std::string("growth across an edit: ") +
                 (!grew ? "nothing grew" :
                  !kept ? "a refused reload forgot what grew" :
                  !forgot ? "an applied reload kept what grew on the old graph" :
                  !regrew ? "nothing grew after the reload" :
                            "a reload taken off again kept what grew on the old graph"));
    }

    clearChannels(synth);
    std::remove(path.c_str());
}

static void
checkGrowDepth (const std::map<std::string, thcPlugin *> &plugins,
                thSynth *synth)
{
    const std::string path = thUtil::tempFile("gencheck-depth-");

    {
        std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);

        out << "seed 11;\ninstrument pad { dsp \"bass.dsp\"; };\n"
               "chain melody {\n    stage s gen::eno_line { notes = "
               "\"A2 C3\"; period = 0.5 s; prob = 1; };\n"
               "    sink { instrument = pad; };\n};\n"
               "chain shape {\n    stage g gen::grow { every = 1 s; "
               "depth = 2; shrink = 0; };\n"
               "    sink { instrument = pad; };\n};\n";
    }

    clearChannels(synth);

    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);
        std::vector<std::string> stack;
        std::vector<thcScheduler::GrowthStep> log;
        std::string why;

        sched.setAuditionSynchronous(true);
        sched.setGrower([synth] (const std::string &text,
                                 const std::string &base, unsigned int choice,
                                 const std::string &kinds, size_t want,
                                 std::vector<std::string> &g,
                                 std::vector<std::string> &w,
                                 std::string &why)
                        { return NodeMutate::grow(synth, text, base, choice,
                                                  kinds, want, g, w, why); });

        if (!loader.load(path, &sched))
            fail("the piece growing to its depth does not load");
        else
        {
            const int ch = sched.instrument("pad")->channel;

            sched.start();

            for (double t = 0; t < 3.5; t += 0.05)
            {
                sched.stepTransport(0.05);
                drainSynth();
            }

            if (!sched.growth(ch, stack, log) || stack.size() != 2)
                fail("gen::grow at its depth did not step back: " +
                     std::to_string(stack.size()) + " on the stack");

            sched.growBackTo(ch, 0, why);

            for (double t = 0; t < 1.0; t += 0.05)
            {
                sched.stepTransport(0.05);
                drainSynth();
            }

            if (!sched.growth(ch, stack, log) || stack.size() != 2)
                fail("gen::grow put back to its declared graph did not grow "
                     "again: " + std::to_string(stack.size()) + " on the "
                     "stack");
        }
    }

    clearChannels(synth);
    std::remove(path.c_str());
}

static void
checkGrowToward (const std::map<std::string, thcPlugin *> &plugins,
                 thSynth *synth)
{
    /* Binary, as the scheduler reads it: a CRLF checkout's graph is
       another text in text mode. */
    std::ifstream in(thUtil::findDataFile("bass.dsp", "dsp", "THINK_DSP_PATH",
                                          DSP_PATH).c_str(), std::ios::binary);
    const std::string base((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    std::vector<std::string> options, whats;
    std::string why;

    if (!NodeMutate::grow(synth, base, base, 0, "voice", 16, options, whats,
                          why) ||
        options.size() < 2)
    {
        fail("bass.dsp has too few second voices to choose among: " + why);
        return;
    }

    const std::string wander = grownToward(plugins, synth, base, "", 16, true);

    for (size_t i = 0; i < options.size(); i++)
    {
        if (options[i] == wander)
            continue;

        for (int sync = 0; sync < 2; sync++)
            if (grownToward(plugins, synth, options[i], "aim", 16, sync) !=
                options[i])
                fail(std::string("gen::grow toward a graph one edit away did "
                                 "not reach it, with the ear answering ") +
                     (sync ? "in the tick" : "later"));

        if (!grownToward(plugins, synth, options[i], "aim", 16, false,
                         REWOUND).empty())
            fail("a growth still being heard went on after a rewind");

        /* A node-arg edit that comes while the edits are heard is for the
           graph they make, as on a host that grew at once. */
        grownToward(plugins, synth, options[i], "aim", 16, false, HEARD_OUT,
                    [&] (thcScheduler &, int ch)
        {
            thMidiChan *c = synth->getChannel(ch);
            thSynthTree *tree = c != NULL ? c->modnode() : NULL;
            thNode *n = tree != NULL ? tree->findNode("sub") : NULL;
            thArg *a = n != NULL ? n->getArg("waveform") : NULL;

            if (a == NULL || (*a)[0] != 3)
                fail("a node-arg edit made while a growth was heard was "
                     "lost when the growth went on");
        }, 0,
                    "chain poke {\n    stage r gen::reshape { node = \"sub\"; "
                    "arg = \"waveform\"; from = 3; to = 3; every = 2 s; "
                    "steps = 1; };\n    sink { instrument = pad; };\n};\n");

        if (!grownToward(plugins, synth, options[i], "aim", 16, false,
                         TO_MIDI).empty())
            fail("a growth still being heard outlived a swap to a MIDI "
                 "instrument");

        /* One edit heard is still heard, so a host has its distance. */
        grownToward(plugins, synth, options[i], "aim", 1, true, HEARD_OUT,
                    [&] (thcScheduler &sched, int ch)
        {
            std::vector<std::string> stack;
            std::vector<thcScheduler::GrowthStep> log;

            if (!sched.growth(ch, stack, log) || log.size() != 1 ||
                log[0].heard.size() != 1 || std::isnan(log[0].distance) ||
                std::isnan(log[0].from))
                fail("a growth toward a target hearing one edit is not "
                     "logged as heard");
        });

        /* What a host is told: the edit in words, each heard, and the
           graph on the channel nearer than the one it grew from. Then
           back to the declared graph, which is logged too. */
        grownToward(plugins, synth, options[i], "aim", 16, true, HEARD_OUT,
                    [&] (thcScheduler &sched, int ch)
        {
            std::vector<std::string> stack;
            std::vector<thcScheduler::GrowthStep> log;
            std::string text, why;

            if (!sched.growth(ch, stack, log) || stack.size() != 2 ||
                stack[1] != whats[i] || log.size() != 1 ||
                log[0].heard.size() < 2 || log[0].taken < 0 ||
                !(log[0].distance < log[0].from) ||
                log[0].distance != log[0].heard[log[0].taken])
                fail("a growth toward a target is not logged as heard");

            if (!sched.growBackTo(ch, 0, why) || sched.grownText(ch, text) ||
                !sched.growth(ch, stack, log) || stack.size() != 1 ||
                log.size() != 2 || log[1].depth != 0 || !log[1].what.empty())
                fail("going back to the declared graph did not: " + why);
        });

        /* The target is the edit with what it added moved well away, so
           the edit as it comes is near it but not on it: tuned first, the
           step lands nearer. */
        std::string aim = options[i];
        thSynthTree *before, *after;

        {
            thUtil::GraphHold a = thUtil::addGraphText("gencheck-base.dsp",
                                                       base);
            thUtil::GraphHold b = thUtil::addGraphText("gencheck-aim.dsp",
                                                       aim);

            before = synth->parseTree("gencheck-base.dsp");
            after = synth->parseTree("gencheck-aim.dsp");
        }

        std::vector<NodeMutate::Gene> genes;
        NodeMutate::Shape was;

        if (before != NULL && after != NULL)
        {
            NodeMutate::read(before, base, NULL, &was);
            NodeMutate::read(after, aim, &genes, NULL);
        }

        delete before;
        delete after;

        bool moved = false;

        for (const NodeMutate::Gene &g : genes)
            if (!moved && g.choices.empty() && !g.node.empty() &&
                std::find(was.names.begin(), was.names.end(), g.node) ==
                    was.names.end())
                moved = NodeMutate::write(aim, g, NodeMutate::fromU(
                            g, NodeMutate::toU(g, g.value) + 2.0));

        double untuned = NAN, tuned = NAN;
        bool playsTuned = false;

        for (int t = 0; moved && t < 2; t++)
            grownToward(plugins, synth, aim, "aim", 16, true, HEARD_OUT,
                        [&] (thcScheduler &sched, int ch)
            {
                std::vector<std::string> stack;
                std::vector<thcScheduler::GrowthStep> log;

                std::string text;

                if (sched.growth(ch, stack, log) && !log.empty())
                    (t ? tuned : untuned) = log.back().distance;

                if (t && sched.grownText(ch, text))
                    playsTuned = std::find(options.begin(), options.end(),
                                           text) == options.end();
            }, t ? 6 : 0);

        if (!moved)
            fail("the second voice added no constant to move");
        else if (!(tuned < untuned))
            fail("an edit tuned before it was heard did not land nearer: " +
                 std::to_string(tuned) + " dB tuned, " +
                 std::to_string(untuned) + " untuned");
        else if (!playsTuned)
            fail("the channel plays an edit as it came, not as it was tuned");

        return;
    }

    fail("gen::grow without a target grew none of the edits on offer");
}

static void
checkStructureEdits (const std::map<std::string, thcPlugin *> &plugins,
                     thSynth *synth, const std::string &genFile)
{
    const std::string piece =
        (std::filesystem::path(genFile).parent_path() / "reshape.gen").string();

    if (!std::filesystem::exists(piece))
    {
        fail("reshape.gen is not beside " + genFile);
        return;
    }

    clearChannels(synth);

    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(piece, &sched))
        {
            for (size_t i = 0; i < loader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

            fail("reshape.gen does not load");
            return;
        }

        /* voice is amb01 and glass is ts1, and only one of them declares
           `cutoff'. So which graph is on the channel is a question with
           an answer, rather than a thing to take on trust. */
        const thcInstrument *voice = sched.instrument("voice");
        const thcInstrument *glass = sched.instrument("glass");

        if (voice == NULL || glass == NULL)
            fail("reshape.gen no longer declares voice and glass");
        else
        {
            const int ch = voice->channel;

            drainSynth();

            if (synth->getChanArg(ch, "fmin") == NULL)
                fail("the piece did not open on the instrument it declares");

            std::string why;

            if (!sched.swapInstrument(ch, "glass", why))
                fail("a swap to glass was refused: " + why);

            drainSynth();

            /* ts1 has a cutoff and amb01 does not: the graph changed. */
            if (synth->getChanArg(ch, "cutoff") == NULL)
                fail("after the swap the channel is not playing glass");

            if (synth->getChanArg(ch, "fmin") != NULL)
                fail("after the swap the old graph is still there");

            /* And the values came with it, not just the graph. */
            thArg *res = synth->getChanArg(ch, "res");

            if (res == NULL || fabs((*res)[0] - 0.5) > 1e-4)
                fail("the swapped-in instrument did not bring its values");

            /* Back, and then the fine edit -- which needs amb01, since
               `fmap' is one of its nodes. */
            if (!sched.swapInstrument(ch, "voice", why))
                fail("a swap back to voice was refused: " + why);

            drainSynth();

            if (!sched.setNodeArg(ch, "fmap", "inmax", 0.25f, why))
                fail("a node arg the patch never declared was refused: " +
                     why);
            else
            {
                /* Read back off the prototype tree, which is where a
                   new voice would read it. */
                thMidiChan *c = synth->getChannel(ch);
                thSynthTree *tree = c != NULL ? c->modnode() : NULL;
                thNode *n = tree != NULL ? tree->findNode("fmap") : NULL;
                thArg *a = n != NULL ? n->getArg("inmax") : NULL;

                if (a == NULL || fabs((*a)[0] - 0.25) > 1e-5)
                    fail("the node arg did not take");

                /* And it really is not a chanarg -- if it were, this
                   whole mechanism would be a chanarg with extra steps. */
                if (synth->getChanArg(ch, "inmax") != NULL)
                    fail("'inmax' is a chanarg after all, which would make "
                         "this the wrong test entirely");
            }

            /* A rewind puts the file back. */
            sched.reset();
            drainSynth();

            thNode *n2 = NULL;
            thMidiChan *c2 = synth->getChannel(ch);
            thSynthTree *t2 = c2 != NULL ? c2->modnode() : NULL;

            if (t2 != NULL)
                n2 = t2->findNode("fmap");

            thArg *a2 = n2 != NULL ? n2->getArg("inmax") : NULL;

            if (a2 != NULL && fabs((*a2)[0] - 0.25) < 1e-5)
                fail("a rewind left a structure edit in place");
        }
    }

    drainSynth();

    /* Replay, the gate every piece passes and the one a structure edit
       had to earn before it was allowed to exist. */
    {
        clearChannels(synth);

        thcScheduler a(synth);
        thcGenLoader la(plugins);

        if (!la.load(piece, &a))
            fail("reshape.gen did not load for the replay check");
        else
        {
            const std::string first = render(a, 130.0, 0.02);

            a.reset();

            const std::string second = render(a, 130.0, 0.02);

            if (first.empty())
                fail("reshape.gen delivered nothing at all");
            else if (first.find("P ") == std::string::npos)
                fail("no structure edits in reshape.gen's stream");
            else if (first != second)
                fail("a piece with structure edits in it did not replay");

            /* And the sweep moves on every step it takes.
             *
               A ping-pong that reflects *at* its walls rather than one
               short of them emits its top value twice running, and its
               bottom twice running -- a cycle two ticks long than the
               file asks for that stalls at each extreme. Nothing about
               the replay gate can see that: both renders stall
               identically. Consecutive equal values on one arg is the
               shape of the bug, said directly. */
            std::map<std::string, std::string> last;
            std::istringstream lines(first);
            std::string line;

            while (std::getline(lines, line))
            {
                if (line.compare(0, 2, "E ") != 0)
                    continue;

                /* "E <at> <ch> <node> <arg> <value>": node and arg
                   together are which constant this is, and the value is
                   what has to have moved since last time. */
                std::istringstream f(line);
                std::string tag, at, ch, node, arg, val;

                if (!(f >> tag >> at >> ch >> node >> arg >> val))
                    continue;

                const std::string key = ch + " " + node + "." + arg;

                if (last.count(key) && last[key] == val)
                {
                    fail("a node-arg sweep emitted '" + val +
                         "' twice running for " + key);
                    break;
                }

                last[key] = val;
            }

            if (last.empty())
                fail("no node-arg edits in reshape.gen's stream");
        }
    }

    drainSynth();
    clearChannels(synth);

    /* ---- what `pass = 0' is allowed to eat ---- */

    /* A transformer told not to pass notes eats the notes, and nothing
     * else.
     *
     * Two halves of one rule. A stage consuming what it is *for* is a
     * design; a stage consuming everything that happens to flow through
     * it is a hole in a pipeline -- a gen::reshape in front of a
     * `pass = 0' arp delivered nothing at all, silently, and the piece
     * simply never changed. And the off goes with its on: forwarding a
     * release whose press this stage ate is an off for a note it did not
     * play, which the scheduler hands to delNote and which then silences
     * whatever else is sounding at that pitch.
     */
    {
        clearChannels(synth);

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);
        std::string tmp = thUtil::tempFile("gencheck-passrule-");

        if (tmp.empty())
            fail("the pass-rule check could not make a scratch file");
        else
        {
            {
                std::ofstream out(tmp.c_str(), std::ios::trunc);

                out << "seed 7;\n"
                    << "instrument pad { dsp \"amb01.dsp\"; };\n"
                    << "chain edits {\n"
                    << "  stage r gen::reshape { node = \"fmap\";"
                    << " arg = \"inmax\"; from = 1; to = 0.25;"
                    << " every = 1 s; steps = 4; };\n"
                    << "  stage a xform::arp { pass = 0; };\n"
                    << "  sink { instrument = pad; };\n"
                    << "};\n"
                    << "chain keys {\n"
                    << "  input midi;\n"
                    << "  stage m xform::markov { pass = 0; };\n"
                    << "  sink { instrument = pad; };\n"
                    << "};\n"
                    /* All three transformers that carry the rule, since
                       the fix landed on one of them first and the other
                       two kept the bug for a release. */
                    << "chain keys2 {\n"
                    << "  input midi;\n"
                    << "  stage l xform::life { pass = 0; listen = 1; };\n"
                    << "  sink { instrument = pad; };\n"
                    << "};\n"
                    << "chain keys3 {\n"
                    << "  input midi;\n"
                    << "  stage p xform::arp { pass = 0; };\n"
                    << "  sink { instrument = pad; };\n"
                    << "};\n";

                if (!out.good())
                    fail("the pass-rule check could not write " + tmp);
            }

            if (!loader.load(tmp, &sched))
            {
                for (size_t i = 0; i < loader.errors().size(); i++)
                    fprintf(stderr, "gencheck: %s\n",
                            loader.errors()[i].c_str());

                fail("the pass-rule piece did not load");
            }
            else
            {
                int edits = 0, notes = 0;

                sigc::connection conn = sched.sigDelivered.connect(
                    [&edits, &notes](const thcEvent &ev)
                    {
                        if (ev.type == THC_EV_NODEARG)
                            edits++;
                        else if (ev.type == THC_EV_NOTE ||
                                 ev.type == THC_EV_NOTEOFF)
                            notes++;
                    });

                sched.start();

                /* The press and its release, both of which the markov
                   stage is told to eat. */
                thcEvent key = {};

                key.type = THC_EV_NOTE;
                key.u.note.level = 1;
                key.channel = 0;
                key.u.note.note = 60;
                key.u.note.velocity = 90;
                key.u.note.duration = 0;
                key.at = sched.now();
                sched.injectMidiEvent(key);

                sched.stepTransport(0.1);

                thcEvent up = {};

                up.type = THC_EV_NOTEOFF;
                up.channel = 0;
                up.u.note.note = 60;
                up.at = sched.now();
                sched.injectMidiEvent(up);

                for (int i = 0; i < 200; i++)
                    sched.stepTransport(0.02);

                sched.stop();
                conn.disconnect();
                drainSynth();

                if (edits == 0)
                    fail("a 'pass = 0' transformer swallowed the structure "
                         "edits of the stage in front of it");

                if (notes != 0)
                    fail("a 'pass = 0' transformer ate a press and "
                         "forwarded its release anyway");
            }

            std::filesystem::remove(tmp);
        }

        clearChannels(synth);
    }

    /* ---- two events at one instant come out the way they went in ---- */

    /* A heap does not order equal keys, and a re-pressed held root makes
     * a pile of exactly equal keys: xform::harmonize releases the old
     * chord at `at + spread*v' and presses the new one at `at + spread*v'
     * -- the same instant, deliberately, because that is what replacing a
     * chord means. Popped in heap order an on could be delivered ahead of
     * the off emitted before it, and deliver() then ran addNote followed
     * by delNote on the same pitch: the voice was created and immediately
     * killed, and held_ kept an entry for a note nothing was playing.
     *
     * Asserted as the harm rather than as the ordering, because the
     * ordering is only interesting for what it does: walk the delivered
     * stream in order, and every pitch of a chord nobody released has to
     * end up sounding.
     */
    {
        clearChannels(synth);

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);
        std::string tmp = thUtil::tempFile("gencheck-tieorder-");

        if (tmp.empty())
            fail("the tie-order check could not make a scratch file");
        else
        {
            {
                std::ofstream out(tmp.c_str(), std::ios::trunc);

                out << "seed 3;\n"
                    << "instrument pad { dsp \"amb01.dsp\"; };\n"
                    << "chain keys {\n"
                    << "  input midi;\n"
                    /* spread 0 so every voice collides, which is the
                       case the heap was free to reorder. */
                    << "  stage h xform::harmonize { voices = 3;"
                    << " spread = 0 s; root = 1; };\n"
                    << "  sink { instrument = pad; };\n"
                    << "};\n";

                if (!out.good())
                    fail("the tie-order check could not write " + tmp);
            }

            if (!loader.load(tmp, &sched))
                fail("the tie-order piece did not load");
            else
            {
                std::map<int, bool> sounding;
                int offs = 0;

                sigc::connection conn = sched.sigDelivered.connect(
                    [&sounding, &offs](const thcEvent &ev)
                    {
                        if (ev.type == THC_EV_NOTE)
                            sounding[ev.u.note.note] = true;
                        else if (ev.type == THC_EV_NOTEOFF)
                        {
                            sounding[ev.u.note.note] = false;
                            offs++;
                        }
                    });

                sched.start();

                thcEvent key = {};

                key.type = THC_EV_NOTE;
                key.u.note.level = 1;
                key.channel = 0;
                key.u.note.note = 60;
                key.u.note.velocity = 90;
                key.u.note.duration = 0;    /* held */
                key.at = sched.now();
                sched.injectMidiEvent(key);

                for (int i = 0; i < 10; i++)
                    sched.stepTransport(0.02);

                /* The re-press: one key, one entry, so the old chord is
                   released and the new one pressed at the same instant. */
                key.at = sched.now();
                sched.injectMidiEvent(key);

                for (int i = 0; i < 20; i++)
                    sched.stepTransport(0.02);

                /* Listening stops before the transport does. A stop
                   flushes every held note and says so -- an off per key
                   on sigDelivered, which is how the roll learns a bar
                   it is drawing has ended (thcScheduler::flushHeld).
                   Those are real releases and nothing to do with the
                   re-press this is about, and counting them would turn
                   "nobody released the chord" into a statement about
                   teardown. */
                conn.disconnect();
                sched.stop();
                drainSynth();

                if (offs == 0)
                    fail("the tie-order check saw no releases, so the "
                         "re-press it is about did not happen");

                if (sounding.empty())
                    fail("the tie-order check heard nothing at all");

                for (std::map<int, bool>::const_iterator i = sounding.begin();
                     i != sounding.end(); ++i)
                    if (!i->second)
                    {
                        std::ostringstream s;

                        s << "a re-pressed chord ended with pitch "
                          << i->first << " released: an on was delivered "
                          << "before the off emitted ahead of it";
                        fail(s.str());
                        break;
                    }
            }

            std::filesystem::remove(tmp);
        }

        clearChannels(synth);
    }

    /* ---- what a rewind reaches, and what it leaves alone ---- */

    /* A rewind restores the channels a structure edit touched and no
     * others.
     *
     * applyInstrument goes through the host's patch loader, which drops
     * the channel and re-parses the .dsp -- so re-applying every
     * declaration because *one* of them moved threw away hand-tuned
     * values and disarmed probes on channels nothing had been near, and
     * did it only once a swap had happened to fire. Rewind behaving
     * differently depending on how far the piece had got is the part
     * worth a gate: the cheap way to see it is that an untouched
     * channel's graph is the same object afterwards, where a restored
     * one is not.
     */
    {
        clearChannels(synth);

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(piece, &sched))
            fail("reshape.gen did not load for the rewind-scope check");
        else
        {
            const thcInstrument *voice = sched.instrument("voice");
            const thcInstrument *other = sched.instrument("bell");

            if (voice == NULL || other == NULL ||
                voice->channel == other->channel)
                fail("reshape.gen no longer declares voice and bell on "
                     "channels of their own");
            else
            {
                drainSynth();

                thMidiChan *before = synth->getChannel(other->channel);
                std::string why;

                /* One edit, on voice's channel only. */
                if (!sched.setNodeArg(voice->channel, "fmap", "inmax",
                                      0.25f, why))
                    fail("the rewind-scope check could not make its edit: " +
                         why);

                sched.reset();
                drainSynth();

                if (synth->getChannel(other->channel) != before)
                    fail("a rewind rebuilt a channel no structure edit had "
                         "touched");

                thMidiChan *c = synth->getChannel(voice->channel);
                thSynthTree *t = c != NULL ? c->modnode() : NULL;
                thNode *n = t != NULL ? t->findNode("fmap") : NULL;
                thArg *a = n != NULL ? n->getArg("inmax") : NULL;

                if (n == NULL || a == NULL)
                    fail("a rewind left the edited channel without the "
                         "graph its declaration names");
                else if (fabs((*a)[0] - 0.25) < 1e-5)
                    fail("a rewind left a structure edit in place");
            }
        }

        clearChannels(synth);
    }

    /* ---- a list the panel wrote rather than the loader ---- */

    /* The loader normalises an instrument list to "voice,bell,glass" and
     * checks every name in it, so a piece read off disk never exercises
     * what a composer does with the separators. The param panel is the
     * other writer, and it stores what was typed: a list edited in the
     * window to "voice, bell, glass" reaches the plugin with the spaces
     * still in it. Splitting on commas alone made that a name with a
     * space welded to the front, and every swap to it was refused by a
     * service that had never heard of " bell" -- a piece that quietly
     * stopped swapping, with nothing in the log tying it to the edit
     * that did it.
     *
     * Asserted on the event rather than on the tape, because the tape is
     * whitespace-separated and reading a name back out of it would eat
     * the very space this is about.
     */
    {
        clearChannels(synth);

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(piece, &sched))
            fail("reshape.gen did not load for the spaced-list check");
        else
        {
            thcStage *swap = NULL;

            for (size_t i = 0; i < sched.chainCount() && swap == NULL; i++)
            {
                thcChain *c = sched.chain(i);

                for (size_t j = 0; c != NULL && j < c->stages.size(); j++)
                    if (c->stages[j]->plugin->name() == "swap")
                    {
                        swap = c->stages[j].get();
                        break;
                    }
            }

            if (swap == NULL)
                fail("reshape.gen no longer has a gen::swap stage");
            else
            {
                const int idx = swap->plugin->paramIndex("instruments");

                /* Exactly what Composer::applyParam does to a live
                   stage: the typed text, stored as typed, then the
                   changed notification the panel sends after it. */
                if (idx < 0 ||
                    !swap->params.setString("instruments",
                                            "voice, bell, glass"))
                    fail("gen::swap has no 'instruments' param");
                else
                {
                    swap->params.notifyChanged(idx);

                    std::vector<std::string> swapped;
                    sigc::connection conn = sched.sigDelivered.connect(
                        [&swapped](const thcEvent &ev)
                        {
                            if (ev.type == THC_EV_PATCH)
                                swapped.push_back(ev.u.patch.name
                                                  ? ev.u.patch.name : "");
                        });

                    sched.start();

                    while (sched.now() < 130.0)
                        sched.stepTransport(0.02);

                    sched.stop();
                    conn.disconnect();
                    drainSynth();

                    for (size_t i = 0; i < swapped.size(); i++)
                        if (sched.instrument(swapped[i]) == NULL)
                            fail("a spaced instrument list swapped to '" +
                                 swapped[i] + "', which the piece does "
                                 "not declare");

                    if (swapped.empty())
                        fail("a spaced instrument list produced no swaps");
                }
            }
        }
    }

    drainSynth();
    clearChannels(synth);

    /* ---- the refusals ---- */

    expectReject(plugins, synth, "swap-unknown-instrument",
        "instrument pad { dsp \"amb01.dsp\"; };\n"
        "chain c { stage m gen::swap { instruments = ghost; };"
        " sink { instrument = pad; }; };",
        "no instrument called 'ghost'");

    expectReject(plugins, synth, "swap-unknown-in-list",
        "instrument pad { dsp \"amb01.dsp\"; };\n"
        "chain c { stage m gen::swap { instruments = \"pad,ghost\"; };"
        " sink { instrument = pad; }; };",
        "no instrument called 'ghost'");

    /* The services say no by name, which is what a piece hitting one
       mid-play has to read in the log. */
    {
        clearChannels(synth);

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        /* Said rather than skipped. A block of refusals inside an
           `if (loaded)' with no else is a block that reports success the
           day the piece stops loading, which is the day you want to hear
           about it most. */
        if (!loader.load(piece, &sched))
            fail("the structure-edit piece did not load");
        else
        {
            const thcInstrument *voice = sched.instrument("voice");
            const int ch = voice != NULL ? voice->channel : 0;
            std::string why;

            drainSynth();

            if (sched.swapInstrument(ch, "nosuchinstrument", why))
                fail("a swap to an undeclared instrument succeeded");

            /* A channel the piece declares no instrument for. A swap
               rebuilds a whole graph, so reaching one is reaching into
               somebody's loaded patch and throwing it away -- and a
               rewind would not put it back, because it is in no
               declaration to be restored from. */
            if (sched.swapInstrument(15, "bell", why))
                fail("a swap onto a channel the piece does not own "
                     "succeeded");

            /* And the fine edit onto the same channel, which had no such
               refusal and needed it more. A swap into somebody's
               hand-loaded patch is loud; rewriting one constant inside
               their graph is silent, and reset() restores by re-applying
               *declarations*, so there is nothing that would ever put it
               back.
             *
               With a graph actually on that channel, which is the whole
               point: written against an empty one this passed on
               "nothing is loaded there" and would have gone on passing
               with the refusal deleted. So put the patch a person would
               have had loaded onto it first, and then ask -- and read
               the message, because there are two ways to say no here and
               only one of them is the one under test. */
            const std::string handLoaded = thUtil::findDataFile(
                "amb01.dsp", "dsp", "THINK_DSP_PATH", DSP_PATH);

            if (handLoaded.empty() ||
                synth->loadTree(handLoaded.c_str(), 15,
                                TH_DEFAULT_CHAN_AMP) == NULL)
                fail("could not put a patch on channel 16 by hand");
            else
            {
                drainSynth();

                why.clear();

                if (sched.setNodeArg(15, "fmap", "inmax", 0.25f, why))
                    fail("a node arg on a channel the piece does not own "
                         "succeeded");
                else if (why.find("does not") == std::string::npos &&
                         why.find("not one this piece declares") ==
                             std::string::npos)
                    fail("a node arg on an undeclared channel was refused, "
                         "but for the wrong reason: " + why);
            }

            if (sched.setNodeArg(ch, "nosuchnode", "x", 1, why))
                fail("a node arg on a node that is not there succeeded");

            if (sched.setNodeArg(ch, "fmap", "nosucharg", 1, why))
                fail("a node arg the module never declared succeeded");

            /* `fmap.in' is wired to ionode->velocity. Writing a number
               over it would silently unwire the graph, which is an
               add/remove/rewire edit wearing a value edit's clothes. */
            if (sched.setNodeArg(ch, "fmap", "in", 1, why))
                fail("a wired node arg was overwritten with a constant");

            /* And the other kind of wire, which is the one the first
               draft let through: `fmap.outmin' is `@fmin'. thNode::setArg
               retypes an arg to ARG_VALUE whatever it was, and
               assignChanArgPointers only re-points args still typed
               ARG_CHANNEL -- so a number written here kills that
               channel's fmin for the rest of the session, silently. */
            if (sched.setNodeArg(ch, "fmap", "outmin", 0.5, why))
                fail("a node arg wired to a chanarg was overwritten with "
                     "a constant");

            /* And a swap to what is already there does nothing rather
               than rebuilding the graph into a copy of itself, because a
               gen::swap cannot see what its sink's channel holds: point
               one at a list whose first name is what the sink already
               plays and the opening tick would cut every sounding voice
               for no change. "Did nothing" is the prototype tree still
               being the same object -- a rebuild goes through loadTree,
               which makes a new one. */
            thMidiChan *mc = synth->getChannel(ch);
            const void *before = mc != NULL ? (void *)mc->modnode() : NULL;

            if (!sched.swapInstrument(ch, sched.holding(ch), why))
                fail("a swap to the instrument already there was refused");

            mc = synth->getChannel(ch);

            if (before == NULL ||
                before != (const void *)(mc != NULL ? mc->modnode() : NULL))
                fail("a swap to the instrument already there rebuilt the "
                     "graph anyway");

            /* A swapped-away instrument stops driving the channel it
               was on.
             *
               A knob bound into an instrument's chanarg is a *push*: the
               knob moves, the chanarg is written. The connections used
               to be appended and never removed, so swapping `quiet' onto
               `loud's channel left loud's binding pushing into it
               alongside quiet's own values -- one knob nudge and the
               instrument the file says is playing is not the one you
               hear. Both instruments are the same .dsp on purpose, so
               the stale binding finds a real arg to write through
               instead of failing to find one and looking fixed. */
            {
                const std::string body =
                    "@k = 0.4;\n@k.min = 0;\n@k.max = 1;\n"
                    "instrument loud {\n"
                    "    dsp \"amb01.dsp\";\n"
                    "    fmin = @k;\n"
                    "};\n"
                    "instrument quiet {\n"
                    "    dsp \"amb01.dsp\";\n"
                    "    fmin = 0.2;\n"
                    "};\n"
                    "chain c { stage s gen::eno_line { };"
                    " sink { instrument = loud; }; };\n";

                const std::string path = thUtil::tempFile("gencheck-swapkn-");

                if (path.empty())
                    fail("could not write the swapped-knob piece");
                else
                {
                    FILE *f = fopen(path.c_str(), "w");

                    if (f == NULL)
                        fail("could not write the swapped-knob piece");
                    else
                    {
                        fputs(body.c_str(), f);
                        fclose(f);
                    }

                    clearChannels(synth);

                    thcScheduler s2(synth);
                    thcGenLoader l2(plugins);

                    if (!l2.load(path, &s2))
                        fail("the swapped-knob piece did not load");
                    else
                    {
                        const thcInstrument *loud = s2.instrument("loud");
                        const int lch = loud != NULL ? loud->channel : 0;
                        std::string w2;

                        drainSynth();

                        if (!s2.swapInstrument(lch, "quiet", w2))
                            fail("swapping quiet in failed: " + w2);
                        else
                        {
                            drainSynth();

                            thArg *k = s2.knob("k");
                            thArg *fmin = synth->getChanArg(lch, "fmin");

                            if (k == NULL || fmin == NULL)
                                fail("the swapped-in instrument did not "
                                     "arrive whole");
                            else
                            {
                                k->setValue(0.9f);

                                if (fabs((*fmin)[0] - 0.2) > 1e-5)
                                    fail("a swapped-away instrument's knob "
                                         "binding still drives the channel");
                            }
                        }
                    }

                    remove(path.c_str());
                }

                clearChannels(synth);
            }

        }
    }

    clearChannels(synth);
}

/* How many notes a scratch piece delivers in `seconds'. The two things
 * a board fed notes can be asked -- "did it draw" and "did it refuse to
 * draw" -- are both this number against zero. */
static int
notesFrom (const std::map<std::string, thcPlugin *> &plugins,
           thSynth *synth, const std::string &what,
           const std::string &body, double seconds)
{
    const std::string path = thUtil::tempFile("gencheck-plays-");

    if (path.empty())
    {
        fail("could not write the piece for " + what);
        return -1;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;
    }

    clearChannels(synth);
    drainSynth();

    int n = -1;

    {
        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched))
        {
            for (size_t i = 0; i < loader.errors().size(); i++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[i].c_str());

            fail(what + " did not load");
        }
        else
        {
            std::istringstream lines(render(sched, seconds, 0.02));
            std::string line;

            n = 0;

            while (std::getline(lines, line))
                if (line.compare(0, 2, "N ") == 0)
                    n++;
        }
    }

    remove(path.c_str());
    clearChannels(synth);

    return n;
}

/* ---- 7. a chain that is a pipeline ------------------------------------- */

/* colony.gen, and the two things it needed that did not exist.
 *
 * gen::life gained a receive, so an upstream stage can draw on the board
 * the way a mouse already could; xform::harmonize turns a note into a
 * chord counted in scale degrees. Both are easy to write in a way that
 * looks right and does nothing, so both are asked directly.
 *
 * 1. Feeding the board CHANGES WHAT IT PLAYS. This is the claim the
 *    piece's header makes and the one worth defending: the same board,
 *    rendered with the line and without it, must not produce the same
 *    stream -- and with it must reach rows the blinker alone never
 *    touches. A receive that quietly dropped every note would pass a
 *    "does it still load" gate forever.
 * 2. A pitch the ladder cannot spell draws nothing, rather than landing
 *    on the nearest row it can find.
 * 3. `listen = 0' is the pure generator glider.gen still wants.
 * 4. The chord is DIATONIC. Two degrees above the first pentatonic
 *    degree and two above the second are different numbers of
 *    semitones; a harmonizer that added a fixed interval would give the
 *    same gap everywhere and is the thing this must not be.
 * 5. `voices = 1' passes the note through untouched, `root = 0' drops
 *    it, and `below = 1' puts the harmony underneath.
 * 6. The whole piece replays.
 */
static void
checkColony (const std::map<std::string, thcPlugin *> &plugins,
             thSynth *synth, const std::string &genFile)
{
    const std::string piece =
        (std::filesystem::path(genFile).parent_path() / "colony.gen").string();

    if (!std::filesystem::exists(piece))
    {
        fail("colony.gen is not beside " + genFile);
        return;
    }

    clearChannels(synth);

    /* ---- 1. the line makes a difference ---- */

    /* Two renders of the same file, one with the line's onsets turned
       off. Editing the piece rather than writing a fresh one on purpose:
       what is being gated is the shipped configuration, and a scratch
       file tuned until it passed would gate nothing about it. */
    {
        const std::string text = slurp(piece);

        if (text.find("fills = 7;") == std::string::npos)
            fail("colony.gen no longer spells its euclid's fills the way "
                 "the gate looks for");
        else
        {
            std::string silent = text;
            const size_t at = silent.find("fills = 7;");

            silent.replace(at, strlen("fills = 7;"), "fills = 0;");

            const std::string sp = thUtil::tempFile("gencheck-colony-");

            if (sp.empty())
                fail("could not write the line-off variant");
            else
            {
                {
                    std::ofstream out(sp.c_str(), std::ios::trunc);

                    out << silent;
                }

                std::string withLine, without;
                std::set<int> pitchesWith, pitchesWithout;

                for (int pass = 0; pass < 2; pass++)
                {
                    clearChannels(synth);
                    drainSynth();

                    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
                    thcGenLoader loader(plugins);

                    if (!loader.load(pass ? sp : piece, &sched))
                    {
                        fail(pass ? "the line-off variant did not load"
                                  : "colony.gen did not load");
                        break;
                    }

                    const std::string tape = render(sched, 90.0, 0.04);

                    (pass ? without : withLine) = tape;

                    /* Which rows of the board were reached. Only the
                       colony's channel counts: the floor chain plays its
                       own pitches on its own instrument and would mask
                       a board that never left its blinker. */
                    std::istringstream lines(tape);
                    std::string line;

                    while (std::getline(lines, line))
                    {
                        std::istringstream f(line);
                        std::string tag, at2, ch, note;

                        if (!(f >> tag >> at2 >> ch >> note) || tag != "N")
                            continue;

                        if (atoi(ch.c_str()) != 0)
                            continue;

                        (pass ? pitchesWithout : pitchesWith)
                            .insert(atoi(note.c_str()));
                    }
                }

                if (withLine.empty())
                    fail("colony.gen delivered nothing at all");
                else if (withLine == without)
                    fail("feeding gen::life a line changed nothing about "
                         "what it played");
                else if (pitchesWith.size() <= pitchesWithout.size())
                    fail("the line did not spread the colony past the "
                         "pitches the blinker reaches alone");

                remove(sp.c_str());
            }
        }
    }

    clearChannels(synth);
    drainSynth();

    /* ---- 2, 3. what the board does and does not accept ---- */

    /* One generation of a board fed four notes: two the ladder can spell
       and two it cannot. Only the spellable ones may draw. */
    /* A 4x2 board, empty, and a rhythm on the two pitches its ladder
       spells. `trigger = 1' so a drawn cell is heard the generation it
       is drawn rather than having to survive into a birth -- what is
       being asked here is whether the cell arrived at all. */
    {
        const char *shape =
            "instrument pad { dsp \"amb01.dsp\"; };\n"
            "chain c {\n"
            "  stage src gen::euclid { steps = 4; fills = 4; notes = \"%s\";"
            " period = 0.25 s; hold = 0.2 s; };\n"
            "  stage b gen::life { width = 4; height = 2; wrap = 0;"
            " scatter = 0; board = \"..../....\"; notes = \"C4 D4\";"
            " trigger = 1; period = 1 s; hold = 0.5 s; listen = %d;"
            " pass = 0; };\n"
            "  sink { instrument = pad; };\n"
            "};\n";

        char body[1024];

        snprintf(body, sizeof(body), shape, "C4 D4", 1);

        if (notesFrom(plugins, synth, "life-listens", body, 6.0) <= 0)
            fail("a line played into gen::life drew nothing on the board");

        /* C#4 and D#4 are not on a ladder of C4 and D4. A receive that
           snapped to the nearest row would fill this board just as fast
           as the one above, and a piece would have no way to tell a
           mistyped note from a meant one. */
        snprintf(body, sizeof(body), shape, "C#4 D#4", 1);

        if (notesFrom(plugins, synth, "life-ignores-unspellable",
                      body, 6.0) != 0)
            fail("gen::life drew cells for pitches its ladder cannot spell");

        /* And `listen = 0' is the plugin glider.gen has always had. */
        snprintf(body, sizeof(body), shape, "C4 D4", 0);

        if (notesFrom(plugins, synth, "life-listen-0", body, 6.0) != 0)
            fail("gen::life drew on its board with listen = 0");
    }

    /* `pass' is about notes, and a stage that ate anything else would
       be a hole in the pipeline rather than a stage in it.
     *
       The first draft gated the emit on `pass' for every event type, so
       a `pass = 0' board silently swallowed the note-offs, chanarg
       writes and structure edits of every stage upstream of it -- a
       gen::reshape in front of one delivered nothing at all, and the
       piece it was in had a chain that quietly did nothing. Nothing a
       note tape can see, which is why it is asked here directly. */
    {
        const std::string body =
            "instrument pad { dsp \"amb01.dsp\"; };\n"
            "chain c {\n"
            "  stage r gen::reshape { node = \"fmap\"; arg = \"inmax\";"
            " from = 1; to = 0.5; every = 0.5 s; steps = 4; };\n"
            "  stage b gen::life { width = 4; height = 2; wrap = 0;"
            " scatter = 0; board = \"..../....\"; notes = \"C4 D4\";"
            " period = 1 s; hold = 0.5 s; listen = 1; pass = 0; };\n"
            "  sink { instrument = pad; };\n"
            "};\n";

        const std::string path = thUtil::tempFile("gencheck-passthru-");

        if (path.empty())
            fail("could not write the pass-through piece");
        else
        {
            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << body;
            }

            clearChannels(synth);
            drainSynth();

            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            if (!loader.load(path, &sched))
                fail("the pass-through piece did not load");
            else if (render(sched, 6.0, 0.02).find("E ") == std::string::npos)
                fail("a gen::life with pass = 0 swallowed the structure "
                     "edits of the stage in front of it");

            remove(path.c_str());
            clearChannels(synth);
        }
    }

    clearChannels(synth);
    drainSynth();

    /* ---- 4, 5. the chord is counted in degrees ---- */

    {
        clearChannels(synth);
        drainSynth();

        /* A minor pentatonic on A: 45 48 50 52 55, then 57. Two degrees
           above 45 is 50 -- five semitones -- and two above 48 is 52,
           which is four. A fixed-interval shifter cannot tell those
           apart, and telling them apart is the whole plugin. */
        const std::string body =
            "instrument pad { dsp \"amb01.dsp\"; };\n"
            "chain c {\n"
            "  stage src gen::euclid { steps = 2; fills = 2;"
            "    notes = \"A2 C3\"; period = 1 s; hold = 0.5 s; };\n"
            "  stage h xform::harmonize { scale = \"A2 C3 D3 E3 G3\";"
            "    voices = 2; step = 2; spread = 0 s; taper = 1; };\n"
            "  sink { instrument = pad; };\n"
            "};\n";

        const std::string path = thUtil::tempFile("gencheck-harm-");

        if (path.empty())
            fail("could not write the harmonize piece");
        else
        {
            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << body;
            }

            clearChannels(synth);

            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            if (!loader.load(path, &sched))
                fail("the harmonize piece did not load");
            else
            {
                std::set<int> heard;
                std::istringstream lines(render(sched, 6.0, 0.02));
                std::string line;

                while (std::getline(lines, line))
                {
                    std::istringstream f(line);
                    std::string tag, at, ch, note;

                    if ((f >> tag >> at >> ch >> note) && tag == "N")
                        heard.insert(atoi(note.c_str()));
                }

                /* Roots, and the second degree above each. */
                if (!heard.count(45) || !heard.count(48))
                    fail("harmonize dropped the roots it was given");
                else if (!heard.count(50))
                    fail("harmonize did not stack two degrees above 45");
                else if (!heard.count(52))
                    fail("harmonize did not stack two degrees above 48");
                else if (heard.count(47) || heard.count(51) ||
                         heard.count(53))
                    fail("harmonize emitted a pitch outside its scale");

                /* The two gaps differ, measured rather than asserted.
                 *
                   The first draft of this compared two literals -- 50-45
                   against 52-48 -- which the compiler can answer without
                   running anything, so it was a comment with a shape
                   like a test. What has to be measured is the *gap this
                   plugin produced*, which means finding what it stacked
                   over each root in the stream rather than naming it. */
                int over45 = -1, over48 = -1;

                for (std::set<int>::iterator i = heard.begin();
                     i != heard.end(); ++i)
                {
                    if (*i > 45 && *i < 48 + 12 && over45 < 0 && *i != 48)
                        over45 = *i;

                    if (*i > 48 && over48 < 0)
                        over48 = *i;
                }

                if (over45 < 0 || over48 < 0)
                    fail("harmonize stacked nothing over one of its roots");
                else if (over45 - 45 == over48 - 48)
                    fail("harmonize put the same number of semitones over "
                         "both roots; it is counting semitones, not "
                         "degrees");
            }

            remove(path.c_str());
        }
    }

    clearChannels(synth);
    drainSynth();

    /* `voices = 1' is a passthrough -- the identity every transformer
       should have and the one worth pinning, because it is what a piece
       reaches for when it wants the stage present and doing nothing. */
    {
        const char *shape =
            "instrument pad { dsp \"amb01.dsp\"; };\n"
            "chain c {\n"
            "  stage src gen::euclid { steps = 2; fills = 2;"
            "    notes = \"A2 C3\"; period = 1 s; hold = 0.5 s; };\n"
            "  %s"
            "  sink { instrument = pad; };\n"
            "};\n";

        struct { const char *what; const char *stage; bool wantRoot;
                 int wantOther; size_t exact; } cases[] = {
            { "voices = 1 was not a passthrough",
              "stage h xform::harmonize { scale = \"A2 C3 D3 E3 G3\";"
              " voices = 1; };\n", true, -1, 2 },
            /* Not just "45 is there" -- euclid supplies that whatever
               harmonize does. The identity claim is that *nothing else*
               is there, which `exact' below is what checks. */
            { "root = 0 still sounded the note it was given",
              "stage h xform::harmonize { scale = \"A2 C3 D3 E3 G3\";"
              " voices = 2; step = 2; root = 0; };\n", false, 50, 2 },
            { "below = 1 did not stack downward",
              "stage h xform::harmonize { scale = \"A2 C3 D3 E3 G3\";"
              " voices = 2; step = 2; below = 1; };\n", true, 40, 4 },
        };

        for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
        {
            char body[2048];

            snprintf(body, sizeof(body), shape, cases[c].stage);

            const std::string path = thUtil::tempFile("gencheck-harm2-");

            if (path.empty())
            {
                fail("could not write a harmonize variant");
                continue;
            }

            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << body;
            }

            clearChannels(synth);
            drainSynth();

            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            if (!loader.load(path, &sched))
                fail(std::string("a harmonize variant did not load: ") +
                     cases[c].what);
            else
            {
                std::set<int> heard;
                std::istringstream lines(render(sched, 6.0, 0.02));
                std::string line;

                while (std::getline(lines, line))
                {
                    std::istringstream f(line);
                    std::string tag, at, ch, note;

                    if ((f >> tag >> at >> ch >> note) && tag == "N")
                        heard.insert(atoi(note.c_str()));
                }

                if (heard.count(45) != (cases[c].wantRoot ? 1u : 0u))
                    fail(cases[c].what);
                else if (cases[c].wantOther >= 0 &&
                         !heard.count(cases[c].wantOther))
                    fail(cases[c].what);
                else if (heard.size() != cases[c].exact)
                    fail(std::string(cases[c].what) + " (heard " +
                         std::to_string(heard.size()) + " distinct "
                         "pitches, wanted " +
                         std::to_string(cases[c].exact) + ")");
            }

            remove(path.c_str());
        }
    }

    clearChannels(synth);
    drainSynth();

    /* ---- 5b. every on gets exactly one off ---- */

    /* The half of a transformer that no rendered tape can see.
     *
     * A generator's notes carry their own duration, so the scheduler
     * derives each off from the event it delivered and a transformer
     * that never thinks about offs at all still works. Live input does
     * not: a key arrives as a THC_EV_NOTE with duration 0 and a
     * THC_EV_NOTEOFF whenever the hand lets go, and a transformer that
     * turned one note into five owes five offs, at the right pitches
     * and at the right times. Three ways to get that wrong, all of
     * which this plugin did, all of which leave a note ringing until
     * the program is closed:
     *
     *   - a pitch pressed twice before either release;
     *   - `spread', where each voice has to be released as late as it
     *     was pressed, or the offs arrive before their own ons;
     *   - a press that emitted nothing, whose release must emit nothing
     *     rather than forwarding the root it deliberately dropped.
     *
     * So this drives the chain by hand and counts. Pitch by pitch, and
     * with the times compared, because "the same number of ons and
     * offs" is a gate that a chord released at the wrong pitches walks
     * straight through.
     */
    {
        struct Case
        {
            const char *what;
            const char *stage;
            bool        twice;      /* press it again before releasing */
        };

        static const Case cases[] = {
            { "a held chord",
              "stage h xform::harmonize { scale = \"A2 C3 D3 E3 G3\";"
              " voices = 3; step = 2; };\n", false },
            { "a held chord pressed twice",
              "stage h xform::harmonize { scale = \"A2 C3 D3 E3 G3\";"
              " voices = 3; step = 2; };\n", true },
            /* A chord voiced from the one before it: the second
               press is the first one this stage has led, and it has to
               release what it led rather than what it would have
               stacked. */
            { "a led chord pressed twice",
              "stage h xform::harmonize { scale = \"A2 C3 D3 E3 G3\";"
              " voices = 3; step = 2; lead = 1; };\n", true },
            { "a rolled chord released early",
              "stage h xform::harmonize { scale = \"A2 C3 D3 E3 G3\";"
              " voices = 3; step = 2; spread = 0.5 s; };\n", false },
            { "a chord whose root was dropped",
              "stage h xform::harmonize { scale = \"A2 C3 D3 E3 G3\";"
              " voices = 1; root = 0; };\n", false },
        };

        for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
        {
            char body[1024];

            snprintf(body, sizeof(body),
                     "chain hands {\n"
                     "  input midi;\n"
                     "  %s"
                     "  sink { channel = 1; };\n"
                     "};\n", cases[c].stage);

            const std::string path = thUtil::tempFile("gencheck-held-");

            if (path.empty())
            {
                fail("could not write the held-note piece");
                continue;
            }

            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << body;
            }

            clearChannels(synth);
            drainSynth();

            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            if (!loader.load(path, &sched))
                fail(std::string("the held-note piece did not load: ") +
                     cases[c].what);
            else
            {
                /* pitch -> (ons, offs), and the time of each. */
                std::map<int, std::vector<double> > ons, offs;

                sigc::connection conn = sched.sigDelivered.connect(
                    [&ons, &offs](const thcEvent &ev)
                    {
                        if (ev.type == THC_EV_NOTE)
                            ons[ev.u.note.note].push_back(ev.at);
                        else if (ev.type == THC_EV_NOTEOFF)
                            offs[ev.u.note.note].push_back(ev.at);
                    });

                sched.start();

                thcEvent key = {};

                key.type = THC_EV_NOTE;
                key.u.note.level = 1;
                key.channel = 0;
                key.u.note.note = 45;
                key.u.note.velocity = 90;
                key.u.note.duration = 0;
                key.at = sched.now();

                sched.injectMidiEvent(key);

                if (cases[c].twice)
                {
                    sched.stepTransport(0.1);

                    key.at = sched.now();
                    sched.injectMidiEvent(key);
                }

                /* Let go well inside the roll, which is what makes the
                   spread case a question at all. */
                sched.stepTransport(0.15);

                thcEvent up = {};

                up.type = THC_EV_NOTEOFF;
                up.channel = 0;
                up.u.note.note = 45;
                up.at = sched.now();

                sched.injectMidiEvent(up);

                if (cases[c].twice)
                    sched.injectMidiEvent(up);

                /* Long enough for a 0.5s roll's last voice and its off. */
                for (int i = 0; i < 200; i++)
                    sched.stepTransport(0.02);

                conn.disconnect();

                for (std::map<int, std::vector<double> >::iterator
                         i = ons.begin(); i != ons.end(); ++i)
                {
                    const size_t up2 = i->second.size();
                    const size_t down = offs.count(i->first)
                        ? offs[i->first].size() : 0;

                    if (up2 != down)
                    {
                        fail(std::string(cases[c].what) + ": pitch " +
                             std::to_string(i->first) + " sounded " +
                             std::to_string(up2) + " times and was "
                             "released " + std::to_string(down));
                        break;
                    }

                    /* And each release after the press it answers. An
                       off ahead of its own on is a note that never
                       stops. */
                    bool bad = false;

                    for (size_t k = 0; k < up2; k++)
                        if (offs[i->first][k] < i->second[k])
                            bad = true;

                    if (bad)
                    {
                        fail(std::string(cases[c].what) + ": pitch " +
                             std::to_string(i->first) + " was released "
                             "before it sounded");
                        break;
                    }
                }

                /* And nothing released that never sounded. */
                for (std::map<int, std::vector<double> >::iterator
                         i = offs.begin(); i != offs.end(); ++i)
                    if (!ons.count(i->first))
                    {
                        fail(std::string(cases[c].what) + ": pitch " +
                             std::to_string(i->first) + " was released "
                             "but never sounded");
                        break;
                    }
            }

            remove(path.c_str());
        }
    }

    clearChannels(synth);
    drainSynth();

    /* ---- 6. and the whole thing replays ---- */

    {
        clearChannels(synth);

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(piece, &sched))
            fail("colony.gen did not load for the replay check");
        else
        {
            const std::string first = render(sched, 100.0, 0.04);

            sched.reset();

            const std::string second = render(sched, 100.0, 0.04);

            if (first.empty())
                fail("colony.gen delivered nothing");
            else if (first != second)
                fail("colony.gen did not replay; a learner or a board is "
                     "carrying state across a rewind");
        }
    }

    clearChannels(synth);
}

/* ---- 8. every shipped piece still loads -------------------------------- */

/* ---- the phrasing plugins ---------------------------------------------- */

/* A note off the tape. */
struct Heard
{
    double at;
    int    channel, note, vel;
    double dur, level;
    double aux[4];             /* zeros where the tape printed none */
    std::string say;           /* "K.AH.M", or empty */
};

static std::vector<Heard>
notesOf (const std::string &tape)
{
    std::vector<Heard> out;
    std::istringstream lines(tape);
    std::string line;

    while (std::getline(lines, line))
    {
        std::istringstream f(line);
        std::string tag;
        Heard h = {};

        if ((f >> tag >> h.at >> h.channel >> h.note >> h.vel >> h.dur >>
              h.level) &&
            tag == "N")
        {
            if (!(f >> h.aux[0] >> h.aux[1] >> h.aux[2] >> h.aux[3]))
                h.aux[0] = h.aux[1] = h.aux[2] = h.aux[3] = 0;

            const size_t said = line.find(" say=");

            if (said != std::string::npos)
                h.say = line.substr(said + 5);

            out.push_back(h);
        }
    }

    return out;
}

/* Write `body' out, load it, render `seconds' of it, and hand back the
 * tape. Empty, with `what' in the failure, for a piece that did not load. */
static std::string
tapeBody (const std::map<std::string, thcPlugin *> &plugins, thSynth *synth,
          const char *what, const std::string &body, double seconds)
{
    const std::string path = thUtil::tempFile("gencheck-kit-");

    if (path.empty())
    {
        fail(std::string("could not write the ") + what + " piece");
        return std::string();
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;
    }

    clearChannels(synth);
    drainSynth();

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(path, &sched))
    {
        for (size_t k = 0; k < loader.errors().size(); k++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

        fail(std::string("the ") + what + " piece did not load");
        remove(path.c_str());
        return std::string();
    }

    const std::string tape = render(sched, seconds, 0.02);

    remove(path.c_str());
    return tape;
}

/* And the notes on it. */
static std::vector<Heard>
playBody (const std::map<std::string, thcPlugin *> &plugins, thSynth *synth,
          const char *what, const std::string &body, double seconds)
{
    return notesOf(tapeBody(plugins, synth, what, body, seconds));
}

static bool
near (double a, double b)
{
    return std::fabs(a - b) < 1e-6;
}

/* Ties and accents in a grammar, a rest in a pool, and the transformers
 * that shape a phrase: form, swing, echo, chance, ratchet. Each is the
 * arithmetic a piece leans on, measured off the tape. */
static void
checkPhrasing (const std::map<std::string, thcPlugin *> &plugins,
               thSynth *synth)
{
    {
        const char *need[] = { "lsystem", "euclid", "form", "swing", "echo",
                               "chance", "ratchet", "level", "humanize",
                               "eno_line", "quantize", "vary", "evolve",
                               NULL };

        for (int i = 0; need[i] != NULL; i++)
            if (plugins.find(need[i]) == plugins.end())
            {
                fail(std::string("module '") + need[i] +
                     "' is missing; build the plugins first");
                return;
            }
    }

    /* A tie lengthens the note before it and takes a step; an accent
       mark moves the next note's velocity; the phrase is as long as its
       steps and repeats on the step after the last. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "ties",
            "chain c {\n"
            "  stage src gen::lsystem { axiom = \">F__r<<F\"; rules = \"\";"
            "    depth = 0; notes = \"C4\"; step = 1 s; hold = 0.5 s;"
            "    vel = 80; accent = 10; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 9.5);

        if (h.size() != 4)
            fail("ties: expected 4 notes in 9.5 s, got " +
                 std::to_string(h.size()));
        else
        {
            if (!near(h[0].at, 0) || !near(h[0].dur, 2.5) || h[0].vel != 90)
                fail("ties: `>F__' should be one note at 0, 2.5 s long, "
                     "at velocity 90");

            if (!near(h[1].at, 4) || !near(h[1].dur, 0.5) || h[1].vel != 60)
                fail("ties: `<<F' after a rest should land at 4 s, 0.5 s "
                     "long, at velocity 60");

            if (!near(h[2].at, 5))
                fail("ties: a five-step phrase should repeat at 5 s, not "
                     "at " + std::to_string(h[2].at));
        }
    }

    /* A velocity spread is +/- its size, whichever sign it is written
       with: twenty notes at 64 stay within ten of it. */
    {
        static const char *const cases[][2] = {
            { "eno_line", "gen::eno_line { notes = \"C4\"; period = 0.1 s;"
                          " hold = 0.05 s; vel = 64; vel_jitter = V; }" },
            { "humanize", "xform::humanize { time = 0 s; vel = V; }" },
        };

        for (const auto &c : cases)
            for (const char *v : { "10", "-10" })
            {
                std::string stage = c[1];

                stage.replace(stage.find(" V;") + 1, 1, v);

                const bool xform = stage.compare(0, 7, "xform::") == 0;
                const std::string label = std::string(c[0]) + " vel " + v;
                std::vector<Heard> h = playBody(plugins, synth,
                    label.c_str(),
                    "seed 7;\nchain c {\n" +
                    std::string(xform ? "  stage n gen::eno_line { notes = "
                                        "\"C4\"; period = 0.1 s; hold = "
                                        "0.05 s; vel = 64; };\n" : "") +
                    "  stage s " + stage + ";\n"
                    "  sink { channel = 1; };\n};\n", 2.0);
                bool within = h.size() >= 10;

                for (const Heard &n : h)
                    within = within && n.vel >= 54 && n.vel <= 74;

                if (!within)
                    fail(label + ": expected velocities 54 to 74");
            }
    }

    /* A rest in a cycled pool takes an onset and sounds nothing. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "pool rest",
            "chain c {\n"
            "  stage src gen::euclid { steps = 3; fills = 3;"
            "    notes = \"C4 . E4\"; period = 1 s; hold = 0.5 s; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 2.5);

        if (h.size() != 2 || h[0].note != 60 || h[1].note != 64 ||
            !near(h[1].at, 2))
            fail("pool rest: `C4 . E4' should sound C4 at 0 and E4 at 2, "
                 "with the rest taking its turn between");
    }

    /* A note list plays to its end, however long; a phrase given by name
       is a list like any other. The only D4 and E4 here are the 129th and
       130th entries, so a stage that reads the whole list sounds one of
       them. An `at' below zero is anywhere on the tape. */
    {
        std::string list;

        for (int i = 0; i < 128; i++)
            list += "C4 ";

        list += "D4 E4";

        const std::string src =
            "  stage src gen::euclid { period = 1 s; hold = 0.5 s; ";
        const std::string fast =
            "  stage src gen::euclid { steps = 1; fills = 1;"
            " period = 0.05 s; hold = 0.02 s; ";
        const struct
        {
            const char *what;
            std::string stages;
            double      seconds, at;
            int         note;
        } rows[] = {
            { "euclid notes, 129th",
              fast + "notes = \"" + list + "\"; };\n", 6.5, 6.4, 62 },
            { "euclid notes, 130th",
              fast + "notes = \"" + list + "\"; };\n", 6.5, 6.45, 64 },
            { "euclid fill",
              fast + "every = 1; fill = \"" + list + "\"; };\n",
              6.5, 6.4, 62 },
            { "lsystem notes",
              "  stage src gen::lsystem { axiom = \"" +
              std::string(128, '+') + "F\"; rules = \"\"; depth = 0;"
              " notes = \"" + list + "\"; step = 1 s; hold = 0.5 s; };\n",
              0.5, 0, 62 },
            { "quantize scale",
              src + "steps = 1; fills = 1; notes = \"D4\"; };\n"
              "  stage q xform::quantize { scale = \"" + list + "\"; };\n",
              0.5, 0, 62 },
            { "vary scale",
              src + "steps = 2; fills = 2; notes = \"C3 C4\"; };\n"
              "  stage v xform::vary { scale = \"" + list + "\";"
              " approach = 1; };\n",
              1.5, 1, 52 },
            { "eno_line notes",
              "  stage src gen::eno_line { notes = \"" + list + "\";"
              " period = 0.01 s; prob = 1; hold = 0.005 s; };\n",
              10, -1, 62 },
            { "evolve notes",
              "  stage src gen::evolve { notes = \"" + list + "\";"
              " mutate = 1; density = 1; smooth = 0; step = 0.02 s;"
              " hold = 0.01 s; };\n",
              30, -1, 62 },
        };

        for (const auto &row : rows)
        {
            const std::vector<Heard> h = playBody(plugins, synth, row.what,
                "chain c {\n" + row.stages +
                "  sink { channel = 1; };\n"
                "};\n", row.seconds);
            bool heard = false;

            for (const Heard &n : h)
                if (n.note == row.note && (row.at < 0 || near(n.at, row.at)))
                    heard = true;

            if (!heard)
                fail(std::string(row.what) + ": a list of 130 notes never "
                     "sounded " + std::to_string(row.note) +
                     (row.at < 0 ? std::string()
                                 : " at " + std::to_string(row.at) + " s") +
                     "; " + std::to_string(h.size()) + " notes heard");
        }
    }

    /* An axiom no rule rewrites is a tune written out, and plays whole
       however long: 600 notes a hundredth apart, the last a D4. Rules
       that grow without end are still held to a phrase's worth. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "long axiom",
            "chain c {\n"
            "  stage src gen::lsystem { axiom = \"" + std::string(599, 'F') +
            "+F\"; rules = \"\"; depth = 0; notes = \"C4 D4\";"
            " step = 0.01 s; hold = 0.005 s; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 5.995);

        if (h.size() != 600 || h.back().note != 62 || !near(h.back().at, 5.99))
            fail("a 600-note axiom at depth 0 should play all 600, the last "
                 "a D4 at 5.99 s; heard " + std::to_string(h.size()));

        h = playBody(plugins, synth, "runaway rules",
            "chain c {\n"
            "  stage src gen::lsystem { axiom = \"F\"; rules = \"F=FF\";"
            " depth = 20; notes = \"C4\"; step = 0.01 s; hold = 0.005 s;"
            " };\n"
            "  sink { channel = 1; };\n"
            "};\n", 8);

        if (h.empty() || h.size() > 512)
            fail("F=FF at depth 20 should be held to 512 notes a phrase; "
                 "heard " + std::to_string(h.size()) + " in 8 s");
    }

    /* form: the pattern is bars, counted from zero, and a note in a
       resting bar is dropped. Two notes a bar, `x.' over one-second
       bars: the first, third and fifth seconds sound. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "form",
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C4\"; period = 0.5 s; hold = 0.2 s; };\n"
            "  stage f xform::form { pattern = \"x.\"; bar = 1 s; mode = 0; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 5.9);

        bool ok = h.size() == 6;

        for (size_t i = 0; ok && i < h.size(); i++)
            if ((long)floor(h[i].at + 1e-6) % 2 != 0)
                ok = false;

        if (!ok)
            fail("form: `x.' over 1 s bars should pass exactly the even "
                 "seconds' notes; got " + std::to_string(h.size()));

        /* mode 1: the pattern once, then everything. */
        h = playBody(plugins, synth, "form intro",
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C4\"; period = 1 s; hold = 0.2 s; };\n"
            "  stage f xform::form { pattern = \"..\"; bar = 1 s; mode = 1; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 4.5);

        if (h.size() != 3 || !near(h[0].at, 2))
            fail("form: `..' with mode 1 should rest two bars and then "
                 "play on");
    }

    /* swing: odd divisions of the grid move later by a third of a
       division at amount 1; even ones stay. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "swing",
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C4\"; period = 0.25 s; hold = 0.1 s; };\n"
            "  stage s xform::swing { grid = 0.25 s; amount = 1; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 0.9);

        if (h.size() != 4)
            fail("swing: expected 4 notes, got " + std::to_string(h.size()));
        else if (!near(h[0].at, 0) || !near(h[2].at, 0.5))
            fail("swing: the onbeats moved");
        else if (!near(h[1].at, 0.25 + 0.25 / 3) ||
                 !near(h[3].at, 0.75 + 0.25 / 3))
            fail("swing: the offbeats did not move a third of a division");
    }

    /* echo: repeats `time' apart, each `decay' as loud, and with `pass'
       off the note itself is not heard. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "echo",
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C4\"; period = 10 s; hold = 0.1 s; vel = 100; };\n"
            "  stage e xform::echo { repeats = 2; time = 0.5 s; decay = 0.5;"
            "    shift = 12; pass = 0; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 5);

        if (h.size() != 2)
            fail("echo: two repeats with pass off should be two notes, got "
                 + std::to_string(h.size()));
        else if (!near(h[0].at, 0.5) || h[0].vel != 50 || h[0].note != 72 ||
                 !near(h[1].at, 1.0) || h[1].vel != 25 || h[1].note != 84)
            fail("echo: repeats should land at 0.5 and 1.0, at 50 and 25, "
                 "an octave up each time");
    }

    /* chance: at 0 nothing passes, at 1 everything does, and in between
       the same seed drops the same notes twice. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "chance",
            "seed 5;\n"
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C4\"; period = 0.1 s; hold = 0.05 s; };\n"
            "  stage g xform::chance { prob = 0; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 2);

        if (!h.empty())
            fail("chance: prob 0 let a note through");

        h = playBody(plugins, synth, "chance",
            "seed 5;\n"
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C4\"; period = 0.1 s; hold = 0.05 s; };\n"
            "  stage g xform::chance { prob = 1; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 1.95);

        if (h.size() != 20)
            fail("chance: prob 1 should pass all 20 notes, passed " +
                 std::to_string(h.size()));

        const std::string half =
            "seed 5;\n"
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C4\"; period = 0.1 s; hold = 0.05 s; };\n"
            "  stage g xform::chance { prob = 0.5; };\n"
            "  sink { channel = 1; };\n"
            "};\n";

        std::vector<Heard> a = playBody(plugins, synth, "chance", half, 3.95);
        std::vector<Heard> b = playBody(plugins, synth, "chance", half, 3.95);

        if (a.empty() || a.size() == 40)
            fail("chance: prob 0.5 over 40 notes kept " +
                 std::to_string(a.size()) + ", which is not a coin");
        else if (a.size() != b.size())
            fail("chance: the same seed kept a different number of notes "
                 "the second time");
        else
            for (size_t i = 0; i < a.size(); i++)
                if (!near(a[i].at, b[i].at))
                {
                    fail("chance: the same seed dropped different notes "
                         "the second time");
                    break;
                }
    }

    /* A fader changes the note's gain without changing how it is played. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "level",
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C4\"; period = 10 s; hold = 0.1 s; vel = 100; };\n"
            "  stage l xform::level { gain = 0.6; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 5);

        if (h.size() != 1 || h[0].vel != 100 || !near(h[0].level, 0.6))
            fail("level: gain 0.6 should leave velocity 100 and set level 0.6");
    }

    /* ratchet: a burst is `count' notes across the note's own duration,
       so it is as long as what it replaced. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "ratchet",
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C4\"; period = 10 s; hold = 1 s; vel = 100; };\n"
            "  stage r xform::ratchet { count = 4; prob = 1; decay = 0.5; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 5);

        if (h.size() != 4)
            fail("ratchet: one note at prob 1, count 4 should be 4 notes, "
                 "got " + std::to_string(h.size()));
        else
        {
            double span = 0;

            for (size_t i = 0; i < h.size(); i++)
            {
                if (!near(h[i].at, i * 0.25) || !near(h[i].dur, 0.25))
                    fail("ratchet: the burst is not evenly across the note");

                span += h[i].dur;
            }

            if (!near(span, 1) || h[1].vel != 50 || h[3].vel != 13)
                fail("ratchet: the burst should be as long as the note "
                     "and decay by half each time");
        }
    }
}

/* ---- words ------------------------------------------------------------- */

/* xform::say puts a syllable on each note, in order and round again; a
 * chord is one syllable; brackets are ARPAbet as written, `~' holds the
 * last vowel and `_' is a pause; and gen::arp carries what each held note
 * says onto the steps it takes from it. And the rules spell the words
 * they are for. */
static void
checkSay (const std::map<std::string, thcPlugin *> &plugins, thSynth *synth)
{
    if (plugins.find("say") == plugins.end())
    {
        fail("module 'say' is missing; build the plugins first");
        return;
    }

    auto says = [](const std::vector<Heard> &h) {
        std::string out;

        for (size_t i = 0; i < h.size(); i++)
            out += (i ? " " : "") + (h[i].say.empty() ? "-" : h[i].say);

        return out;
    };
    auto piece = [](const std::string &words, const std::string &more,
                    const std::string &sayArgs = "") {
        return "chain c {\n"
               "  stage src gen::euclid { steps = 1; fills = 1;"
               "    notes = \"C4\"; period = 0.5 s; hold = 0.2 s; vel = 100;"
               " };\n" + more +
               "  stage w xform::say { words = \"" + words + "\"; " +
               sayArgs + "};\n"
               "  sink { channel = 1; };\n"
               "};\n";
    };

    {
        const std::string got = says(playBody(plugins, synth, "say",
            piece("computer world", ""), 2.9));

        if (got != "K.AH.M P.Y.UW T.ER W.ER.L.D K.AH.M P.Y.UW")
            fail("say: computer world over six notes is a syllable each, "
                 "round again; got " + got);
    }

    {
        const std::vector<Heard> h = playBody(plugins, synth, "say chord",
            piece("one two",
                  "  stage h xform::harmonize { voices = 3; step = 2;"
                  " spread = 0 s; };\n"), 0.9);

        if (says(h) != "W.AH.N W.AH.N W.AH.N T.UW T.UW T.UW")
            fail("say: a three-note chord is one syllable; got " + says(h));
    }

    {
        const std::string got = says(playBody(plugins, synth, "say marks",
            piece("[R OW - B AA T] [k ae1 t] la ~ _", ""), 2.9));

        if (got != "R.OW B.AA.T K.AE.T L.AH AH _")
            fail("say: brackets, a held vowel and a pause; got " + got);
    }

    {
        const std::string got = says(playBody(plugins, synth, "say breath",
            piece("one, two... three _ four!", ""), 3.9));

        if (got != "W.AH.N _ T.UW _ TH.R.IY _ F.AO.R _")
            fail("say: punctuation is a breath, one for a run of it; got " +
                 got);
    }

    {
        const std::string got = says(playBody(plugins, synth, "say held breath",
            piece("one, ~ two", ""), 1.9));

        if (got != "W.AH.N _ AH T.UW")
            fail("say: a ~ after a breath holds the vowel before it; got " +
                 got);
    }

    {
        const std::string got = says(playBody(plugins, synth, "say arp",
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C4\"; period = 4 s; hold = 3.9 s; vel = 100; };\n"
            "  stage h xform::harmonize { voices = 2; step = 2;"
            " spread = 0 s; };\n"
            "  stage w xform::say { words = \"ah\"; };\n"
            "  stage a gen::arp { pattern = 0; octaves = 1; period = 0.5 s;"
            " hold = 0.4 s; vel = 90; pass = 0; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 1.4));

        if (got.empty() || got.find('-') != std::string::npos)
            fail("say: gen::arp's steps say what the held notes said; got " +
                 got);
    }

    /* Legato: a note held into the next, so a mono voice slides. */
    {
        struct Case { const char *name, *words, *args; double durs[5]; };
        static const Case cases[] = {
            { "held into the next sounded syllable only",
              "one two three _ four", "legato = 0.05 s;",
              { 0.25, 0.25, 0.2, 0.2, 0.2 } },
            { "at most half the note", "la la", "legato = 1 s;",
              { 0.3, 0.2, 0.3, 0.2, 0.3 } },
            { "on by default", "la la", "", { 0.3, 0.2, 0.3, 0.2, 0.3 } },
            { "off at 0", "la la", "legato = 0 s;",
              { 0.2, 0.2, 0.2, 0.2, 0.2 } },
            { "never shortening", "la la", "legato = -1 s;",
              { 0.2, 0.2, 0.2, 0.2, 0.2 } },
        };

        for (const Case &c : cases)
        {
            const std::vector<Heard> h = playBody(plugins, synth, "say legato",
                piece(c.words, "", c.args), 2.4);
            std::string got;

            for (const Heard &n : h)
                got += " " + std::to_string(n.dur);

            bool ok = h.size() == 5;

            for (size_t i = 0; ok && i < 5; i++)
                ok = near(h[i].dur, c.durs[i]);
            if (!ok)
                fail(std::string("say legato: ") + c.name + "; durations" +
                     got);
        }
    }

    /* Words the rules get wrong come from the CMU dictionary. */
    {
        const std::string got = says(playBody(plugins, synth, "say dictionary",
            piece("beauty juice canoe swan", ""), 2.9));

        if (got != "B.Y.UW T.IY JH.UW.S K.AH N.UW S.W.AA.N")
            fail("say: the dictionary spells what the rules do not; got " +
                 got);
    }

    /* Words the exceptions do not list, so the rules alone. */
    static const char *const spelled[][2] = {
        { "stop", "S T AA P" },     { "she", "SH IY" },
        { "sells", "S EH L Z" },    { "night", "N AY T" },
        { "phone", "F OW N" },      { "making", "M EY K IH NG" },
        { "ship", "SH IH P" },      { "thing", "TH IH NG" },
        { "you're", "Y UW R" },     { "happy", "HH AE P IY" },
        { "little", "L IH T AH L" },
    };

    for (const auto &w : spelled)
        if (englishToPhonemes(w[0]) != w[1])
            fail(std::string("say: the rules spell ") + w[0] + " as " +
                 englishToPhonemes(w[0]) + ", not " + w[1]);

    /* What a stage that times its own syllables reads: ' for a stressed one,
       ~ for a function word's, and | where a word ends. */
    static const char *const read[][2] = {
        { "computer", "K.AH.M 'P.Y.UW T.ER|" },
        { "the canoe", "~'DH.AH| K.AH 'N.UW|" },
        { "It's of", "~'IH.T.S| ~'AH.V|" },
        { "stop, two", "'S.T.AA.P| '_| 'T.UW|" },
        { "[R OW - B AA0 T] [k ae1 t]", "'R.OW B.AA.T| 'K.AE.T|" },
        { "la ~ ~ so", "'L.AH 'AH 'AH| 'S.OW|" },
        { "la, ~", "'L.AH| '_| 'AH|" },
        { "robot", "'R.OW 'B.AA.T|" },
    };

    for (const auto &w : read)
    {
        std::vector<Syllable> syllables;
        std::string got;

        readWords(w[0], syllables);
        for (const Syllable &s : syllables)
        {
            char name[64];

            thPhonemeSpell(s.codes.data(), (int)s.codes.size(), name, sizeof(name));
            got += std::string(got.empty() ? "" : " ") + (s.function ? "~" : "") +
                   (s.stressed ? "'" : "") + name + (s.ends ? "|" : "");
        }
        if (got != w[1])
            fail(std::string("say: ") + w[0] + " reads as " + got + ", not " + w[1]);
    }

    /* Words the rules get wrong: an irregular vowel, a silent T. */
    static const char *const listed[][2] = {
        { "says", "S EH Z" },       { "listen", "L IH1 S AH0 N" },
        { "listening", "L IH1 S AH0 N IH0 NG" },
    };

    for (const auto &w : listed)
        if (englishSpell(w[0]) != w[1])
            fail(std::string("say: ") + w[0] + " is said " + w[1] +
                 ", not " + englishSpell(w[0]));
}

/* ---- throws ------------------------------------------------------------ */

/* xform::throw: every note passes, and the ones the pattern marks bring
 * the knob up `lead' before them and down `hold' after, on a chanarg sink
 * beside the note sink or on the note sink alone when the stage names the
 * knob, while the dry ones put it down at their own
 * instant. A note every half second under "..x." is a throw at 1 s and
 * 3 s. And thrown notes closer together than `hold' keep it up: wherever
 * one's `down' lands inside the next one's throw, the knob goes back up
 * at the same instant, so it never rests at `down' between them. */
static void
checkThrow (const std::map<std::string, thcPlugin *> &plugins,
            thSynth *synth)
{
    if (plugins.find("throw") == plugins.end())
    {
        fail("module 'throw' is missing; build the plugins first");
        return;
    }

    const std::string tape = tapeBody(plugins, synth, "throw",
        "chain c {\n"
        "  stage src gen::euclid { steps = 1; fills = 1;"
        "    notes = \"C4\"; period = 0.5 s; hold = 0.1 s; vel = 100; };\n"
        "  stage t xform::throw { pattern = \"..x.\"; up = 1; down = 0;"
        " hold = 0.2 s; lead = 0.01 s; };\n"
        "  sink { channel = 1; };\n"
        "  sink { channel = 1; chanarg = \"throwtest\"; };\n"
        "};\n", 3.9);
    std::istringstream lines(tape);
    std::string line, knob;
    int notes = 0;

    while (std::getline(lines, line))
    {
        std::istringstream f(line);
        std::string tag, name;
        double at, value;
        int chan;

        if (line.compare(0, 2, "N ") == 0)
            notes++;
        else if ((f >> tag >> at >> chan >> name >> value) && tag == "C")
        {
            char b[64];

            snprintf(b, sizeof(b), "%s%.2f=%g", knob.empty() ? "" : " ", at,
                     value);
            knob += b;
        }
    }

    if (notes != 8 ||
        knob != "0.00=0 0.50=0 0.99=1 1.20=0 1.50=0 2.00=0 2.50=0 2.99=1 "
                "3.20=0 3.50=0")
        fail("throw: eight notes, the knob down on the dry ones and up "
             "before the third of each four and down after it; got " +
             std::to_string(notes) + " notes and " + knob);

    /* And with the knob named on the stage, the instrument's one sink
       carries the notes and the knob both: the same tape. */
    const std::string one = tapeBody(plugins, synth, "throw one sink",
        "chain c {\n"
        "  stage src gen::euclid { steps = 1; fills = 1;"
        "    notes = \"C4\"; period = 0.5 s; hold = 0.1 s; vel = 100; };\n"
        "  stage t xform::throw { pattern = \"..x.\"; up = 1; down = 0;"
        " hold = 0.2 s; lead = 0.01 s; knob = \"throwtest\"; };\n"
        "  sink { channel = 1; };\n"
        "};\n", 3.9);

    if (one != tape)
        fail("throw: `knob' through one sink is not the tape of two sinks");

    /* Sixteenths at 0.125 s under "x" with a hold of 0.2 s. */
    const std::string close = tapeBody(plugins, synth, "throw close",
        "chain c {\n"
        "  stage src gen::euclid { steps = 1; fills = 1;"
        "    notes = \"C4\"; period = 0.125 s; hold = 0.05 s; vel = 100; };\n"
        "  stage t xform::throw { pattern = \"x\"; hold = 0.2 s;"
        " lead = 0.01 s; };\n"
        "  sink { channel = 1; };\n"
        "  sink { channel = 1; chanarg = \"throwtest\"; };\n"
        "};\n", 0.55);
    std::istringstream tape2(close);
    std::vector<std::pair<double, double>> last;

    while (std::getline(tape2, line))
    {
        std::istringstream f(line);
        std::string tag, name;
        double at, value;
        int chan;

        if ((f >> tag >> at >> chan >> name >> value) && tag == "C")
        {
            if (!last.empty() && fabs(last.back().first - at) < 1e-9)
                last.back().second = value;
            else
                last.push_back(std::make_pair(at, value));
        }
    }

    bool held = last.size() >= 3;

    for (size_t i = 0; held && i < last.size(); i++)
        held = last[i].second == 1;

    if (!held)
        fail("throw: throws closer than `hold' keep the knob up between "
             "them");
}

/* ---- a composed beat repeat --------------------------------------------- */

/* gen::stutter: `length' before the end of each `period' the hold goes up
 * with the first roll, the length steps through the rest at equal parts,
 * and the hold comes down as the phrase ends -- each value naming its
 * knob, through a `*' sink. */
static void
checkStutter (const std::map<std::string, thcPlugin *> &plugins,
              thSynth *synth)
{
    /* A length of less than nothing is the default second, not a roll
       scheduled backwards past the phrase's end. */
    const char *const lengths[] = { "1 s", "-1 s" };
    const std::string want =
        "1.00 fx.beats=0.5, 1.00 fx.hold=1, 1.50 fx.beats=0.25, "
        "2.00 fx.hold=0, 3.00 fx.beats=0.5, 3.00 fx.hold=1, "
        "3.50 fx.beats=0.25";

    for (const char *length : lengths)
    {
        const std::string tape = tapeBody(plugins, synth, "stutter",
            std::string("chain c {\n"
            "  stage s gen::stutter { period = 2 s; length = ") + length +
            "; rolls = \"0.5 0.25\"; };\n"
            "  sink { channel = 1; chanarg = \"*\"; };\n"
            "};\n", 3.9);
        std::istringstream lines(tape);
        std::string line, got;

        while (std::getline(lines, line))
        {
            std::istringstream f(line);
            std::string tag, name;
            double at, value;
            int chan;

            if ((f >> tag >> at >> chan >> name >> value) && tag == "C")
            {
                char b[64];

                snprintf(b, sizeof(b), "%s%.2f %s=%g", got.empty() ? "" : ", ",
                         at, name.c_str(), value);
                got += b;
            }
        }

        if (got != want)
            fail(std::string("stutter: at a length of ") + length +
                 ", the hold up a second before each two-second phrase ends, "
                 "the roll halving at its middle; got " + got);
    }
}

/* ---- a graph's text args ------------------------------------------------ */

/* `smp.file = "kit_ride_mid.wav";' in an instrument block reaches the
 * sampler node in that instrument's graph, on the prototype every voice is
 * built from, and leaves another instrument on the same graph alone. A
 * node the graph lacks and an arg that is a number are refused by name.
 * And the editor still indexes the instrument that carries one. */
static void
checkInstrumentText (const std::map<std::string, thcPlugin *> &plugins,
                     thSynth *synth)
{
    const std::string head =
        "name \"t\"; author \"x\"; description \"x\";\n"
        "instrument a { dsp \"orchhit.dsp\"; };\n";
    const std::string tail =
        "chain c { stage src gen::lsystem { axiom = \"F\"; depth = 0;"
        " notes = \"C4\"; step = 1 s; hold = 0.5 s; vel = 100; };"
        " sink { instrument = b; }; };\n";
    auto load = [&](const std::string &line, thcScheduler &sched,
                    std::string &errors) {
        const std::string path = thUtil::tempFile("gencheck-text-");

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << head << "instrument b { dsp \"orchhit.dsp\"; " << line
                << " };\n" << tail;
        }

        thcGenLoader loader(plugins);
        const bool ok = loader.load(path, &sched);

        errors.clear();
        for (const std::string &e : loader.errors())
            errors += e + "\n";

        thcGenEdit::Doc doc;
        std::string why;

        if (ok && (thcGenEdit::describe(path, doc, why) != thcGenEdit::OK ||
                   doc.instruments.size() != 2))
            fail("instrument text: the editor indexes both instruments of a "
                 "piece with one; " + why);

        remove(path.c_str());
        return ok;
    };
    auto fileOn = [&](thcScheduler &sched, const char *name) {
        for (const thcInstrument &in : sched.instruments())
            if (in.name == name)
            {
                thMidiChan *ch = synth->getChannel(in.channel);
                thNode *n = ch && ch->modnode()
                    ? ch->modnode()->findNode("smp") : NULL;
                thArg *f = n ? n->getArg("file") : NULL;

                return f ? f->text() : std::string("(none)");
            }

        return std::string("(no instrument)");
    };

    {
        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);
        std::string errors;

        if (!load("smp.file = \"kit_ride_mid.wav\";", sched, errors))
            fail("instrument text: smp.file did not load: " + errors);
        else if (fileOn(sched, "b") != "kit_ride_mid.wav" ||
                 fileOn(sched, "a") != "orchhit.wav")
            fail("instrument text: b plays " + fileOn(sched, "b") +
                 " and a plays " + fileOn(sched, "a"));
    }

    const struct { const char *line, *says; } refused[] = {
        { "nope.file = \"x.wav\";", "no node called 'nope'" },
        { "smp.freq = \"x\";", "gives 'smp.freq' no quoted name" },
        { "smp.file2 = \"x.wav\";", "gives 'smp.file2' no quoted name" },
    };

    for (const auto &r : refused)
    {
        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);
        std::string errors;

        if (load(r.line, sched, errors) ||
            errors.find(r.says) == std::string::npos)
            fail(std::string("instrument text: ") + r.line +
                 " should be refused, saying \"" + r.says + "\"; got " +
                 errors);
    }

    clearChannels(synth);
    drainSynth();
}

/* `tuning NAME { scale = "..."; };' declares a tuning; `tuning = NAME;' in
 * an instrument loads its channel with it, and an instrument without one
 * stays untuned. Bad tunings and bad references are refused by name, a
 * reload hears a changed tuning and leaves an unchanged one alone, and the
 * editor keeps the line through "pick a graph" without listing it as a
 * chanarg. */
static void
checkTunings (const std::map<std::string, thcPlugin *> &plugins,
              thSynth *synth)
{
    const std::string just =
        "tuning just { scale = \"9/8 5/4 4/3 3/2 5/3 15/8 2/1\"; };\n";
    const std::string tail =
        "chain c { stage src gen::lsystem { axiom = \"F\"; depth = 0;"
        " notes = \"C4\"; step = 1 s; hold = 0.5 s; vel = 100; };"
        " sink { instrument = b; }; };\n";
    auto write = [&](const std::string &path, const std::string &tunings,
                     const std::string &line) {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << "name \"t\"; author \"x\"; description \"x\";\n" << tunings
            << "instrument a { dsp \"pluck.dsp\"; };\n"
            << "instrument b { dsp \"pluck.dsp\"; " << line << " };\n" << tail;
    };
    auto load = [&](const std::string &tunings, const std::string &line,
                    thcScheduler &sched, std::string &errors) {
        const std::string path = thUtil::tempFile("gencheck-tuning-");

        write(path, tunings, line);

        thcGenLoader loader(plugins);
        const bool ok = loader.load(path, &sched);

        errors.clear();
        for (const std::string &e : loader.errors())
            errors += e + "\n";

        remove(path.c_str());
        return ok;
    };
    auto tuningOn = [&](thcScheduler &sched, const char *name) {
        for (const thcInstrument &in : sched.instruments())
            if (in.name == name)
            {
                thMidiChan *ch = synth->getChannel(in.channel);

                return ch ? ch->tuning() : NULL;
            }

        return (const thTuning *)NULL;
    };

    /* Loaded: b's channel is tuned, a's is not. */
    {
        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);
        std::string errors;

        if (!load(just, "tuning = just;", sched, errors))
            fail("tuning: a tuned instrument did not load: " + errors);
        else
        {
            const thTuning *t = tuningOn(sched, "b");

            if (t == NULL || fabs(t->note(61) - 62.039100017307746) > 1e-9 ||
                t->note(60) != 60)
                fail("tuning: b's channel is not in just intonation");
            if (tuningOn(sched, "a") != NULL)
                fail("tuning: a, which names no tuning, is tuned");
        }
    }

    /* A keymap: the seven header values and the map, as a .kbm has them. */
    {
        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);
        std::string errors;

        if (!load("tuning at440 { scale = \"9/8 5/4 4/3 3/2 5/3 15/8 2/1\";"
                  " keymap = \"0 0 127 60 69 440 7\"; };\n",
                  "tuning = at440;", sched, errors))
            fail("tuning: a keymap did not load: " + errors);
        else if (tuningOn(sched, "b") == NULL || tuningOn(sched, "b")->note(69) != 69)
            fail("tuning: the keymap's reference is not 69 at 440 Hz");
    }

    const struct { const char *tunings, *line, *says; } refused[] = {
        { "", "tuning = nope;", "no tuning called 'nope'" },
        { "tuning just { scale = \"2/1\"; };\ntuning just { scale = \"2/1\"; };\n",
          "", "tuning 'just' is already declared" },
        /* One error for one mistake: the instrument naming the failed
           tuning adds none. */
        { "tuning just { scale = \"9/8 abc 2/1\"; };\n", "tuning = just;", "'abc'" },
        { "tuning just { scale = \"\"; };\n", "tuning = just;", "no degrees" },
        { "tuning just { keymap = \"0 0 127 60 69 440 12\"; };\n", "tuning = just;",
          "tuning just wants a scale" },
        { "tuning just { scale = \"2/1\"; color = 1; };\n", "", "tuning just: no field 'color'" },
        { "tuning just { scale = \"2/1\"; keymap = \"0 0 200 60 69 440 1\"; };\n", "",
          "keymap" },
        { "tuning just { scale = \"2/1\"; };\n", "tuning = just; tuning = just;",
          "names two tunings" },
        { "tuning just { scale = \"2/1\"; };\n", "tuning = 3;", "tuning wants a tuning's name" },
    };

    for (const auto &r : refused)
    {
        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);
        std::string errors;

        if (load(r.tunings, r.line, sched, errors) ||
            errors.find(r.says) == std::string::npos ||
            std::count(errors.begin(), errors.end(), '\n') != 1)
            fail(std::string("tuning: ") + r.tunings + r.line +
                 " should be refused, once, saying \"" + r.says + "\"; got " +
                 errors);
    }

    /* Declared below the instrument that names it: unknown there, as a
       preset is. */
    {
        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);
        const std::string path = thUtil::tempFile("gencheck-tuning-");

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << "name \"t\"; author \"x\"; description \"x\";\n"
                << "instrument b { dsp \"pluck.dsp\"; tuning = just; };\n"
                << just << tail;
        }

        thcGenLoader loader(plugins);
        std::string errors;

        const bool ok = loader.load(path, &sched);

        for (const std::string &e : loader.errors())
            errors += e + "\n";

        if (ok || errors.find("no tuning called 'just'") == std::string::npos)
            fail("tuning: a tuning named above its declaration loaded, or "
                 "said something else: " + errors);

        remove(path.c_str());
    }

    /* A live edit: a changed tuning reaches the channel; the same tuning
       leaves the channel as it was. */
    {
        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);
        thcGenLoader loader(plugins);
        const std::string path = thUtil::tempFile("gencheck-tuning-");
        std::string why;
        auto edit = [&](const std::string &tunings) {
            write(path, tunings, "tuning = just;");

            thcScheduler next(synth);
            thcGenLoader staged(plugins);

            sched.prepareEdit(next, {});

            return staged.load(path, &next) &&
                   sched.adopt(next, thcScheduler::EditPlan(), why);
        };
        auto channelOf = [&](const char *name) {
            for (const thcInstrument &in : sched.instruments())
                if (in.name == name)
                    return synth->getChannel(in.channel);

            return (thMidiChan *)NULL;
        };

        write(path, just, "tuning = just;");

        if (!loader.load(path, &sched))
            fail("tuning: the edited piece did not load");
        else
        {
            const thMidiChan *before = channelOf("b");
            const thTuning *t = NULL;

            if (!edit(just))
                fail("tuning: an unchanged edit did not apply: " + why);
            else if (channelOf("b") != before)
                fail("tuning: an unchanged tuning reloaded the channel");

            if (!edit("tuning just { scale = \"100.0 2/1\"; };\n"))
                fail("tuning: a changed edit did not apply: " + why);
            else if ((t = tuningOn(sched, "b")) == NULL || t->note(61) != 61 ||
                     t->note(62) != 72)
                fail("tuning: a changed tuning did not reach the channel");

            /* And taken away: the channel plays untuned. */
            write(path, just, "");

            thcScheduler next(synth);
            thcGenLoader staged(plugins);

            sched.prepareEdit(next, {});

            if (!staged.load(path, &next) ||
                !sched.adopt(next, thcScheduler::EditPlan(), why))
                fail("tuning: an edit taking the tuning away did not apply: " + why);
            else if (tuningOn(sched, "b") != NULL)
                fail("tuning: an instrument whose tuning was taken away is tuned");
        }

        remove(path.c_str());
    }

    /* The editor: `tuning = just;' is not a chanarg, and picking another
       graph keeps it. */
    {
        const std::string path = thUtil::tempFile("gencheck-tuning-");
        thcGenEdit::Doc doc;
        std::string why;

        write(path, just, "tuning = just;");

        if (thcGenEdit::describe(path, doc, why) != thcGenEdit::OK)
            fail("tuning: the editor could not index the piece: " + why);
        else
            for (const auto &in : doc.instruments)
                for (const auto &v : in.values)
                    if (v.name == "tuning")
                        fail("tuning: the editor lists the tuning as a chanarg");

        if (thcGenEdit::setInstrumentGraph(path, "b", "rhodes.dsp", why) != thcGenEdit::OK)
            fail("tuning: picking a graph failed: " + why);
        else
        {
            std::ifstream in(path.c_str());
            std::stringstream text;

            text << in.rdbuf();

            if (text.str().find("tuning = just;") == std::string::npos)
                fail("tuning: picking a graph dropped the tuning:\n" + text.str());
        }

        remove(path.c_str());
    }

    clearChannels(synth);
    drainSynth();
}

/* ---- the harmony plugins ------------------------------------------------ */

/* progression walks a key with a cadence at every phrase end, two stages
 * with one `seed' walk together, bassline plays a pattern under a root
 * in degrees of the scale, and counterpoint keeps to the scale, to
 * consonances, and off parallel perfects. */
static void
checkHarmonyKit (const std::map<std::string, thcPlugin *> &plugins,
                 thSynth *synth)
{
    {
        const char *need[] = { "progression", "bassline", "counterpoint",
                               "euclid", NULL };

        for (int i = 0; need[i] != NULL; i++)
            if (plugins.find(need[i]) == plugins.end())
            {
                fail(std::string("module '") + need[i] +
                     "' is missing; build the plugins first");
                return;
            }
    }

    /* C major from C3: 48 50 52 53 55 57 59. Phrases of four: chords 0
       and 4 are the tonic, chord 3 the dominant, and everything is in
       the pool. Two chains with the same seed agree note for note. */
    {
        const std::string body =
            "seed 11;\n"
            "chain a {\n"
            "  stage src gen::progression { scale = \"C3 D3 E3 F3 G3 A3 B3\";"
            "    every = 1 s; hold = 0.9 s; phrase = 4; wander = 0.2;"
            "    seed = 42; };\n"
            "  sink { channel = 1; };\n"
            "};\n"
            "chain b {\n"
            "  stage src gen::progression { scale = \"C3 D3 E3 F3 G3 A3 B3\";"
            "    every = 1 s; hold = 0.9 s; phrase = 4; wander = 0.2;"
            "    seed = 42; };\n"
            "  sink { channel = 2; };\n"
            "};\n";

        std::vector<Heard> h = playBody(plugins, synth, "progression",
                                        body, 15.5);
        std::vector<Heard> a, b;

        for (size_t i = 0; i < h.size(); i++)
            (h[i].channel == 0 ? a : b).push_back(h[i]);

        if (a.size() != 16 || b.size() != 16)
            fail("progression: expected 16 chords on each of two chains, "
                 "got " + std::to_string(a.size()) + " and " +
                 std::to_string(b.size()));
        else
        {
            static const int pool[7] = { 48, 50, 52, 53, 55, 57, 59 };

            for (size_t i = 0; i < a.size(); i++)
            {
                bool inPool = false;

                for (int k = 0; k < 7; k++)
                    if (a[i].note == pool[k])
                        inPool = true;

                if (!inPool)
                    fail("progression: a root outside the key");

                if (i % 4 == 0 && a[i].note != 48)
                    fail("progression: a phrase that does not open on the "
                         "tonic");

                if (i % 4 == 3 && a[i].note != 55)
                    fail("progression: a phrase that does not close on the "
                         "dominant");

                if (a[i].note != b[i].note)
                    fail("progression: two stages with one seed walked "
                         "different chords");
            }
        }
    }

    /* bassline: `rtfo' under C3 with octave -1 is C2 E2 G2 C3, one step
       apart, and the root itself is not heard with pass off; a tie is
       one longer note. In A minor the third under A is minor. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "bassline",
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C3\"; period = 10 s; hold = 2 s; };\n"
            "  stage b xform::bassline { scale = \"C3 D3 E3 F3 G3 A3 B3\";"
            "    pattern = \"rtfo_\"; step = 0.25 s; hold = 0.2 s;"
            "    octave = -1; pass = 0; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 5);

        if (h.size() != 4)
            fail("bassline: `rtfo_' should be four notes, got " +
                 std::to_string(h.size()));
        else if (h[0].note != 36 || h[1].note != 40 || h[2].note != 43 ||
                 h[3].note != 48)
            fail("bassline: `rtfo' under C3 an octave down is not C2 E2 "
                 "G2 C3");
        else if (!near(h[1].at, 0.25) || !near(h[3].dur, 0.45))
            fail("bassline: steps are not `step' apart, or the tie did "
                 "not lengthen the octave");

        h = playBody(plugins, synth, "bassline minor",
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"A2\"; period = 10 s; hold = 2 s; };\n"
            "  stage b xform::bassline { scale = \"A2 B2 C3 D3 E3 F3 G3\";"
            "    pattern = \"t\"; step = 0.25 s; hold = 0.2 s;"
            "    octave = 0; pass = 0; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 5);

        if (h.size() != 1 || h[0].note != 48)
            fail("bassline: the third over A in A minor should be C, the "
                 "scale's third and not a major one");
    }

    /* counterpoint: under a C major line every added note is in the key
       and at a consonance, the first is a perfect one, and no two
       successive pairs are parallel fifths or octaves. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "counterpoint",
            "chain c {\n"
            "  stage src gen::euclid { steps = 8; fills = 8;"
            "    notes = \"C4 D4 E4 F4 G4 A4 G4 E4\"; period = 0.5 s;"
            "    hold = 0.4 s; vel = 100; };\n"
            "  stage k xform::counterpoint { scale = \"C3 D3 E3 F3 G3 A3 B3\";"
            "    below = 1; taper = 0.5; pass = 1; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 3.9);

        if (h.size() != 16)
            fail("counterpoint: eight melody notes should be sixteen on the "
                 "tape, got " + std::to_string(h.size()));
        else
        {
            static const bool inC[12] = { 1,0,1,0,1,1,0,1,0,1,0,1 };
            int lastM = -1, lastC = -1;

            for (size_t i = 0; i + 1 < h.size(); i += 2)
            {
                const Heard &m = h[i].vel == 100 ? h[i] : h[i + 1];
                const Heard &c = h[i].vel == 100 ? h[i + 1] : h[i];
                const int iv = m.note - c.note;

                if (c.vel != 50)
                    fail("counterpoint: the added voice is not tapered");

                if (!inC[c.note % 12])
                    fail("counterpoint: an added note outside the scale");

                if (iv <= 0 || (iv % 12 != 0 && iv % 12 != 3 &&
                                iv % 12 != 4 && iv % 12 != 7 &&
                                iv % 12 != 8 && iv % 12 != 9))
                    fail("counterpoint: an added note at a dissonance, or "
                         "above the melody");

                if (i == 0 && iv % 12 != 0 && iv % 12 != 7)
                    fail("counterpoint: the first interval is not perfect");

                if (lastM >= 0)
                {
                    const int prev = lastM - lastC;
                    const bool perf = iv % 12 == 0 || iv % 12 == 7;
                    const bool prevPerf = prev % 12 == 0 || prev % 12 == 7;

                    if (perf && prevPerf && m.note != lastM &&
                        c.note != lastC &&
                        (m.note > lastM) == (c.note > lastC))
                        fail("counterpoint: parallel perfect intervals");
                }

                lastM = m.note;
                lastC = c.note;
            }
        }
    }
}

/* ---- held notes through the transformers ------------------------------ */

/* An off must go where its on went, and every stage that can drop, delay
 * or replace a note owes that. None of the three rules below is obvious,
 * each was got wrong once, and none of them is visible in a rendered
 * piece -- a stuck note is a piece that sounds slightly wrong an hour in.
 * So each is played by hand here, in virtual time, live input being the
 * only thing that asks the question at all.
 */

struct Touch
{
    double at;
    int    note, vel;
    double dur;                 /* 0: a key held down                    */
    bool   on;
};

struct Sounded
{
    double at;
    int    channel, note;
    double dur;
    bool   on;
};

/* Load `body', play `hand' into it, and hand back every note and off the
 * scheduler delivered -- offs included, which is what separates this from
 * playBody: the whole question here is which offs come out. */
static std::vector<Sounded>
playHand (const std::map<std::string, thcPlugin *> &plugins, thSynth *synth,
          const char *what, const std::string &body,
          const std::vector<Touch> &hand, double seconds)
{
    std::vector<Sounded> out;
    const std::string path = thUtil::tempFile("gencheck-held-");

    if (path.empty())
    {
        fail(std::string("could not write the ") + what + " piece");
        return out;
    }

    {
        std::ofstream f(path.c_str(), std::ios::trunc);

        f << body;
    }

    clearChannels(synth);
    drainSynth();

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(path, &sched))
    {
        for (size_t k = 0; k < loader.errors().size(); k++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

        fail(std::string("the ") + what + " piece did not load");
        remove(path.c_str());
        return out;
    }

    sigc::connection conn = sched.sigDelivered.connect(
        [&out](const thcEvent &ev)
        {
            if (ev.type != THC_EV_NOTE && ev.type != THC_EV_NOTEOFF)
                return;

            Sounded s;

            s.at = ev.at;
            s.channel = ev.channel;
            s.note = ev.u.note.note;
            s.dur = ev.u.note.duration;
            s.on = (ev.type == THC_EV_NOTE);

            out.push_back(s);
        });

    sched.start();

    size_t next = 0;

    while (sched.now() < seconds)
    {
        sched.stepTransport(0.02);

        /* `<=', and the whole backlog each step: a hand written at 0.30
           on a 0.02 clock must not fall between two steps. */
        while (next < hand.size() && hand[next].at <= sched.now())
        {
            thcEvent ev = {};

            ev.type = hand[next].on ? THC_EV_NOTE : THC_EV_NOTEOFF;
            ev.u.note.level = 1;
            ev.at = sched.now();
            ev.channel = 0;
            ev.u.note.note = hand[next].note;
            ev.u.note.velocity = hand[next].vel;
            ev.u.note.duration = hand[next].dur;

            sched.injectMidiEvent(ev);
            next++;
        }
    }

    sched.stop();
    conn.disconnect();
    drainSynth();

    remove(path.c_str());

    if (next != hand.size())
        fail(std::string(what) + ": the hand did not finish inside the "
             "render; the piece is shorter than the part");

    return out;
}

static int
countOff (const std::vector<Sounded> &heard)
{
    int n = 0;

    for (size_t i = 0; i < heard.size(); i++)
        if (!heard[i].on)
            n++;

    return n;
}

/* ---- a key taken over by a later note --------------------------------- */

/* ---- the seed reaches the noise --------------------------------------
 *
 * A hat is noise, and euclid's hits are the same whatever the seed, so
 * what changes between two renders here is the DSP's draw. One seed twice
 * is one sound twice, on the one synth; another seed is another sound.
 */
static bool
renderSeeded (const std::map<std::string, thcPlugin *> &plugins,
              thSynth *synth, unsigned seed, std::vector<float> &heard)
{
    const std::string body =
        "seed " + std::to_string(seed) + ";\n"
        "tempo 120;\n"
        "instrument hat { dsp \"hat.dsp\"; };\n"
        "chain hat {\n"
        "    stage src gen::euclid { steps = 1; fills = 1; notes = \"C4\";\n"
        "        period = 0.25 s; hold = 0.1 s; };\n"
        "    sink { instrument = hat; };\n"
        "};\n";
    const std::string path = thUtil::tempFile("gencheck-seed-");

    if (path.empty())
        return false;

    {
        std::ofstream f(path.c_str(), std::ios::trunc);

        f << body;
    }

    clearChannels(synth);

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);
    const bool loaded = loader.load(path, &sched);

    remove(path.c_str());

    if (!loaded)
        return false;

    const int window = synth->getWindowlen();
    const int outputs = synth->audioChannelCount();

    heard.clear();
    sched.start();

    while (sched.now() < 1)
    {
        sched.stepTransport((double)window / TH_DEFAULT_SAMPLES);
        synth->process();
        heard.insert(heard.end(), synth->getOutput(),
                     synth->getOutput() + outputs * window);
    }

    sched.stop();
    clearChannels(synth);

    return true;
}

static void
checkSeedReachesNoise (const std::map<std::string, thcPlugin *> &plugins,
                       thSynth *synth)
{
    std::vector<float> one, again, two;

    if (!renderSeeded(plugins, synth, 1, one) ||
        !renderSeeded(plugins, synth, 1, again) ||
        !renderSeeded(plugins, synth, 2, two))
    {
        fail("the seeded hat did not load");
        return;
    }

    double loud = 0;

    for (float v : one)
        loud = std::max(loud, (double)fabsf(v));

    if (loud < 0.01)
        fail("the seeded hat is silent");
    else if (one != again)
        fail("one seed played twice is two different hats");
    else if (one == two)
        fail("seeds 1 and 2 play the same noise");
}

/* A channel keys its voices by note number, so a note struck on a key
 * that is already sounding takes the key over, and whatever was going to
 * end the note before it must not end this one instead. Neither a
 * derived off nor a key coming up reaches a tape as the voice it ends,
 * so this listens: organ0 holds at full level until its off and lets go
 * at once, and a window is loud exactly while a voice is keyed.
 *
 *   held under composed   key down 0-2 s, a composed note 1-4 s on it:
 *                          the key coming up at 2 s must not end it
 *   composed under held   a composed note 5-8 s, the key down 6-9 s:
 *                          the composed off at 8 s must not end the key
 */
static void
checkRetriggerAudio (const std::map<std::string, thcPlugin *> &plugins,
                     thSynth *synth)
{
    const std::string body =
        "tempo 60;\n"
        "instrument org { dsp \"organ0.dsp\"; };\n"
        "chain keys { input midi; sink { instrument = org; }; };\n"
        "chain early {\n"
        "    start = 1 beats;\n"
        "    stage seq gen::grid { notes = \"C4\"; steps = 1; rows = 1;\n"
        "        cells = \"x\"; period = 32 beats; hold = 3 beats; };\n"
        "    sink { instrument = org; };\n"
        "};\n"
        "chain late {\n"
        "    start = 5 beats;\n"
        "    stage seq gen::grid { notes = \"C4\"; steps = 1; rows = 1;\n"
        "        cells = \"x\"; period = 32 beats; hold = 3 beats; };\n"
        "    sink { instrument = org; };\n"
        "};\n";

    const std::string path = thUtil::tempFile("gencheck-retrigger-");

    if (path.empty())
    {
        fail("could not write the retrigger piece");
        return;
    }

    {
        std::ofstream f(path.c_str(), std::ios::trunc);

        f << body;
    }

    clearChannels(synth);

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(path, &sched))
    {
        for (size_t k = 0; k < loader.errors().size(); k++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

        fail("the retrigger piece did not load");
        remove(path.c_str());
        return;
    }

    remove(path.c_str());

    int channel = -1;

    for (const thcInstrument &inst : sched.instruments())
        if (inst.name == "org")
            channel = inst.channel;

    if (channel < 0)
    {
        fail("the retrigger piece's organ has no channel");
        return;
    }

    struct Key { double at; bool down; };
    const Key keys[] = { { 0, true }, { 2, false }, { 6, true }, { 9, false } };
    size_t next = 0;

    const int window = synth->getWindowlen();
    const int outputs = synth->audioChannelCount();
    const double dt = (double)window / TH_DEFAULT_SAMPLES;

    /* Mix RMS over [from, to), by transport time. */
    struct Span { double from, to, sumsq = 0; size_t n = 0; };
    Span spans[] = { { 2.3, 3.8 }, { 4.3, 4.9 }, { 8.3, 8.8 }, { 9.3, 9.9 } };

    sched.start();

    while (sched.now() < 10.5)
    {
        const double t = sched.now();

        while (next < sizeof keys / sizeof keys[0] && keys[next].at <= t)
        {
            thcEvent ev = {};

            ev.type = keys[next].down ? THC_EV_NOTE : THC_EV_NOTEOFF;
            ev.at = t;
            ev.channel = channel;
            ev.u.note.note = 60;
            ev.u.note.velocity = 100;
            ev.u.note.level = 1;
            ev.u.note.duration = 0;

            sched.injectMidiEvent(ev);
            next++;
        }

        sched.stepTransport(dt);
        synth->process();

        const float *out = synth->getOutput();

        for (Span &s : spans)
            if (t >= s.from && t < s.to)
                for (int i = 0; i < outputs * window; i++)
                {
                    s.sumsq += (double)out[i] * out[i];
                    s.n++;
                }
    }

    sched.stop();
    clearChannels(synth);

    auto rms = [](const Span &s)
    { return s.n ? std::sqrt(s.sumsq / s.n) : 0.0; };

    char buf[160];

    snprintf(buf, sizeof buf, "%.4f / %.4f / %.4f / %.4f", rms(spans[0]),
             rms(spans[1]), rms(spans[2]), rms(spans[3]));

    if (rms(spans[0]) < 0.01)
        fail(std::string("a key coming up ended the composed note that "
                         "took it over (RMS ") + buf + ")");

    if (rms(spans[2]) < 0.01)
        fail(std::string("a composed note's off ended the key held down "
                         "over it (RMS ") + buf + ")");

    if (rms(spans[1]) > 0.001 || rms(spans[3]) > 0.001)
        fail(std::string("a voice sounded past every off on its key (RMS ") +
             buf + ")");
}

/* ---- instruments played over MIDI ------------------------------------- */

/* A thcMidiOut that records what the scheduler hands it, and answers
 * attach() as told. */
struct FakeMidiOut : public thcMidiOut
{
    struct Call
    {
        std::string what;       /* on, off, cc, attach, detach, flush     */
        int channel, note, velocity;
        std::string name;
        double value;
        int64_t when;
    };

    bool answer = true;
    std::vector<Call> calls;
    thcInstrument attached;

    bool attach (int channel, const thcInstrument &inst,
                 std::string &why) override
    {
        calls.push_back({ "attach", channel, 0, 0, inst.name, 0, 0 });
        attached = inst;

        if (!answer)
            why = "no port matches '" + inst.midi + "'";

        return answer;
    }

    void detach (int channel) override
    {
        calls.push_back({ "detach", channel, 0, 0, "", 0, 0 });
    }

    void noteOn (int channel, int note, int velocity, float level,
                 int64_t when) override
    {
        calls.push_back({ "on", channel, note, velocity, "", level, when });
    }

    void noteOff (int channel, int note, int64_t when) override
    {
        calls.push_back({ "off", channel, note, 0, "", 0, when });
    }

    void control (int channel, const std::string &name, double value,
                  int64_t when) override
    {
        calls.push_back({ "cc", channel, 0, 0, name, value, when });
    }

    void flush (int channel) override
    {
        calls.push_back({ "flush", channel, 0, 0, "", 0, 0 });
    }

    bool clockOn = false;

    bool wantsClock (void) const override { return clockOn; }

    /* `note' is the kind, `velocity' the position. */
    void clock (int kind, int position, int64_t when) override
    {
        calls.push_back({ "clock", -1, kind, position, "", 0, when });
    }

    size_t count (const std::string &what) const
    {
        size_t n = 0;

        for (const Call &c : calls)
            if (c.what == what)
                n++;

        return n;
    }
};

/* `midi "port"; midichannel = N;': the parse, the refusals, and the
 * route -- notes, their offs and the chanargs a `cc' maps go to the
 * host's thcMidiOut, stamped on the clock the step was given, and
 * nothing reaches the synth; where no port answers the dsp plays, or
 * nothing does. */
static void
checkMidiOut (const std::map<std::string, thcPlugin *> &plugins,
              thSynth *synth)
{
    expectReject(plugins, synth, "midi-no-channel",
        "instrument ext { midi \"Fake\"; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = ext; }; };",
        "names a midi port and no midichannel");

    expectReject(plugins, synth, "midi-channel-range",
        "instrument ext { midi \"Fake\"; midichannel = 17; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = ext; }; };",
        "midichannel wants a whole number 1-16");

    expectReject(plugins, synth, "midi-details-no-port",
        "instrument pad { dsp \"organ0.dsp\"; midichannel = 2; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = pad; }; };",
        "sets MIDI details but names no midi port");

    expectReject(plugins, synth, "midi-cc-mode",
        "instrument ext { midi \"Fake\"; midichannel = 1; cc x = 123; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = ext; }; };",
        "cc wants a whole number 0-119");

    expectReject(plugins, synth, "midi-cc-twice",
        "instrument ext { midi \"Fake\"; midichannel = 1; cc x = 20;"
        " cc x = 21; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = ext; }; };",
        "maps 'x' twice");

    expectReject(plugins, synth, "midi-cc-range",
        "instrument ext { midi \"Fake\"; midichannel = 1;"
        " cc x = 20 { min = 5; max = 5; }; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = ext; }; };",
        "wants a max above its min");

    expectReject(plugins, synth, "midi-sink-unmapped",
        "instrument ext { midi \"Fake\"; midichannel = 1; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { instrument = ext; chanarg = \"cutoff\"; }; };",
        "maps no cc or bend called 'cutoff'");

    expectReject(plugins, synth, "midi-bend-twice",
        "instrument ext { midi \"Fake\"; midichannel = 1; bend a; bend b; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = ext; }; };",
        "bends twice");

    expectReject(plugins, synth, "midi-args-no-dsp",
        "instrument ext { midi \"Fake\"; midichannel = 1; amp = 20; };\n"
        "chain c { stage s gen::eno_line { }; sink { instrument = ext; }; };",
        "has no dsp to set it on");

    const std::string body =
        "tempo 60;\n"
        "instrument ext {\n"
        "    midi \"Fake\"; midichannel = 3; midiprogram = 5;\n"
        "    cc cutoff = 74 { min = 100; max = 1100; };\n"
        "    DSP\n"
        "};\n"
        "chain notes {\n"
        "    stage g gen::grid { notes = \"C4\"; steps = 1; rows = 1;\n"
        "        cells = \"x\"; period = 1 beats; hold = 0.5 beats; };\n"
        "    sink { instrument = ext; };\n"
        "};\n"
        "chain sweep {\n"
        "    stage s gen::steps { values = \"0 1\"; period = 1 beats;\n"
        "        min = 100; max = 600; };\n"
        "    sink { instrument = ext; chanarg = \"cutoff\"; };\n"
        "};\n";

    /* Loads `text' with `out' as the host's output, steps it `seconds'
       on a clock of whole microseconds from `base', and stops. */
    const int64_t base = 1000000000;

    auto play = [&](const std::string &text, thcMidiOut *out,
                    double seconds, thcScheduler &sched) -> bool
    {
        const std::string path = thUtil::tempFile("gencheck-midiout-");

        {
            std::ofstream f(path.c_str(), std::ios::trunc);

            f << text;
        }

        clearChannels(synth);
        sched.setMidiOut(out);
        sched.setAuditionSynchronous(true);

        thcGenLoader loader(plugins);
        const bool ok = loader.load(path, &sched);

        std::filesystem::remove(path);

        if (!ok)
        {
            for (size_t k = 0; k < loader.errors().size(); k++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

            return false;
        }

        sched.start();

        for (int step = 1; step * 0.02 <= seconds + 1e-9; step++)
            sched.stepTransportAt(0.02, base + (int64_t)step * 20000);

        sched.stop();
        drainSynth();
        return true;
    };

    auto withDsp = [&](const std::string &dsp)
    {
        std::string b = body;

        b.replace(b.find("DSP"), 3, dsp);
        return b;
    };

    /* Played on the device. */
    {
        FakeMidiOut out;
        thcScheduler sched(synth);

        if (!play(withDsp(""), &out, 2.1, sched))
            fail("the MIDI piece did not load");
        else
        {
            const int ch = sched.instruments()[0].channel;

            if (out.count("attach") != 1 || out.attached.midi != "Fake" ||
                out.attached.midiChannel != 2 ||
                out.attached.midiProgram != 4 ||
                out.attached.ccs.size() != 1 ||
                out.attached.ccs[0].cc != 74 ||
                out.attached.ccs[0].min != 100 ||
                out.attached.ccs[0].max != 1100)
                fail("the MIDI instrument was not attached as declared");

            if (!sched.playsOverMidi(ch) || !sched.midiWhy(ch).empty())
                fail("an attached instrument is not reported as played "
                     "over MIDI");

            if (synth->getChannel(ch) != NULL)
                fail("an instrument played over MIDI loaded a graph too");

            /* Notes at 0, 1, 2 s, each 0.5 s long; stamps on the step's
               clock, whatever step delivered them. */
            std::vector<int64_t> ons, offs;

            for (const FakeMidiOut::Call &c : out.calls)
                if (c.what == "on" && c.channel == ch && c.note == 60)
                    ons.push_back(c.when);
                else if (c.what == "off" && c.channel == ch && c.note == 60)
                    offs.push_back(c.when);

            bool stamped = ons.size() == 3 && offs.size() >= 2;

            for (size_t i = 0; stamped && i < 2; i++)
                stamped = ons[i] == base + (int64_t)i * 1000000 &&
                          offs[i] == ons[i] + 500000;

            if (!stamped)
            {
                std::string got;

                for (int64_t w : ons)
                    got += " on " + std::to_string(w - base);
                for (int64_t w : offs)
                    got += " off " + std::to_string(w - base);

                fail("notes to a device were not stamped at their times:" +
                     got);
            }

            size_t ccs = 0;

            for (const FakeMidiOut::Call &c : out.calls)
                if (c.what == "cc")
                {
                    ccs++;

                    if (c.channel != ch || c.name != "cutoff" ||
                        (c.value != 100 && c.value != 600))
                        fail("a chanarg to a device arrived as " + c.name +
                             " = " + std::to_string(c.value));
                }

            if (ccs < 2)
                fail("the chanargs did not reach the device");

            if (out.calls.empty() || out.calls.back().what != "flush" ||
                out.calls.back().channel != ch)
                fail("stopping did not flush the device");

            sched.clearChains();

            if (out.calls.back().what != "detach" || sched.playsOverMidi(ch))
                fail("the route did not go with the piece");
        }
    }

    /* A channel past the engine's, as a host may write one: refused, and
       no device table written past its end. */
    {
        FakeMidiOut out;
        thcScheduler sched(synth);

        if (!play(withDsp(""), &out, 0.02, sched))
            fail("the MIDI piece did not load for a channel past the end");
        else
        {
            std::string why;

            sched.instrument(0)->channel = 1000;
            out.calls.clear();

            if (sched.applyInstrument(0, why) || out.count("attach") != 0 ||
                why.find("past the engine's last") == std::string::npos)
                fail("an instrument on channel 1001 was applied: " + why);

            sched.clearChains();
        }
    }

    /* Past MIDI's sixteen: an instrument on a device on engine channel 21
       is flushed by a stop and detached by a clear, as one on channel 1
       is above. */
    {
        FakeMidiOut out;
        thcScheduler sched(synth);

        sched.setChannelTaken([](int channel) { return channel < 20; });

        if (!play(withDsp(""), &out, 2.1, sched))
            fail("the MIDI piece did not load on channel 21");
        else
        {
            const int ch = sched.instruments()[0].channel;

            if (ch != 20 || !sched.playsOverMidi(ch))
                fail("the device's instrument is not on channel 21: " +
                     std::to_string(ch + 1));

            if (out.calls.empty() || out.calls.back().what != "flush" ||
                out.calls.back().channel != ch)
                fail("stopping did not flush the device on channel 21");

            sched.clearChains();

            if (out.calls.back().what != "detach" || sched.playsOverMidi(ch))
                fail("the route on channel 21 did not go with the piece");
        }
    }

    /* A seek: the device hears where each controller ended up, once. */
    {
        FakeMidiOut out;
        thcScheduler sched(synth);

        if (!play(withDsp(""), &out, 0.02, sched))
            fail("the MIDI piece did not load for a seek");
        else
        {
            out.calls.clear();
            sched.seek(60);

            size_t ccs = 0;

            for (const FakeMidiOut::Call &c : out.calls)
                if (c.what == "cc")
                    ccs++;

            if (ccs != 1)
                fail("a seek sent " + std::to_string(ccs) + " controller "
                     "values for one chanarg, not its last");
        }
    }

    /* Taking an instrument off is about its own route: another
       instrument's graph, stranded on the channel a MIDI instrument has
       attached since, comes off without detaching the device. And one
       applied over itself starts from nothing on the device. */
    {
        FakeMidiOut out;
        thcScheduler sched(synth);

        if (!play(withDsp("dsp \"organ0.dsp\";"), &out, 0.02, sched))
            fail("the MIDI piece did not load for the route checks");
        else
        {
            const int ch = sched.instruments()[0].channel;
            thcInstrument stranded = sched.instruments()[0];

            stranded.name = "old";
            stranded.midi.clear();
            out.calls.clear();
            sched.unapply(stranded);

            if (out.count("detach") != 0 || !sched.playsOverMidi(ch))
                fail("taking a graph off a channel detached the device "
                     "another instrument plays there");

            /* Applied again, and this time no port answers: the dsp
               plays, and the device is not left attached as well. */
            std::string why;

            out.answer = false;
            out.calls.clear();

            if (!sched.applyInstrument(0, why) ||
                out.count("detach") != 1 || sched.playsOverMidi(ch) ||
                synth->getChannel(ch) == NULL)
                fail("an instrument applied over itself was left half on "
                     "the device: " + why);

            /* And back: the fallback graph comes off. */
            out.answer = true;
            drainSynth();

            if (!sched.applyInstrument(0, why) || !sched.playsOverMidi(ch))
                fail("an instrument applied again did not return to the "
                     "device: " + why);
            else
            {
                drainSynth();

                if (synth->getChannel(ch) != NULL)
                    fail("the fallback graph stayed on the channel after "
                         "the device took it back");
            }
        }
    }

    /* A swap onto a device and off it again: the channel's graph comes
       off when the device takes it, and a graph goes back on, with the
       device detached, when a graph's instrument is swapped back. */
    {
        FakeMidiOut out;
        thcScheduler sched(synth);
        const std::string text =
            "tempo 60;\n"
            "instrument pad { dsp \"organ0.dsp\"; };\n"
            "instrument ext { midi \"Fake\"; midichannel = 4; };\n"
            "chain c { stage g gen::grid { notes = \"C4\"; steps = 1;\n"
            "    rows = 1; cells = \"x\"; period = 1 beats; hold = 0.5 beats; };\n"
            "    sink { instrument = pad; }; };\n";

        if (!play(text, &out, 0.02, sched))
            fail("the swap piece did not load");
        else
        {
            const int ch = sched.instrument("pad")->channel;
            std::string why;

            drainSynth();

            const bool onDevice = sched.swapInstrument(ch, "ext", why) &&
                                  sched.playsOverMidi(ch) &&
                                  out.count("attach") == 2;

            drainSynth();

            if (!onDevice || synth->getChannel(ch) != NULL ||
                sched.holding(ch) != "ext")
                fail("a swap onto a MIDI instrument did not put the channel "
                     "on the device: " + why);

            out.calls.clear();

            const bool back = sched.swapInstrument(ch, "pad", why);

            drainSynth();

            if (!back || sched.playsOverMidi(ch) ||
                out.count("detach") != 1 || synth->getChannel(ch) == NULL)
                fail("a swap off a MIDI instrument did not put the graph "
                     "back: " + why);
        }
    }

    /* Swaps against a device that answers and then does not, and a
       rewind: a MIDI-only instrument with no port, swapped for a graph,
       then applied again once a port answers, holds its channel again --
       so the next swap is a swap; a rewind over the swapped graph takes it
       off; and a channel a swap put on a device goes back to silence when
       the device stops answering. */
    {
        FakeMidiOut out;
        thcScheduler sched(synth);
        const std::string text =
            "tempo 60;\n"
            "instrument ext { midi \"Fake\"; midichannel = 4; };\n"
            "instrument pad { dsp \"organ0.dsp\"; };\n"
            "chain c { stage s gen::eno_line { }; sink { instrument = ext; }; };\n";

        out.answer = false;

        if (!play(text, &out, 0.02, sched))
            fail("the swap-and-apply piece did not load");
        else
        {
            const int ch = sched.instrument("ext")->channel;
            const int padCh = sched.instrument("pad")->channel;
            std::string why;

            sched.swapInstrument(ch, "pad", why);
            drainSynth();

            if (synth->getChannel(ch) == NULL || sched.holding(ch) != "pad")
                fail("a MIDI-only instrument with no port swapped for a "
                     "graph did not load the graph");

            /* A port answers now, and the declared instrument is applied
               again, as a host's reroute does. */
            out.answer = true;
            sched.unapplyInstrument(0);
            sched.applyInstrument(0, why);
            drainSynth();

            const bool back = sched.playsOverMidi(ch) &&
                              synth->getChannel(ch) == NULL &&
                              sched.holding(ch) == "ext";

            sched.swapInstrument(ch, "pad", why);
            drainSynth();

            if (!back || sched.playsOverMidi(ch) ||
                synth->getChannel(ch) == NULL)
                fail("after applying an instrument again, a swap away from "
                     "it did nothing");

            /* A rewind with no port: the swapped graph comes off. */
            out.answer = false;
            sched.reset();
            drainSynth();

            if (synth->getChannel(ch) != NULL || sched.holding(ch) != "ext")
                fail("a rewind left a swapped graph on a MIDI-only channel "
                     "with no port");

            /* A graph's channel swapped onto the device; then the device
               goes, and the swap is decided again. */
            out.answer = true;
            sched.swapInstrument(padCh, "ext", why);

            const bool onDevice = sched.playsOverMidi(padCh);

            out.answer = false;
            out.calls.clear();

            const int again = sched.reapplySwapped("");

            drainSynth();

            if (!onDevice || again != 1 || sched.playsOverMidi(padCh) ||
                out.count("detach") != 1 || synth->getChannel(padCh) != NULL)
                fail("a channel swapped onto a device did not leave it when "
                     "the device went");
        }
    }

    /* MIDI clock: Start from the top, a tick every 24th of a beat stamped
       at its beat, Stop with the transport, and Song Position and Continue
       from where it stopped, on the next sixteenth. */
    {
        FakeMidiOut out;
        thcScheduler sched(synth);
        const std::string path = thUtil::tempFile("gencheck-clock-");

        {
            std::ofstream f(path.c_str(), std::ios::trunc);

            f << "tempo 120;\n"
                 "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };\n";
        }

        out.clockOn = true;
        sched.setMidiOut(&out);

        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched))
            fail("the clock piece did not load");
        else
        {
            std::vector<FakeMidiOut::Call> clocks;
            const auto take = [&]()
            {
                for (const FakeMidiOut::Call &c : out.calls)
                    if (c.what == "clock")
                        clocks.push_back(c);

                out.calls.clear();
            };

            sched.start();

            for (int step = 1; step <= 51; step++)    /* to 1.02 s */
                sched.stepTransportAt(0.02, base + (int64_t)step * 20000);

            sched.stop();
            take();

            /* 120 bpm: a tick each 1/48 s, 0 to 48 in 1.02 s. */
            bool stamped = clocks.size() == 51 &&
                           clocks[0].note == thcMidiOut::CLOCK_START &&
                           clocks[50].note == thcMidiOut::CLOCK_STOP;

            for (int k = 0; stamped && k < 49; k++)
                stamped = clocks[k + 1].note == thcMidiOut::CLOCK_TICK &&
                          clocks[k + 1].when ==
                              base + (int64_t)llround(k * 1e6 / 48);

            if (!stamped)
                fail("MIDI clock: not Start, 49 ticks at their beats and Stop "
                     "(" + std::to_string(clocks.size()) + " messages)");

            clocks.clear();
            sched.start();
            sched.stepTransportAt(0.2, base + 1220000);
            sched.stop();
            take();

            /* Stopped at beat 2.04: on from the next sixteenth, 9, which
               is tick 54. */
            const bool resumed =
                clocks.size() >= 3 &&
                clocks[0].note == thcMidiOut::CLOCK_POSITION &&
                clocks[0].velocity == 9 &&
                clocks[1].note == thcMidiOut::CLOCK_CONTINUE &&
                clocks[2].note == thcMidiOut::CLOCK_TICK &&
                clocks[2].when == base + 1220000 -
                                  (int64_t)llround((2.44 - 54 / 24.0) *
                                                  0.5 * 1e6);

            if (!resumed)
                fail("MIDI clock: a resume is not Song Position 9, Continue "
                     "and the tick of that sixteenth");

            out.clockOn = false;
            out.calls.clear();
            sched.start();
            sched.stepTransportAt(0.2, base + 1420000);
            sched.stop();

            if (out.count("clock") != 0)
                fail("MIDI clock sent to an output that did not ask for it");
        }

        std::filesystem::remove(path);
    }

    /* No port: the dsp plays, and the reason is kept. */
    {
        FakeMidiOut out;
        thcScheduler sched(synth);

        out.answer = false;

        if (!play(withDsp("dsp \"organ0.dsp\";"), &out, 1.1, sched))
            fail("the MIDI piece with a dsp did not load");
        else
        {
            const int ch = sched.instruments()[0].channel;

            if (sched.playsOverMidi(ch) || synth->getChannel(ch) == NULL ||
                sched.midiWhy(ch).find("no port matches") == std::string::npos)
                fail("with no port, the dsp did not play in its place");

            if (out.count("on") != 0 || out.count("cc") != 0)
                fail("with no port, notes still went to the device");
        }
    }

    /* No port and no dsp: loads, and is silent. No output at all. */
    {
        thcScheduler sched(synth);

        if (!play(withDsp(""), NULL, 1.1, sched))
            fail("a MIDI-only piece did not load without a MIDI output");
        else
        {
            const int ch = sched.instruments()[0].channel;

            if (synth->getChannel(ch) != NULL ||
                sched.midiWhy(ch) != "no MIDI output in this host")
                fail("a MIDI-only instrument with no output was not left "
                     "silent with its reason: " + sched.midiWhy(ch));
        }
    }

    clearChannels(synth);
}

/* A thcNoteTap that keeps what it was told, and which keys it holds down
 * as a synth keys its voices: an on takes the key, an off lets it go. */
struct RecordingTap : public thcNoteTap
{
    std::vector<std::string> calls;
    std::set<std::pair<int, int> > down;

    void noteOn (int channel, int note, int velocity, float level,
                 const float *aux) override
    {
        (void)velocity;
        (void)level;
        (void)aux;
        calls.push_back("on " + std::to_string(channel) + ":" + std::to_string(note));
        down.insert({ channel, note });
    }

    void noteOff (int channel, int note) override
    {
        calls.push_back("off " + std::to_string(channel) + ":" + std::to_string(note));
        down.erase({ channel, note });
    }

    void flush (int channel) override
    {
        calls.push_back("flush " + std::to_string(channel));
        for (auto k = down.begin(); k != down.end(); )
            k = channel < 0 || k->first == channel ? down.erase(k) : std::next(k);
    }

    size_t count (const std::string &what) const
    {
        size_t n = 0;

        for (const std::string &c : calls)
            n += c.compare(0, what.size(), what) == 0;

        return n;
    }
};

/* ---- a host whose voices are compiled -------------------------------- */

/* The BOX's way of playing a piece (esp32/box): no graph is loaded and an
 * empty synth stands in for one; the notes go to the host (setNotesOut),
 * and each instrument's chanargs are the host's (setChanArgSource), made
 * as dspcompile's Knobs::declared makes them. Played that way, a piece
 * must make the same notes at the same steps, and write the same values
 * into the same chanargs, as on the desktop's synth: a section's knob, an
 * instrument arg bound to it, one written in beats, and a chain's sink.
 * A stop ends the note it holds and flushes the host, and a piece with a
 * mix effect, which the host has no graph for, is refused. */
struct StepLog
{
    int step = 0;
    std::vector<std::string> lines;

    void add (const std::string &what, int channel, int note, int velocity,
              const float *aux = NULL)
    {
        std::string line = std::to_string(step) + " " + what + " " +
                           std::to_string(channel) + ":" + std::to_string(note) +
                           " " + std::to_string(velocity);

        for (int i = 0; aux != NULL && i < 4; i++)
            line += " " + std::to_string(aux[i]);
        lines.push_back(line);
    }
};

struct StepTap : public thcNoteTap
{
    StepLog *log;

    void noteOn (int channel, int note, int velocity, float, const float *aux)
        override { log->add("on", channel, note, velocity, aux); }
    void noteOff (int channel, int note) override
    { log->add("off", channel, note, 0); }
    void flush (int) override {}
};

struct StepOut : public FakeMidiOut
{
    StepLog *log;
    std::vector<std::string> said;

    void voiceOn (int channel, int note, int velocity, float, const float *aux,
                  const unsigned char *say, int64_t) override
    {
        char spelled[200];

        thPhonemeSpell(say, THC_NOTE_SAY, spelled, sizeof(spelled));
        said.push_back(spelled);
        log->add("on", channel, note, velocity, aux);
    }
    void noteOff (int channel, int note, int64_t) override
    { log->add("off", channel, note, 0); }
};

static void
checkCompiledHost (const std::map<std::string, thcPlugin *> &plugins,
                   thSynth *synth)
{
    const std::string piece =
        "tempo 120;\n"
        "seed 7;\n"
        "@k = 0.2;\n"
        "@k.min = 0;\n"
        "@k.max = 1;\n"
        "instrument lead { dsp \"ladder.dsp\"; sub = @k; glide = 0.25 beats; };\n"
        "section one 2 bars { @k = 0.3; };\n"
        "section two 2 bars { @k = 0.9; };\n"
        "chain notes {\n"
        "    stage g gen::grid { notes = \"C4\"; steps = 1; rows = 1;\n"
        "        cells = \"x\"; period = 1 beats; hold = 0.5 beats; };\n"
        "    stage v xform::vary { pan = 0.5; tone = 0.5; attack = 0.5; };\n"
        "    stage w xform::say { words = \"[L AA]\"; };\n"
        "    sink { instrument = lead; };\n"
        "};\n"
        "chain sweep {\n"
        "    stage s gen::steps { values = \"0 1\"; period = 1 beats;\n"
        "        min = 0.1; max = 0.8; };\n"
        "    sink { instrument = lead; chanarg = \"res\"; };\n"
        "};\n";
    const int steps = 455;      /* both sections, and into a note the stop ends */

    /* What the patch declares, before any piece sets it: the surface a
       compiled voice's Knobs::declared gives the BOX. */
    struct Declared { float value, min, max; std::string units; };
    std::map<std::string, Declared> declared;
    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        clearChannels(synth);
        if (!loader.loadText("instrument lead { dsp \"ladder.dsp\"; };\n"
                             "chain c { input midi; sink { instrument = lead; }; };\n",
                             "declared.gen", &sched))
        {
            fail("compiled host: ladder.dsp did not load: " +
                 (loader.errors().empty() ? "" : loader.errors()[0]));
            return;
        }
        for (const auto &kv : synth->getChanArgs(sched.instruments()[0].channel))
            declared[kv.first] = { (*kv.second)[0], kv.second->min(),
                                   kv.second->max(), kv.second->units() };
    }

    /* The desktop's run: graphs on the synth, notes heard by a tap. */
    StepLog desk;
    std::vector<std::string> deskArgs;
    {
        StepTap tap;
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        tap.log = &desk;
        clearChannels(synth);
        sched.setNoteTap(&tap);
        sched.setAuditionSynchronous(true);
        if (!loader.loadText(piece, "compiled.gen", &sched))
        {
            fail("compiled host: the piece did not load on the desktop: " +
                 (loader.errors().empty() ? "" : loader.errors()[0]));
            return;
        }

        const int ch = sched.instruments()[0].channel;

        sched.start();
        for (desk.step = 1; desk.step <= steps; desk.step++)
        {
            sched.stepTransportAt(0.02, 1000000000 + (int64_t)desk.step * 20000);
            for (const auto &kv : declared)
                if (thArg *a = synth->getChanArg(ch, kv.first))
                    deskArgs.push_back(std::to_string(desk.step) + " " + kv.first +
                                       " " + std::to_string((*a)[0]));
        }
        sched.stop();
        drainSynth();
    }

    /* The BOX's: an empty synth, the notes to the host, the chanargs its
       own. */
    StepLog box;
    std::vector<std::string> boxArgs;
    size_t flushed = 0;
    std::vector<std::string> said;
    std::map<int, std::map<std::string, std::unique_ptr<thArg> > > surface;
    const auto boxRun = [&](const std::string &text, std::string &why) -> bool
    {
        thSynth empty("", TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
        StepOut out;
        thcScheduler sched(&empty);
        thcGenLoader loader(plugins);

        out.log = &box;
        surface.clear();
        sched.setNotesOut(&out);
        sched.setAuditionSynchronous(true);
        sched.setChanArgSource([&](int c, const std::string &n) -> thArg *
        {
            const auto a = surface[c].find(n);

            return a == surface[c].end() ? NULL : a->second.get();
        });
        sched.setInstrumentLoader([&](const thcInstrument &inst, std::string &)
        {
            for (const auto &d : declared)
            {
                thArg *a = new thArg(d.first, d.second.value);

                a->setMin(d.second.min);
                a->setMax(d.second.max);
                a->setUnits(d.second.units);
                surface[inst.channel][d.first].reset(a);
            }
            return true;
        });
        sched.setInstrumentUnloader([](const thcInstrument &) { return true; });
        sched.setEffectLoader([](int, const std::string &, int, std::string &)
                              { return true; });
        if (!loader.loadText(text, "compiled.gen", &sched))
        {
            why = loader.errors().empty() ? "" : loader.errors()[0];
            return false;
        }

        const int ch = sched.instruments()[0].channel;

        sched.start();
        for (box.step = 1; box.step <= steps; box.step++)
        {
            sched.stepTransportAt(0.02, 1000000000 + (int64_t)box.step * 20000);
            for (const auto &kv : surface[ch])
                boxArgs.push_back(std::to_string(box.step) + " " + kv.first + " " +
                                  std::to_string((*kv.second)[0]));
        }
        sched.stop();
        flushed = out.count("flush");
        said = out.said;
        return true;
    };

    std::string why;

    if (!boxRun(piece, why))
    {
        fail("compiled host: the piece did not load the BOX's way: " + why);
        return;
    }

    const auto firstDiff = [](const std::vector<std::string> &a,
                              const std::vector<std::string> &b)
    {
        for (size_t i = 0; i < std::max(a.size(), b.size()); i++)
            if (i >= a.size() || i >= b.size() || a[i] != b[i])
                return "the desktop has '" + (i < a.size() ? a[i] : "nothing") +
                       "', the BOX '" + (i < b.size() ? b[i] : "nothing") + "'";
        return std::string();
    };

    std::set<std::string> down;

    for (const std::string &l : box.lines)
    {
        std::istringstream in(l);
        std::string step, what, key;

        in >> step >> what >> key;
        if (what == "on")
            down.insert(key);
        else
            down.erase(key);
    }

    if (desk.lines.empty() || boxArgs.empty())
        fail("compiled host: the piece played nothing to compare");
    else if (!firstDiff(desk.lines, box.lines).empty())
        fail("compiled host: the notes differ: " + firstDiff(desk.lines, box.lines));
    else if (!firstDiff(deskArgs, boxArgs).empty())
        fail("compiled host: the chanargs differ: " + firstDiff(deskArgs, boxArgs));
    else if (!down.empty() || box.lines.back().rfind(std::to_string(steps + 1) + " off", 0))
        fail("compiled host: a stop did not end the note it held");
    else if (flushed == 0)
        fail("compiled host: a stop did not flush the host's queue");
    else if (std::count(said.begin(), said.end(), "L.AA") != (long)said.size())
        fail("compiled host: a note did not say what the piece put on it: '" +
             said[0] + "'");

    /* A piece from memory is named in its errors by the name it was given. */
    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        if (loader.loadText("chain c { };\n", "named.gen", &sched) ||
            loader.errors().empty() || loader.errors()[0].rfind("named.gen:1:", 0) != 0)
            fail("compiled host: a piece from memory's error does not name it: " +
                 (loader.errors().empty() ? "" : loader.errors()[0]));
    }

    /* A mix effect has no voice on such a host to carry it. */
    if (boxRun("effect \"fx/limiter.dsp\";\n" + piece, why))
        fail("compiled host: a piece with a mix effect was played without it");
    else if (why.find("fx/limiter.dsp") == std::string::npos)
        fail("compiled host: a mix effect was refused without naming it: " + why);
}

/* A hand holding a knob: neither a section's `@k = v' nor a chain's knob
 * sink moves it while it is held, and let go, it takes what the piece last
 * asked for -- where the knob stands in the same piece played unheld. Let
 * go before the piece asked for anything, it stays where the hand left
 * it. */
static void
checkHeldKnobs (const std::map<std::string, thcPlugin *> &plugins,
                thSynth *synth)
{
    const std::string head = "tempo 120;\n@s = 0.2;\n";
    const std::string rest =
        "section one 1 bars { @s = 0.3; };\n"
        "section two 1 bars { @s = 0.9; };\n"
        "section three 1 bars { @s = 0.6; };\n";
    const std::string chain =
        "chain w {\n"
        "    stage s gen::steps { values = \"0 1\"; period = 1 beats;\n"
        "        min = 0.1; max = 0.8; };\n"
        "    sink { knob = @c; };\n"
        "};\n";
    const std::string piece = head + "@c = 0.2;\n" + rest + chain;
    const float hand = 0.55f;
    const int steps = 280;

    /* The knob at each step, held from `from' to `to' (none for -1), and
       sought back to the top at step 150 if `seek'. */
    const auto play = [&](const char *name, int from, int to, bool seek,
                          std::string &why)
    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);
        std::vector<float> at;

        clearChannels(synth);
        sched.setAuditionSynchronous(true);
        if (!loader.loadText(piece, "held.gen", &sched))
        {
            why = "the piece did not load: " +
                  (loader.errors().empty() ? "" : loader.errors()[0]);
            return at;
        }

        thArg *k = sched.knob(name);

        sched.start();
        for (int step = 1; step <= steps; step++)
        {
            if (step == from)
            {
                sched.holdKnob(k);
                k->setValue(hand);
                sched.knobMoved(k, false);
            }
            if (step == to)
                sched.letGoKnob(k);
            if (seek && step == 150)
                sched.seek(0);
            sched.stepTransportAt(0.02, 1000000000 + (int64_t)step * 20000);
            at.push_back((*k)[0]);
        }
        sched.stop();
        return at;
    };

    static const struct { const char *knob, *writer; } KNOBS[] = {
        { "s", "a section" }, { "c", "a chain's sink" },
    };

    for (const auto &t : KNOBS)
    for (const bool seek : { false, true })
    {
        std::string why;
        const std::vector<float> free = play(t.knob, -1, -1, seek, why);
        const std::vector<float> held = play(t.knob, 50, 262, seek, why);
        const std::vector<float> early = play(t.knob, 55, 58, false, why);
        const std::string writer = std::string(t.writer) +
                                   (seek ? ", sought back to the top," : "");

        if (!why.empty())
        {
            fail("held knobs: " + why);
            return;
        }

        int moved = -1;

        for (int i = 49; i < 261 && moved < 0; i++)
            if (held[i] != hand)
                moved = i + 1;
        if (moved >= 0)
            fail("held knobs: " + writer + " moved @" + t.knob +
                 " while a hand held it, at step " + std::to_string(moved) +
                 ", to " + std::to_string(held[moved - 1]));
        else if (std::count(free.begin() + 49, free.begin() + 261, free[49]) == 212)
            fail("held knobs: " + writer + " never wrote @" + t.knob +
                 ", so holding it proves nothing");
        else if (held[261] != free[261])
            fail(std::string("held knobs: let go, @") + t.knob + " is " +
                 std::to_string(held[261]) + ", not " + std::to_string(free[261]) +
                 ", what " + writer + " last asked for");
        else if (early[57] != hand)
            fail(std::string("held knobs: let go before ") + t.writer +
                 " asked for anything, @" + t.knob + " is " +
                 std::to_string(early[57]) + ", not where the hand left it");
    }

    /* An edit while the sink's knob is held, at step 100 once the sink has
       asked for something: a changed declaration sets the knob, and a
       knob the edit retires is held no longer, so letting go of it then
       applies nothing. */
    static const struct { const char *what; bool retire; } EDITS[] = {
        { "an edit of @c's declaration", false },
        { "an edit retiring @c", true },
    };

    for (const auto &e : EDITS)
    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);
        std::string why;

        clearChannels(synth);
        sched.setAuditionSynchronous(true);
        if (!loader.loadText(piece, "held.gen", &sched))
        {
            fail("held knobs: the piece did not load");
            return;
        }

        thArg *k = sched.knob("c");
        float now = NAN;

        sched.start();
        for (int step = 1; step <= 100; step++)
        {
            if (step == 50)
            {
                sched.holdKnob(k);
                k->setValue(hand);
                sched.knobMoved(k, false);
            }
            sched.stepTransportAt(0.02, 1000000000 + (int64_t)step * 20000);
        }

        thcScheduler next(synth);
        thcGenLoader edit(plugins);

        sched.prepareEdit(next, {});
        if (!edit.loadText(e.retire ? head + rest : head + "@c = 0.4;\n" +
                                                    rest + chain,
                           "held.gen", &next) ||
            !sched.adopt(next, thcScheduler::EditPlan(), why))
            fail(std::string("held knobs: ") + e.what + " did not apply " + why);
        else
        {
            if (e.retire)
                sched.letGoKnob(k);
            now = (*k)[0];
        }
        sched.stop();

        if (e.retire && now != hand)
            fail(std::string("held knobs: let go after ") + e.what + ", it is " +
                 std::to_string(now) + ", not where the hand left it");
        else if (!e.retire && now != 0.4f)
            fail(std::string("held knobs: ") + e.what + " left it at " +
                 std::to_string(now) + ", not the text's 0.4");
    }
}

/* setNoteTap: the tap hears each note the piece sounds and each end,
 * whichever way the note ended -- its duration up, its key let go, a stop
 * with the note still held, its instrument swapped out from under it --
 * the notes of an instrument played over MIDI too, and a halt as a flush
 * of every channel. */
static void
checkNoteTap (const std::map<std::string, thcPlugin *> &plugins,
              thSynth *synth)
{
    const std::string text =
        "tempo 60;\n"
        "instrument organ { dsp \"organ0.dsp\"; };\n"
        "instrument pad { dsp \"amb01.dsp\"; };\n"
        "instrument ext { midi \"Fake\"; midichannel = 1; };\n"
        "chain beat {\n"
        "    stage g gen::grid { notes = \"C4\"; steps = 1; rows = 1;\n"
        "        cells = \"x\"; period = 1 beats; hold = 0.5 beats; };\n"
        "    sink { instrument = organ; };\n"
        "};\n"
        "chain keys { input midi; sink { instrument = organ; }; };\n"
        "chain far {\n"
        "    stage g gen::grid { notes = \"G4\"; steps = 1; rows = 1;\n"
        "        cells = \"x\"; period = 1 beats; hold = 0.5 beats; };\n"
        "    sink { instrument = ext; };\n"
        "};\n";
    const std::string path = thUtil::tempFile("gencheck-notetap-");

    {
        std::ofstream f(path.c_str(), std::ios::trunc);

        f << text;
    }

    const auto run = [&](bool halt, bool swap, RecordingTap &tap, std::string &why)
    {
        FakeMidiOut out;
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        clearChannels(synth);
        sched.setMidiOut(&out);
        sched.setNoteTap(&tap);
        sched.setAuditionSynchronous(true);
        if (!loader.load(path, &sched))
        {
            why = "the piece did not load";
            return;
        }

        const int organ = sched.instruments()[0].channel;
        const auto key = [&](thcEventType type, int note)
        {
            thcEvent ev = {};

            ev.type = type;
            ev.channel = organ;
            ev.u.note.level = 1;
            ev.u.note.note = note;
            ev.u.note.velocity = 90;
            ev.at = sched.now();
            sched.injectMidiEvent(ev);
        };

        sched.start();
        for (int step = 1; step <= 105; step++)
        {
            if (step == 15)
                key(THC_EV_NOTE, 64);       /* held, and let go at 0.6 s */
            if (step == 20 && swap)
            {
                std::string swhy;

                if (!sched.swapInstrument(organ, "pad", swhy))
                    why = "the swap was refused: " + swhy;
                else if (tap.down.count({ organ, 64 }))
                    why = "the key held when its instrument was swapped "
                          "out is still down";
            }
            if (step == 30)
                key(THC_EV_NOTEOFF, 64);
            if (step == 65)
                key(THC_EV_NOTE, 72);       /* held through the stop */
            sched.stepTransport(0.02);
        }
        if (halt)
            sched.halt();
        else
            sched.stop();
        drainSynth();
    };

    {
        RecordingTap tap;
        std::string why;

        run(false, false, tap, why);

        /* C4 and G4 at 0, 1 and 2 s, the third cut by the stop at 2.1 s;
           E4 held and let go; C5 held into the stop. */
        if (why.empty() && (tap.count("on ") != 8 || tap.count("off ") != 8 ||
                            !tap.down.empty()))
        {
            why = std::to_string(tap.count("on ")) + " ons and " +
                  std::to_string(tap.count("off ")) + " offs, " +
                  std::to_string(tap.down.size()) + " keys left down:";
            for (const std::string &c : tap.calls)
                why += " " + c;
        }
        if (!why.empty())
            fail("a note tap did not hear every note and its end: " + why);
    }

    {
        RecordingTap tap;
        std::string why;

        run(true, false, tap, why);
        if (why.empty() && (tap.calls.empty() || tap.calls.back() != "flush -1"))
            why = "the last call was " + (tap.calls.empty() ? std::string("none")
                                                             : tap.calls.back());
        if (!why.empty())
            fail("a halt did not reach the note tap as a flush of every "
                 "channel: " + why);
    }

    {
        RecordingTap tap;
        std::string why;

        run(false, true, tap, why);
        if (!why.empty())
            fail("a note tap did not hear a swap end its channel's notes: " + why);
    }

    std::filesystem::remove(path);
    clearChannels(synth);
}

static void
checkHeldNotes (const std::map<std::string, thcPlugin *> &plugins,
                thSynth *synth)
{
    {
        const char *need[] = { "form", "echo", "counterpoint", NULL };

        for (int i = 0; need[i] != NULL; i++)
            if (plugins.find(need[i]) == plugins.end())
            {
                fail(std::string("module '") + need[i] +
                     "' is missing; build the plugins first");
                return;
            }
    }

    /* xform::form. Bar 0 plays, bar 1 rests. A held key and a note
       carrying its own duration both go through in bar 0; the duration
       one never sends its off back this way, so a stage that counted it
       would be holding a tally for pitch 60 that nothing spends. Bar 1's
       press is dropped, and the release that follows it must be dropped
       with it -- spending that tally instead is an off downstream for a
       pitch this stage is not holding, which takes somebody else's note
       down. */
    {
        const std::string body =
            "chain g {\n"
            "    input midi;\n"
            "    stage f xform::form { pattern = \"x.\"; bar = 1 s;"
            "        mode = 0; };\n"
            "    sink { channel = 1; };\n"
            "};\n";

        std::vector<Touch> hand;
        const Touch part[] = {
            { 0.10, 60, 90, 0.0, true  },   /* held, in a playing bar    */
            { 0.30, 60, 90, 0.2, true  },   /* and one with a duration   */
            { 0.50, 60,  0, 0.0, false },   /* the held one comes up     */
            { 1.10, 60, 90, 0.0, true  },   /* dropped: a resting bar    */
            { 1.30, 60,  0, 0.0, false },   /* and so is this            */
        };

        for (size_t i = 0; i < sizeof(part) / sizeof(part[0]); i++)
            hand.push_back(part[i]);

        const std::vector<Sounded> heard =
            playHand(plugins, synth, "form", body, hand, 2.0);

        int on = 0;

        for (size_t i = 0; i < heard.size(); i++)
            if (heard[i].on)
                on++;

        if (on != 2)
            fail("form: expected the two notes in the playing bar, got " +
                 std::to_string(on));

        if (countOff(heard) != 1)
            fail("form: expected one off -- the held note's -- and got " +
                 std::to_string(countOff(heard)) +
                 "; a dropped note's release was forwarded");
    }

    /* xform::counterpoint against a scale of one pitch class. Nothing is
       a third, fifth, sixth or octave from D in a scale of nothing but C,
       so the stage puts up nothing, and what puts up nothing takes down
       nothing. The marker for "nothing" used to be -1 and used to go out
       as a note number. `pass' is off, so anything at all on this tape
       came from the stage itself. */
    {
        const std::string body =
            "chain c {\n"
            "    input midi;\n"
            "    stage v xform::counterpoint { scale = \"C3\"; below = 1;"
            "        pass = 0; };\n"
            "    sink { channel = 1; };\n"
            "};\n";

        std::vector<Touch> hand;
        const Touch part[] = {
            { 0.10, 62, 90, 0.0, true  },
            { 0.50, 62,  0, 0.0, false },
        };

        for (size_t i = 0; i < sizeof(part) / sizeof(part[0]); i++)
            hand.push_back(part[i]);

        const std::vector<Sounded> heard =
            playHand(plugins, synth, "counterpoint", body, hand, 1.0);

        for (size_t i = 0; i < heard.size(); i++)
            if (heard[i].note < 0 || heard[i].note > 127)
                fail("counterpoint: delivered note " +
                     std::to_string(heard[i].note) +
                     ", which is not a pitch");

        if (!heard.empty())
            fail("counterpoint: a root the scale had no consonance for "
                 "still put " + std::to_string(heard.size()) +
                 " event(s) out");
    }

    /* xform::echo, and a key pressed twice before it comes up. Two
       presses make two sets of repeats and only one release is ever
       coming, so the first set has to come down as the second goes up --
       or it never comes down at all. `pass' is off, so the count is the
       echoes' own. */
    {
        const std::string body =
            "chain e {\n"
            "    input midi;\n"
            "    stage r xform::echo { repeats = 2; time = 0.1 s;"
            "        decay = 0.9; shift = 0; pass = 0; };\n"
            "    sink { channel = 1; };\n"
            "};\n";

        std::vector<Touch> hand;
        const Touch part[] = {
            { 0.10, 60, 100, 0.0, true  },
            { 0.40, 60, 100, 0.0, true  },   /* again, without letting go */
            { 0.80, 60,   0, 0.0, false },
        };

        for (size_t i = 0; i < sizeof(part) / sizeof(part[0]); i++)
            hand.push_back(part[i]);

        const std::vector<Sounded> heard =
            playHand(plugins, synth, "echo", body, hand, 2.0);

        int on = 0;

        for (size_t i = 0; i < heard.size(); i++)
            if (heard[i].on)
                on++;

        if (on != 4)
            fail("echo: two presses at two repeats each is four echoes, "
                 "got " + std::to_string(on));
        else if (countOff(heard) != on)
            fail("echo: " + std::to_string(on) + " echoes went up and " +
                 std::to_string(countOff(heard)) +
                 " came down; the first press's repeats are stuck");
    }

    /* xform::chance is xform::form's bookkeeping with a die in front of
       it, so it is pinned by the rule rather than by a count: which notes
       a seeded gate keeps is its business, but an off it lets through for
       a press it dropped is nobody's. Only held ons are counted -- one
       carrying a duration releases itself downstream and never appears
       here as an off -- so the running balance for a pitch is the number
       of keys this stage is holding down, and it cannot go negative. */
    {
        const std::string body =
            "seed 7;\n"
            "chain d {\n"
            "    input midi;\n"
            "    stage g xform::chance { prob = 0.5; };\n"
            "    sink { channel = 1; };\n"
            "};\n";

        std::vector<Touch> hand;

        for (int i = 0; i < 8; i++)
        {
            const double t = 0.1 + i * 0.4;
            const Touch bar[] = {
                { t,        60, 90, 0.2, true  },  /* releases itself    */
                { t + 0.15, 60, 90, 0.0, true  },  /* a key held down    */
                { t + 0.30, 60,  0, 0.0, false },  /* and let go         */
            };

            for (size_t k = 0; k < sizeof(bar) / sizeof(bar[0]); k++)
                hand.push_back(bar[k]);
        }

        const std::vector<Sounded> heard =
            playHand(plugins, synth, "chance", body, hand, 4.0);

        if (heard.empty())
            fail("chance: a gate at even odds let nothing through in "
                 "twenty-four events; the piece is not playing");

        int holding = 0;

        for (size_t i = 0; i < heard.size(); i++)
        {
            if (heard[i].on)
            {
                if (heard[i].dur <= 0)
                    holding++;
            }
            else if (--holding < 0)
            {
                fail("chance: an off came through for a press that did "
                     "not, at " + std::to_string(heard[i].at) + " s");
                break;
            }
        }
    }

    /* Not a held note, but the same shape of mistake: a value that is not
       a pitch reaching a sink as one. docs/GEN_FORMAT.md lets a `.' into any
       note list and rests the whole idea on every ladder filtering what
       it is handed to 0..127. gen::life climbs a ladder and was the one
       that did not, so a rest in its scale played note -1 on row 0 and
       notes 11, 23, 35 above it -- a wrong pitch rather than a silence.
       Checked here rather than in a shipped piece because no shipped
       piece writes a rest into a life ladder, which is exactly why it
       went unnoticed. */
    if (plugins.find("life") == plugins.end())
        fail("module 'life' is missing; build the plugins first");
    else
    {
        const std::string body =
            "scale gapped \"C3 . E3 . G3\";\n"
            "chain b {\n"
            "    stage board gen::life {\n"
            "        board = \"............/"
            "............/............/....OOO...../"
            "............/............\";\n"
            "        width = 12; height = 6;\n"
            "        scatter = 0; trigger = 0; wrap = 1;\n"
            "        notes = gapped;\n"
            "        period = 0.1 s; hold = 0.05 s; vel = 84;\n"
            "    };\n"
            "    sink { channel = 1; };\n"
            "};\n";

        const std::vector<Heard> heard =
            playBody(plugins, synth, "life-rest", body, 4.0);

        if (heard.empty())
            fail("life: a blinker on a gapped ladder played nothing");

        for (size_t i = 0; i < heard.size(); i++)
            if (heard[i].note < 0 || heard[i].note > 127)
            {
                fail("life: a rest in the ladder played note " +
                     std::to_string(heard[i].note) +
                     ", which is not a pitch");
                break;
            }
    }
}

/* The corpus instinct, applied to .gen.
 *
 * Everything above builds its own files or leans on the one piece passed
 * in, so the other shipped pieces were gated by nothing at all: a param
 * renamed in a plugin, a unit tightened in the loader, a knob whose
 * metadata stopped being accepted, and fern.gen or loom.gen would have
 * quietly stopped loading with no test anywhere to say so. dspcheck has
 * swept dsp/ for exactly this reason since long before any of this.
 *
 * Loading is most of it, and one thing more: a piece that loads and then
 * says nothing is a piece with a typo in it, and the demos are meant to
 * be read as much as heard. So every piece with a generator in it has to
 * deliver something inside a minute of its own virtual time. A piece
 * whose chains are all `input midi' is exempt, because silence is
 * exactly what it should produce with nobody playing -- hands.gen is
 * that piece, and the exemption is why the check can be strict about
 * everything else.
 *
 * Replay determinism is not swept here: it needs a pinned seed and three
 * minutes, and one piece carrying that is enough.
 */
/* Every .gen beside the one the harness was handed, or nothing when
 * there is no directory to sweep, which is not a failure. Sorted so a
 * failure names the same file on every machine; the directory order is
 * the filesystem's business, not the test's. */
static std::vector<std::filesystem::path>
piecesBeside (const std::string &genFile)
{
    std::vector<std::filesystem::path> files;

    const std::filesystem::path dir =
        std::filesystem::path(genFile).parent_path();

    std::error_code ec;

    if (dir.empty() || !std::filesystem::is_directory(dir, ec))
        return files;

    for (const auto &e : std::filesystem::directory_iterator(dir, ec))
    {
        if (ec)
            break;

        if (e.path().extension() == ".gen")
            files.push_back(e.path());
    }

    std::sort(files.begin(), files.end());

    return files;
}

/* ---- the floor: rows, ducks and transpositions ------------------------ */

/* A chanarg off the tape. */
struct Knob
{
    double at;
    int    channel;
    double value;
};

static std::vector<Knob>
knobsOf (const std::string &tape)
{
    std::vector<Knob> out;
    std::istringstream lines(tape);
    std::string line;

    while (std::getline(lines, line))
    {
        std::istringstream f(line);
        std::string tag, name;
        Knob k;

        if ((f >> tag >> k.at >> k.channel >> name >> k.value) && tag == "C")
            out.push_back(k);
    }

    return out;
}

static std::vector<Knob>
turnBody (const std::map<std::string, thcPlugin *> &plugins, thSynth *synth,
          const char *what, const std::string &body, double seconds)
{
    std::vector<Knob> none;
    const std::string path = thUtil::tempFile("gencheck-floor-");

    if (path.empty())
    {
        fail(std::string("could not write the ") + what + " piece");
        return none;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;
    }

    clearChannels(synth);
    drainSynth();

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(path, &sched))
    {
        for (size_t k = 0; k < loader.errors().size(); k++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

        fail(std::string("the ") + what + " piece did not load");
        remove(path.c_str());
        return none;
    }

    std::vector<Knob> heard = knobsOf(render(sched, seconds, 0.02));

    remove(path.c_str());
    return heard;
}

/* gen::steps maps a row onto a range and holds on `_'; gen::pump dips a
 * knob on the beat and comes back; xform::transpose moves a note and its
 * release by the same amount. */
static void
checkFloor (const std::map<std::string, thcPlugin *> &plugins,
            thSynth *synth)
{
    {
        const char *need[] = { "steps", "pump", "transpose", "euclid", NULL };

        for (int i = 0; need[i] != NULL; i++)
            if (plugins.find(need[i]) == plugins.end())
            {
                fail(std::string("module '") + need[i] +
                     "' is missing; build the plugins first");
                return;
            }
    }

    /* "1 0 _ 0.5" over 10..20: 20 at 0, 10 at 0.25, nothing at 0.5, 15 at
       0.75, and the row round again at 1. */
    {
        std::vector<Knob> k = turnBody(plugins, synth, "steps",
            "instrument pad { dsp \"amb01.dsp\"; };\n"
            "chain c {\n"
            "  stage src gen::steps { values = \"1 0 _ 0.5\";"
            "    period = 0.25 s; min = 10; max = 20; };\n"
            "  sink { instrument = pad; chanarg = \"fmin\"; };\n"
            "};\n", 1.2);

        /* Three values a row -- the hold sends nothing -- at 0, 0.25 and
           0.75, and the row round again at 1.0: four inside 1.2 s. */
        if (k.size() != 4)
            fail("steps: a four-step row with one hold should send three "
                 "values a row, four inside 1.2 s; sent " +
                 std::to_string(k.size()));
        else if (!near(k[0].value, 20) || !near(k[1].value, 10) ||
                 !near(k[1].at, 0.25) || !near(k[2].value, 15) ||
                 !near(k[2].at, 0.75) || !near(k[3].at, 1.0) ||
                 !near(k[3].value, 20))
            fail("steps: the row did not map onto min..max in time");
    }

    /* A duck: the first value of a cycle is level * (1 - depth), the last
       is back at level, and the values never fall between. */
    {
        std::vector<Knob> k = turnBody(plugins, synth, "pump",
            "instrument pad { dsp \"amb01.dsp\"; };\n"
            "chain c {\n"
            "  stage src gen::pump { period = 0.5 s; depth = 0.5;"
            "    hold = 0.05 s; rise = 0.3 s; level = 40; steps = 10;"
            "    curve = 1; };\n"
            "  sink { instrument = pad; chanarg = \"amp\"; };\n"
            "};\n", 0.95);

        if (k.size() != 20)
            fail("pump: ten steps a cycle for two cycles should be twenty "
                 "values; got " + std::to_string(k.size()));
        else
        {
            if (!near(k[0].value, 20) || !near(k[9].value, 40) ||
                !near(k[10].value, 20) || !near(k[10].at, 0.5))
                fail("pump: a cycle should start at level * (1 - depth) "
                     "and end at level, then start again");

            for (size_t i = 1; i < 10; i++)
                if (k[i].value < k[i - 1].value - 1e-6)
                    fail("pump: the way back up went down");
        }
    }

    /* A transposition moves the note; one pushed off the keyboard is
       dropped rather than folded. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "transpose",
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"C4\"; period = 1 s; hold = 0.5 s; };\n"
            "  stage t xform::transpose { semitones = 7; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 1.5);

        if (h.size() != 2 || h[0].note != 67 || h[1].note != 67)
            fail("transpose: C4 up seven should be G4");

        h = playBody(plugins, synth, "transpose off the top",
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1;"
            "    notes = \"G9\"; period = 1 s; hold = 0.5 s; };\n"
            "  stage t xform::transpose { semitones = 12; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 1.5);

        if (!h.empty())
            fail("transpose: a note pushed off the keyboard should be "
                 "dropped, not folded");
    }
}


/* The arrangement's own lines, for the claim that an edit aimed
   elsewhere leaves them byte for byte as they were. */
static std::vector<std::string>
sectionLines (const std::string &text)
{
    std::vector<std::string> out;
    std::istringstream in(text);
    std::string line;

    while (std::getline(in, line))
        if (line.compare(0, 7, "section") == 0)
            out.push_back(line);

    return out;
}

/* ---- the arrangement (docs/GEN_FORMAT.md 5c) --------------------------------
 *
 * A section is the piece's shape written once, in the order it is played,
 * instead of an xform::form pattern under every chain. What is checked is
 * what it claims: which chains are heard when, that a level scales the
 * voice gain rather than velocity, that `section end' stops the
 * transport where it says, that a name no chain answers to is caught at
 * load, and that an editor's splices leave the arrangement's bytes alone.
 */
static void
checkSections (const std::map<std::string, thcPlugin *> &plugins,
               thSynth *synth)
{
    if (plugins.find("euclid") == plugins.end())
    {
        fail("module 'euclid' is missing; build the plugins first");
        return;
    }

    /* Two chains a beat apart at 120, four beats to a bar: one bar is two
       seconds and holds four notes of each. Three bars, each doing
       something different to them. */
    const std::string body =
        "tempo 120;\n"
        "meter 4;\n"
        "seed 5;\n"
        "section one   1 bars { snare = 0; };\n"
        "section two   1 bars { kick = 0; };\n"
        "section three 1 bars { kick = 0.5; snare = 0; };\n"
        "chain kick {\n"
        "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
        "    notes = \"C2\"; period = 1 beats; hold = 0.2 beats;\n"
        "    vel = 100; };\n"
        "  sink { channel = 1; };\n"
        "};\n"
        "chain snare {\n"
        "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
        "    notes = \"D2\"; period = 1 beats; hold = 0.2 beats;\n"
        "    vel = 80; };\n"
        "  sink { channel = 2; };\n"
        "};\n";

    {
        /* Just under three bars, so the fourth -- which is the first one
           round again -- is not half in the count. */
        std::vector<Heard> h = playBody(plugins, synth, "sections", body,
                                        5.9);
        size_t kick[3] = { 0, 0, 0 }, snare[3] = { 0, 0, 0 };
        bool levelOk = true;

        for (size_t i = 0; i < h.size(); i++)
        {
            const int bar = (int)(h[i].at / 2.0 + 1e-9);

            if (bar < 0 || bar > 2)
            {
                fail("sections: a note landed outside the three bars");
                continue;
            }

            if (h[i].channel == 0)
            {
                kick[bar]++;

                if (h[i].vel != 100 ||
                    !near(h[i].level, bar == 2 ? 0.5 : 1.0))
                    levelOk = false;
            }
            else
            {
                snare[bar]++;

                if (h[i].vel != 80 || !near(h[i].level, 1.0))
                    levelOk = false;
            }
        }

        if (kick[0] != 4 || kick[1] != 0 || kick[2] != 4)
            fail("sections: the kick should play the first bar, sit out "
                 "the second and come back for the third; heard " +
                 std::to_string(kick[0]) + "/" + std::to_string(kick[1]) +
                 "/" + std::to_string(kick[2]));

        if (snare[0] != 0 || snare[1] != 4 || snare[2] != 0)
            fail("sections: the snare should be heard in the second bar "
                 "only; heard " + std::to_string(snare[0]) + "/" +
                 std::to_string(snare[1]) + "/" +
                 std::to_string(snare[2]));

        if (!levelOk)
            fail("sections: a level of 0.5 should halve voice gain and "
                 "leave velocities unchanged");
    }

    /* The list cycles: the fourth bar is the first section again. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "sections cycle",
                                        body, 7.9);
        size_t kick = 0, snare = 0;

        for (size_t i = 0; i < h.size(); i++)
            if (h[i].at >= 6.0)
                (h[i].channel == 0 ? kick : snare)++;

        if (kick != 4 || snare != 0)
            fail("sections: the list should cycle, so the fourth bar is "
                 "the first section again");
    }

    /* `section end;': the piece stops itself where it says it does, and
       the transport says so. */
    {
        const std::string ends =
            "tempo 120;\n"
            "meter 4;\n"
            "section only 1 bars { };\n"
            "section end;\n"
            "chain kick {\n"
            "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
            "    notes = \"C2\"; period = 1 beats; hold = 0.2 beats;\n"
            "    vel = 100; };\n"
            "  sink { channel = 1; };\n"
            "};\n";

        const std::string path = thUtil::tempFile("gencheck-secend-");

        if (path.empty())
            fail("could not write the section-end piece");
        else
        {
            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << ends;
            }

            clearChannels(synth);
            drainSynth();

            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            if (!loader.load(path, &sched))
                fail("the section-end piece did not load");
            else
            {
                /* render() stops at the end of the piece as well as at
                   the time asked for; four seconds is twice the
                   arrangement. */
                std::vector<Heard> h = notesOf(render(sched, 4.0, 0.02));

                if (h.size() != 4)
                    fail("section end: one bar of four should deliver four "
                         "notes and then nothing; delivered " +
                         std::to_string(h.size()));

                if (sched.running())
                    fail("section end: the transport did not stop itself");

                if (sched.now() > 2.05)
                    fail("section end: the transport stopped at " +
                         std::to_string(sched.now()) + " s, not at the "
                         "end of the last section");
            }

            remove(path.c_str());
        }
    }

    /* The things a section can get wrong, each by name and line. */
    expectReject(plugins, synth, "section-no-unit",
        "section a 8 { };\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "write a unit");

    expectReject(plugins, synth, "section-no-such-chain",
        "section a 8 bars { nope = 0; };\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "not a chain in this piece");

    expectReject(plugins, synth, "late-meter",
        "section a 8 bars { };\nmeter 3;\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "before the first section");

    expectReject(plugins, synth, "after-section-end",
        "section a 8 bars { };\nsection end;\nsection b 8 bars { };\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "nothing comes after");

    expectReject(plugins, synth, "negative-level",
        "section a 8 bars { c = -1; };\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "cannot be negative");

    expectReject(plugins, synth, "duplicate-section",
        "section a 8 bars { };\nsection a 4 bars { };\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "already declared");

    /* And the editor, which does not write an arrangement and must
       therefore not disturb one. */
    {
        const std::string path = thUtil::tempFile("gencheck-secedit-");

        if (path.empty())
        {
            fail("could not write the section-editing piece");
            return;
        }

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << "# the arrangement, with a comment in it\n" << body;
        }

        const std::string before = slurp(path);
        std::string why;

        /* The panel reads past the arrangement to the chains under it. */
        thcGenEdit::Doc doc;

        editOk(thcGenEdit::describe(path, doc, why), why,
               "describe over sections");

        if (doc.chains.size() != 2 || doc.chains[0].name != "kick")
            fail("describe did not read past the arrangement to the "
                 "chains under it");

        editOk(thcGenEdit::setTempo(path, 140, why), why,
               "setTempo over sections");
        editOk(thcGenEdit::setParam(path, "kick", 0, "vel", "110", why),
               why, "setParam over sections");

        if (sectionLines(slurp(path)) != sectionLines(before))
            fail("an edit elsewhere in the file rewrote the arrangement");

        /* A chain a section names cannot quietly go. */
        if (thcGenEdit::removeChain(path, "kick", why) != thcGenEdit::REFUSED)
            fail("removing a chain the arrangement names was allowed");

        /* A rename takes the arrangement with it. */
        editOk(thcGenEdit::renameChain(path, "kick", "boom", why), why,
               "renameChain under sections");

        const std::string after = slurp(path);

        if (after.find("boom = 0.5") == std::string::npos ||
            after.find("kick") != std::string::npos)
            fail("a renamed chain left the arrangement naming the old one");

        if (after.find("# the arrangement, with a comment in it") ==
            std::string::npos)
            fail("editing over an arrangement lost a comment");

        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched))
        {
            for (size_t k = 0; k < loader.errors().size(); k++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

            fail("the edited arrangement no longer loads");
        }
        else if (sched.sections().size() != 3 || sched.endsAfterSections())
            fail("the edited arrangement did not read back as three "
                 "cycling sections");

        remove(path.c_str());
    }
}

/* ---- where the arrangement goes: loop, hold, cue ----------------------------
 *
 * The arrangement as a game drives it. `section loop' says where the list
 * goes round to, so an intro is heard once; `hold' is a section that waits;
 * a cue moves the piece to a section at the next grid line, from the API or
 * from a knob. What is checked is what each claims, bar by bar, and the one
 * thing a cue could quietly get wrong: notes a chain emitted before the cue
 * still obey it, because the gate is read when they are delivered.
 */

/* Loads `body', plays `seconds' of it, and calls `each' before every step:
   where a test moves a knob or cues a section, as a host would while the
   piece plays. The notes delivered, and the scheduler left as it ended. */
static std::vector<Heard>
playCued (const std::map<std::string, thcPlugin *> &plugins, thSynth *synth,
          const char *what, const std::string &body, double seconds,
          const std::function<void (thcScheduler &)> &each,
          double *endedAt = NULL, bool *stillRunning = NULL)
{
    std::vector<Heard> out;
    const std::string path = thUtil::tempFile("gencheck-cue-");

    if (path.empty())
    {
        fail(std::string("could not write the ") + what + " piece");
        return out;
    }

    {
        std::ofstream f(path.c_str(), std::ios::trunc);

        f << body;
    }

    clearChannels(synth);
    drainSynth();

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(path, &sched))
    {
        for (size_t k = 0; k < loader.errors().size(); k++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

        fail(std::string("the ") + what + " piece did not load");
        remove(path.c_str());
        return out;
    }

    long posted = 0;
    sigc::connection conn = sched.sigDelivered.connect(
        [&out, &posted](const thcEvent &ev)
        {
            posted++;

            if (ev.type != THC_EV_NOTE)
                return;

            Heard h;

            h.at = ev.at;
            h.channel = ev.channel;
            h.note = ev.u.note.note;
            h.vel = ev.u.note.velocity;
            h.dur = ev.u.note.duration;
            h.level = ev.u.note.level;
            h.aux[0] = h.aux[1] = h.aux[2] = h.aux[3] = 0;
            out.push_back(h);
        });

    sched.start();

    while (sched.now() < seconds && sched.running())
    {
        each(sched);
        sched.stepTransport(0.02);

        if (posted >= TH_COMMAND_QUEUE_SIZE / 4)
        {
            drainSynth();
            posted = 0;
        }
    }

    if (endedAt != NULL)
        *endedAt = sched.now();

    if (stillRunning != NULL)
        *stillRunning = sched.running();

    sched.stop();
    conn.disconnect();
    drainSynth();
    remove(path.c_str());

    return out;
}

/* Notes per two-second bar on one channel, for `bars' bars. */
static std::vector<int>
perBar (const std::vector<Heard> &h, int channel, int bars)
{
    std::vector<int> n(bars, 0);

    for (const Heard &x : h)
    {
        const int bar = (int)(x.at / 2.0 + 1e-9);

        if (x.channel == channel && bar >= 0 && bar < bars)
            n[bar]++;
    }

    return n;
}

static std::string
barsText (const std::vector<int> &n)
{
    std::string s;

    for (size_t i = 0; i < n.size(); i++)
        s += (i ? "/" : "") + std::to_string(n[i]);

    return s;
}

/* A section sets a knob as it begins, however it was reached: in order,
 * round a loop, again under a hold, cued -- and a rewind is the first
 * section's. Heard as the level xform::level reads off the knob, a bar at
 * a time; and written by the editor, with a hold, a loop and a cue. */
static void
checkSectionKnobs (const std::map<std::string, thcPlugin *> &plugins,
                   thSynth *synth)
{
    const std::string kick =
        "@lift = 0.5;\n"
        "chain kick {\n"
        "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
        "    notes = \"C2\"; period = 1 beats; hold = 0.2 beats;\n"
        "    vel = 100; };\n"
        "  stage up xform::level { gain = @lift; };\n"
        "  sink { channel = 1; };\n"
        "};\n";
    /* The level of each two-second bar's notes, all one value or -1. */
    const auto levels = [](const std::vector<Heard> &h, int bars)
    {
        std::string s;

        for (int bar = 0; bar < bars; bar++)
        {
            double v = -1;

            for (const Heard &x : h)
                if ((int)(x.at / 2.0 + 1e-9) == bar)
                    v = v < 0 || std::fabs(v - x.level) < 1e-6 ? x.level
                                                               : -2;

            char b[16];

            snprintf(b, sizeof b, "%s%g", bar ? "/" : "", v);
            s += b;
        }

        return s;
    };
    const auto nothing = [](thcScheduler &) { };

    {
        const std::vector<Heard> h = playCued(plugins, synth,
            "section knobs", "tempo 120;\nmeter 4;\n"
            "section intro 1 bars { @lift = 1; };\n"
            "section a     1 bars { @lift = 0.25; };\n"
            "section b     1 bars { };\n"
            "section loop a;\n" + kick, 9.9, nothing);

        if (levels(h, 5) != "1/0.25/0.25/0.25/0.25")
            fail("a section's knob should be set as it begins, and kept "
                 "through a section that does not set it: " +
                 levels(h, 5));
    }

    /* A seek hears what playing straight there does, on a chain that
       composes a phrase ahead: what it composed before a section set the
       knob plays as composed either way. */
    {
        const std::string ahead =
            "tempo 120;\nmeter 4;\n"
            "section a 1 bars { @lift = 0.25; };\n"
            "section b 1 bars { @lift = 1; };\n"
            "@lift = 0.5;\n"
            "chain line {\n"
            "  stage src gen::lsystem { axiom = \"F+F+F-F+F+F-F-F+F-F+F\";\n"
            "    rules = \"\"; depth = 0; notes = \"C4 D4 E4 G4 A4\";\n"
            "    step = 0.5 beats; hold = 0.4 beats; vel = 90; };\n"
            "  stage up xform::level { gain = @lift; };\n"
            "  sink { channel = 1; };\n"
            "};\n";
        const auto from = [](const std::vector<Heard> &h, double t)
        {
            std::string s;

            for (const Heard &x : h)
                if (x.at >= t)
                {
                    char b[64];

                    snprintf(b, sizeof b, "%.3f:%d:%g ", x.at, x.note,
                             x.level);
                    s += b;
                }

            return s;
        };
        bool sought = false;
        const std::vector<Heard> straight = playCued(plugins, synth,
            "section knobs straight", ahead, 7.9, nothing);
        const std::vector<Heard> jumped = playCued(plugins, synth,
            "section knobs sought", ahead, 7.9, [&sought](thcScheduler &s)
            {
                if (!sought)
                {
                    sought = true;
                    s.seek(5);
                }
            });

        if (from(straight, 5.5).empty() ||
            from(straight, 5.5) != from(jumped, 5.5))
            fail("a seek into a section that sets a knob should hear what "
                 "playing straight there does:\n  straight " +
                 from(straight, 5.5) + "\n  sought   " + from(jumped, 5.5));
    }

    /* b holds until it is cued on to c; a rewind is a's again. */
    {
        double rewound = -1;
        const std::vector<Heard> h = playCued(plugins, synth,
            "section knobs held", "tempo 120;\nmeter 4;\n" + kick +
            "section a 1 bars { @lift = 0.25; };\n"
            "section b 1 bars hold { @lift = 1; };\n"
            "section c 1 bars { @lift = 0.75; };\n",
            9.9, [&rewound](thcScheduler &s)
            {
                if (s.now() > 4.9 && s.now() < 4.93)
                    s.cueSection(2, 4);

                if (s.now() > 7.9)
                {
                    s.reset();
                    rewound = (*s.knob("lift"))[0];
                }
            });

        if (levels(h, 4) != "0.25/1/1/0.75" || rewound != 0.25f)
            fail("a held section's knob should stay, a cued one's be set, "
                 "and a rewind's be the first section's: " + levels(h, 4) +
                 ", rewound to " + std::to_string(rewound));
    }

    /* Written by the editor: the knob in a section, a hold, the loop and
       the cue, into a file that loads with all of them. */
    {
        const std::string path = thUtil::tempFile("gencheck-sknob-");
        std::string why;

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << "tempo 120;\nmeter 4;\n@go = 0;\n" << kick
                << "section a 1 bars { };\nsection b 1 bars { };\n";
        }

        editOk(thcGenEdit::setSectionLevel(path, "b", "@lift", 1, why), why,
               "a section's knob");
        editOk(thcGenEdit::addSection(path, "c", "2 bars", "b",
                                      { { "@lift", 0.75 } }, why), why,
               "a section copied with its knob");
        editOk(thcGenEdit::setSectionHold(path, "b", true, why), why,
               "setSectionHold");
        editOk(thcGenEdit::setSectionLoop(path, "b", why), why,
               "setSectionLoop");
        editOk(thcGenEdit::addCue(path, "go", "1 bars", why), why, "addCue");

        if (thcGenEdit::addCue(path, "lift", "1 bars", why) !=
            thcGenEdit::REFUSED)
            fail("a second cue knob was written, which does not load");

        int rewritten = 0;

        if (thcGenEdit::removeKnob(path, "lift", 0.5, rewritten, why) !=
            thcGenEdit::REFUSED)
            fail("a knob a section sets was removed from under it");

        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);
        thcGenLoader loader(plugins);
        const auto &secs = sched.sections();

        if (!loader.load(path, &sched))
            fail("the section knobs the editor wrote do not load: " +
                 (loader.errors().empty() ? std::string()
                                          : loader.errors()[0]));
        else if (secs.size() != 3 || secs[1].knobs.size() != 1 ||
                 secs[1].knobs[0].second != 1 || !secs[1].hold ||
                 secs[2].knobs.size() != 1 ||
                 secs[2].knobs[0].second != 0.75 || sched.loopsFrom() != 1)
            fail("the editor's section knobs, hold or loop did not read "
                 "back");

        editOk(thcGenEdit::setSectionHold(path, "b", false, why), why,
               "setSectionHold off");
        editOk(thcGenEdit::setSectionLevel(path, "c", "@lift", std::nan(""),
                                           why), why,
               "a section's knob taken out");
        editOk(thcGenEdit::setSectionLoop(path, "", why), why,
               "setSectionLoop out");

        thcScheduler again(synth);
        thcGenLoader reader(plugins);

        if (!reader.load(path, &again) || again.sections()[1].hold ||
            again.loopsFrom() != 0 || !again.sections()[2].knobs.empty())
            fail("a hold, a loop and a knob taken out are still there");

        remove(path.c_str());
    }
}

static void
checkCues (const std::map<std::string, thcPlugin *> &plugins,
           thSynth *synth)
{
    if (plugins.find("euclid") == plugins.end() ||
        plugins.find("lsystem") == plugins.end())
    {
        fail("modules 'euclid' and 'lsystem' are needed; build the plugins "
             "first");
        return;
    }

    /* At 120, four to the bar: a bar is two seconds and holds four of
       each. */
    const std::string chains =
        "chain kick {\n"
        "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
        "    notes = \"C2\"; period = 1 beats; hold = 0.2 beats;\n"
        "    vel = 100; };\n"
        "  sink { channel = 1; };\n"
        "};\n"
        "chain snare {\n"
        "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
        "    notes = \"D2\"; period = 1 beats; hold = 0.2 beats;\n"
        "    vel = 80; };\n"
        "  sink { channel = 2; };\n"
        "};\n";
    const auto nothing = [](thcScheduler &) { };

    /* `section loop a;': the intro once, then a and b round again. */
    {
        std::vector<Heard> h = playCued(plugins, synth, "section loop",
            "tempo 120;\nmeter 4;\n"
            "section intro 1 bars { snare = 0; };\n"
            "section a     1 bars { kick = 0; };\n"
            "section b     1 bars { snare = 0; kick = 0.5; };\n"
            "section loop a;\n" + chains, 9.9, nothing);
        const std::vector<int> k = perBar(h, 0, 5), s = perBar(h, 1, 5);

        if (barsText(k) != "4/0/4/0/4" || barsText(s) != "0/4/0/4/0")
            fail("section loop: the intro should be heard once and a and "
                 "b go round after it; kick " + barsText(k) + ", snare " +
                 barsText(s));
    }

    /* `hold': the section plays again until something moves it on, and
       a cue on a bar grid moves it at the next bar line -- not where the
       hand was. After the cued section the list runs as written, which
       here goes round to the hold again. */
    {
        bool cued = false;
        double landed = -1;
        std::vector<Heard> h = playCued(plugins, synth, "hold and cue",
            "tempo 120;\nmeter 4;\n"
            "section wait 1 bars hold { snare = 0; };\n"
            "section go   1 bars { kick = 0; };\n" + chains, 9.9,
            [&](thcScheduler &s)
            {
                if (!cued && s.now() >= 3.0)
                {
                    landed = s.cueSection(1, 4);
                    cued = true;
                }
            });
        const std::vector<int> k = perBar(h, 0, 5), s = perBar(h, 1, 5);

        if (barsText(k) != "4/4/0/4/4" || barsText(s) != "0/0/4/0/0")
            fail("hold and cue: two bars waiting, the cued bar, and back "
                 "to waiting; kick " + barsText(k) + ", snare " +
                 barsText(s));

        if (!near(landed, 4.0))
            fail("hold and cue: a cue at 3 s on a bar grid should land on "
                 "the bar line at 4 s, not " + std::to_string(landed));
    }

    /* A grid of 0 waits for the section playing to end. */
    {
        bool cued = false;
        std::vector<Heard> h = playCued(plugins, synth, "cue at the end",
            "tempo 120;\nmeter 4;\n"
            "section long 2 bars hold { snare = 0; };\n"
            "section next 1 bars { kick = 0; };\n" + chains, 7.9,
            [&](thcScheduler &s)
            {
                if (!cued && s.now() >= 1.0)
                {
                    s.cueSection(1, 0);
                    cued = true;
                }
            });
        const std::vector<int> s = perBar(h, 1, 4);

        if (barsText(s) != "0/0/4/0")
            fail("cue at the end: the two-bar section should finish before "
                 "the cued one; snare " + barsText(s));
    }

    /* The gate is read at delivery. A grammar emits its whole phrase at
       the top, two bars of it; the cue made a moment later still silences
       the second bar, which was emitted before anybody asked. */
    {
        bool cued = false;
        std::vector<Heard> h = playCued(plugins, synth, "cue after emission",
            "tempo 120;\nmeter 4;\n"
            "section play 1 bars hold { };\n"
            "section rest 1 bars { lead = 0; };\n"
            "chain lead {\n"
            "  stage src gen::lsystem { axiom = \"FFFFFFFF\"; rules = \"\";\n"
            "    depth = 0; notes = \"C4\"; step = 1 beats;\n"
            "    hold = 0.5 beats; vel = 90; };\n"
            "  sink { channel = 3; };\n"
            "};\n", 7.9,
            [&](thcScheduler &s)
            {
                if (!cued && s.now() >= 0.1)
                {
                    s.cueSection(1, 4);
                    cued = true;
                }
            });
        const std::vector<int> n = perBar(h, 2, 4);

        if (barsText(n) != "4/0/4/4")
            fail("cue after emission: the bar the cue lands on should be "
                 "silent though the phrase was written before it; heard " +
                 barsText(n));
    }

    /* `cue @act 1 bars;': the knob names the section, 1 the first, and
       0 names none. */
    {
        std::vector<Heard> h = playCued(plugins, synth, "cue knob",
            "tempo 120;\nmeter 4;\n"
            "@act = 0;\n"
            "section calm  1 bars hold { snare = 0; };\n"
            "section storm 1 bars hold { kick = 0; };\n"
            "cue @act 1 bars;\n" + chains, 11.9,
            [&](thcScheduler &s)
            {
                thArg *act = s.knob("act");

                if (act == NULL)
                    return;

                if (s.now() >= 1.0 && s.now() < 1.02)
                    act->setValue(2);
                else if (s.now() >= 5.0 && s.now() < 5.02)
                    act->setValue(1);
                else if (s.now() >= 7.0 && s.now() < 7.02)
                    act->setValue(0);
            });
        const std::vector<int> k = perBar(h, 0, 6);

        if (barsText(k) != "4/0/0/4/4/4")
            fail("cue knob: calm, storm from the next bar, calm again, and "
                 "a knob at 0 cueing nothing; kick " + barsText(k));
    }

    /* A piece that ends ends where the cues have taken it. */
    {
        bool cued = false, running = true;
        double ended = 0;
        std::vector<Heard> h = playCued(plugins, synth, "cue and end",
            "tempo 120;\nmeter 4;\n"
            "section a 1 bars { };\n"
            "section b 1 bars { };\n"
            "section end;\n" + chains, 20, [&](thcScheduler &s)
            {
                if (!cued && s.now() >= 3.0)
                {
                    s.cueSection(0, 4);
                    cued = true;
                }
            }, &ended, &running);

        if (running || ended < 7.9 || ended > 8.05)
            fail("cue and end: cued back to the top at the third bar, the "
                 "piece should end after four bars, not at " +
                 std::to_string(ended) + " s");
    }

    /* The scheduler's own account: spans as played, and a rewind takes
       the cues back. */
    {
        const std::string path = thUtil::tempFile("gencheck-cuespans-");

        {
            std::ofstream f(path.c_str(), std::ios::trunc);

            f << "tempo 120;\nmeter 4;\n"
                 "section intro 1 bars { };\n"
                 "section a     1 bars hold { };\n"
                 "section b     2 bars { };\n"
                 "section loop a;\n" << chains;
        }

        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);

        sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched))
            fail("the cue-spans piece did not load");
        else
        {
            if (sched.sectionAt(1) != 0 || sched.sectionAt(3) != 1 ||
                sched.sectionAt(31) != 1)
                fail("cue spans: the intro, then a holding for ever");

            if (!std::isinf(sched.arrangementEnd()))
                fail("cue spans: a piece that loops has no end");

            sched.start();

            while (sched.now() < 2.5)
                sched.stepTransport(0.02);

            const double at = sched.cueSection(2, 4);

            if (!near(at, 4.0) || sched.sectionAt(5) != 2 ||
                sched.sectionAt(8.5) != 1)
                fail("cue spans: b from 4 s for two bars, then round to a");

            std::vector<thcScheduler::SectionSpan> spans =
                sched.sectionSpans(10);
            std::string got;

            for (const auto &sp : spans)
                got += std::to_string(sp.section) + "@" +
                       std::to_string((int)std::lround(sp.start)) + " ";

            if (got != "0@0 1@2 2@4 1@8 ")
                fail("cue spans: expected 0@0 1@2 2@4 1@8, got " + got);

            sched.reset();

            if (sched.sectionAt(5) != 1)
                fail("cue spans: a rewind should take the cue back");

            /* A section behind a hold is still somewhere a click can
               reach. */
            sched.seekSection(2);

            /* A seek stops short of its target by a microsecond, so
               what is due there is heard. */
            if (std::fabs(sched.now() - 4.0) > 1e-5 ||
                sched.sectionAt(4.0) != 2)
                fail("seekSection: b should be reached through the hold, "
                     "at 4 s; got " + std::to_string(sched.now()));

            sched.stop();
            drainSynth();
        }

        remove(path.c_str());
    }

    /* The knob is read as the section it names. A nudge that names the
       same one cues nothing; a chain writing it cues the same on a seek as
       it did on the way through. */
    {
        const std::string path = thUtil::tempFile("gencheck-cueknob-");

        {
            std::ofstream f(path.c_str(), std::ios::trunc);

            f << "tempo 120;\nmeter 4;\n@act = 0;\n"
                 "section a 2 bars hold { };\n"
                 "section b 2 bars hold { };\n"
                 "cue @act 1 bars;\n"
                 "chain arr { stage s gen::steps { values = \"0 _ _ 1 _ _ _ _\";\n"
                 "    period = 2 beats; min = 0; max = 2; };\n"
                 "    sink { knob = @act; }; };\n" << chains;
        }

        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);

        sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);
        const auto spans = [&sched] (double until)
        {
            std::string got;

            for (const auto &sp : sched.sectionSpans(until))
                got += std::to_string(sp.section) + "@" +
                       std::to_string((int)std::lround(sp.start)) + " ";

            return got;
        };

        if (!loader.load(path, &sched))
            fail("the cue-knob piece did not load");
        else
        {
            sched.start();

            /* The chain writes 2 at three seconds: b from the bar line at
               four. A hand then nudges the knob to 1.6, which still names
               b, and nothing more is cued. */
            while (sched.now() < 4.5)
                sched.stepTransport(0.02);

            sched.knob("act")->setValue(1.6f);

            while (sched.now() < 7.9)
                sched.stepTransport(0.02);

            const std::string straight = spans(7.9);

            if (straight != "0@0 1@4 ")
                fail("cue knob: written to name b at three seconds and "
                     "nudged within it, expected 0@0 1@4, got " + straight);

            sched.seek(7.9);

            if (spans(7.9) != "0@0 1@4 ")
                fail("cue knob: a seek should cue as the chain did on the "
                     "way through; got " + spans(7.9));

            sched.stop();
            drainSynth();
        }

        remove(path.c_str());
    }

    /* Sections that do not hold. The knob naming the section the piece is
       in, or moving off it and back inside a bar, does not restart it;
       and a cue for the end of a section, made behind a cue still to
       land, waits for the end of the cued one. */
    {
        const std::string path = thUtil::tempFile("gencheck-cuesame-");

        {
            std::ofstream f(path.c_str(), std::ios::trunc);

            f << "tempo 120;\nmeter 4;\n@act = 0;\n"
                 "section a 8 bars { };\n"
                 "section b 8 bars { };\n"
                 "cue @act 1 bars;\n" << chains;
        }

        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);

        sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);
        const auto spans = [&sched] (double until)
        {
            std::string got;

            for (const auto &sp : sched.sectionSpans(until))
                got += std::to_string(sp.section) + "@" +
                       std::to_string((int)std::lround(sp.start)) + " ";

            return got;
        };

        if (!loader.load(path, &sched))
            fail("the cue-same piece did not load");
        else
        {
            const std::pair<double, float> moves[] = {
                { 1.0, 1 }, { 1.2, 2 }, { 1.5, 1 }, { 17, 2 } };

            sched.start();

            for (size_t m = 0; sched.now() < 20; )
            {
                if (m < 4 && sched.now() >= moves[m].first)
                    sched.knob("act")->setValue(moves[m++].second);

                sched.stepTransport(0.02);
            }

            if (spans(40) != "0@0 1@16 0@32 ")
                fail("cue same: a knob naming the section the piece is in "
                     "should cue nothing; got " + spans(40));

            sched.reset();
            sched.start();

            while (sched.now() < 1)
                sched.stepTransport(0.02);

            sched.cueSection(1, 4);
            sched.cueSection(0, 0);

            if (spans(20) != "0@0 1@2 0@18 ")
                fail("cue same: a cue for the end of the section, behind "
                     "one for b at 2 s, should wait for b's end; got " +
                     spans(20));

            sched.stop();
            drainSynth();
        }

        remove(path.c_str());
    }

    /* Exported, a cue a chain makes on the way is in the markers, and the
       piece runs to where the cue has taken its end: here a again from
       the second bar, then b, over at six seconds. */
    {
        const std::string path = thUtil::tempFile("gencheck-cueexport-");

        {
            std::ofstream f(path.c_str(), std::ios::trunc);

            f << "tempo 120;\nmeter 4;\n@act = 0;\n"
                 "section a 1 bars { };\n"
                 "section b 1 bars { };\n"
                 "section end;\n"
                 "cue @act 1 bars;\n"
                 "chain arr { stage s gen::steps { values = \"1 _ _ _ _ _ _ _\";\n"
                 "    period = 1 beats; min = 0; max = 1; };\n"
                 "    sink { knob = @act; }; };\n";
        }

        thcMidiExport::Options options;
        std::vector<uint8_t> bytes;
        std::string why, markers;
        double length = 0;

        if (!thcMidiExport::render(plugins, silentSynth, path, options, bytes,
                                   why, &length))
            fail("cue export: " + why);

        /* A marker is FF 06, a length and the name. */
        for (size_t i = 0; i + 3 < bytes.size(); i++)
            if (bytes[i] == 0xff && bytes[i + 1] == 0x06 &&
                bytes[i + 2] == 1)
                markers += (char)bytes[i + 3];

        if (markers != "aab" || std::fabs(length - 6.0) > 0.03)
            fail("cue export: expected markers aab over 6 s, got " +
                 markers + " over " + std::to_string(length));

        remove(path.c_str());
    }

    /* Three more claims, on one piece of holds: a glide within a bar cues
       only where it stops; a click on a section behind a hold gets there
       even when a chain cues on the way; and the arrangement as written
       ends where no cue has taken it. */
    {
        const std::string path = thUtil::tempFile("gencheck-cueglide-");

        {
            std::ofstream f(path.c_str(), std::ios::trunc);

            f << "tempo 120;\nmeter 4;\n@act = 0;\n"
                 "section a 1 bars hold { };\n"
                 "section b 1 bars hold { };\n"
                 "section c 1 bars hold { };\n"
                 "section d 1 bars { };\n"
                 "section end;\n"
                 "cue @act 1 bars;\n"
                 "chain arr { stage s gen::steps { values = \"0 1 _ _ _ _ _ _\";\n"
                 "    period = 1 beats; min = 0; max = 1; };\n"
                 "    sink { knob = @act; }; };\n" << chains;
        }

        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);

        sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched))
            fail("the cue-glide piece did not load");
        else
        {
            if (!std::isinf(sched.arrangementEnd(true)))
                fail("cue glide: a piece that waits in a hold has no end "
                     "as written");

            sched.start();

            /* The chain writes 1 at half a second, naming a; then a hand
               glides the knob through b and c to d inside the first bar. */
            const float glide[] = { 2, 2.5f, 3, 3.5f, 4 };

            for (size_t g = 0; sched.now() < 3.9; )
            {
                if (g < 5 && sched.now() >= 0.8 + g * 0.2)
                    sched.knob("act")->setValue(glide[g++]);

                sched.stepTransport(0.02);
            }

            std::string got;

            for (const auto &sp : sched.sectionSpans(3.9))
                got += std::to_string(sp.section) + "@" +
                       std::to_string((int)std::lround(sp.start)) + " ";

            if (got != "0@0 3@2 ")
                fail("cue glide: a glide through b and c to d inside one "
                     "bar should cue d alone; got " + got);

            if (!std::isfinite(sched.arrangementEnd()) ||
                !std::isinf(sched.arrangementEnd(true)))
                fail("cue glide: cued out of the holds, the piece ends; as "
                     "written, it still waits");

            /* c is behind two holds, and the chain cues a on the way. */
            sched.seekSection(2);

            if (std::fabs(sched.now() - 4.0) > 1e-5 ||
                sched.sectionAt(4.0) != 2)
                fail("seekSection: c should be reached past the holds and "
                     "the chain's cue, at 4 s; got section " +
                     std::to_string(sched.sectionAt(4.0)) + " at " +
                     std::to_string(sched.now()));

            sched.stop();
            drainSynth();
        }

        remove(path.c_str());
    }

    /* The things these can get wrong, each by name and line. */
    expectReject(plugins, synth, "loop-no-such-section",
        "section a 1 bars { };\nsection loop nowhere;\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "no section called nowhere");

    expectReject(plugins, synth, "loop-no-name",
        "section a 1 bars { };\nsection loop 8 bars { };\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "'section loop' wants the name");

    expectReject(plugins, synth, "after-section-loop",
        "section a 1 bars { };\nsection loop a;\nsection b 1 bars { };\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "the list is closed");

    expectReject(plugins, synth, "cue-no-such-knob",
        "section a 1 bars { };\ncue @nope 1 bars;\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "'@nope' is not a declared knob");

    expectReject(plugins, synth, "cue-twice",
        "@x = 0;\nsection a 1 bars { };\ncue @x 1 bars;\ncue @x 2 bars;\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "one already");

    expectReject(plugins, synth, "cue-in-seconds",
        "@x = 0;\nsection a 1 bars { };\ncue @x 2 s;\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "bars or beats");

    expectReject(plugins, synth, "cue-then-meter",
        "@x = 0;\ncue @x 1 bars;\nmeter 3;\nsection a 1 bars { };\n"
        "chain c { stage s gen::eno_line { }; sink { channel = 1; }; };",
        "before the first section, cue");

    /* And the editor: a hold section is still a section it can edit, and
       a rename or a removal cannot leave `section loop' naming nothing. */
    {
        const std::string path = thUtil::tempFile("gencheck-cueedit-");

        {
            std::ofstream f(path.c_str(), std::ios::trunc);

            f << "tempo 120;\nmeter 4;\n"
                 "section intro 1 bars { };\n"
                 "section a     2 bars hold { kick = 0; };\n"
                 "section loop a;\n" << chains;
        }

        std::string why;

        editOk(thcGenEdit::setSectionLength(path, "a", "4 bars", why), why,
               "setSectionLength on a hold section");
        editOk(thcGenEdit::renameSection(path, "a", "main", why), why,
               "renameSection of the loop's target");

        if (thcGenEdit::removeSection(path, "main", why) !=
            thcGenEdit::REFUSED)
            fail("removing the section 'section loop' names was allowed");

        editOk(thcGenEdit::addSection(path, "outro", "1 bars", "", {}, why),
               why, "addSection above section loop");

        const std::string text = slurp(path);

        if (text.find("section main") == std::string::npos ||
            text.find("4 bars hold { kick = 0; };") == std::string::npos)
            fail("the hold section was not renamed and resized in place");

        if (text.find("section loop main;") == std::string::npos)
            fail("a renamed section left 'section loop' naming the old "
                 "one");

        if (text.find("outro") == std::string::npos ||
            text.find("outro") > text.find("section loop"))
            fail("a new section should go above 'section loop', which "
                 "closes the list");

        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched))
            fail("the arrangement the editor wrote does not load");
        else if (sched.sections().size() != 3 ||
                 !sched.sections()[1].hold || sched.loopsFrom() != 1)
            fail("the arrangement the editor wrote lost its hold or its "
                 "loop");

        remove(path.c_str());
    }

    checkSectionKnobs(plugins, synth);
}

/* ---- xform::follow ---------------------------------------------------------
 *
 * A figure written once over the first root moves with the progression by
 * scale steps, so a D minor figure over Bb is a Bb major one; with the
 * chromatic default it is a transposition that follows a timeline. And
 * which root is under a note is read off the note's own time, so a
 * grammar that emits ahead is moved bar by bar.
 */
static void
checkFollow (const std::map<std::string, thcPlugin *> &plugins,
             thSynth *synth)
{
    if (plugins.find("follow") == plugins.end())
    {
        fail("module 'follow' is missing; build the plugins first");
        return;
    }

    const auto nothing = [](thcScheduler &) { };

    {
        std::vector<Heard> h = playCued(plugins, synth, "follow diatonic",
            "tempo 120;\n"
            "scale dmin \"D3 E3 F3 G3 A3 Bb3 C4\";\n"
            "chain c {\n"
            "  stage src gen::euclid { steps = 2; fills = 2; rotate = 0;\n"
            "    notes = \"D3 A3\"; period = 1 beats; hold = 0.2 beats; };\n"
            "  stage f xform::follow { roots = \"D3 Bb2\"; every = 4 beats;\n"
            "    scale = dmin; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 5.9, nothing);
        std::string got;

        for (const Heard &x : h)
            got += std::to_string(x.note) + " ";

        /* D A D A over D; Bb F Bb F over Bb; D A again. */
        if (got != "50 57 50 57 46 53 46 53 50 57 50 57 ")
            fail("follow: D A over D should be Bb F over Bb, by scale "
                 "steps; got " + got);
    }

    {
        std::vector<Heard> h = playCued(plugins, synth, "follow ahead",
            "tempo 120;\n"
            "chain c {\n"
            "  stage src gen::lsystem { axiom = \"FFFFFFFF\"; rules = \"\";\n"
            "    depth = 0; notes = \"E4\"; step = 1 beats;\n"
            "    hold = 0.5 beats; };\n"
            "  stage f xform::follow { roots = \"C4 D4\"; every = 4 beats; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 3.9, nothing);
        std::string got;

        for (const Heard &x : h)
            got += std::to_string(x.note) + " ";

        if (got != "64 64 64 64 66 66 66 66 ")
            fail("follow: a phrase emitted in one piece should still move "
                 "a tone at the second bar, chromatically by default; "
                 "got " + got);
    }

    /* A held key that the second root walks off the keyboard sounds
       nothing, and its release must not take the next press of that key
       down with it: releases go to presses in order, the dropped one
       included. */
    {
        const std::vector<Touch> hand = {
            { 1.2, 110, 90, 0.0, true  },   /* over C6: 134, dropped     */
            { 2.2, 110, 90, 0.0, true  },   /* over C4: sounds 110       */
            { 2.5, 110,  0, 0.0, false },   /* the dropped press's       */
            { 2.8, 110,  0, 0.0, false },   /* the sounding one's        */
        };
        std::string got;

        for (const Sounded &x : playHand(plugins, synth, "follow dropped",
                "chain c { input midi;\n"
                "  stage f xform::follow { roots = \"C4 C6\"; every = 1 s; };\n"
                "  sink { channel = 1; }; };\n", hand, 3.0))
            got += std::string(x.on ? "on " : "off ") +
                   std::to_string(x.note) + " at " +
                   std::to_string((int)std::lround(x.at * 10)) + "; ";

        if (got != "on 110 at 22; off 110 at 28; ")
            fail("follow: the dropped press's release took the sounding "
                 "one down; got " + got);
    }
}

/* A piece of grids as a host plays it: a pattern a section chooses, a
   seek into it, and an edit that builds a track again under a keyboard. */
static void
checkGridPlaying (const std::map<std::string, thcPlugin *> &plugins,
                  thSynth *synth)
{
    const std::string path = thUtil::tempFile("gencheck-grid-");
    const std::string next = thUtil::tempFile("gencheck-grid-");
    const auto write = [] (const std::string &to, const std::string &text)
    {
        std::ofstream out(to.c_str(), std::ios::trunc);

        out << text;
    };
    /* "beat note" for each note from `from' beats on, at 120. */
    const auto notes = [] (const std::string &tape, double from)
    {
        std::istringstream in(tape);
        std::string out, type;

        for (std::string line; std::getline(in, line); )
        {
            std::istringstream f(line);
            double at;
            int channel, note;

            if (f >> type >> at >> channel >> note && type == "N" &&
                at * 2 >= from - 1e-6)
            {
                char buf[32];

                snprintf(buf, sizeof(buf), "%g %d; ", at * 2, note);
                out += buf;
            }
        }

        return out;
    };

    write(path,
          "tempo 120;\n@pattern = 1;\n@pattern.min = 1;\n"
          "@pattern.max = 4;\n"
          "section a 1 bars { @pattern = 1; };\n"
          "section b 1 bars { @pattern = 2; };\n"
          "chain c {\n"
          "    stage g gen::grid { notes = \"C4\"; steps = 2; rows = 1;\n"
          "        cells = \"x.\"; cells2 = \".x\"; pattern = @pattern;\n"
          "        period = 1 beats; hold = 0.5 beats; };\n"
          "    sink { channel = 1; };\n"
          "};\n");

    {
        clearChannels(synth);

        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched))
        {
            fail("the grid arrangement did not load");
            return;
        }

        const std::string tape = render(sched, 4.0, 0.01);
        const std::string got = notes(tape, 0);
        const std::string want = "0 60; 2 60; 5 60; 7 60; ";

        if (got.compare(0, want.size(), want) != 0)
            fail("a section did not choose a grid's pattern from its first "
                 "step: " + got);

        clearChannels(synth);

        thcScheduler sought(synth);
        thcGenLoader again(plugins);

        if (!again.load(path, &sought))
            fail("the grid arrangement did not load again");
        else
        {
            sought.seek(2.5);

            const std::string from = notes(render(sought, 4.0, 0.01), 5);

            if (from.empty() || from != notes(tape, 5).substr(0, from.size()))
                fail("a seek into a grid's pattern played " + from +
                     "not " + notes(tape, 5));
        }
    }

    /* Edited mid-step: the track is built again, and is on the step and
       the beat it would have been on had the text always said so. */
    const std::string before =
        "tempo 120;\n"
        "chain c {\n"
        "    input midi;\n"
        "    stage g gen::grid { notes = \"C4 D4 E4 F4\"; steps = 4; "
        "rows = 4;\n"
        "        cells = \".../.../.../...\"; period = 1 beats; "
        "hold = 0.5 beats; };\n"
        "    sink { channel = 1; };\n"
        "};\n";
    std::string after = before;

    after.replace(after.find("\".../.../.../...\""),
                  strlen("\".../.../.../...\""),
                  "\"...x/..x./.x../x...\"");
    write(path, before);
    write(next, after);
    clearChannels(synth);

    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);
        std::vector<std::string> errors;

        if (!loader.load(path, &sched))
            fail("the keyboard grid did not load");
        else
        {
            render(sched, 2.75, 0.01);

            if (!thcGenDiff::apply(sched, plugins, path, next, {}, errors))
                fail("the keyboard grid's edit did not apply");

            /* Beat 5.5 now: beat 6 is step 2, the third row up. */
            const std::string got = notes(render(sched, 3.75, 0.01), 0);
            const std::string want = "6 64; 7 65; ";

            if (got.compare(0, want.size(), want) != 0)
                fail("an edit under a keyboard moved a grid off the beat: " +
                     got);
        }
    }

    clearChannels(synth);
    drainSynth();
    std::filesystem::remove(path);
    std::filesystem::remove(next);
}

/* The live mute and solo (thcScheduler::setMuted, setSoloed), set
 * mid-piece the way the canvas's buttons set them: a solo silences every
 * chain not soloed, a mute wins over a solo on the same chain, clearing
 * both brings everything back -- and a key held on an `input midi' chain
 * that is muted before it is let go still gets its note-off. */
static void
checkMuteSolo (const std::map<std::string, thcPlugin *> &plugins,
               thSynth *synth)
{
    if (plugins.find("euclid") == plugins.end())
    {
        fail("module 'euclid' is missing; build the plugins first");
        return;
    }

    const std::string path = thUtil::tempFile("gencheck-mute-");

    if (path.empty())
    {
        fail("could not write the mute piece");
        return;
    }

    /* Four notes a second on each of two channels, and a third chain
       that is only a key. */
    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << "seed 5;\n"
               "chain kick {\n"
               "  stage src gen::euclid { steps = 4; fills = 4; "
               "rotate = 0;\n"
               "    notes = \"C2\"; period = 0.25 s; hold = 0.1 s;\n"
               "    vel = 100; };\n"
               "  sink { channel = 1; };\n"
               "};\n"
               "chain snare {\n"
               "  stage src gen::euclid { steps = 4; fills = 4; "
               "rotate = 0;\n"
               "    notes = \"D2\"; period = 0.25 s; hold = 0.1 s;\n"
               "    vel = 80; };\n"
               "  sink { channel = 2; };\n"
               "};\n"
               "chain keys {\n"
               "  input midi;\n"
               "  sink { channel = 3; };\n"
               "};\n";
    }

    clearChannels(synth);
    drainSynth();

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(path, &sched))
    {
        for (size_t k = 0; k < loader.errors().size(); k++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

        fail("the mute piece did not load");
        remove(path.c_str());
        return;
    }

    remove(path.c_str());

    /* Per second of the piece, how many notes each channel delivered,
       and whether the key's off arrived. */
    int heard[5][2] = {};
    bool keyOn = false, keyOff = false;

    sigc::connection conn = sched.sigDelivered.connect(
        [&](const thcEvent &ev)
        {
            const int sec = (int)ev.at;

            if (ev.type == THC_EV_NOTE && ev.channel < 2 && sec >= 0 &&
                sec < 5)
                heard[sec][ev.channel]++;

            if (ev.channel == 2 && ev.type == THC_EV_NOTE)
                keyOn = true;

            /* Before the stop, whose flush would release it anyway. */
            if (ev.channel == 2 && ev.type == THC_EV_NOTEOFF &&
                ev.at < 1.0)
                keyOff = true;
        });

    auto key = [&sched](thcEventType type)
    {
        thcEvent ev = {};

        ev.type = type;
        ev.at = sched.now();
        ev.channel = 2;
        ev.u.note.note = 60;
        ev.u.note.velocity = 100;
        ev.u.note.level = 1;
        sched.injectMidiEvent(ev);
    };

    sched.start();

    /* Second 0 as written; 1, the snare soloed; 2, the kick muted and
       the solo gone; 3, the kick soloed as well as muted; 4, both
       cleared. Each change is made one step short of its second: the
       step that reaches a whole second runs the stage due on it, so a
       change made after that step would miss the second's first note. */
    for (int step = 0; step < 250; step++)
    {
        if (step == 49)
            sched.setSoloed(1, true);

        if (step == 99)
        {
            sched.setSoloed(1, false);
            sched.setMuted(0, true);
        }

        if (step == 149)
            sched.setSoloed(0, true);

        if (step == 199)
        {
            sched.setMuted(0, false);
            sched.setSoloed(0, false);
        }

        /* The key: down while the chain is heard, muted, then up. */
        if (step == 10)
            key(THC_EV_NOTE);

        if (step == 20)
            sched.setMuted(2, true);

        if (step == 30)
            key(THC_EV_NOTEOFF);

        sched.stepTransport(0.02);
    }

    sched.stop();
    conn.disconnect();
    drainSynth();

    const int want[5][2] = {
        { 4, 4 },   /* as written                                      */
        { 0, 4 },   /* the snare soloed                                */
        { 0, 4 },   /* the kick muted                                  */
        { 0, 0 },   /* the kick soloed and muted: the only solo, mute  */
        { 4, 4 },   /* both cleared                                    */
    };

    for (int sec = 0; sec < 5; sec++)
        if (heard[sec][0] != want[sec][0] || heard[sec][1] != want[sec][1])
            fail("mute/solo: second " + std::to_string(sec) +
                 " should deliver " + std::to_string(want[sec][0]) +
                 " kicks and " + std::to_string(want[sec][1]) +
                 " snares; heard " + std::to_string(heard[sec][0]) +
                 " and " + std::to_string(heard[sec][1]));

    if (!keyOn)
        fail("mute/solo: the key was never delivered");
    else if (!keyOff)
        fail("mute/solo: a key held on a chain muted before it was let go "
             "lost its note-off");
}

/* Which chain made an event, and when each stage last did something:
 * what the composer view flashes and the roll colors by. Two chains on
 * one channel, told apart only by pitch, so the channel cannot be what
 * answers. */
static void
checkChainIdentity (const std::map<std::string, thcPlugin *> &plugins,
                    thSynth *synth)
{
    if (plugins.find("euclid") == plugins.end())
    {
        fail("module 'euclid' is missing; build the plugins first");
        return;
    }

    const std::string path = thUtil::tempFile("gencheck-who-");

    if (path.empty())
    {
        fail("could not write the chain identity piece");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << "seed 5;\n"
               "chain low {\n"
               "  stage src gen::euclid { steps = 4; fills = 4; "
               "rotate = 0;\n"
               "    notes = \"C2\"; period = 0.25 s; hold = 0.1 s;\n"
               "    vel = 100; };\n"
               "  stage up xform::transpose { semitones = 0; };\n"
               "  sink { channel = 1; };\n"
               "};\n"
               "chain high {\n"
               "  stage src gen::euclid { steps = 4; fills = 4; "
               "rotate = 0;\n"
               "    notes = \"D4\"; period = 0.25 s; hold = 0.1 s;\n"
               "    vel = 80; ahead = 1; };\n"
               "  sink { channel = 1; };\n"
               "};\n";
    }

    clearChannels(synth);
    drainSynth();

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(path, &sched))
    {
        for (size_t k = 0; k < loader.errors().size(); k++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

        fail("the chain identity piece did not load");
        remove(path.c_str());
        return;
    }

    remove(path.c_str());

    int right = 0, wrong = 0;

    sigc::connection conn = sched.sigDelivered.connect(
        [&](const thcEvent &ev)
        {
            if (ev.type != THC_EV_NOTE)
                return;

            const int want = ev.u.note.note < 50 ? 0 : 1;

            (sched.deliveringChain() == want ? right : wrong)++;
        });

    int pendingRight = 0, pendingWrong = 0;

    sched.start();

    for (int step = 0; step < 100; step++)
    {
        if (step == 50)
            sched.setMuted(1, true);

        sched.stepTransport(0.02);

        const std::vector<thcEvent> &pending = sched.peekPending();
        const std::vector<int> &chains = sched.peekPendingChains();

        for (size_t i = 0; i < pending.size() && i < chains.size(); i++)
            if (pending[i].type == THC_EV_NOTE)
                (chains[i] == (pending[i].u.note.note < 50 ? 0 : 1)
                     ? pendingRight : pendingWrong)++;
    }

    const thcChain *low = sched.chain(0), *high = sched.chain(1);
    const double now = sched.now();

    sched.stop();
    conn.disconnect();
    drainSynth();

    if (right == 0 || wrong != 0)
        fail("chain identity: " + std::to_string(wrong) + " of " +
             std::to_string(right + wrong) + " delivered notes named the "
             "wrong chain");

    /* `ahead = 1' keeps a cycle of the second chain's notes pending. */
    if (pendingRight == 0 || pendingWrong != 0)
        fail("chain identity: " + std::to_string(pendingWrong) + " of " +
             std::to_string(pendingRight + pendingWrong) + " pending "
             "notes named the wrong chain");

    if (low == NULL || high == NULL || low->stages.size() != 2)
        fail("chain identity: the piece's chains are not what was written");
    else
    {
        if (!(low->stages[0]->lastOut > now - 0.3) ||
            !(low->stages[1]->lastIn > now - 0.3) ||
            !(low->stages[1]->lastOut > now - 0.3))
            fail("chain identity: a stage's activity times did not follow "
                 "what it emitted");

        if (!(low->lastHeard[0] > now - 0.3))
            fail("chain identity: a playing chain was not marked heard");

        if (!(high->lastHeard[0] < 2.1) || !(high->lastGated[0] > now - 0.3))
            fail("chain identity: a muted chain was marked heard, or its "
                 "drops were not marked");

        /* A rewind forgets them, or the replay would light where the
           last run did. */
        sched.reset();

        if (low->lastHeard[0] != -1 || low->stages[0]->lastOut != -1 ||
            high->lastGated[0] != -1)
            fail("chain identity: a rewind kept the activity times");
    }
}

/* The session grid's model of a piece: what it reads -- the sections in
 * order with their lengths as written, the playing and cued ones, a row
 * per chain then per knob, written cells and not -- what it refuses, and
 * what it writes, read back. A toggle turns a cell off and back to the
 * level it had, remembered across builds.
 */
static void
checkSessionModel (void)
{
    const std::string path = thUtil::tempFile("gencheck-session-");

    if (path.empty())
    {
        fail("could not write the session piece");
        return;
    }

    auto write = [&path] (const std::string &text)
    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << text;
    };
    const std::string chains =
        "chain kick {\n"
        "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
        "    notes = \"C2\"; period = 1 beats; hold = 0.2 beats;\n"
        "    vel = 100; };\n"
        "  sink { channel = 1; };\n"
        "};\n"
        "chain conductor {\n"
        "  stage src gen::euclid { steps = 4; fills = 1; rotate = 0;\n"
        "    notes = \"C2\"; period = 1 beats; hold = 0.2 beats;\n"
        "    vel = 100; };\n"
        "  sink { knob = @act; };\n"
        "};\n";
    const std::string sections =
        "section intro 2 bars { kick = 0.75; @kick = 0.25; };\n"
        "section verse 8 beats hold { };\n"
        "section end;\n";

    write("tempo 120;\n@kick = 0.5;\n@act = 1;\n" + sections + chains);

    SessionModel model;
    thSession grid;
    std::string why, warn;

    if (!model.build(path, 1, 0, grid, why))
    {
        fail("session model: the piece did not read: " + why);
        remove(path.c_str());
        return;
    }

    std::string seen;

    for (const auto &c : grid.columns)
        seen += c.name + "/" + c.length + (c.hold ? "/hold" : "") +
                (c.playing ? "/playing" : "") + (c.cued ? "/cued" : "") + " ";

    for (const auto &r : grid.rows)
    {
        seen += "| " + std::string(r.knob ? "@" : "") + r.name +
                (r.notes ? " notes" : "") + (r.cues ? " cues" : "");

        for (const auto &cell : r.cells)
            seen += cell.written ? " " + std::to_string(cell.value).substr(0, 4)
                                 : " -";
    }

    const std::string want =
        "intro/2 bars/cued verse/8 beats/hold/playing | kick notes 0.75 -"
        "| conductor - -| @kick 0.25 -| @act - -";

    if (seen != want || grid.ending != thSession::ENDS)
    {
        fail("session model: read as\n  " + seen + "\nnot\n  " + want);
        remove(path.c_str());
        return;
    }

    /* Edits, each read back. */
    auto made = [&] (thSessionEdit e)
    {
        return model.propose(e, why, warn) &&
               model.apply(path, e, why) == thcGenEdit::OK &&
               model.build(path, -1, -1, grid, why) &&
               grid.rows.size() == 4 && grid.columns.size() >= 2;
    };
    thSessionEdit e;

    e.kind = thSessionEdit::LEVEL;
    e.section = "verse";
    e.row = "kick";
    e.value = 0.5;

    const bool level = made(e) && grid.rows[0].cells[1].written &&
                       grid.rows[0].cells[1].value == 0.5;

    /* The knob, though a chain shares its name. */
    e.row = "@kick";
    e.section = "intro";
    e.set = false;

    const bool cleared = made(e) && !grid.rows[2].cells[0].written &&
                         grid.rows[0].cells[0].value == 0.75;

    e = thSessionEdit();
    e.kind = thSessionEdit::DUPLICATE;
    e.section = "verse";
    e.name = "chorus";

    const bool copied = made(e) && grid.columns.size() == 3 &&
                        grid.columns[2].name == "chorus" &&
                        grid.columns[2].hold;

    e = thSessionEdit();
    e.kind = thSessionEdit::MOVE;
    e.section = "chorus";

    const bool moved = made(e) && grid.columns[0].name == "chorus";

    /* Round from the first, from an end and from a loop. */
    e = thSessionEdit();
    e.kind = thSessionEdit::LOOP;

    const bool cycles = made(e) && grid.ending == thSession::CYCLES;

    e.section = "verse";

    const bool looped = made(e) && grid.ending == thSession::LOOPS &&
                        grid.loopTo == "verse";

    e.section = "";

    const bool unlooped = made(e) && grid.ending == thSession::CYCLES;

    if (!level || !cleared || !copied || !moved || !cycles || !looped ||
        !unlooped)
        fail("session model: an edit did not read back as made: level " +
             std::to_string(level) + ", cleared " + std::to_string(cleared) +
             ", copied " + std::to_string(copied) + ", moved " +
             std::to_string(moved) + ", cycles " + std::to_string(cycles) +
             ", looped " + std::to_string(looped) + ", unlooped " +
             std::to_string(unlooped) + ": " + why + "\n" + slurp(path));

    /* A cell clicked off and on again comes back at 0.75, after a build
       between; an unwritten one goes off, and one off with nothing
       remembered comes on at 1. */
    thSessionEdit off = model.toggle("intro", "kick");
    const bool turnedOff = off.value == 0 && made(off);
    thSessionEdit on = model.toggle("intro", "kick");
    thSessionEdit fresh = model.toggle("chorus", "conductor");
    SessionModel other;

    other.build(path, -1, -1, grid, why);

    thSessionEdit forgot = other.toggle("intro", "kick");

    if (!turnedOff || on.value != 0.75 || fresh.value != 0 ||
        forgot.value != 1)
        fail("session model: toggled, intro's kick went " +
             std::to_string(off.value) + " then " + std::to_string(on.value) +
             ", chorus's conductor to " + std::to_string(fresh.value) +
             ", and with nothing remembered to " +
             std::to_string(forgot.value));

    /* Refused: a level below 0, a section not there; with a cue, any
       reordering -- and muting the chain that writes the cue's knob is
       said first. */
    thSessionEdit bad;

    bad.kind = thSessionEdit::LEVEL;
    bad.section = "intro";
    bad.row = "kick";
    bad.value = -1;

    const bool negative = !model.propose(bad, why, warn);

    bad.section = "nowhere";
    bad.value = 1;

    const bool missing = !model.propose(bad, why, warn);

    write("tempo 120;\n@kick = 0.5;\n@act = 1;\n" + sections + chains +
          "cue @act 1 bars;\n");
    model.build(path, -1, -1, grid, why);

    thSessionEdit reorder;

    reorder.kind = thSessionEdit::MOVE;
    reorder.section = "verse";

    const bool cueRefused = !model.propose(reorder, why, warn) &&
                            why.find("@act") != std::string::npos;

    thSessionEdit mute;

    mute.kind = thSessionEdit::LEVEL;
    mute.section = "intro";
    mute.row = "conductor";
    mute.value = 0;

    const bool warned = model.propose(mute, why, warn) &&
                        warn.find("@act") != std::string::npos &&
                        grid.rows[1].cues;

    if (!negative || !missing || !cueRefused || !warned)
        fail("session model: refused a negative level " +
             std::to_string(negative) + ", a missing section " +
             std::to_string(missing) + ", a reorder under a cue " +
             std::to_string(cueRefused) + ", warned of muting the cue's " +
             "chain " + std::to_string(warned));

    /* Drift on a knob, for the rings with none: the one with an amount of
       its own keeps it, and a knob of that name is another's. */
    const auto ring = [] (const std::string &name, const std::string &drift)
    {
        return "chain " + name + " { stage r gen::euclid { steps = 4;" +
               drift + " }; sink { channel = 1; }; };\n";
    };
    thSessionEdit drift;

    drift.kind = thSessionEdit::DRIFT;
    write("@drift = 0.5;\n" + ring("bare", "") + ring("none", " drift = -0.0;") +
          ring("own", " drift = 0.25;"));

    const bool offered = model.build(path, -1, -1, grid, why) &&
                         grid.stillRings && model.propose(drift, why, warn) &&
                         model.apply(path, drift, why) == thcGenEdit::OK &&
                         model.build(path, -1, -1, grid, why);
    const std::string text = slurp(path);
    const auto has = [&text] (const std::string &line)
    { return text.find(line) != std::string::npos; };

    if (!offered || !has("@drift = 0.5;") || !has("@drift2 = 0;") ||
        text.find("drift = @drift2;") == text.rfind("drift = @drift2;") ||
        !has("drift = 0.25;") || has("drift = -0.0;"))
        fail("session model: two rings of three given a knob for drift: " +
             why + "\n" + text);

    /* All or nothing: refused once it has begun, the piece is as it was and
       nothing is left beside it. */
    write(ring("bare", ""));
    model.build(path, -1, -1, grid, why);

    const std::string before = slurp(path), copy = path + ".drift-tmp",
                      blocked = copy + ".gen-edit-tmp";

    std::filesystem::create_directory(blocked);

    const bool refused = model.apply(path, drift, why) != thcGenEdit::OK;

    std::filesystem::remove(blocked);

    if (!refused || slurp(path) != before || std::filesystem::exists(copy))
        fail("session model: a knob for drift half written: refused " +
             std::to_string(refused) + "\n" + slurp(path));

    model.apply(path, drift, why);
    model.build(path, -1, -1, grid, why);

    /* Once, not where another ring is on a knob, and not for a piece with no
       ring. */
    const bool twice = model.propose(drift, why, warn);

    write("@loose = 0.5;\n" + ring("bare", "") + ring("on", " drift = @loose;"));
    model.build(path, -1, -1, grid, why);

    const bool beside = model.propose(drift, why, warn);

    write("chain c { stage s gen::eno_line { notes = \"C4\"; };"
          " sink { channel = 1; }; };\n");
    model.build(path, -1, -1, grid, why);

    if (twice || beside || model.propose(drift, why, warn) || why.empty())
        fail("session model: a knob for drift offered again, or with no "
             "ring to drift");

    remove(path.c_str());
}

/* Sections edited while a piece plays, and cued by a person.
 *
 * A live edit keeps the piece where it is: in a held section on its
 * third pass, taking the hold off would put it two sections on if the
 * list were walked again from the top, and removing the section playing
 * hands its place to the one that now stands there. A person's cue
 * (cueInstead) replaces the one pending, and asking for the section
 * playing takes it back; cuedSection says which is coming. And a
 * section's knob value set and cleared in place.
 */
static void
checkSectionsLive (const std::map<std::string, thcPlugin *> &plugins,
                   thSynth *synth)
{
    const std::string chains =
        "chain kick {\n"
        "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
        "    notes = \"C2\"; period = 1 beats; hold = 0.2 beats;\n"
        "    vel = 100; };\n"
        "  sink { channel = 1; };\n"
        "};\n";
    const std::string head = "tempo 120;\n@k = 0.5;\n@j = 0.5;\n";
    const std::string held =
        "section a 1 bars { };\n"
        "section b 1 bars hold { };\n"
        "section c 1 bars { };\n";
    auto playedTo = [&] (thcScheduler &sched, double seconds,
                         const std::string &sections)
    {
        thcGenLoader loader(plugins);

        clearChannels(synth);
        sched.setAuditionSynchronous(true);

        if (!loader.loadText(head + sections + chains, "live.gen", &sched))
            return false;

        sched.start();

        for (int step = 1; step <= (int)(seconds / 0.02 + 0.5); step++)
            sched.stepTransportAt(0.02, 1000000000 + (int64_t)step * 20000);

        return true;
    };
    auto edited = [&] (thcScheduler &sched, const std::string &sections)
    {
        thcScheduler next(synth);
        thcGenLoader edit(plugins);
        std::string why;

        sched.prepareEdit(next, {});
        return edit.loadText(head + sections + chains, "live.gen", &next) &&
               sched.adopt(next, thcScheduler::EditPlan(), why);
    };
    const struct
    {
        const char *what;
        std::string sections;
        const char *playing;        /* after the edit, at 7 s */
    } EDITS[] = {
        { "the hold taken off the section playing",
          "section a 1 bars { };\nsection b 1 bars { };\n"
          "section c 1 bars { };\n", "b" },
        { "a section added before it",
          "section x 1 beats { };\n" + held, "b" },
        { "the section playing taken out",
          "section a 1 bars { };\nsection c 2 bars { };\n", "c" },
    };

    /* A bar is 2 s: a 0-2, then b held from 2, its third pass 6-8. */
    for (const auto &e : EDITS)
    {
        thcScheduler sched(synth);
        thcScheduler::SectionSpan span;

        if (!playedTo(sched, 7, held) || !edited(sched, e.sections))
        {
            fail(std::string("sections live: ") + e.what + " did not apply");
            continue;
        }

        const bool found = sched.sectionSpanAt(sched.now(), span);
        const std::string at = found
            ? sched.sections()[span.section].name : "nothing";

        if (at != e.playing || std::fabs(span.start - 6) > 1e-6)
            fail(std::string("sections live: after ") + e.what +
                 ", 7 s is in " + at + " from " + std::to_string(span.start) +
                 " s, not " + e.playing + " from 6 s");
        sched.stop();
    }

    thcScheduler sched(synth);

    if (!playedTo(sched, 0.5, "section a 1 bars { };\nsection b 1 bars { };\n"
                              "section c 1 bars { };\nsection d 1 bars { };\n"))
    {
        fail("sections live: the piece did not load");
        return;
    }

    /* In a: c then d leaves d; b, which comes next anyway, and a, which
       is playing, each only take back what is cued. */
    std::string cued;

    for (size_t s : { 2, 3, 1, 3, 0 })
    {
        sched.cueInstead(s, 0);
        cued += std::to_string(sched.cuedSection()) + " ";
    }

    if (cued != "2 3 -1 3 -1 ")
        fail("sections live: a person's cues of c, d, b, d and a left " +
             cued + "cued, not 2 3 -1 3 -1");

    /* A knob value given to b before it begins is what b sets it to. */
    const bool set = sched.setSectionKnob(1, "k", 0.75, true) &&
                     sched.setSectionKnob(2, "k", 0.25, true) &&
                     sched.setSectionKnob(2, "k", 0, false) &&
                     !sched.setSectionKnob(1, "nope", 1, true);

    for (int step = 1; step <= 100; step++)
        sched.stepTransportAt(0.02, 2000000000 + (int64_t)step * 20000);

    const float k = (*sched.knob("k"))[0];

    if (!set || k != 0.75f || !sched.sections()[2].knobs.empty())
        fail("sections live: b set to give @k 0.75 left it at " +
             std::to_string(k) + (set ? "" : ", and an edit was refused"));
    sched.stop();

    /* A value given to one knob of the section playing is heard, and
       leaves where the section's other knobs have got to since. */
    thcScheduler two(synth);

    if (!playedTo(two, 0.5, "section a 4 bars { @k = 1; @j = 2; };\n"))
    {
        fail("sections live: the piece with two knobs did not load");
        return;
    }

    two.knob("j")->setValue(3);
    two.setSectionKnob(0, "k", 0.25, true);
    two.stepTransportAt(0.02, 3000000000);

    const float k2 = (*two.knob("k"))[0], j2 = (*two.knob("j"))[0];

    if (k2 != 0.25f || j2 != 3)
        fail("sections live: @k set to 0.25 as its section plays, @j moved "
             "to 3, left them at " + std::to_string(k2) + " and " +
             std::to_string(j2));
    two.stop();
}

/* Sections moved, copied, added, taken out and the list's end changed at
 * random, from a piece with a held section, one setting a knob, a comment
 * inside one and `section end;' -- after every edit the file read back
 * (thcGenEdit::sections) and loaded (the scheduler's sections) agree with
 * a model of what was done, in order and in what each section holds. And
 * what each new edit writes, once each.
 */
static void
checkSectionOrder (const std::map<std::string, thcPlugin *> &plugins,
                   thSynth *synth)
{
    const std::string path = thUtil::tempFile("gencheck-order-");

    if (path.empty())
    {
        fail("could not write the section-order piece");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << "tempo 120;\n"
               "@k = 0.5;\n"
               "section a 1 bars { kick = 0; };\n"
               "section b 2 bars hold {\n"
               "    # the quiet one\n"
               "    snare = 0.5;\n"
               "};\n"
               "section c 4 beats { @k = 0.25; };\n"
               "section end;\n"
               "chain kick {\n"
               "  stage src gen::euclid { steps = 4; fills = 4; "
               "rotate = 0;\n"
               "    notes = \"C2\"; period = 1 beats; hold = 0.2 beats;\n"
               "    vel = 100; };\n"
               "  sink { channel = 1; };\n"
               "};\n"
               "chain snare {\n"
               "  stage src gen::euclid { steps = 4; fills = 4; "
               "rotate = 0;\n"
               "    notes = \"D2\"; period = 1 beats; hold = 0.2 beats;\n"
               "    vel = 80; };\n"
               "  sink { channel = 2; };\n"
               "};\n";
    }

    using R = thcGenEdit::Result;
    std::string why;
    std::vector<thcGenEdit::SectionText> read;
    thcGenEdit::Ending ending;

    /* Once each: a copy keeps everything but its name, a move to the top
       and past the last keeps the end below them, and the end turns into
       a loop and back. */
    editOk(thcGenEdit::duplicateSection(path, "b", "b2", why), why,
           "duplicateSection");
    editOk(thcGenEdit::moveSection(path, "c", "", why), why,
           "moveSection to the top");
    editOk(thcGenEdit::moveSection(path, "a", "b2", why), why,
           "moveSection after the last");
    thcGenEdit::sections(path, read, ending, why);

    {
        std::string order;

        for (const auto &s : read)
            order += s.name + " ";

        const std::string text = slurp(path);

        if (order != "c b b2 a " || !ending.ends || read.size() != 4 ||
            !read[2].hold || read[2].length != "2 bars" ||
            text.find("    # the quiet one\n    snare = 0.5;\n",
                      text.find("section b2")) == std::string::npos ||
            text.rfind("section end;") < text.rfind("section a "))
            fail("moved and copied, the sections read back as " + order +
                 "from:\n" + text);
    }

    editOk(thcGenEdit::setSectionLoop(path, "b", why), why,
           "setSectionLoop");
    editOk(thcGenEdit::setSectionEnd(path, true, why), why,
           "setSectionEnd over a loop");
    thcGenEdit::sections(path, read, ending, why);

    if (!ending.ends || !ending.loopTo.empty())
        fail("setSectionEnd did not put the end back over the loop:\n" +
             slurp(path));

    editOk(thcGenEdit::setSectionEnd(path, false, why), why,
           "setSectionEnd off");
    thcGenEdit::sections(path, read, ending, why);

    if (ending.ends || slurp(path).find("section end") != std::string::npos)
        fail("setSectionEnd(false) left the end in:\n" + slurp(path));

    /* At random, against a model: the order, each section's length, hold
       and levels, and how the list closes -- from that file, and from one
       written untidily: statements sharing lines, comments after them, a
       meter on the first section's line, a section named like a chain. */
    struct Held
    {
        std::string length;
        bool hold;
        std::vector<std::pair<std::string, double> > levels;
    };
    const std::string chains =
        "chain kick {\n"
        "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
        "    notes = \"C2\"; period = 1 beats; hold = 0.2 beats;\n"
        "    vel = 100; };\n"
        "  sink { channel = 1; };\n"
        "};\n"
        "chain snare {\n"
        "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
        "    notes = \"D2\"; period = 1 beats; hold = 0.2 beats;\n"
        "    vel = 80; };\n"
        "  sink { channel = 2; };\n"
        "};\n";
    const std::string untidy =
        "tempo 120; @k = 0.5;\n"
        "meter 3; section kick 2 bars { kick = 0; }; # the first\n"
        "section b 3 beats hold { snare = 0.5; @k = 1; }; section c 1 bars "
        "{ };  # shared\n"
        "section d 4 bars { kick = 0.25; }; section end;\n" + chains;

    /* `meter' beats a bar: what a section's bars fold to. */
    auto walk = [&] (const std::string &label, unsigned seed, int meter)
    {
        thcGenEdit::sections(path, read, ending, why);

        std::vector<std::string> order;
        std::map<std::string, Held> held;
        bool ends = ending.ends;
        std::string loopTo = ending.loopTo;
        int fresh = 0;
        auto rnd = [&seed] (size_t n)
        {
            seed = seed * 1103515245u + 12345u;
            return n == 0 ? 0 : (size_t)((seed >> 8) % n);
        };

        for (const auto &sec : read)
        {
            order.push_back(sec.name);
            held[sec.name] = { sec.length, sec.hold, sec.levels };
        }

        for (int step = 0; step < 400; step++)
        {
            const std::string any = order[rnd(order.size())];
            const std::string other = order[rnd(order.size())];
            std::string did;
            R r = thcGenEdit::OK;

            switch (rnd(6))
            {
                case 0:
                case 1:
                {
                    const std::string after = rnd(4) == 0 ? "" : other;

                    did = "move " + any + " after '" + after + "'";
                    r = thcGenEdit::moveSection(path, any, after, why);

                    if (r == thcGenEdit::OK && after != any)
                    {
                        order.erase(std::find(order.begin(), order.end(),
                                              any));
                        order.insert(after.empty() ? order.begin()
                            : std::find(order.begin(), order.end(), after)
                              + 1, any);
                    }

                    break;
                }

                case 2:
                {
                    const std::string copy = "d" + std::to_string(fresh++);

                    did = "duplicate " + any + " as " + copy;
                    r = thcGenEdit::duplicateSection(path, any, copy, why);

                    if (r == thcGenEdit::OK)
                    {
                        order.insert(std::find(order.begin(), order.end(),
                                               any) + 1, copy);
                        held[copy] = held[any];
                    }

                    break;
                }

                case 3:
                {
                    const std::string name = "n" + std::to_string(fresh++);

                    did = "add " + name + " after '" + other + "'";
                    r = thcGenEdit::addSection(path, name, "1 bars", other,
                                               {}, why);

                    if (r == thcGenEdit::OK)
                    {
                        order.insert(std::find(order.begin(), order.end(),
                                               other) + 1, name);
                        held[name] = { "1 bars", false, {} };
                    }

                    break;
                }

                case 4:
                    did = "remove " + any;

                    if (order.size() <= 2)
                        continue;

                    r = thcGenEdit::removeSection(path, any, why);

                    if (r == thcGenEdit::OK)
                        order.erase(std::find(order.begin(), order.end(),
                                              any));
                    else if (r == thcGenEdit::REFUSED && any == loopTo)
                        r = thcGenEdit::OK;

                    break;

                default:
                    switch (rnd(3))
                    {
                        case 0:
                            did = "end";
                            r = thcGenEdit::setSectionEnd(path, true, why);
                            ends = true;
                            loopTo.clear();
                            break;
                        case 1:
                            did = "go round";
                            r = thcGenEdit::setSectionEnd(path, false, why);
                            ends = false;
                            loopTo.clear();
                            break;
                        default:
                            did = "loop to " + any;
                            r = thcGenEdit::setSectionLoop(path, any, why);
                            ends = false;
                            loopTo = any;
                    }
            }

            if (r != thcGenEdit::OK)
            {
                fail(label + ", step " + std::to_string(step) + ": " + did +
                     ": " + why + "\n" + slurp(path));
                return;
            }

            const R readR = thcGenEdit::sections(path, read, ending, why);
            std::string got, want;
            bool same = readR == thcGenEdit::OK &&
                        read.size() == order.size() &&
                        ending.ends == ends && ending.loopTo == loopTo;

            for (size_t i = 0; i < read.size(); i++)
            {
                const Held &h = held[i < order.size() ? order[i] : ""];

                got += read[i].name + " ";

                if (same && (read[i].name != order[i] ||
                             read[i].length != h.length ||
                             read[i].hold != h.hold ||
                             read[i].levels != h.levels))
                    same = false;
            }

            for (const auto &n : order)
                want += n + " ";

            thcScheduler sched(synth);
            thcGenLoader loader(plugins);
            const bool loads = loader.load(path, &sched);
            bool scheduled = loads &&
                             sched.sections().size() == order.size();

            for (size_t i = 0; scheduled && i < order.size(); i++)
            {
                const thcSection &sec = sched.sections()[i];
                const std::string &len = held[order[i]].length;
                const double n = strtod(len.c_str(), NULL);
                const double beats =
                    len.find("bar") != std::string::npos ? n * meter : n;

                scheduled = sec.name == order[i] && sec.beats &&
                            sec.length == beats;
            }

            if (!same || !scheduled)
            {
                fail(label + ", step " + std::to_string(step) + ": " + did +
                     ": read " + got + "loaded " + (loads ? "" : "not ") +
                     "for " + want + "\n" + slurp(path));
                return;
            }
        }
    };

    walk("section order", 11, 4);

    auto untidyFile = [&] ()
    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << untidy;
    };

    /* Once each, untidily: to the top past the meter sharing the first
       section's line, which has to stay above them all, and a section
       moved with the comment after it on its line. */
    untidyFile();
    editOk(thcGenEdit::moveSection(path, "b", "", why), why,
           "moveSection to the top past a meter");
    editOk(thcGenEdit::moveSection(path, "c", "d", why), why,
           "moveSection with a comment after it");

    {
        const std::string text = slurp(path);
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        const size_t c = text.find("section c"), shared = text.find("# shared");

        if (text.find("meter 3;") > text.find("section b") ||
            shared == std::string::npos || shared < c ||
            text.find('\n', c) < shared ||
            shared < text.find("section d") ||
            !loader.load(path, &sched) || !sched.endsAfterSections())
            fail("moved untidily, the sections read:\n" + text);
    }

    untidyFile();
    walk("section order, untidy", 23, 3);

    remove(path.c_str());
}

/* A chain's level in a section, edited: thcGenEdit::setSectionLevel
 * writes an entry into a one-line block and into a block written a line
 * at a time, changes one, and takes one out at 1 -- each file one the
 * loader reads back with the levels asked for -- and the scheduler's
 * setSectionLevel does the same to a running piece. */
static void
checkSectionEdits (const std::map<std::string, thcPlugin *> &plugins,
                   thSynth *synth)
{
    const std::string path = thUtil::tempFile("gencheck-arr-");

    if (path.empty())
    {
        fail("could not write the arrangement piece");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << "tempo 120;\n"
               "section a 1 bars { kick = 0; };\n"
               "section b 1 bars {\n"
               "    snare = 0.5;\n"
               "};\n"
               "chain kick {\n"
               "  stage src gen::euclid { steps = 4; fills = 4; "
               "rotate = 0;\n"
               "    notes = \"C2\"; period = 1 beats; hold = 0.2 beats;\n"
               "    vel = 100; };\n"
               "  sink { channel = 1; };\n"
               "};\n"
               "chain snare {\n"
               "  stage src gen::euclid { steps = 4; fills = 4; "
               "rotate = 0;\n"
               "    notes = \"D2\"; period = 1 beats; hold = 0.2 beats;\n"
               "    vel = 80; };\n"
               "  sink { channel = 2; };\n"
               "};\n";
    }

    std::string why;

    editOk(thcGenEdit::setSectionLevel(path, "a", "snare", 0.25, why), why,
           "setSectionLevel into a one-line section");
    editOk(thcGenEdit::setSectionLevel(path, "b", "kick", 0, why), why,
           "setSectionLevel into a section of lines");
    editOk(thcGenEdit::setSectionLevel(path, "a", "kick", 0.75, why), why,
           "setSectionLevel changing a level");
    editOk(thcGenEdit::setSectionLevel(path, "b", "snare", 1, why), why,
           "setSectionLevel back to as written");

    if (thcGenEdit::setSectionLevel(path, "c", "kick", 0, why) !=
        thcGenEdit::NOT_FOUND ||
        thcGenEdit::setSectionLevel(path, "a", "bass", 0, why) !=
        thcGenEdit::NOT_FOUND ||
        thcGenEdit::setSectionLevel(path, "a", "kick", -1, why) !=
        thcGenEdit::REFUSED)
        fail("setSectionLevel took a section, a chain or a level that is "
             "not there");

    const std::string text = slurp(path);

    if (text.find("snare = 0.5") != std::string::npos ||
        text.find("section b 1 bars {\n    kick = 0;\n};") ==
            std::string::npos)
        fail("setSectionLevel wrote the lines section as:\n" + text);

    thcScheduler sched(synth);
    thcGenLoader loader(plugins);

    if (!loader.load(path, &sched))
    {
        for (size_t k = 0; k < loader.errors().size(); k++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

        fail("the edited arrangement did not load:\n" + text);
        remove(path.c_str());
        return;
    }

    remove(path.c_str());

    if (sched.sectionLevelOf(0, "kick") != 0.75 ||
        sched.sectionLevelOf(0, "snare") != 0.25 ||
        sched.sectionLevelOf(1, "kick") != 0 ||
        sched.sectionLevelOf(1, "snare") != 1)
        fail("the edited arrangement read back with other levels:\n" +
             text);

    /* The shapes a hand-written arrangement comes in: an empty block, a
       block's only entry, an entry last on a line after another, and a
       block of lines indented its own way. */
    {
        const std::string more = thUtil::tempFile("gencheck-arr2-");

        if (more.empty())
            fail("could not write the second arrangement piece");
        else
        {
            {
                std::ofstream out(more.c_str(), std::ios::trunc);

                out << text.substr(text.find("chain kick"))
                    << "section e 1 bars {};\n"
                       "section o 1 bars { kick = 0; };\n"
                       "section t 1 bars { kick = 0;  snare = 0;\n"
                       "                   };\n"
                       "section l 1 bars {\n"
                       "        kick = 0;\n"
                       "};\n";
            }

            editOk(thcGenEdit::setSectionLevel(more, "e", "kick", 0, why),
                   why, "setSectionLevel into an empty block");
            editOk(thcGenEdit::setSectionLevel(more, "o", "kick", 1, why),
                   why, "setSectionLevel taking out a block's only entry");
            editOk(thcGenEdit::setSectionLevel(more, "t", "snare", 1, why),
                   why, "setSectionLevel taking out the last on a line");
            editOk(thcGenEdit::setSectionLevel(more, "l", "snare", 0, why),
                   why, "setSectionLevel into an indented block");

            const std::string got = slurp(more);

            if (got.find("section e 1 bars { kick = 0; };") ==
                    std::string::npos ||
                got.find("section o 1 bars { };") == std::string::npos ||
                got.find("{ kick = 0;\n") == std::string::npos ||
                got.find("        kick = 0;\n        snare = 0;\n};") ==
                    std::string::npos)
                fail("setSectionLevel wrote the hand-written shapes as:\n" +
                     got);

            thcScheduler again(synth);
            thcGenLoader reader(plugins);

            if (!reader.load(more, &again))
                fail("the hand-written shapes, edited, did not load:\n" +
                     got);

            remove(more.c_str());
        }
    }

    /* The same edits to a file whose lines end "\r\n", as one written
       on Windows does: written and read back in binary, so what is
       compared is the bytes, on every platform. */
    {
        const std::string crlf = thUtil::tempFile("gencheck-arr3-");

        if (crlf.empty())
            fail("could not write the CRLF arrangement piece");
        else
        {
            std::string body = text.substr(text.find("chain kick")) +
                "section l 1 bars {\n"
                "    kick = 0;\n"
                "    snare = 0;\n"
                "};\n"
                "section t 1 bars { kick = 0;  snare = 0;\n"
                "                   };\n";
            std::string bytes;

            for (char ch : body)
                bytes += ch == '\n' ? std::string("\r\n")
                                     : std::string(1, ch);

            {
                std::ofstream out(crlf.c_str(),
                                  std::ios::trunc | std::ios::binary);

                out << bytes;
            }

            editOk(thcGenEdit::setSectionLevel(crlf, "l", "kick", 1, why),
                   why, "setSectionLevel taking out a CRLF line");
            editOk(thcGenEdit::setSectionLevel(crlf, "l", "kick", 0.5, why),
                   why, "setSectionLevel into a CRLF block");
            editOk(thcGenEdit::setSectionLevel(crlf, "t", "snare", 1, why),
                   why, "setSectionLevel taking out the last on a CRLF "
                        "line");

            std::string got;

            {
                std::ifstream in(crlf.c_str(), std::ios::binary);

                got.assign(std::istreambuf_iterator<char>(in),
                           std::istreambuf_iterator<char>());
            }

            if (got.find("section l 1 bars {\r\n    snare = 0;\r\n"
                         "    kick = 0.5;\r\n};") == std::string::npos ||
                got.find("{ kick = 0;\r\n") == std::string::npos)
                fail("setSectionLevel on a CRLF file wrote:\n" + got);

            remove(crlf.c_str());
        }
    }

    sched.setSectionLevel(1, "snare", 0.5);
    sched.setSectionLevel(0, "kick", 1);

    if (sched.sectionLevelOf(1, "snare") != 0.5 ||
        sched.sectionLevelOf(0, "kick") != 1 ||
        sched.sections()[0].levels.size() != 1)
        fail("thcScheduler::setSectionLevel did not set, or take out, a "
             "level");
}

/* A ring that drifts. The rules of a change, over many seeds and shapes;
 * then the stage: starts as written, drifts the same way from the same
 * seed whichever way it sends its notes, can be kept as text that plays
 * what was heard, and is laid out afresh by a gesture, which writes down
 * nothing it did not do. */
static void
checkDrift (const std::map<std::string, thcPlugin *> &plugins,
            thSynth *synth)
{
    for (unsigned seed = 0; seed < 300; seed++)
    {
        std::mt19937 rng(seed);
        const int steps = (int)thcUniformIndex(rng, 2, 24);
        const int most = (int)thcUniformIndex(rng, 1, 6);
        const int reach = (int)thcUniformIndex(rng, 0, 4);
        std::vector<int> homes;

        for (int i = 0; i < steps; i++)
            if (thcUniformIndex(rng, 0, 2) == 0)
                homes.push_back(i);

        if (homes.size() < 2)
            continue;

        thcDrift d;
        int seen = 0;

        d.lay(steps, homes);

        for (int round = 0; round < 60; round++)
        {
            const std::vector<thcDrift::Hit> was = d.hits;
            size_t oldest = was.size();

            /* The one that goes back first, and may then be the one
               changed: from where it is written. */
            if (d.changes() >= most)
                for (size_t i = 0; i < was.size(); i++)
                    if (was[i].changed() && (oldest == was.size() ||
                                             was[i].age < was[oldest].age))
                        oldest = i;

            /* Round as many pitches as the ring would have of its own, or
               up a scale to the last note there is. */
            const auto pitch = [reach, seed](size_t, int offset)
            {
                return seed % 2 ? 127 + std::min(offset, 0)
                    : ((offset % (reach + 1)) + reach + 1) % (reach + 1);
            };

            d.wander(rng, most, reach, pitch);

            int put = 0, made = 0;
            bool ok = d.changes() <= most && !d.hits[0].changed();

            for (size_t i = 0; i < d.hits.size(); i++)
            {
                const thcDrift::Hit &h = d.hits[i];

                const int at = i == oldest ? was[i].home : was[i].at;
                const int offset = i == oldest ? 0 : was[i].offset;

                if (h.age != was[i].age)
                    made++, ok = ok && (h.at != at || pitch(i, h.offset) !=
                                                          pitch(i, offset));
                else if (h.at != was[i].at || h.offset != was[i].offset)
                    put++, ok = ok && !h.changed();

                ok = ok && (h.at != h.home || h.offset == 0 ||
                            pitch(i, h.offset) != pitch(i, 0));
                ok = ok && h.home == homes[i] && h.at >= 0 && h.at < steps &&
                     std::abs(h.offset) <= reach &&
                     (i == 0 || h.at > d.hits[i - 1].at);
            }

            seen += made;

            thcDrift back;

            back.lay(steps, homes);
            back.read(d.text().c_str());

            for (size_t i = 0; i < d.hits.size(); i++)
                ok = ok && back.hits[i].at == d.hits[i].at &&
                     back.hits[i].offset == d.hits[i].offset;

            if (!ok || made > 1 || put > 1 || back.text() != d.text())
            {
                fail("drift broke its rules at seed " + std::to_string(seed) +
                     ", round " + std::to_string(round) + ": \"" + d.text() +
                     "\" reads back as \"" + back.text() + "\"");
                return;
            }
        }

        if (seen == 0 && reach > 0)
            fail("a drifting pattern never changed, at seed " +
                 std::to_string(seed));
    }

    struct Heard {
        std::vector<std::pair<int, int> > notes;    /* step, note */
        int from = 0;

        static void emit (void *ctx, const thcEvent *ev)
        {
            Heard *h = static_cast<Heard *>(ctx);

            if (ev->type == THC_EV_NOTE)
                h->notes.push_back({ (int)lround(ev->at) - h->from,
                                     ev->u.note.note });
        }
    };

    struct Rig {
        thcScheduler sched;
        thcGenLoader loader;
        thcStage    *ring = NULL;
        double       now = 0;

        Rig (thSynth *s, const std::map<std::string, thcPlugin *> &p)
            : sched(s), loader(p) {}

        bool build (const std::string &params, int seed = 11)
        {
            const std::string path = thUtil::tempFile("gencheck-drift-");
            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << "seed " << seed
                    << ";\nchain c { stage s gen::euclid { steps = 16; "
                       "fills = 6; period = 1 s; notes = \"C3 D3 E3 G3 A3 C4\"; "
                    << params << " }; sink { channel = 1; }; };\n";
            }

            const bool ok = loader.load(path, &sched);

            std::filesystem::remove(path);

            if (ok)
                ring = sched.chain(0)->stages[0].get();

            return ok;
        }

        /* One time round. */
        std::vector<std::pair<int, int> > cycle (void)
        {
            Heard h;
            const double end = now + 16;

            h.from = (int)lround(now);

            while (now < end - 0.5)
            {
                thcTransport t = { now, 60.0, now, 1 };
                thcEventSink sink = { &h, Heard::emit };

                now = ring->plugin->tick(ring->state, &t, &sink);
            }

            std::sort(h.notes.begin(), h.notes.end());
            return h.notes;
        }
        bool kept (std::string &text)
        {
            return ring->plugin->keep(ring->state,
                                      ring->plugin->paramIndex("changes"),
                                      text);
        }
        bool captured (std::string &text)
        {
            return ring->plugin->capture(ring->state,
                                         ring->plugin->paramIndex("changes"),
                                         text);
        }
        void press (double x, double y, thcInputType type)
        {
            thcInputEvent ev = {};

            ev.type = type;
            ev.x = x;
            ev.y = y;
            ev.w = ev.h = 100;
            ev.button = 1;
            ring->plugin->input(ring->state, &ev);
        }
    };

    Rig plain(synth, plugins), one(synth, plugins), two(synth, plugins),
        flat(synth, plugins);

    if (!plain.build("") || !one.build("drift = 1;") ||
        !two.build("drift = 1; ahead = 1;") ||
        !flat.build("drift = 1; scale = \"C3 D3 E3 G3 A3\"; most = 6;"))
    {
        fail("the drifting rings did not load");
        return;
    }

    const auto written = plain.cycle();
    std::string text;
    int moved = 0;

    if (one.cycle() != written || two.cycle() != written || one.kept(text))
        fail("a drifting ring does not begin as it is written");

    for (int i = 0; i < 12; i++)
    {
        const auto heard = one.cycle();

        if (heard != two.cycle())
            fail("a ring drifts otherwise with ahead = 1");

        /* What a picture of it is told is what was heard, sent a step at a
           time or a turn at once. The first asks before its next turn
           starts, and the second after all of this one has left. */
        for (Rig *rig : { &one, &two })
        {
            thcRing ring;
            std::vector<std::pair<int, int> > drawn;

            if (rig->ring->plugin->ring(rig->ring->state, ring))
                for (int h = 0; h < ring.hitCount; h++)
                    drawn.push_back({ ring.hits[h].step, ring.hits[h].note });

            if (drawn != heard || ring.at != rig->now - 16 ||
                ring.period != 1)
                fail("a ring is not drawn as it plays");
        }

        if (plain.cycle() != written)
            fail("a ring without drift changed");

        if (!one.kept(text))
            continue;

        moved += heard != written;

        Rig again(synth, plugins);

        if (!again.build("changes = \"" + text + "\";"))
            fail("kept changes do not load: " + text);
        else if (again.cycle() != heard || again.cycle() != heard)
            fail("kept changes do not play what was heard: " + text);
    }

    Rig other(synth, plugins);

    if (!other.build("drift = 1;", 12))
        fail("a drifting ring of another seed did not load");
    else
    {
        std::string theirs;

        for (int i = 0; i < 13; i++)
            other.cycle();

        if (one.kept(text) && other.kept(theirs) && text == theirs)
            fail("a ring drifts the same way whatever the seed: " + text);
    }

    if (moved < 8)
        fail("a ring with drift = 1 changed in only " +
             std::to_string(moved) + " of 12 times round");

    for (int i = 0; i < 40; i++)
        for (const auto &n : flat.cycle())
        {
            const int pc = n.second % 12;

            if (pc != 0 && pc != 2 && pc != 4 && pc != 7 && pc != 9)
                fail("a drifting ring left its scale for " +
                     std::to_string(n.second));
        }

    /* Its steps edited while the piece is stopped: no change is kept by the
       numbers of the ring that was. */
    Rig edited(synth, plugins);

    if (!edited.build("drift = 1;"))
        fail("a drifting ring to edit did not load");
    else
    {
        for (int i = 0; i < 12 && !edited.kept(text); i++)
            edited.cycle();

        const bool had = edited.kept(text);

        edited.ring->params.set("steps", 12);

        if (!had || edited.kept(text))
            fail("a ring of other steps keeps the changes of the one before: " +
                 text);

        edited.ring->params.set("steps", 16);

        if (!edited.kept(text))
            fail("asking what a ring would keep took its changes away");
    }

    /* A fill, and the cycles round it: each drawn till the next begins. */
    for (const char *ahead : { "0", "1" })
    {
        Rig fills(synth, plugins);

        if (!fills.build("fill = \"C5 D5 E5\"; every = 2; ahead = " +
                         std::string(ahead) + ";"))
        {
            fail("a ring with a fill did not load");
            continue;
        }

        std::set<std::vector<std::pair<int, int> > > kinds;

        for (int i = 0; i < 4; i++)
        {
            const auto heard = fills.cycle();
            std::vector<std::pair<int, int> > drawn;
            thcRing ring;

            if (fills.ring->plugin->ring(fills.ring->state, ring))
                for (int h = 0; h < ring.hitCount; h++)
                    drawn.push_back({ ring.hits[h].step, ring.hits[h].note });

            kinds.insert(heard);
            if (drawn != heard)
                fail("time round " + std::to_string(i) + " of a ring with a "
                     "fill, ahead = " + ahead + ", is not drawn as it played");
        }

        if (kinds.size() < 2)
            fail("a ring with a fill never played it");
    }

    /* A press that changes nothing writes nothing; a turn lays the ring
       out afresh, and empties `changes' only where the piece has some. */
    one.press(50, 8, THC_IN_PRESS);
    one.press(50, 8, THC_IN_RELEASE);

    if (one.captured(text) || !one.kept(text))
        fail("a press on a drifting ring's edge wrote down its drift, or "
             "lost it");

    one.press(50, 8, THC_IN_PRESS);
    one.press(92, 50, THC_IN_DRAG);
    one.press(92, 50, THC_IN_RELEASE);

    thcRing now;

    if (!two.ring->plugin->ring(two.ring->state, now) || now.steps != 16 ||
        now.hitCount != 6)
        fail("a ring does not say what it is");

    if (one.captured(text) || one.kept(text))
        fail("turning a drifting ring left its changes standing");

    Rig held(synth, plugins);

    if (!held.build("changes = \"4>5\";"))
        fail("a ring with changes did not load");
    else
    {
        held.press(50, 50, THC_IN_PRESS);

        if (!held.captured(text) || !text.empty())
            fail("a hit added to a ring with changes should empty them");

        if (!held.kept(text) || !text.empty())
            fail("a ring back from the changes written for it does not say "
                 "that it has none");
    }

    Rig top(synth, plugins);

    if (!top.build("changes = \"1>2:+1\";") || top.cycle() != written)
        fail("the first hit of a ring changed");
}

/* A tape loop and a grid as rings: what each says it is playing is what is
 * heard, when, and for how long. */
static void
checkLoopRings (const std::map<std::string, thcPlugin *> &plugins,
                thSynth *synth)
{
    const std::string path = thUtil::tempFile("gencheck-loops-");

    std::ofstream(path.c_str(), std::ios::trunc) <<
        "seed 3;\n"
        "chain tape { stage s gen::eno_line { notes = \"C4 E4 G4\"; "
        "period = 1 s; jitter = 0.3 s; prob = 0.6; hold = 0.5 s; };\n"
        "  sink { channel = 1; }; };\n"
        "chain grid { stage s gen::grid { notes = \"C2 D2 E2\"; steps = 8; "
        "rows = 3; period = 0.25 s; hold = 0.1 s; listen = 0;\n"
        "  cells = \"....X.../x--...../x.....x.\"; };\n"
        "  sink { channel = 2; }; };\n";

    thcScheduler sched(synth);
    thcGenLoader loader(plugins);

    sched.setAuditionSynchronous(true);
    drainSynth();

    const bool loaded = loader.load(path, &sched);

    std::filesystem::remove(path);

    if (!loaded || sched.chainCount() != 2)
    {
        fail("the tape loop and the grid did not load");
        return;
    }

    /* When, which note, for how long; in thousandths of a second. */
    typedef std::set<std::vector<long> > Notes;

    Notes heard[2], drawn[2];
    std::set<long> silent;
    const double end = 16;
    const auto add = [end] (Notes &to, double at, int note, double length)
    {
        if (at < end - 2)
            to.insert({ lround(at * 1000), note, lround(length * 1000) });
    };
    const auto ring = [&sched] (size_t chain, thcRing &out)
    {
        thcStage *s = sched.chain(chain)->stages[0].get();

        return s->plugin->ring(s->state, out);
    };
    thcRing r;

    if (!ring(0, r) || r.period != 0 || r.hitCount != 1 || r.turns ||
        !ring(1, r) || r.period != 0 || r.hitCount != 4 || r.turns ||
        r.rows != 3 || r.low != 36 || r.high != 40)
        fail("a tape loop or a grid does not say what it is before it plays");

    sigc::connection conn = sched.sigDelivered.connect(
        [&] (const thcEvent &ev)
        {
            if (ev.type == THC_EV_NOTE)
                add(heard[ev.channel == 0 ? 0 : 1], ev.at, ev.u.note.note,
                    ev.u.note.duration);
        });

    sched.start();

    while (sched.now() < end)
    {
        sched.stepTransport(0.01);

        if (ring(0, r) && r.period > 0 && r.hits[0].note < 0)
            silent.insert(lround(r.at * 1000));

        for (size_t c = 0; c < 2; c++)
            if (ring(c, r) && r.period > 0)
                for (int h = 0; h < r.hitCount; h++)
                {
                    const thcRingHit &hit = r.hits[h];
                    const double at = r.at + hit.step * r.period;

                    /* A point is no longer than its step. */
                    if (hit.note >= 0 && at >= 0)
                        add(drawn[c], at, hit.note, hit.length > 0
                            ? hit.length * r.period : 0.1);
                }
    }

    conn.disconnect();
    sched.stop();
    drainSynth();

    for (size_t c = 0; c < 2; c++)
        if (heard[c].size() < 5 || heard[c] != drawn[c])
            fail(std::string(c ? "a grid" : "a tape loop") +
                 " is not drawn as it plays: " +
                 std::to_string(heard[c].size()) + " notes heard, " +
                 std::to_string(drawn[c].size()) + " drawn");

    if (silent.empty())
        fail("a tape loop's silent turn is not drawn as one");

    if (!ring(1, r) || !r.hits[2].accent || r.hits[0].accent)
        fail("a grid's accent is not drawn");
}

/* The pictures that became controls, and freezing a chain: the euclid
 * ring takes a hit from a press in its middle and turns under a drag
 * round it; accent's steps are marked by a press and painted by a drag;
 * each hands its param back through composer_capture. And a chain that
 * played quarter notes for three bars freezes into a grid that reads
 * them back as a pattern, loads, and plays them. */
static void
checkDrawnControls (const std::map<std::string, thcPlugin *> &plugins,
                    thSynth *synth)
{
    if (plugins.find("euclid") == plugins.end() ||
        plugins.find("accent") == plugins.end() ||
        plugins.find("grid") == plugins.end())
    {
        fail("euclid, accent or grid is missing; build the plugins first");
        return;
    }

    const std::string path = thUtil::tempFile("gencheck-draw-");

    if (path.empty())
    {
        fail("could not write the drawn-controls piece");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << "tempo 120;\n"
               "meter 4;\n"
               "chain beat {\n"
               "  stage src gen::euclid { steps = 8; fills = 4; "
               "rotate = 0;\n"
               "    notes = \"C2\"; period = 0.5 beats; "
               "hold = 0.2 beats;\n"
               "    vel = 100; };\n"
               "  stage acc xform::accent { pattern = \"\"; "
               "grid = 0.25 beats; };\n"
               "  sink { channel = 1; };\n"
               "};\n";
    }

    thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
    thcGenLoader loader(plugins);

    if (!loader.load(path, &sched) || sched.chainCount() != 1)
    {
        for (size_t k = 0; k < loader.errors().size(); k++)
            fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

        fail("the drawn-controls piece did not load");
        remove(path.c_str());
        return;
    }

    thcStage *ring = sched.chain(0)->stages[0].get();
    thcStage *acc = sched.chain(0)->stages[1].get();
    auto gesture = [](thcStage *st, thcInputType type, double x, double y,
                      int button)
    {
        thcInputEvent ev = {};

        ev.type = type;
        ev.x = x;
        ev.y = y;
        ev.w = 100;
        ev.h = 100;
        ev.button = button;
        st->plugin->input(st->state, &ev);
    };
    /* The pictures that are editors of their own params say so, and a
       Life board, which the piece goes on changing, does not. */
    if (!ring->plugin->inputEdits() || !acc->plugin->inputEdits() ||
        !plugins.at("grid")->inputEdits() ||
        (plugins.count("life") && plugins.at("life")->inputEdits()))
        fail("THC_INPUT_EDITS should be euclid's, accent's and grid's, and "
             "not life's");

    const int fills = ring->plugin->paramIndex("fills");
    const int rotate = ring->plugin->paramIndex("rotate");
    const int pattern = acc->plugin->paramIndex("pattern");

    /* The middle adds a hit, the other button takes one away. */
    gesture(ring, THC_IN_PRESS, 50, 50, 1);
    gesture(ring, THC_IN_RELEASE, 50, 50, 1);

    if (ring->plugin->capture(ring->state, fills) != "5")
        fail("a press in the euclid ring's middle should make 5 fills; "
             "captured '" + ring->plugin->capture(ring->state, fills) + "'");

    gesture(ring, THC_IN_PRESS, 50, 50, 3);
    gesture(ring, THC_IN_PRESS, 50, 50, 3);

    if (ring->plugin->capture(ring->state, fills) != "3")
        fail("two presses with the other button should leave 3 fills");

    /* Grabbed at twelve o'clock (step 0 of 8) and dragged to three
       (step 2): the pattern turns two steps clockwise. */
    gesture(ring, THC_IN_PRESS, 50, 8, 1);
    gesture(ring, THC_IN_DRAG, 92, 50, 1);
    gesture(ring, THC_IN_RELEASE, 92, 50, 1);

    if (ring->plugin->capture(ring->state, rotate) != "6")
        fail("a drag round the euclid ring by two steps should rotate it "
             "to 6 of 8; captured '" +
             ring->plugin->capture(ring->state, rotate) + "'");

    /* A grab whose release was lost is over at the next press: a press
       in the middle and a drag from there leave the rotation alone. */
    gesture(ring, THC_IN_PRESS, 50, 8, 1);
    gesture(ring, THC_IN_PRESS, 50, 50, 1);
    gesture(ring, THC_IN_DRAG, 92, 50, 1);

    if (ring->plugin->capture(ring->state, rotate) != "6")
        fail("a drag from the euclid ring's middle turned it, from a grab "
             "whose release never came");

    gesture(ring, THC_IN_RELEASE, 92, 50, 1);

    if (!acc->plugin->capture(acc->state, pattern).empty())
        fail("an untouched accent captured a pattern");

    /* An empty pattern offers sixteen steps: press the first, drag over
       the next three, and press the third again to clear it. */
    gesture(acc, THC_IN_PRESS, 1, 50, 1);
    gesture(acc, THC_IN_DRAG, 20, 50, 1);
    gesture(acc, THC_IN_RELEASE, 20, 50, 1);
    gesture(acc, THC_IN_PRESS, 13, 50, 1);

    if (acc->plugin->capture(acc->state, pattern) != "xx.x............")
        fail("accent's drawn pattern should be xx.x............; "
             "captured '" + acc->plugin->capture(acc->state, pattern) +
             "'");

    /* The param said again: what is drawn gives way to it. */
    acc->plugin->paramChanged(acc->state, pattern);

    if (!acc->plugin->capture(acc->state, pattern).empty())
        fail("accent kept a drawn pattern over a param change");

    /* A click on a long pattern marks its step and keeps the rest: 300
       steps across 100 wide, so x = 1 is step 3. */
    {
        std::string want(300, '.');

        want[299] = 'x';
        acc->params.setString(pattern, want);
        want[3] = 'x';
        gesture(acc, THC_IN_PRESS, 1, 50, 1);
        gesture(acc, THC_IN_RELEASE, 1, 50, 1);

        const std::string got = acc->plugin->capture(acc->state, pattern);

        if (got != want)
            fail("a click on a 300-step accent pattern captured " +
                 std::to_string(got.size()) + " steps, not the 300 with "
                 "step 3 marked");

        acc->params.setString(pattern, "");
    }

    ring->plugin->paramChanged(ring->state, fills);
    ring->plugin->paramChanged(ring->state, rotate);

    /* Three bars of four hits in eight half-beat steps, then frozen. */
    sched.start();

    while (sched.now() < 6.0 + 1e-9)
    {
        sched.stepTransport(0.02);
        drainSynth();
    }

    thcFreeze::Params params;
    std::string why;

    if (!thcFreeze::fromChain(sched, 0, 2, params, why))
        fail("freezing a chain that played should work: " + why);
    else
    {
        std::map<std::string, std::string> got(params.begin(),
                                               params.end());
        const std::string bar = "x...x...x...x...";

        if (got["cells"] != "\"" + bar + bar + "\"" ||
            got["steps"] != "32" || got["rows"] != "1" ||
            got["notes"] != "\"C2\"" || got["period"] != "0.25 beats")
        {
            std::string all;

            for (const auto &p : params)
                all += p.first + " = " + p.second + "; ";

            fail("the frozen grid should be two bars of quarter notes on "
                 "C2: " + all);
        }

        editOk(thcGenEdit::addChain(path, thcFreeze::frozenName("beat",
                   { "beat" }), 1, "", "frozen", "gen", "grid", params,
                   why), why, "addChain of a frozen grid");

        const std::vector<Heard> heard =
            playBody(plugins, synth, "frozen", slurp(path), 3.9);
        int frozen = 0;

        for (const Heard &h : heard)
            if (h.note == 36 && std::fabs(h.at * 2 - std::lround(h.at * 2)) <
                                    1e-6)
                frozen++;

        /* Both chains play C2 on the beat: eight each in two bars. */
        if (frozen != 16)
            fail("the frozen chain should double the original on the "
                 "beat; heard " + std::to_string(frozen) + " of 16");

        /* A chain turned down by an xform::level freezes turned down:
           the grid holds velocities, and the level goes on after it. */
        thcGenEdit::Chain quiet;
        thcGenEdit::Sink sink = {};

        quiet.name = "beat";
        quiet.stages.push_back({ "volume", "xform", "level",
                                 { { "gain", "0.3" } } });
        sink.channel = 1;
        quiet.sinks.push_back(sink);
        editOk(thcFreeze::write(path, quiet, sched, "beat_quiet", params,
                                why), why, "thcFreeze::write");

        const std::string text = slurp(path);
        const size_t at = text.find("chain beat_quiet");

        if (at == std::string::npos ||
            text.find("stage volume xform::level", at) == std::string::npos ||
            text.find("gain = 0.3", at) == std::string::npos)
            fail("a frozen chain should keep its level stage: " +
                 (at == std::string::npos ? text : text.substr(at)));
    }

    /* A phrase with two pitches, a held note, and a note struck again
       inside its own tie: the ladder bottom row last, the held note as
       long as its release made it, and the tie ended by the second
       strike. Played into an `input midi' chain at 120, so a step is
       0.125 s and two bars are four seconds. */
    {
        const std::string keys = thUtil::tempFile("gencheck-keys-");

        {
            std::ofstream out(keys.c_str(), std::ios::trunc);

            out << "tempo 120;\n"
                   "chain hands {\n"
                   "  input midi;\n"
                   "  sink { channel = 1; };\n"
                   "};\n";
        }

        thcScheduler live(synth);
        thcGenLoader reader(plugins);

        live.setAuditionSynchronous(true);

        if (keys.empty() || !reader.load(keys, &live))
            fail("the live freeze piece did not load");
        else
        {
            auto key = [&live](thcEventType type, int note)
            {
                thcEvent ev = {};

                ev.type = type;
                ev.at = live.now();
                ev.channel = 0;
                ev.u.note.note = note;
                ev.u.note.velocity = 100;
                ev.u.note.level = 1;
                live.injectMidiEvent(ev);
            };

            live.start();

            while (live.now() < 1.0 - 1e-9)
                live.stepTransport(0.0625);

            key(THC_EV_NOTE, 64);

            while (live.now() < 1.5 - 1e-9)
                live.stepTransport(0.0625);

            key(THC_EV_NOTEOFF, 64);

            while (live.now() < 4.0 - 1e-9)
                live.stepTransport(0.0625);

            drainSynth();

            /* And two strikes of C4 by hand: a long one, and a short one
               two steps into it. */
            live.chain(0)->played.push_front({ 0.25, 0.125, 60, 100 });
            live.chain(0)->played.push_front({ 0.0, 0.5, 60, 100 });

            thcFreeze::Params held;

            if (!thcFreeze::fromChain(live, 0, 2, held, why))
                fail("the live phrase would not freeze: " + why);
            else
            {
                std::map<std::string, std::string> got(held.begin(),
                                                       held.end());
                const std::string dots(16, '.');

                if (got["cells"] != "\"........x---...." + dots +
                                    "/x-x............." + dots + "\"" ||
                    got["notes"] != "\"C4 E4\"" || got["rows"] != "2")
                    fail("the live phrase froze as cells = " + got["cells"] +
                         ", notes = " + got["notes"]);
            }

            live.stop();
        }

        remove(keys.c_str());
    }

    std::vector<std::string> taken = { "beat", "beat_frozen" };

    if (thcFreeze::frozenName("beat", taken) != "beat_frozen2")
        fail("a second freeze should be called beat_frozen2");

    remove(path.c_str());
}

/* thcScheduler::seek: to four seconds, from the top, silently, and then
 * played on -- the notes from there are the notes a piece played
 * straight through makes from there, random choices and all, and none
 * before it is heard. */
static void
checkSeek (const std::map<std::string, thcPlugin *> &plugins,
           thSynth *synth)
{
    const std::string body =
        "seed 17;\n"
        "tempo 120;\n"
        "chain line {\n"
        "  stage src gen::eno_line { notes = \"C4 E4 G4\"; period = 0.7 s;\n"
        "    jitter = 0.3 s; prob = 0.6; };\n"
        "  sink { channel = 1; };\n"
        "};\n"
        "chain beat {\n"
        "  stage src gen::euclid { steps = 8; fills = 5; rotate = 0;\n"
        "    notes = \"C2 D2\"; period = 0.25 beats; hold = 0.2 beats;\n"
        "    vel = 100; ahead = 1; };\n"
        "  stage c xform::chance { prob = 0.5; };\n"
        "  sink { channel = 2; };\n"
        "};\n"
        "chain bar {\n"
        "  stage src gen::euclid { steps = 1; fills = 1; rotate = 0;\n"
        "    notes = \"C1\"; period = 4 beats; hold = 1 beats;\n"
        "    vel = 90; };\n"
        "  sink { channel = 3; };\n"
        "};\n";

    const std::string path = thUtil::tempFile("gencheck-seek-");

    if (path.empty())
    {
        fail("could not write the seek piece");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << body;
    }

    /* `how': 0 straight through, 1 a seek to 4 s on a stopped transport
       then Play, 2 a seek to 4 s from 2 s while playing. */
    auto play = [&](int how, std::string &tape)
    {
        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        sched.setAuditionSynchronous(true);

        if (!loader.load(path, &sched))
            return false;

        sigc::connection conn = sched.sigDelivered.connect(
            [&tape](const thcEvent &ev)
            {
                if (ev.type != THC_EV_NOTE)
                    return;

                char b[96];

                snprintf(b, sizeof(b), "%.9f %d %d\n", ev.at, ev.channel,
                         ev.u.note.note);
                tape += b;
            });

        if (how == 1)
        {
            sched.seek(4.0);

            if (sched.running() || std::fabs(sched.now() - 4.0) > 1e-5)
                fail("a seek on a stopped transport should wait at 4 s");
        }

        sched.start();

        while (sched.now() < 8.0 - 1e-9)
        {
            if (how == 2 && std::fabs(sched.now() - 2.0) < 1e-9)
            {
                tape.clear();
                sched.seek(4.0);

                if (!sched.running())
                    fail("a seek while playing should go on playing");
            }

            sched.stepTransport(0.02);
            drainSynth();
        }

        sched.stop();
        conn.disconnect();
        drainSynth();

        return true;
    };

    std::string straight, sought, onTheFly;

    if (!play(0, straight) || !play(1, sought) || !play(2, onTheFly))
    {
        fail("the seek piece did not load");
        remove(path.c_str());
        return;
    }

    remove(path.c_str());

    /* Each run between four seconds and just short of eight: where the
       last step of each lands past eight is the stepping's business. */
    auto window = [](const std::string &t)
    {
        std::string out, line;
        std::istringstream lines(t);

        while (std::getline(lines, line))
        {
            const double at = atof(line.c_str());

            if (at >= 4.0 - 1e-9 && at < 7.9)
                out += line + "\n";
        }

        return out;
    };

    const std::string tail = window(straight);

    sought = window(sought);
    onTheFly = window(onTheFly);

    /* At 120 a bar is two seconds, so the bar chain has its downbeat due
       at 4 s exactly: the seek must not swallow it. */
    if (tail.find("4.000000000 2 ") == std::string::npos)
        fail("the straight run should have a note at exactly 4 s");

    if (tail.empty() || sought != tail)
        fail("after a seek to 4 s the piece should play what it plays from "
             "4 s straight through; " + std::to_string(sought.size()) +
             " bytes of tape against " + std::to_string(tail.size()));

    if (onTheFly != tail)
        fail("a seek to 4 s while playing should play on as the piece does "
             "from 4 s; " + std::to_string(onTheFly.size()) + " bytes of "
             "tape against " + std::to_string(tail.size()));
}

/* What a probe draws: each stage keeps the notes it let out. A chance
 * lets out fewer than it was given, a transpose the same number an octave
 * up, and a rewind forgets them. */
static void
checkProbes (const std::map<std::string, thcPlugin *> &plugins,
             thSynth *synth)
{
    const std::string path = thUtil::tempFile("gencheck-probe-");

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << "seed 3;\n"
               "tempo 120;\n"
               "chain c {\n"
               "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
               "    notes = \"C3\"; period = 0.25 beats; hold = 0.1 beats;\n"
               "    vel = 100; };\n"
               "  stage up xform::transpose { semitones = 12; };\n"
               "  stage some xform::chance { prob = 0.5; };\n"
               "  sink { channel = 1; };\n"
               "};\n";
    }

    thcScheduler sched(synth);
    thcGenLoader loader(plugins);

    sched.setAuditionSynchronous(true);

    if (path.empty() || !loader.load(path, &sched))
    {
        fail("the probe piece did not load");
        remove(path.c_str());
        return;
    }

    remove(path.c_str());
    sched.start();

    while (sched.now() < 3.0)
    {
        sched.stepTransport(0.02);
        drainSynth();
    }

    const thcChain *c = sched.chain(0);
    const auto &src = c->stages[0]->out, &up = c->stages[1]->out,
               &some = c->stages[2]->out;
    bool octave = !up.empty();

    for (const thcPlayed &p : up)
        octave = octave && p.note == 60;

    if (src.empty() || up.size() != src.size() || !octave ||
        some.empty() || some.size() >= up.size())
        fail("a probe's notes: " + std::to_string(src.size()) + " out of "
             "euclid, " + std::to_string(up.size()) + " out of transpose, " +
             std::to_string(some.size()) + " out of chance");

    /* What went into the chance is what came out of the transpose. */
    if (c->stages[2]->in.size() != up.size())
        fail("a probe's outlines: " + std::to_string(c->stages[2]->in.size()) +
             " into chance, against " + std::to_string(up.size()) +
             " out of transpose");

    sched.reset();

    if (!c->stages[0]->out.empty() || !c->stages[2]->in.empty())
        fail("a rewind should forget what the stages let out and took in");

    /* A generator placed after another passes the first one's notes on,
       and the arrow after it carries both: so does what a transformer
       after it took in. And a transformer fed live notes takes them in,
       each as long as its release made it. */
    {
        const std::string two = thUtil::tempFile("gencheck-probe2-");

        {
            std::ofstream out(two.c_str(), std::ios::trunc);

            out << "tempo 120;\n"
                   "chain c {\n"
                   "  stage a gen::euclid { steps = 1; fills = 1; "
                   "rotate = 0;\n"
                   "    notes = \"C3\"; period = 1 beats; hold = 0.1 beats;\n"
                   "    vel = 100; };\n"
                   "  stage b gen::euclid { steps = 1; fills = 1; "
                   "rotate = 0;\n"
                   "    notes = \"E3\"; period = 1 beats; hold = 0.1 beats;\n"
                   "    vel = 100; };\n"
                   "  stage up xform::transpose { semitones = 0; };\n"
                   "  sink { channel = 1; };\n"
                   "};\n"
                   "chain keys {\n"
                   "  input midi;\n"
                   "  stage t xform::transpose { semitones = 0; };\n"
                   "  sink { channel = 2; };\n"
                   "};\n";
        }

        thcScheduler s2(synth);
        thcGenLoader l2(plugins);

        s2.setAuditionSynchronous(true);

        if (two.empty() || !l2.load(two, &s2))
            fail("the second probe piece did not load");
        else
        {
            auto key = [&s2](thcEventType type)
            {
                thcEvent ev = {};

                ev.type = type;
                ev.at = s2.now();
                ev.channel = 1;
                ev.u.note.note = 62;
                ev.u.note.velocity = 90;
                ev.u.note.level = 1;
                s2.injectMidiEvent(ev);
            };

            s2.start();

            while (s2.now() < 2.0 - 1e-9)
            {
                if (std::fabs(s2.now() - 0.5) < 1e-9)
                    key(THC_EV_NOTE);

                if (std::fabs(s2.now() - 1.0) < 1e-9)
                    key(THC_EV_NOTEOFF);

                s2.stepTransport(0.02);
                drainSynth();
            }

            auto pitches = [](const std::deque<thcPlayed> &d)
            {
                std::set<int> out;

                for (const thcPlayed &p : d)
                    out.insert(p.note);

                return out;
            };

            const thcChain *pc = s2.chain(0), *kc = s2.chain(1);

            if (pitches(pc->stages[1]->out) != std::set<int>{ 48, 52 } ||
                pitches(pc->stages[2]->in) != std::set<int>{ 48, 52 })
                fail("the arrow after a generator that passes another's "
                     "notes should carry both");

            if (kc->stages[0]->in.size() != 1 ||
                std::fabs(kc->stages[0]->in.front().duration - 0.5) > 0.03)
                fail("a transformer fed a held key should take it in, as "
                     "long as its release made it");
        }

        remove(two.c_str());
    }
}

/* A chain's own seed is its take: what it plays depends on that seed and
 * nothing else -- not the piece's seed, not the chains above it -- and
 * another seed is another take. Two chains of sixteenth notes, each
 * through a coin toss; channel 1 is the seeded one, channel 2 the other.
 */
static void
checkChainSeed (const std::map<std::string, thcPlugin *> &plugins,
                thSynth *synth)
{
    auto chain = [](const std::string &name, int channel,
                    const std::string &seed)
    {
        return "chain " + name + " {\n" + seed +
               "  stage src gen::euclid { steps = 1; fills = 1; "
               "notes = \"C4\"; period = 0.125 s; hold = 0.05 s; };\n"
               "  stage c xform::chance { prob = 0.5; };\n"
               "  sink { channel = " + std::to_string(channel) + "; };\n};\n";
    };
    auto piece = [&](unsigned master, unsigned take, bool above)
    {
        return "seed " + std::to_string(master) + ";\n" +
               (above ? chain("above", 3, "") : "") +
               chain("a", 1, "  seed " + std::to_string(take) + ";\n") +
               chain("b", 2, "");
    };
    auto on = [](const std::string &tape, int channel)
    {
        std::string out;

        for (const Heard &h : notesOf(tape))
            if (h.channel == channel)
                out += std::to_string(h.at) + " ";

        return out;
    };

    const std::string base = renderBody(plugins, synth, "chain-seed",
                                        piece(1, 7, false), 8);
    const struct
    {
        const char *what;
        std::string body;
        bool sameTake, sameOther;
    } cases[] = {
        { "another piece seed", piece(2, 7, false), true, false },
        { "a chain added above it", piece(1, 7, true), true, false },
        { "another take", piece(1, 8, false), false, true },
    };

    if (on(base, 0).empty())
    {
        fail("a seeded chain played nothing");
        return;
    }

    for (const auto &c : cases)
    {
        const std::string tape = renderBody(plugins, synth, "chain-seed",
                                            c.body, 8);

        if ((on(tape, 0) == on(base, 0)) != c.sameTake)
            fail(std::string("a seeded chain under ") + c.what +
                 (c.sameTake ? " played another take"
                             : " played the same take"));

        if ((on(tape, 1) == on(base, 1)) != c.sameOther)
            fail(std::string("an unseeded chain under ") + c.what +
                 (c.sameOther ? " changed" : " did not change"));
    }

    /* The writer: a take given to a chain that had none, which goes above
       its stages where the loader wants it, then another, then none. */
    const std::string path = thUtil::tempFile("gencheck-chain-seed-");
    std::string why;
    auto seedOf = [&](void)
    {
        thcGenEdit::Doc d;
        std::string w;

        return thcGenEdit::describe(path, d, w) == thcGenEdit::OK &&
               d.chains.size() == 2 && d.chains[1].hasSeed
                   ? (long)d.chains[1].seed : -1L;
    };

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << piece(1, 7, false);
    }

    if (thcGenEdit::setChainSeed(path, "b", true, 9, why) != thcGenEdit::OK ||
        seedOf() != 9)
        fail("the writer would not give a chain a seed: " + why);

    if (renderBody(plugins, synth, "chain-seed", slurp(path), 1).empty())
        fail("the piece the seed writer left did not play");

    if (thcGenEdit::setChainSeed(path, "b", true, 10, why) !=
            thcGenEdit::OK || seedOf() != 10)
        fail("the writer would not change a chain's seed: " + why);

    if (thcGenEdit::setChainSeed(path, "b", false, 0, why) !=
            thcGenEdit::OK || seedOf() != -1)
        fail("the writer would not take a chain's seed out: " + why);

    std::filesystem::remove(path);

    const std::string late =
        "chain a {\n  stage src gen::euclid { steps = 1; fills = 1; "
        "notes = \"C4\"; period = 1 s; hold = 0.1 s; };\n  seed 3;\n"
        "  sink { channel = 1; };\n};\n";

    expectReject(plugins, synth, "chain-seed-late", late,
                 "seed must come before its stages");
    expectReject(plugins, synth, "chain-seed-sink",
                 "chain a {\n  input midi;\n  sink { channel = 1; };\n"
                 "  seed 3;\n};\n", "seed after sink");
}

/* Instruments written by the editor: one added above the chains of a piece
 * that had none, a second after it, a chain playing it, and each step a
 * file that loads -- taking one out refused while a chain plays it.
 */
static void
checkInstrumentEdits (const std::map<std::string, thcPlugin *> &plugins,
                      thSynth *synth)
{
    const std::string path = thUtil::tempFile("gencheck-instruments-");
    std::string why;
    auto loads = [&](const char *what)
    {
        if (renderBody(plugins, synth, "instruments", slurp(path), 1).empty())
            fail(std::string("after ") + what + " the piece did not play");
    };
    auto names = [&](void)
    {
        thcGenEdit::Doc d;
        std::string w, out;

        if (thcGenEdit::describe(path, d, w) == thcGenEdit::OK)
            for (const auto &in : d.instruments)
                out += in.name + "=" + in.dsp + " ";

        return out;
    };

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << "tempo 120;\nchain a {\n  stage src gen::euclid { steps = 4; "
               "fills = 2; notes = \"C4\"; period = 0.25 s; };\n"
               "  sink { channel = 1; };\n};\n";
    }

    const std::vector<std::pair<std::string, std::string> > level = {
        { "amp", "20" } };

    if (thcGenEdit::addInstrument(path, "lead", "organ0.dsp", level, why) !=
            thcGenEdit::OK ||
        thcGenEdit::addInstrument(path, "pad", "amb01.dsp",
                                  { { "send", "" } }, why) !=
            thcGenEdit::OK ||
        names() != "lead=organ0.dsp pad=amb01.dsp ")
        fail("the editor would not add two instruments in order: " + why +
             " " + names());

    if (slurp(path).find("instrument lead") > slurp(path).find("chain a"))
        fail("the first instrument was written below the chains");

    loads("adding instruments");

    if (thcGenEdit::addInstrument(path, "lead", "amb01.dsp", {}, why) !=
        thcGenEdit::REFUSED)
        fail("the editor added a second instrument called lead");

    if (thcGenEdit::addChain(path, "tune", 0, "lead", "src", "gen", "euclid",
                             { { "steps", "4" }, { "fills", "1" },
                               { "notes", "\"E4\"" } }, why) !=
        thcGenEdit::OK)
        fail("a chain could not be added on the new instrument: " + why);

    loads("a chain on it");

    if (thcGenEdit::removeInstrument(path, "lead", why) !=
        thcGenEdit::REFUSED)
        fail("an instrument a chain plays was taken out");

    /* Named elsewhere than a sink: another's effect keyed by it, a swap
       stage's list. Either taken out is a file that does not load. */
    const std::string named = slurp(path);
    const struct { const char *what, *add; } elsewhere[] = {
        { "an effect's side chain",
          "instrument duck { dsp \"amb01.dsp\"; effect \"fx/vocoder.dsp\" "
          "{ side = pad; }; };\n" },
        { "a swap stage's list",
          "chain swapper {\n  stage m gen::swap { instruments = "
          "\"lead, pad\"; };\n  sink { channel = 2; };\n};\n" },
    };

    for (const auto &e : elsewhere)
    {
        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << named << e.add;
        }

        if (thcGenEdit::removeInstrument(path, "pad", why) !=
            thcGenEdit::REFUSED)
            fail(std::string("an instrument named by ") + e.what +
                 " was taken out");
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << named;
    }

    if (thcGenEdit::removeChain(path, "tune", why) != thcGenEdit::OK ||
        thcGenEdit::removeInstrument(path, "lead", why) != thcGenEdit::OK ||
        names() != "pad=amb01.dsp ")
        fail("the editor would not take an instrument out: " + why);

    loads("taking it out");
    std::filesystem::remove(path);
}

/* Sections written by the editor: the first above the chains, one after
 * it copying a level, one above `section end;', renamed and resized, the
 * lengths and names the loader would refuse refused, and the last taken
 * out taking the end with it -- the file loading at each step.
 */
static void
checkSectionWrites (const std::map<std::string, thcPlugin *> &plugins,
                    thSynth *synth)
{
    const std::string path = thUtil::tempFile("gencheck-sections-");
    std::string why;
    auto loads = [&](const char *what)
    {
        if (renderBody(plugins, synth, "sections", slurp(path), 1).empty())
            fail(std::string("after ") + what + " the piece did not play");
    };
    auto order = [&](void)
    {
        std::string out;

        for (const std::string &l : sectionLines(slurp(path)))
            out += l.substr(0, l.find_first_of(" ", 8)) + "|";

        return out;
    };

    {
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << "tempo 120;\nchain a {\n  stage src gen::euclid { steps = 4; "
               "fills = 2; notes = \"C4\"; period = 0.25 s; };\n"
               "  sink { channel = 1; };\n};\n";
    }

    if (thcGenEdit::addSection(path, "intro", "8 bars", "", {}, why) !=
            thcGenEdit::OK ||
        slurp(path).find("section intro") > slurp(path).find("chain a"))
        fail("the first section was not written above the chains: " + why);

    loads("a first section");

    if (thcGenEdit::addSection(path, "verse", "16 bars", "intro",
                               { { "a", 0.5 } }, why) != thcGenEdit::OK ||
        slurp(path).find("section verse 16 bars { a = 0.5; };") ==
            std::string::npos)
        fail("a section copying a level was not written: " + why);

    {
        std::string text = slurp(path);
        const size_t at = text.find("chain a");

        text.insert(at, "section end;\n\n");
        std::ofstream out(path.c_str(), std::ios::trunc);

        out << text;
    }

    if (thcGenEdit::addSection(path, "outro", "4 beats", "", {}, why) !=
            thcGenEdit::OK ||
        order() != "section intro|section verse|section outro|section end;|")
        fail("a last section was not written above the end: " + order());

    loads("a section above the end");

    if (thcGenEdit::renameSection(path, "verse", "chorus", why) !=
            thcGenEdit::OK ||
        thcGenEdit::setSectionLength(path, "chorus", "2 s", why) !=
            thcGenEdit::OK ||
        slurp(path).find("section chorus 2 s {") == std::string::npos)
        fail("a section was not renamed and resized: " + why);

    loads("a rename and a new length");

    const struct { const char *what; thcGenEdit::Result r; } refused[] = {
        { "a length with no unit",
          thcGenEdit::setSectionLength(path, "chorus", "4", why) },
        { "a length of nothing",
          thcGenEdit::setSectionLength(path, "chorus", "0 bars", why) },
        { "a length in ms",
          thcGenEdit::setSectionLength(path, "chorus", "40 ms", why) },
        { "a section called end",
          thcGenEdit::addSection(path, "end", "4 bars", "", {}, why) },
        { "a second section called intro",
          thcGenEdit::addSection(path, "intro", "4 bars", "", {}, why) },
        { "a rename onto another section",
          thcGenEdit::renameSection(path, "chorus", "intro", why) },
        { "a length the lexer reads as no number",
          thcGenEdit::setSectionLength(path, "chorus", ".5 bars", why) },
        { "a chain given two levels",
          thcGenEdit::addSection(path, "twice", "4 bars", "",
                                 { { "a", 0 }, { "a", 0.5 } }, why) },
    };

    for (const auto &c : refused)
        if (c.r != thcGenEdit::REFUSED)
            fail(std::string("the editor wrote ") + c.what);

    for (const char *name : { "intro", "chorus", "outro" })
        if (thcGenEdit::removeSection(path, name, why) != thcGenEdit::OK)
            fail(std::string("section ") + name + " was not taken out: " +
                 why);

    if (slurp(path).find("section") != std::string::npos)
        fail("the last section out left its end behind");

    loads("every section taken out");

    /* Where a section goes in pieces laid out otherwise: below a meter
       the chains come before, beside an end sharing its line, and after
       a section whose line ends in a comment, which stays with it. */
    const std::string chainA =
        "chain a {\n  stage src gen::euclid { steps = 4; fills = 2; "
        "notes = \"C4\"; period = 0.25 s; };\n  sink { channel = 1; };\n};\n";
    const struct { const char *what, *before, *after, *want; } placed[] = {
        { "below a meter after the chains",
          "", "meter 3;\n", "meter 3;\nsection new 4 bars { };" },
        { "beside an end sharing a line",
          "section a 4 bars { }; section end;\n", "",
          "section a 4 bars { }; section new 4 bars { }; section end;" },
        { "after a section and its comment",
          "section a 4 bars { };  # the quiet start\n", "",
          "# the quiet start\nsection new 4 bars { };" },
    };

    for (const auto &c : placed)
    {
        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << "tempo 120;\n" << c.before << chainA << c.after;
        }

        if (thcGenEdit::addSection(path, "new", "4 bars", "", {}, why) !=
                thcGenEdit::OK ||
            slurp(path).find(c.want) == std::string::npos)
            fail(std::string("a section ") + c.what + " went elsewhere: " +
                 slurp(path));

        loads(c.what);
    }

    std::filesystem::remove(path);
}

static void
checkChainStart (const std::map<std::string, thcPlugin *> &plugins,
                 thSynth *synth)
{
    const std::string body =
        "tempo 120;\n"
        "chain late {\n"
        "  stage src gen::euclid { steps = 1; fills = 1; notes = \"C4\";"
        " period = 1 s; hold = 0.1 s; };\n"
        "  start = 2 s;\n"
        "  sink { channel = 1; };\n"
        "};\n";
    const std::string path = thUtil::tempFile("gencheck-chain-start-");

    if (path.empty())
    {
        fail("could not write the delayed-chain piece");
        return;
    }

    {
        std::ofstream out(path.c_str(), std::ios::trunc);
        out << body;
    }

    thcScheduler sched(synth);
    thcGenLoader loader(plugins);

    if (!loader.load(path, &sched))
        fail("delayed chain did not load: " +
             (loader.errors().empty() ? std::string("unknown error") :
                                        loader.errors()[0]));
    else
    {
        const std::string first = render(sched, 3.1, 0.02);

        if (first.find("N 2 0 60 ") != 0 ||
            first.find("N 1 ") != std::string::npos)
            fail("delayed chain did not first sound at two seconds");

        sched.reset();

        if (render(sched, 3.1, 0.02) != first)
            fail("delayed chain changed after rewind");

        thcGenEdit::Doc doc;
        std::string why;

        if (thcGenEdit::describe(path, doc, why) != thcGenEdit::OK ||
            doc.chains.size() != 1 || doc.chains[0].startText != "2 s")
            fail("the editor lost the chain's authored start");

        if (thcGenEdit::setParam(path, "late", 0, "period", "1 s", why)
            != thcGenEdit::OK || slurp(path) != body)
            fail("the writer changed the delayed chain while editing a stage");

        /* And the writer the panel's entry calls: a start moved, then
           taken out, then put back on a chain that has none -- the last
           of the three is the insert, which goes above the stages. */
        auto startOf = [&](void)
        {
            thcGenEdit::Doc d;
            std::string w;

            return thcGenEdit::describe(path, d, w) == thcGenEdit::OK &&
                   d.chains.size() == 1 ? d.chains[0].startText
                                        : std::string("<unreadable>");
        };

        if (thcGenEdit::setChainStart(path, "late", "4 beats", why)
                != thcGenEdit::OK || startOf() != "4 beats")
            fail("the writer would not move the chain's start");

        if (thcGenEdit::setChainStart(path, "late", "", why)
                != thcGenEdit::OK || !startOf().empty())
            fail("the writer would not take the chain's start out");

        if (thcGenEdit::setChainStart(path, "late", "1 bars", why)
                != thcGenEdit::OK || startOf() != "1 bars")
            fail("the writer would not give a chain a start it had none");

        thcScheduler after(synth);
        thcGenLoader reload(plugins);

        if (!reload.load(path, &after))
            fail("the piece the start writer left did not load: " +
                 (reload.errors().empty() ? std::string("unknown error")
                                          : reload.errors()[0]));

        if (thcGenEdit::setChainStart(path, "late", "2", why)
                != thcGenEdit::REFUSED ||
            thcGenEdit::setChainStart(path, "late", "2 fortnights", why)
                != thcGenEdit::REFUSED ||
            thcGenEdit::setChainStart(path, "nosuch", "2 s", why)
                != thcGenEdit::NOT_FOUND)
            fail("the start writer accepted what the loader would refuse");
    }

    std::filesystem::remove(path);

    const std::string clocked =
        "tempo 120;\nchain c { start = 4 beats;"
        " stage s gen::euclid { steps = 1; fills = 1; notes = \"C4\";"
        " period = 1 s; hold = 0.1 s; };"
        " sink { channel = 1; }; };\n";
    const std::string beatTape = renderBody(plugins, synth, "chain-beat-start",
                                             clocked, 2.1);

    if (beatTape.find("N 2 0 60 ") != 0)
        fail("a chain start in beats did not follow the tempo");

    {
        const std::string beatPath = thUtil::tempFile("gencheck-beat-start-");

        if (!beatPath.empty())
        {
            {
                std::ofstream out(beatPath.c_str(), std::ios::trunc);
                out << clocked;
            }

            thcScheduler clock(synth);
            thcGenLoader beatLoader(plugins);

            if (!beatLoader.load(beatPath, &clock))
                fail("could not load the clocked chain");
            else
            {
                std::vector<double> heard;
                sigc::connection conn = clock.sigDelivered.connect(
                    [&heard](const thcEvent &ev) {
                        if (ev.type == THC_EV_NOTE)
                            heard.push_back(ev.at);
                    });

                clock.start();
                clock.stepTransportTo(1.0);
                clock.setTempo(60);
                clock.stepTransportTo(2.9);

                if (!heard.empty())
                    fail("beat-valued chain started before the new tempo's beat");

                clock.stepTransportTo(3.0);

                if (heard.empty() || !near(heard[0], 3.0))
                    fail("beat-valued chain did not move with a tempo change");

                conn.disconnect();
            }

            std::filesystem::remove(beatPath);
        }
        else
            fail("could not write the clocked-chain piece");
    }

    expectReject(plugins, synth, "chain-start-unit",
        "chain c { start = 2; stage s gen::eno_line { };"
        " sink { channel = 1; }; };", "start needs a unit");
    expectReject(plugins, synth, "chain-start-twice",
        "chain c { start = 1 s; start = 2 s;"
        " stage s gen::eno_line { }; sink { channel = 1; }; };",
        "sets start twice");
    /* A chain written on one line. An insert anchored on the first
       newline after the `chain' keyword lands past the chain's own
       closing brace here, which is a file the next load refuses. */
    {
        const std::string flat =
            "chain one { stage s gen::euclid { steps = 1; fills = 1;"
            " notes = \"C4\"; period = 1 s; hold = 0.1 s; };"
            " sink { channel = 1; }; };\n";
        const std::string path = thUtil::tempFile("gencheck-flat-chain-");
        std::string why;

        if (path.empty())
            fail("could not write the one-line chain");
        else
        {
            {
                std::ofstream out(path.c_str(), std::ios::trunc);
                out << flat;
            }

            if (thcGenEdit::setChainStart(path, "one", "1 s", why)
                    != thcGenEdit::OK ||
                thcGenEdit::setChainInput(path, "one", true, why)
                    != thcGenEdit::OK)
                fail("the editor would not write into a one-line chain");

            thcGenEdit::Doc doc;

            if (thcGenEdit::describe(path, doc, why) != thcGenEdit::OK ||
                doc.chains.size() != 1 ||
                doc.chains[0].startText != "1 s" ||
                !doc.chains[0].inputMidi)
                fail("a one-line chain lost what the editor wrote into it: "
                     + slurp(path));

            clearChannels(synth);
            drainSynth();

            thcScheduler flatSched(synth);
            thcGenLoader flatLoader(plugins);

            if (!flatLoader.load(path, &flatSched))
                fail("the one-line chain the editor wrote does not load: " +
                     (flatLoader.errors().empty()
                          ? std::string("unknown error")
                          : flatLoader.errors()[0]));

            std::filesystem::remove(path);
        }
    }

    expectReject(plugins, synth, "chain-start-after-sink",
        "chain c { stage s gen::eno_line { }; sink { channel = 1; };"
        " start = 1 s; };", "start after sink");
    expectReject(plugins, synth, "chain-start-negative",
        "chain c { start = -1 s; stage s gen::eno_line { };"
        " sink { channel = 1; }; };", "start wants a nonnegative time");

    /* A bar is meter beats, folded as the start is read, so a meter
       under one could not mean what it says -- the same rule a section
       in bars is held to, and the one this adds a second caller to. */
    expectReject(plugins, synth, "chain-start-bars-then-meter",
        "chain c { start = 1 bars; stage s gen::eno_line { };"
        " sink { channel = 1; }; };\nmeter 3;",
        "meter must come before the first section, cue or chain start in "
        "bars");

    /* A start holds generators back, and a chain fed by live MIDI has
       none to hold. */
    expectReject(plugins, synth, "chain-start-no-generator",
        "chain c { start = 1 s; input midi;"
        " stage x xform::echo { }; sink { channel = 1; }; };",
        "has no generator stage");
}


/* ---- voice leading (PIECES_PLAN.md 3a) ---------------------------------
 *
 * A chord is which notes are in it; a voicing is which octave each of
 * them is sung in. xform::harmonize only ever had the second one
 * answer to the first -- stack the degrees on the root, wherever the
 * root happens to be -- so a progression moved in parallel blocks and
 * the ear heard three chords rather than three voices. `lead' keeps the
 * notes and chooses the octaves, and what is asked here is exactly
 * that split:
 *
 * 1. The led chord has the same notes as the stacked one. A stage that
 *    quietly spelled something else when it was turned on would be a
 *    second harmonizer wearing this one's name, and no amount of
 *    smooth voice leading would make up for it.
 * 2. It moves the voices less. Measured on the tape and compared
 *    against the stacking, because "sounds smoother" is not a gate.
 * 3. No voice moves more than a fourth, and one of them holds its
 *    pitch across a chord change -- the common tone, which is the
 *    thing a listener actually hears.
 * 4. `lead = 0' is the stack it always was.
 * 5. Repeated roots do not drift: the same chord twice running is the
 *    same voicing twice running.
 * 6. `span' is a fence around the root. A root an octave down drags
 *    its chord after it, and a span wide enough to allow it leaves the
 *    voices where they were.
 * 7. No voice lands on the root's own pitch, which is a unison and a
 *    voice thrown away.
 */

/* The chords of a tape: the notes that arrive together, low to high. */
static std::vector<std::vector<int> >
chordsOf (const std::vector<Heard> &h)
{
    std::vector<std::vector<int> > out;

    for (size_t i = 0; i < h.size(); i++)
    {
        if (out.empty() || h[i].at - h[i - 1].at > 1e-6)
            out.push_back(std::vector<int>());

        out.back().push_back(h[i].note);
    }

    for (size_t i = 0; i < out.size(); i++)
        std::sort(out[i].begin(), out[i].end());

    return out;
}

/* How far the voices travel from one chord to the next, added up, and
 * the furthest any single one of them goes.
 *
 * The pairing is by register -- the lowest voice of one chord answers
 * the lowest of the next -- because that is all "a voice" can mean once
 * the chords are only pitches on a tape, and because a voicing that
 * crossed its voices to look still would be a worse voicing anyway. */
static long
travel (const std::vector<std::vector<int> > &c, int *worst)
{
    long sum = 0;

    if (worst)
        *worst = 0;

    for (size_t i = 1; i < c.size(); i++)
    {
        if (c[i].size() != c[i - 1].size())
            continue;

        for (size_t v = 0; v < c[i].size(); v++)
        {
            const int d = abs(c[i][v] - c[i - 1][v]);

            sum += d;

            if (worst && d > *worst)
                *worst = d;
        }
    }

    return sum;
}

/* ---- modes: scales in a tuning's degrees ---------------------------------
 *
 * 19-EDO's seven-of-nineteen major (keys 60 63 66 68 71 74 77, then 79 an
 * octave up) and a 3/1 tritave of three degrees, two of them chosen. The
 * tritave is there because it breaks everything a stage could get right by
 * accident: its period is three keys, not twelve, and its keys are not
 * evenly spaced, so key 62 is more than seven semitones above key 60. And
 * one whose first two degrees are six cents apart, where the nearest key
 * and the nearest pitch are not the same key. */
static const char *const kEdo19 =
    "tuning t { edo = 19; }; scale m degrees t \"0 3 6 8 11 14 17\";\n";
static const char *const kTritave =
    "tuning t { scale = \"7/6 3/2 3/1\"; }; scale m degrees t \"0 2\";\n";
static const char *const kNarrow =
    "tuning t { scale = \"380.0 5/4 3/1\"; }; scale m degrees t \"0 2\";\n";
/* Keys 0.02 cent apart, just over the smallest gap a degree scale takes:
   key 61 midway between members 60 and 62, a tie the lower key wins;
   and key 61 0.04 cent over 60 and 0.02 under 62, which 62 wins. */
static const char *const kMidway =
    "tuning t { scale = \"0.02 0.04 1200.0\"; };"
    " scale m degrees t \"0 2\";\n";
static const char *const kNearer =
    "tuning t { scale = \"0.04 0.06 1200.0\"; };"
    " scale m degrees t \"0 2\";\n";

/* One stage, under one note a second, two of them. */
static std::string
modePiece (const char *tuning, const char *note, const std::string &stage)
{
    return std::string("seed 1931;\n") + tuning +
           "chain c { stage s gen::euclid { steps = 1; fills = 1; ahead = 1;"
           " notes = \"" + note + "\"; period = 1 s; hold = 0.1 s; };"
           " stage x xform::" + stage + "; sink { channel = 1; }; };";
}

static std::string
keysText (const std::vector<int> &keys)
{
    std::string out;

    for (int k : keys)
        out += (out.empty() ? "" : " ") + std::to_string(k);

    return out;
}

static void
checkModes (const std::map<std::string, thcPlugin *> &plugins,
            thSynth *synth)
{
    /* Every key, in order. Each case names the rule it holds a stage to. */
    struct Exact { const char *tuning, *note, *stage; std::vector<int> keys; };
    const Exact exact[] = {
        /* Quantize's nearest by pitch, the lower on a tie: 67 is a step
           from 66 and from 68. */
        { kEdo19, "G4", "quantize { mode = m; }", { 66, 66 } },
        /* And 59, where rounding puts 60 7e-15 semitones nearer than 58:
           still a tie. */
        { kEdo19, "B3", "quantize { mode = m; }", { 58, 58 } },
        { kEdo19, "C#4", "quantize { mode = m; }", { 60, 60 } },
        /* Key 61 sounds 0.06 semitones under key 62 and 3.8 over 60. */
        { kNarrow, "C#4", "quantize { mode = m; }", { 62, 62 } },
        /* Keys exactly 0.01 cent apart, the floor itself, which the
           cents sums put a rounding either side of it. */
        { "tuning t { scale = \"0.01 1200.0\"; }; scale m degrees t \"0\";\n",
          "C4", "quantize { mode = m; }", { 60, 60 } },
        { kMidway, "C#4", "quantize { mode = m; }", { 60, 60 } },
        { kNearer, "C#4", "quantize { mode = m; }", { 62, 62 } },
        /* The pickup from mode tones, into a target that is not one. */
        { kEdo19, "C#4", "run { mode = m; prob = 1; steps = 3; "
          "time = 0.375 s; }", { 61, 55, 58, 60, 61 } },
        { kEdo19, "C#4", "run { mode = m; prob = 1; steps = -3; "
          "time = 0.375 s; }", { 61, 68, 66, 63, 61 } },
        /* C4 to G5 is seven mode tones, counted past the departure. */
        { kEdo19, "C#4", "follow { mode = m; roots = \"C4 G5\"; "
          "every = 1 s; }", { 61, 79 } },
        { kEdo19, "C#4", "follow { mode = m; roots = \"G5 C4\"; "
          "every = 1 s; }", { 61, 44 } },
        /* `octave = -1', `o' and `d' are the period: 19 keys, then 3. */
        { kEdo19, "C4", "bassline { mode = m; pattern = \"rtfod\"; "
          "step = 0.0625 s; }", { 41, 47, 52, 60, 22, 41, 47, 52, 60, 22 } },
        { kTritave, "C4", "bassline { mode = m; pattern = \"rtfod\"; "
          "step = 0.0625 s; }", { 57, 60, 63, 60, 54, 57, 60, 63, 60, 54 } },
        /* A fifth (11, perfect) to open, then a third (5) above the
           melody's next note, falling as it rises: contrary, where 11
           again would be parallel fifths. */
        { kEdo19, "C4 D#4", "counterpoint { mode = m; below = 0;"
          " intervals = \"5 6 11p 19p\"; }", { 60, 71, 63, 68 } },
        /* Against a melody rising A#3 to C4, 66 and 71 both fall from
           77 and tie in semitones, and the closer 66 wins. Counted in
           keys, 66's leap of 11 would cost 4 to 71's 1. */
        { kEdo19, "A#3 C4", "counterpoint { mode = m; below = 0;"
          " intervals = \"5 6 11p 19p\"; }", { 58, 77, 60, 66 } },
        /* No mode: the twelve-key rules as they were. From 48, 60
           leaps 12 for (12 - 3) / 2 = 4 and 59 leaps 11 for 4: a tie
           the closer 60 wins. Rounding the 4.5 up would give it to 59. */
        { kEdo19, "G3 D#5", "counterpoint { below = 1; }",
          { 55, 48, 75, 60 } },
        /* One degree to 3/1: from key 0 to 126 the voice leaps 2396
           semitones and scores -1201, and it is still the only voice
           there is. */
        { "tuning t { scale = \"3/1\"; }; scale m degrees t \"0\";\n",
          "C#-1 G9", "counterpoint { mode = m; intervals = \"1p\";"
          " below = 1; }", { 1, 0, 127, 126 } },
        /* Below, by the tritave's period of three keys. */
        { kTritave, "C4", "counterpoint { mode = m; below = 1; pass = 0;"
          " intervals = \"3p\"; }", { 57, 57 } },
    };

    for (const Exact &e : exact)
    {
        std::vector<int> keys;

        for (const Heard &h : playBody(plugins, synth, e.stage,
                                       modePiece(e.tuning, e.note, e.stage),
                                       1.5))
            keys.push_back(h.note);

        if (keys != e.keys)
            fail(std::string("mode: ") + e.stage + " on " + e.note +
                 " played " + keysText(keys) + ", wanted " +
                 keysText(e.keys));
    }

    /* The ladders: generators, so a chain of their own. */
    struct Ladder { const char *tuning, *stage; std::vector<int> keys; };
    const Ladder ladders[] = {
        { kEdo19, "ca { mode = m; notes = \"C4\"; rule = 255; trigger = 1;"
          " width = 9; period = 2 s; }",
          { 60, 63, 66, 68, 71, 74, 77, 79, 82 } },
        { "tuning t { scale = \"5/4 3/2 3/1\"; }; scale m degrees t \"0 2\";",
          "lsystem { mode = m; notes = \"C4\"; axiom = \"-F+F+F+F\";"
          " depth = 0; step = 0.4 s; }", { 59, 60, 62, 63 } },
        /* From the member nearest G9, 125; the next is off the top. */
        { kEdo19, "lsystem { mode = m; notes = \"G9\"; axiom = \"F+F\";"
          " depth = 0; step = 1 s; }", { 125 } },
        /* No mode: the whole pool, wrapping by twelve. */
        { kEdo19, "lsystem { notes = \"C4 E4\"; axiom = \"-F+F+F+F\";"
          " depth = 0; step = 0.4 s; }", { 52, 60, 64, 72 } },
        /* A board's rows, bottom up, from the member nearest C#4. */
        { kEdo19, "grid { mode = m; notes = \"C#4\"; steps = 1; rows = 8;"
          " cells = \"x/x/x/x/x/x/x/x\"; period = 2 s; }",
          { 60, 63, 66, 68, 71, 74, 77, 79 } },
        { kEdo19, "life { mode = m; notes = \"C#4\"; width = 3; height = 8;"
          " board = \"O../O../O../O../O../O../O../O..\"; trigger = 1;"
          " period = 2 s; }", { 60, 63, 66, 68, 71, 74, 77, 79 } },
        /* Across the tritave's period of three keys. */
        { "tuning t { scale = \"5/4 3/2 3/1\"; }; scale m degrees t \"0 2\";",
          "grid { mode = m; notes = \"C4\"; steps = 1; rows = 4;"
          " cells = \"x/x/x/x\"; period = 2 s; }", { 60, 62, 63, 65 } },
        /* Rows over the top of the keyboard are silent. */
        { kEdo19, "grid { mode = m; notes = \"G9\"; steps = 1; rows = 3;"
          " cells = \"x/x/x\"; period = 2 s; }", { 125 } },
        { kEdo19, "life { mode = m; notes = \"G9\"; width = 3; height = 3;"
          " board = \"O../O../O..\"; trigger = 1; period = 2 s; }", { 125 } },
    };

    for (const Ladder &l : ladders)
    {
        std::vector<int> keys;

        for (const Heard &h : playBody(plugins, synth, l.stage,
                 std::string(l.tuning) + "chain c { stage src gen::" +
                 l.stage + "; sink { channel = 1; }; };", 1.5))
            keys.push_back(h.note);

        if (keys != l.keys)
            fail(std::string("mode: ") + l.stage + " played " +
                 keysText(keys) + ", wanted " + keysText(l.keys));
    }

    /* The seeded ones: how many, and only keys the mode allows. */
    struct Drawn { const char *tuning, *note, *stage; std::vector<int> allowed;
                   size_t count; };
    const Drawn drawn[] = {
        { kEdo19, "C4", "vary { mode = m; leap = 1; }", { 41, 79 }, 2 },
        { kTritave, "C4", "vary { mode = m; leap = 1; }", { 57, 63 }, 2 },
        /* A period wider than half the keyboard fits neither way. */
        { "tuning t { edo = 128; }; scale m degrees t \"0\";\n", "C4",
          "vary { mode = m; leap = 1; }", { 60 }, 2 },
        { kEdo19, "C#4", "vary { mode = m; approach = 1; }",
          { 60, 61, 63 }, 4 },
        { kTritave, "C4", "vary { mode = m; ornament = 1; }",
          { 59, 60, 62 }, 6 },
        /* Two semitones of 19-EDO reach three keys either way. */
        { kEdo19, "C4", "cloud { mode = m; pitch = 2; count = 8; "
          "time = 0.1 s; pass = 0; }", { 58, 60, 63 }, 16 },
        { kTritave, "C4", "cloud { mode = m; pitch = 7; count = 8; "
          "time = 0.1 s; pass = 0; }", { 60 }, 16 },
        /* No member in reach: the copies keep the note, as with a scale. */
        { kEdo19, "C#4", "cloud { mode = m; pitch = 0; count = 2; "
          "time = 0.1 s; pass = 0; }", { 61 }, 4 },
    };

    for (const Drawn &d : drawn)
    {
        std::vector<int> keys;

        for (const Heard &h : playBody(plugins, synth, d.stage,
                                       modePiece(d.tuning, d.note, d.stage),
                                       1.5))
            keys.push_back(h.note);

        bool allowed = keys.size() == d.count;

        for (int k : keys)
            allowed = allowed && std::find(d.allowed.begin(), d.allowed.end(),
                                           k) != d.allowed.end();

        if (!allowed)
            fail(std::string("mode: ") + d.stage + " on " + d.note +
                 " played " + keysText(keys) + ", wanted " +
                 std::to_string(d.count) + " of " + keysText(d.allowed));
    }

    /* `pitch' read per note, so a knob that moves it is heard at once:
       off the mode at reach 0, the one member within a semitone after. */
    {
        const std::string body = std::string("seed 1931; tempo 240;\n") +
            kEdo19 + "@reach = 0;\n"
            "section narrow 1 bars { @reach = 0; };\n"
            "section wide 1 bars { @reach = 1; };\n"
            "chain c { stage s gen::euclid { steps = 1; fills = 1;"
            " notes = \"C#4\"; period = 1 s; hold = 0.1 s; };"
            " stage x xform::cloud { mode = m; pitch = @reach; pass = 0;"
            " count = 2; time = 0.1 s; }; sink { channel = 1; }; };";
        std::vector<int> keys;

        for (const Heard &h : playBody(plugins, synth, "cloud reach", body,
                                       1.5))
            keys.push_back(h.note);

        if (keys != std::vector<int>({ 61, 61, 60, 60 }))
            fail("mode: cloud's reach from a knob played " + keysText(keys) +
                 ", wanted 61 61 60 60");
    }

    /* Chords: quantize into harmonize, stacked and then led. Led, the
       second chord keeps its voices where the first left them. */
    const std::string triads =
        "chain c { stage src gen::euclid { notes = \"C4 G5\"; steps = 2;"
        " fills = 2; period = 1 s; }; stage q xform::quantize { mode = m; };"
        " stage h xform::harmonize { mode = m; voices = 3; step = 2; LEAD };"
        " sink { channel = 1; }; };";
    auto withLead = [&](const char *lead)
    {
        std::string body = triads;

        body.replace(body.find("LEAD"), 4, lead);

        return kEdo19 + body;
    };

    if (chordsOf(playBody(plugins, synth, "triads", withLead(""), 1.5)) !=
        std::vector<std::vector<int> >({ { 60, 66, 71 }, { 79, 85, 90 } }))
        fail("mode: 19-EDO triads, or the period above them");

    if (chordsOf(playBody(plugins, synth, "led triads",
                          withLead("lead = 1;"), 1.5)) !=
        std::vector<std::vector<int> >({ { 60, 66, 71 }, { 66, 71, 79 } }))
        fail("mode: led 19-EDO triads");

    {
        const std::string body = std::string(kNarrow) +
            "chain c { stage src gen::euclid { notes = \"C#4\"; steps = 1;"
            " fills = 1; }; stage q xform::quantize { mode = m; };"
            " stage h xform::harmonize { mode = m; voices = 3; step = 2; };"
            " sink { channel = 1; }; };";
        auto chords = chordsOf(playBody(plugins, synth, "tritave", body,
                                        0.05));

        if (chords.empty() ||
            chords.front() != std::vector<int>({ 62, 65, 68 }))
            fail("mode: a chord by pitch, a period of three keys");
    }

    /* A degree piece through a source edit and a seek: the editor keeps
       declarations it does not index, and a seek rebuilds the modes. */
    {
        const std::string path = thUtil::tempFile("gencheck-modes-");
        std::string why;

        std::ofstream(path) << withLead("");

        if (thcGenEdit::setParam(path, "c", 2, "voices", "2", why) !=
            thcGenEdit::OK)
            fail("mode: editing a degree piece: " + why);

        const std::string edited = slurp(path);

        {
            thcScheduler sched(synth);
            thcGenLoader loader(plugins);

            sched.setAuditionSynchronous(true);

            if (!loader.load(path, &sched))
                fail("mode: the edited degree piece did not load");
            else
            {
                sched.seek(0.8);

                if (chordsOf(notesOf(render(sched, 1.5, 0.02))) !=
                    std::vector<std::vector<int> >({ { 79, 85 } }))
                    fail("mode: a degree chord after a seek");
            }
        }

        remove(path.c_str());

        if (edited.find(kEdo19) != 0)
            fail("mode: a source edit lost the degree declarations");
    }

    /* Spans: a tie lengthens the attack before it, and retrograde,
       invert, shift and then move whole spans, a rest-only term included. */
    {
        struct Spans { const char *phrase; size_t slots;
                       std::vector<thcGenLoader::NoteSpan> notes; };
        const Spans spans[] = {
            { "\"0 0 2 4\" with knocks", 8,
              { {60,0,1}, {60,1,2}, {66,4,2}, {71,6,1} } },
            { "\"\" with pause then retrograde \"4 2 1 -1\" with knocks", 11,
              { {58,4,1}, {63,5,2}, {66,8,2}, {71,10,1} } },
            { "knock", 8, { { 60, 0, 1 }, { 60, 1, 2 }, { 66, 4, 2 },
                            { 71, 6, 1 } } },
            { "\". . .\"", 3, {} },
            { "\". 0 _ _\"", 4, { { 60, 1, 3 } } },
            { "retrograde short", 4, { { 66, 1, 1 }, { 60, 2, 2 } } },
            { "invert short", 4, { { 60, 0, 2 }, { 55, 2, 1 } } },
            { "\"0 _\" then shift 1 retrograde invert short", 6,
              { { 60, 0, 2 }, { 58, 3, 1 }, { 63, 4, 2 } } },
            { "retrograde invert \"0 _ 2 .\"", 4,
              { { 55, 1, 1 }, { 60, 2, 2 } } },
            { "short then retrograde short", 8,
              { { 60, 0, 2 }, { 66, 2, 1 }, { 66, 5, 1 }, { 60, 6, 2 } } },
            { "retrograde short then short", 8,
              { { 66, 1, 1 }, { 60, 2, 2 }, { 60, 4, 2 }, { 66, 6, 1 } } },
            { "short then retrograde \". . .\" then short", 11,
              { { 60, 0, 2 }, { 66, 2, 1 }, { 60, 7, 2 }, { 66, 9, 1 } } },
        };

        for (const Spans &sp : spans)
        {
            thcScheduler sched(synth);
            thcGenLoader loader(plugins);
            const std::string piece = std::string(kEdo19) +
                "rhythm knocks \"x x _ . x _ x .\"; rhythm pause \". . .\";"
                "motif knock \"0 0 _ . 2 _ 4 .\"; motif short \"0 _ 2 .\";"
                " phrase p in m from C4 " + sp.phrase + ";";
            const thcGenLoader::ResolvedPhrase *got =
                loader.loadText(piece, "spans.gen", &sched) ?
                loader.resolvedPhrase("p") : nullptr;
            bool same = got && got->slots == sp.slots &&
                        got->notes.size() == sp.notes.size() &&
                        got->hasTies == !sp.notes.empty();

            for (size_t i = 0; same && i < sp.notes.size(); i++)
                same = got->notes[i].key == sp.notes[i].key &&
                       got->notes[i].start == sp.notes[i].start &&
                       got->notes[i].length == sp.notes[i].length;

            if (!same)
                fail(std::string("phrase spans of ") + sp.phrase);
        }
    }

    /* In a plain scale a phrase counts that scale's notes in every octave,
       however it is written: the keys the same degrees give in twelve equal
       steps. */
    {
        const struct { const char *plain, *degrees; } scales[] = {
            { "C3 D3 E3 F3 G3 A3 B3", "0 2 4 5 7 9 11" },
            { "A4 C3 . G2 D5 E4 C5", "0 2 4 7 9" },
            { "F#4 C4", "0 6" },
        };
        const char *const phrases[] = {
            "\"0 1 _ . -1 7\"", "a then shift 2 a", "invert a", "retrograde a with r",
            "(a stretch 2 then shift -1 \"2\" repeat 2) repeat 2",
        };
        const auto spansOf = [&](const std::string &scale, const std::string &phrase)
        {
            thcScheduler sched(synth);
            thcGenLoader loader(plugins);
            std::vector<std::vector<size_t> > spans;
            if (!loader.loadText(scale + " motif a \"0 1 3\"; rhythm r \"x . X _ x\";"
                                 " phrase p in s from C5 " + phrase + ";", "plain.gen", &sched))
            {
                fail("phrase in a plain scale: " + loader.errors().front());
                return spans;
            }
            const auto *got = loader.resolvedPhrase("p");
            spans.push_back({got->slots});
            for (const auto &note : got->notes)
                spans.push_back({(size_t)note.key, note.start, note.length, note.accented});
            return spans;
        };
        for (const auto &scale : scales)
            for (const char *phrase : phrases)
            {
                const auto plain = spansOf(std::string("scale s \"") + scale.plain + "\";", phrase);
                if (plain.size() < 2 ||
                    plain != spansOf(std::string("tuning t { edo = 12; }; scale s degrees t \"") +
                                     scale.degrees + "\";", phrase))
                    fail(std::string("phrase in \"") + scale.plain + "\": " + phrase);
            }

        for (const char *instrument : { "", " tuning = t;" })
            if (playBody(plugins, synth, "plain phrase",
                         std::string("tuning t { edo = 19; }; scale s \"C4 D4 E4\";"
                         " instrument keys { dsp \"pluck.dsp\";") + instrument + " };"
                         " phrase p in s from C4 \"0 1 2\"; phrase q in s from C4 \"0 _\";"
                         " chain c { stage a gen::euclid { notes = p; }; sink { instrument = keys; }; };"
                         " chain d { stage a gen::phrase { phrase = q; };"
                         " sink { instrument = keys; }; };", 0.05).size() < 2)
                fail(std::string("a plain scale's phrase on an instrument with") +
                     (*instrument ? " a tuning" : " no tuning"));
    }

    /* A figure's call plays what its body does with the motifs written in.
       Each random piece is written twice, once with figures and once with
       every parameter and call a motif declared in its place. */
    {
        uint32_t state = 1;
        const auto roll = [&](uint32_t sides)
        {
            state = state * 1664525 + 1013904223;
            return (state >> 16) % sides;
        };
        /* `$0' and `$1' are a body's parameters, and `@' the calls it makes,
           in order. */
        struct Call { int figure; std::string args[2]; };
        struct Body { std::string text; std::vector<Call> calls; };
        const auto body = [&](int figures, bool params)
        {
            Body made;
            const auto atom = [&]() -> std::string
            {
                const char *const plain[] = { "\"0 2\"", "\"1 _ .\"", "rise", "gap" };
                return params && roll(3) ? (roll(2) ? "$0" : "$1") : plain[roll(4)];
            };
            const int terms = 1 + roll(3);
            const bool group = roll(4) == 0;
            for (int i = 0; i < terms; i++)
            {
                const char *const before[] = { "", "", "shift 1 ", "invert ", "retrograde ",
                                               "shift -2 invert " };
                const char *const after[] = { "", "", "", " repeat 2", " stretch 2" };
                made.text += i ? " then " : group ? "(" : "";
                made.text += before[roll(6)];
                if (figures && roll(2))
                {
                    Call call{ (int)roll(figures), {} };
                    for (std::string &arg : call.args)
                    {
                        arg = (roll(3) ? "" : "shift 1 ") + atom();
                        if (roll(3) == 0)
                            arg += " then " + atom();
                    }
                    made.calls.push_back(call);
                    made.text += "@";
                }
                else
                    made.text += atom();
                made.text += roll(8) ? "" : " with two";
                made.text += after[roll(5)];
            }
            if (group)
                made.text += ") repeat 2";
            return made;
        };
        const auto filled = [](std::string text, const std::string &a, const std::string &b)
        {
            for (size_t at; (at = text.find('$')) != std::string::npos; )
                text.replace(at, 2, text[at + 1] == '0' ? a : b);
            return text;
        };
        const std::string head = std::string(kEdo19) + "rhythm two \"x . X _\";"
            " motif rise \"0 1\"; motif gap \"0 . 2\";";
        const auto spansOf = [&](const std::string &piece)
        {
            thcScheduler sched(synth);
            thcGenLoader loader(plugins);
            std::vector<std::vector<size_t> > spans;
            if (loader.loadText(piece, "figures.gen", &sched))
            {
                const auto *got = loader.resolvedPhrase("p");
                spans.push_back({got->slots});
                for (const auto &note : got->notes)
                    spans.push_back({(size_t)note.key, note.start, note.length, note.accented});
            }
            // A figure's own mistake is refused though nothing calls it.
            else if (loader.errors().front().find("figures.gen:2: figure 'f") == 0)
                spans.push_back({});
            return spans;
        };
        int loaded = 0;
        for (int round = 0; round < 2000; round++)
        {
            std::vector<Body> figures;
            std::string called = head, written = head;
            for (int f = 0; f < 3; f++)
                figures.push_back(body(f, true));
            const Body phrase = body(3, false);

            const auto asCalls = [&](const Body &from, const std::string &a, const std::string &b)
            {
                std::string text = from.text;
                for (const Call &call : from.calls)
                    text.replace(text.find('@'), 1, "f" + std::to_string(call.figure) + "(" +
                                 call.args[0] + ", " + call.args[1] + ")");
                return filled(text, a, b);
            };
            int names = 0;
            const std::function<std::string(const Body &, const std::string &, const std::string &)>
                asMotifs = [&](const Body &from, const std::string &a, const std::string &b)
            {
                std::string text = from.text;
                for (const Call &call : from.calls)
                {
                    std::string given[2];
                    for (int i = 0; i < 2; i++)
                    {
                        given[i] = "w" + std::to_string(names++);
                        written += " motif " + given[i] + " (" + filled(call.args[i], a, b) + ");";
                    }
                    const std::string played = asMotifs(figures[call.figure], given[0], given[1]);
                    const std::string name = "w" + std::to_string(names++);
                    written += " motif " + name + " (" + played + ");";
                    text.replace(text.find('@'), 1, name);
                }
                return filled(text, a, b);
            };
            for (int f = 0; f < 3; f++)
                called += " figure f" + std::to_string(f) + " (motif a, motif b) = " +
                          asCalls(figures[f], "a", "b") + ";";
            called += " phrase p in m from C4 " + asCalls(phrase, "", "") + ";";
            const std::string last = asMotifs(phrase, "", "");
            written += " phrase p in m from C4 " + last + ";";

            const auto got = spansOf(called), want = spansOf(written);
            if (got == std::vector<std::vector<size_t> >{{}})
                continue;
            if (got != want)
            {
                fail("figures play unlike they are written out: " + called + "\n  against: " +
                     written);
                break;
            }
            loaded += !got.empty() && !phrase.calls.empty();
        }
        if (loaded < 500)
            fail("only " + std::to_string(loaded) + " random pieces with figures loaded");
    }

    /* gen::phrase: each note as long as its slots times `step' times
       `gate', a rest a slot of silence, at either end of the loop too.
       At 120 BPM a step of 0.5 beats is a 250 ms slot. */
    {
        const auto player = [](const std::string &terms, const char *step,
                               const char *gate)
        {
            return "tempo 120; phrase p in m from C4 " + terms + ";"
                " chain c { stage s gen::phrase { phrase = p; step = " +
                step + "; gate = " + gate + "; vel = 73; };"
                " sink { channel = 1; }; };";
        };
        // A phrase fitted to named rhythms plays as the same phrase
        // written out with its ties and rests.
        const std::string rhythms = "rhythm knock \"x x _ . x _ x .\";"
            " rhythm reply \". x _ x x . x _\"; motif rise \"0 0 2 4\";"
            " motif twice (\"0\" then \"1\") repeat 2;"
            " motif slow (\"0\" then \"1\") stretch 2;"
            " rhythm beat (\"X\" then \"x _\") repeat 2; rhythm spelled \"X x _ X x _\";"
            " motif steps \"0 1\"; rhythm gap \"x _ x\"; motif same (steps);"
            " motif inverted (invert steps); motif reversed (retrograde steps);"
            " motif raised (shift 1 steps); motif fitted (steps with gap);"
            " motif doubled (steps repeat 2); motif slowed (steps stretch 2);";
        const struct { const char *fitted, *written; } fits[] = {
            { "twice then \"4\"", "\"0 1 0 1 4\"" },
            { "same", "\"0 1\"" },
            { "inverted", "\"0 -1\"" },
            { "reversed", "\"1 0\"" },
            { "raised", "\"1 2\"" },
            { "fitted", "\"0 _ 1\"" },
            { "doubled", "\"0 1 0 1\"" },
            { "slowed", "\"0 _ 1 _\"" },
            { "slow then \"4\"", "\"0 _ 1 _ 4\"" },
            { "\"0 1 2 3\" with beat", "\"0 1 2 3\" with spelled" },
            { "\"2\" then (\"0 _\" then \". 4\") stretch 2 then \"1\"",
              "\"2 0 _ _ _ . . 4 _ 1\"" },
            { "((\". 2\" stretch 2) repeat 2 then \".\") stretch 1",
              "\". . 2 _ . . 2 _ .\"" },
            { "(rise with knock then shift 2 rise with reply) repeat 2"
              " then retrograde rise with knock",
              "rise with knock then shift 2 rise with reply then rise with knock"
              " then shift 2 rise with reply then retrograde rise with knock" },
            { "\"1\" then ((\"0 _\" then \"0\") repeat 2 then \". .\") repeat 2 then \"4\"",
              "\"1 0 _ 0 0 _ 0 . . 0 _ 0 0 _ 0 . . 4\"" },
            { "(\". .\" then \".\") repeat 2 then \"0\"",
              "\". . . . . . 0\"" },
            { "rise with knock repeat 3 then shift 2 rise with retrograde knock",
              "rise with knock then rise with knock then rise with knock"
              " then shift 2 rise with retrograde knock" },
            { "\"0 _\" repeat 1 then \".\" repeat 3 then \"0 _\" repeat 2",
              "\"0 _ . . . 0 _ 0 _\"" },
            { "rise with retrograde knock then rise with knock",
              "\". 0 0 _ . 2 _ 4\" then \"0 0 _ . 2 _ 4 .\"" },
            { "retrograde \"0 0 2 4\" with retrograde knock",
              "\"4 2 _ . 0 _ 0 .\"" },
            { "\"0 0 2 4\" with knock then \"4 2 1 0\" with knock",
              "\"0 0 _ . 2 _ 4 .\" then \"4 2 _ . 1 _ 0 .\"" },
            { "rise with knock then retrograde rise with reply",
              "\"0 0 _ . 2 _ 4 .\" then retrograde \". 0 _ 0 2 . 4 _\"" },
        };
        // The knob moves after the phrase is over, which wakes the stage.
        const std::string nudged = "@v = 60; chain k { stage s gen::steps {"
            " values = \"0 1\"; period = 700 ms; min = 50; max = 90; };"
            " sink { knob = @v; }; };";
        const auto onceBody = [&](const std::string &terms, const char *once)
        {
            return tapeBody(plugins, synth, "once", kEdo19 + nudged +
                "phrase p in m from C4 " + terms + "; chain c { stage s"
                " gen::phrase { phrase = p; step = 100 ms; vel = @v;" + once +
                " }; sink { channel = 1; }; };", 5.1);
        };
        for (const char *terms : { "\"0 2 _\"", "\". 0 2 . .\"" })
        {
            const std::string played = onceBody(terms, " once = 1;");
            if (played.empty() ||
                played != onceBody(std::string(terms) + " then \".\" repeat 99", ""))
                fail(std::string("gen::phrase with once did not play ") +
                     terms + " one time");
        }
        for (const auto &fit : fits)
        {
            const std::string fitted = tapeBody(plugins, synth, "fitted",
                kEdo19 + rhythms + player(fit.fitted, "0.5 beats", "1"), 10.1);
            const std::string written = tapeBody(plugins, synth, "written",
                kEdo19 + rhythms + player(fit.written, "0.5 beats", "1"), 10.1);
            if (fitted.empty() || fitted != written)
                fail(std::string("a fitted rhythm plays unlike it written out: ") +
                     fit.fitted);
        }

        // Compare the value against the live generator over multiple cycles.
        for (int fills : {1, 3, 5, 8})
        {
            std::string pitches;
            for (int i = 0; i < fills; ++i)
                pitches += "0 ";
            const std::string count = std::to_string(fills);
            const auto value = tapeBody(plugins, synth, "Euclidean value",
                kEdo19 + std::string("rhythm e euclid ") + count + " of 8;" +
                player("\"" + pitches + "\" with e", "100 ms", "0.5"), 2.35);
            const auto stage = tapeBody(plugins, synth, "Euclidean generator",
                "chain c { stage s gen::euclid { steps = 8; fills = " + count +
                "; notes = \"C4\"; period = 100 ms; hold = 50 ms; vel = 73; };"
                " sink { channel = 1; }; };", 2.35);
            if (value.empty() || value != stage)
                fail("Euclidean rhythm disagrees with generator for " + count + " of 8");
        }
        const std::string silent = "rhythm e euclid 0 of 64;";
        const auto gap = tapeBody(plugins, synth, "silent Euclidean cycle", kEdo19 +
            silent + player("\"\" with e then \"0\"", "100 ms", "1"), 7.1);
        const auto rests = tapeBody(plugins, synth, "explicit silent cycle",
            std::string(kEdo19) + player("\".\" repeat 64 then \"0\"", "100 ms", "1"), 7.1);
        if (gap.empty() || gap != rests)
            fail("zero fills must retain the full Euclidean cycle");

        const std::string groupedRhythm =
            "rhythm tap \"X .\"; rhythm pair (tap then \"x _\");"
            "rhythm form ((pair repeat 2) stretch 2 then \".\");";
        const std::string flatRhythm = "rhythm form \"X _ . . x _ _ _ X _ . . x _ _ _ .\";";
        for (const char *use : {"with form", "with retrograde form"})
        {
            const std::string body = player(std::string("\"0 2 4 1\" ") + use, "100 ms", "0.8");
            const auto grouped = tapeBody(plugins, synth, "grouped rhythm",
                                          kEdo19 + groupedRhythm + body, 4.1);
            const auto flat = tapeBody(plugins, synth, "flat rhythm",
                                       kEdo19 + flatRhythm + body, 4.1);
            if (grouped.empty() || grouped != flat)
                fail("grouped rhythm differs from its expanded slots");
        }

        // The same named group must resolve anew in each mode and at each anchor.
        const std::string vocabulary =
            "motif call \"0 0 2 4\"; motif answer \"4 2 1 0\";"
            "rhythm knock \"X x _ . x _ x .\"; rhythm reply \". x _ x X . x _\";";
        const std::string terms = "call with knock then shift 2 answer with reply";
        const std::string groups = "motif exchange (" + terms + ");"
            "motif verse (exchange repeat 2 then retrograde call with knock);";
        for (const char *tuning : {kEdo19, kTritave})
        {
            for (const char *anchor : {"C4", "Eb4"})
            {
                const std::string prefix =
                    tuning + vocabulary + "phrase p in m from " + anchor + " ";
                const std::string stage = "; chain c { stage s gen::phrase { phrase = p;"
                    " step = 100 ms; vel = 70; accent = 25; }; sink { channel = 1; }; };";
                const auto named = tapeBody(plugins, synth, "named motif group",
                    vocabulary + groups + tuning +
                    "phrase p in m from " + anchor + " verse" + stage, 4.1);
                const auto flat = tapeBody(plugins, synth, "expanded motif group",
                    prefix + terms + " then " + terms +
                    " then retrograde call with knock" + stage, 4.1);
                if (named.empty() || named != flat)
                    fail(std::string("named motif group changed events at ") +
                         anchor + " in " + tuning);
            }
        }

        for (int boost : {0, 20, 90})
        {
            const std::string piece = std::string(kEdo19) +
                "rhythm back \"x X _ .\"; motif pair \"0 2\";"
                "phrase p in m from C4 pair with back then pair with retrograde back"
                " then retrograde pair with back;"
                "chain c { stage s gen::phrase { phrase = p; step = 250 ms; vel = 72;"
                " accent = " + std::to_string(boost) + "; }; sink { channel = 1; }; };";
            const auto heard = playBody(plugins, synth, "accented phrase", piece, 2.95);
            const int loud = std::min(127, 72 + boost);
            const int velocities[] = {72, loud, loud, 72, loud, 72};
            const int keys[] = {60, 66, 60, 66, 66, 60};
            const double starts[] = {0, 0.25, 1.25, 1.75, 2.25, 2.75};
            const double gates[] = {0.25, 0.5, 0.5, 0.25, 0.5, 0.25};
            if (heard.size() != 6)
                fail("accented phrase attack count");
            else for (size_t i = 0; i < heard.size(); ++i)
                if (heard[i].vel != velocities[i] || heard[i].note != keys[i] ||
                    !near(heard[i].at, starts[i]) || !near(heard[i].dur, gates[i]))
                    fail("accented phrase changed pitch, velocity or timing");
        }

        struct Played
        {
            const char *terms, *gate;
            std::vector<double> attacks, durations;
        };
        const Played played[] = {
            { "\"0 0 . .\"", "1", { 0, 0.25, 1 }, { 0.25, 0.25, 0.25 } },
            { "\"0 0 . .\"", "0.5", { 0, 0.25, 1 },
              { 0.125, 0.125, 0.125 } },
            { "\"0 _ . .\"", "1", { 0, 1 }, { 0.5, 0.5 } },
            { "retrograde \"0 _ . .\"", "1", { 0.5 }, { 0.5 } },
            { "\". . . .\"", "1", {}, {} },
            { "\"0 _ . .\"", "0", {}, {} },
        };

        for (const Played &pl : played)
        {
            const std::vector<Heard> notes = playBody(plugins, synth,
                "phrase player",
                kEdo19 + player(pl.terms, "0.5 beats", pl.gate), 1.05);
            bool same = notes.size() == pl.attacks.size();

            for (size_t i = 0; same && i < notes.size(); i++)
                same = near(notes[i].at, pl.attacks[i]) &&
                       near(notes[i].dur, pl.durations[i]) &&
                       notes[i].vel == 73;

            if (!same)
                fail(std::string("gen::phrase played ") + pl.terms +
                     " at gate " + pl.gate + " wrong");
        }

        /* One member above C4, at the same time and length in both. */
        for (const char *tuning : { kEdo19, kTritave })
        {
            const std::vector<Heard> notes = playBody(plugins, synth,
                "tuned phrase player",
                tuning + player("\"1 _ . .\"", "250 ms", "1"), 0.8);

            if (notes.size() != 1 ||
                notes[0].note != (tuning == kEdo19 ? 63 : 62) ||
                !near(notes[0].at, 0) || !near(notes[0].dur, 0.5))
                fail("gen::phrase pitch or length across tunings");
        }

        /* A stage written with no phrase, as the Composer writes a new
           one, loads and stays silent. */
        if (!playBody(plugins, synth, "unset phrase player",
                      std::string(kEdo19) + "chain c { stage s gen::phrase"
                      " { }; sink { channel = 1; }; };", 0.5).empty())
            fail("gen::phrase with no phrase played");

        /* A second attack on a sounding key: the first note's off reaches
           the synth before the new on. A stop releases a held note, and
           a seek into one is silent until the next attack. */
        {
            RecordingTap tap;
            thcScheduler clock(synth);
            thcGenLoader loader(plugins);

            clock.setAuditionSynchronous(true);
            clock.setNoteTap(&tap);

            const std::string piece = std::string(kEdo19) +
                "instrument keys { dsp \"rhodes.dsp\"; tuning = t; };"
                "phrase p in m from C4 \"0 0 _ .\";"
                "chain c { stage s gen::phrase { phrase = p;"
                " step = 250 ms; }; sink { instrument = keys; }; };";

            if (!loader.loadText(piece, "release.gen", &clock))
                fail("could not load the gen::phrase release piece");
            else
            {
                const std::string key =
                    std::to_string(clock.instrument("keys")->channel) +
                    ":60";

                clock.start();
                tap.calls.clear();
                clock.stepTransportTo(0.26);

                if (tap.calls != std::vector<std::string>{
                        "on " + key, "off " + key, "on " + key })
                    fail("gen::phrase's second attack came before the "
                         "first note's release");

                clock.stop();

                if (!tap.down.empty())
                    fail("stopping gen::phrase left a tied note down");

                clock.seek(0.4);
                clock.start();
                tap.calls.clear();
                clock.stepTransportTo(0.99);

                if (tap.count("on ") || !tap.down.empty())
                    fail("a seek into a gen::phrase tie sounded it");

                clock.stepTransportTo(1.01);

                if (tap.count("on ") != 1)
                    fail("gen::phrase did not play its next attack after "
                         "a seek");

                clock.stop();
                drainSynth();
            }
        }

        /* A tempo change at 0.3 s, in the second slot of a four-slot
           note: in beats the slots after that one are twice as long, so
           the loop's next attack is at 0.5 + 2 * 0.5 = 1.5 s rather than
           1 s; in seconds nothing moves. The note already sounding keeps
           the length it was played with. */
        for (const char *step : { "0.5 beats", "0.25 s" })
        {
            thcScheduler clock(synth);
            thcGenLoader loader(plugins);

            if (!loader.loadText(kEdo19 + player("\"0 _ _ _\"", step, "1"),
                                 "clock.gen", &clock))
            {
                fail("could not load the gen::phrase tempo piece");
                continue;
            }

            const bool beats = std::string(step) == "0.5 beats";
            std::vector<thcEvent> heard;
            sigc::connection conn = clock.sigDelivered.connect(
                [&](const thcEvent &e)
                {
                    if (e.type == THC_EV_NOTE)
                        heard.push_back(e);
                });

            clock.start();
            clock.stepTransportTo(0.3);
            clock.setTempo(60);
            clock.stepTransportTo(1.6);

            if (heard.size() < 2 || !near(heard[0].u.note.duration, 1) ||
                !near(heard[1].at, beats ? 1.5 : 1) ||
                !near(heard[1].u.note.duration, beats ? 2 : 1))
                fail(std::string("gen::phrase at ") + step +
                     " moved the wrong attack or release on a tempo "
                     "change");

            conn.disconnect();
            clock.stop();
            drainSynth();
        }
    }

    /* Phrases: offsets counted in members from an anchor, a rest holding
       its step. 19-EDO's members run 1 3 ... 58 60 63 66 68 ... 123 125;
       in the tritave every key is one. */
    struct Phrase
    {
        const char *tuning, *phrase;
        std::vector<int> keys;
        int restStep = 4;
    };
    const Phrase phrases[] = {
        { kEdo19, "from C4 \"0 2 4 7 . 4 2 -1\"",
          { 60, 66, 71, 79, 71, 66, 58 } },
        { "tuning t { scale = \"9/8 5/4 4/3 3/2 5/3 2/1 3/1\"; };"
          " scale m degrees t \"0 1 2 3 4 5 6\";",
          "from C4 \"0 2 4 7 . 4 2 -1\"", { 60, 62, 64, 67, 64, 62, 59 } },
        { kEdo19, "from \"F#4\" rise", { 66, 71, 77, 85, 77, 71, 63 } },
        { kEdo19, "from G5 invert rise", { 79, 74, 68, 60, 68, 74, 82 } },
        { "tuning t { scale = \"9/8 5/4 4/3 3/2 5/3 2/1 3/1\"; };"
          " scale m degrees t \"0 1 2 3 4 5 6\";",
          "from G4 invert rise", { 67, 65, 63, 60, 63, 65, 68 } },
        { kEdo19, "from G5 invert invert rise",
          { 79, 85, 90, 98, 90, 85, 77 } },
        { kEdo19, "from C4 retrograde rise",
          { 58, 66, 71, 79, 71, 66, 60 }, 3 },
        { kEdo19, "from C4 retrograde retrograde rise",
          { 60, 66, 71, 79, 71, 66, 58 } },
        { kEdo19, "from G5 retrograde invert rise",
          { 82, 74, 68, 60, 68, 74, 79 }, 3 },
        { kEdo19, "from G5 invert retrograde rise",
          { 82, 74, 68, 60, 68, 74, 79 }, 3 },
        { kEdo19, "from C4 retrograde invert \"0 1 2\"",
          { 55, 58, 60, 55, 58, 60, 55, 58 } },
        { kEdo19, "from C4 shift 2 retrograde rise",
          { 63, 71, 77, 85, 77, 71, 66 }, 3 },
        { kEdo19, "from C4 shift 2 invert rise",
          { 66, 60, 55, 47, 55, 60, 68 } },
        { kEdo19, "from C4 invert shift 2 rise",
          { 66, 60, 55, 47, 55, 60, 68 } },
        { kEdo19, "from C4 shift -1 \"0\" then shift +2 \"0\" then \"0\"",
          { 58, 66, 60, 58, 66, 60, 58, 66 } },
        /* A short phrase cycles through the eight steps. */
        { kEdo19, "from \"F#4\" \"-3 0 3\"",
          { 58, 66, 74, 58, 66, 74, 58, 66 } },
        /* The lowest member and the highest. */
        { kEdo19, "from C4 \"-22 24\"", { 1, 125, 1, 125, 1, 125, 1, 125 } },
    };

    for (const Phrase &ph : phrases)
    {
        const std::vector<Heard> heard = playBody(plugins, synth, ph.phrase,
            std::string(ph.tuning) + "motif rise \"0 2 4 7 . 4 2 -1\";"
            " phrase p in m " + ph.phrase + ";"
            " chain c { stage s gen::euclid { notes = p; steps = 8;"
            " fills = 8; period = 0.125 s; }; sink { channel = 1; }; };",
            0.94);
        std::vector<int> keys;

        for (const Heard &h : heard)
            keys.push_back(h.note);

        /* Seven notes fill eight steps, so the rest held its step where
           every note after it is a step late. */
        if (ph.keys.size() == 7)
            for (size_t i = 0; i < heard.size(); i++)
                if (!near(heard[i].at,
                          0.125 * (i + ((int)i >= ph.restStep))))
                    fail(std::string("phrase rest timing: ") + ph.phrase);

        if (keys != ph.keys)
            fail(std::string("phrase ") + ph.phrase + " played " +
                 keysText(keys) + ", wanted " + keysText(ph.keys));
    }

    /* Two terms joined, sixteen steps on an eight-step ring: twice
       round, every key and rest in its step. */
    {
        const std::string body = std::string(kEdo19) +
            "motif call \"0 2 4 7 . 4 2 -1\";"
            " phrase p in m from C4 call then retrograde call;"
            " chain c { stage s gen::euclid { notes = p; steps = 8;"
            " fills = 8; period = 0.125 s; }; sink { channel = 1; }; };";
        const std::vector<Heard> heard = playBody(plugins, synth,
                                                  "joined motifs", body,
                                                  3.94);
        const int cycle[] = { 60, 66, 71, 79, -1, 71, 66, 58,
                              58, 66, 71, -1, 79, 71, 66, 60 };
        size_t event = 0;

        for (int step = 0; step < 32; step++)
        {
            const int key = cycle[step % 16];

            if (key < 0)
                continue;

            if (event >= heard.size() || heard[event].note != key ||
                !near(heard[event].at, step * 0.125))
            {
                fail("joined phrase diverged at step " +
                     std::to_string(step + 1));
                break;
            }

            event++;
        }

        if (event != heard.size())
            fail("unexpected events in the joined phrase");
    }

    /* And what the loader refuses, each by what it says. */
    const std::string keys = "instrument keys { dsp \"pluck.dsp\"; "
                             "tuning = t; };\n";
    const std::string chain =
        "chain c { stage s gen::euclid { notes = \"C4\"; };"
        " stage q xform::quantize { mode = m; };"
        " sink { instrument = keys; }; };";
    const std::string swapping =
        "chain c { stage s gen::euclid { notes = \"C4\"; };"
        " stage w gen::swap { instruments = \"keys,other\"; };"
        " stage q xform::quantize { mode = m; };"
        " sink { instrument = keys; }; };";
    const std::string phrased =
        "phrase p in m from C4 \"0 2\";"
        "chain c { stage s gen::euclid { notes = p; };"
        " stage w gen::swap { instruments = \"keys,other\"; };"
        " sink { instrument = keys; }; };";
    const std::string edo(kEdo19);
    std::string rests, longPhrase = "phrase p in m from C4 r";
    for (int i = 0; i < 1024; i++)
    {
        rests += ". ";
        longPhrase += " then r";
    }
    std::string tooLong;
    for (int i = 0; i <= 1048576; i++)
        tooLong += ". ";
    struct Bad { const char *label; std::string body; const char *says; };
    const Bad bad[] = {
        { "named-group-self", "motif a (a);", "declared motif" },
        { "named-group-forward", "motif a (b); motif b \"0\";", "declared motif" },
        { "named-group-missing-close", "motif a (\"0\";", "close group" },
        { "named-group-limit", "motif a (\". .\" repeat 524288); motif b (a then a);",
          "longer than 1048576 slots" },
        { "named-group-long-list", "motif a \"" + tooLong + "\"; motif b (a);",
          "longer than 1048576 slots" },
        { "named-group-silent-shift", edo + "motif a (shift -24 \".\"); phrase p in m from C4 a;",
          "anchor outside the keyboard" },
        { "named-group-passing-shift", edo + "motif a (shift 30 shift -30 \".\");"
          " phrase p in m from C4 a;", "anchor outside the keyboard" },
        // The first mistake in the text is the one reported.
        { "shift-before-bad-shift", edo + "phrase p in m from C4 shift 30 shift x \"0\";",
          "anchor outside the keyboard" },
        { "degree-before-bad-join", edo + "phrase p in m from C4 \"25\" then );",
          "phrase degree 25 is outside" },
        { "fit-before-unknown-motif", edo + "rhythm r \"x\";"
          " phrase p in m from C4 \"0 1\" with r then missing;", "has 1 attack; given 2 degrees" },
        { "group-before-bad-count", edo + "phrase p in m from C4 (\"0\" then \"25\") repeat 0;",
          "phrase degree 25 is outside" },
        { "group-empty", edo + "phrase p in m from C4 ();", "expected a phrase term" },
        { "group-dangling", edo + "phrase p in m from C4 (\"0\" then );", "expected a phrase term" },
        { "group-unclosed", edo + "phrase p in m from C4 (\"0\";", "close group" },
        { "group-unopened", edo + "phrase p in m from C4 \"0\");", "unexpected ')'" },
        { "group-limit", edo + "phrase p in m from C4 \"0\" then (\".\" then \".\") repeat 524288;",
          "longer than 1048576 slots" },
        { "euclid-overfill", "rhythm e euclid 5 of 4;", "at most one attack" },
        { "euclid-empty-cycle", "rhythm e euclid 0 of 0;", "1 to 64" },
        { "euclid-long-cycle", "rhythm e euclid 1 of 65;", "1 to 64" },
        { "euclid-fraction", "rhythm e euclid 1.5 of 4;", "integer counts" },
        { "euclid-negative", "rhythm e euclid -1 of 4;", "integer counts" },
        { "euclid-missing-of", "rhythm e euclid 3 8;", "expected 'of'" },
        { "rhythm-group-forward", "rhythm a (b); rhythm b \"x\";", "declared rhythm" },
        { "rhythm-group-self", "rhythm a (a);", "declared rhythm" },
        { "rhythm-group-empty", "rhythm a ();", "expected a rhythm term" },
        { "rhythm-group-unclosed", "rhythm a (\"x\";", "close group" },
        { "rhythm-group-tie", "rhythm a (\"x\" then \"_\");", "tie needs" },
        { "rhythm-group-limit", "rhythm a (\".\" stretch 1048576 then \"x\");", "1048576 slots" },
        { "stretch-zero", edo + "phrase p in m from C4 \"0\" stretch 0;", "positive integer" },
        { "stretch-fraction", edo + "phrase p in m from C4 \"0\" stretch 1.5;",
          "positive integer" },
        { "stretch-limit", edo + "phrase p in m from C4 \"0\" then \".\" stretch 1048576;",
          "longer than 1048576 slots" },
        { "repeat-zero", edo + "phrase p in m from C4 \".\" repeat 0;", "positive integer" },
        { "repeat-fraction", edo + "phrase p in m from C4 \"0\" repeat 1.25;", "positive integer" },
        { "repeat-too-long", edo + "phrase p in m from C4 \"0\" then \".\" repeat 1048576;",
          "longer than 1048576 slots" },
        { "phrase-too-long",
          edo + "motif r \"" + rests + "\";" + longPhrase + ";",
          "phrase 'p' term 1025 makes the phrase longer than 1048576 slots" },
        { "fit-tied-motif", edo + "rhythm r \"x\"; motif a \"0 _\"; phrase p in m from C4 a with r;",
          "motif 'a' already contains rests or ties" },
        { "fit-rest-motif", edo + "rhythm r \"x\"; motif a \". 0\"; phrase p in m from C4 a with r;",
          "motif 'a' already contains rests or ties" },
        { "fit-motif-count", edo + "rhythm r \"x x\"; motif a \"0\"; phrase p in m from C4 a with r;",
          "rhythm 'r' has 2 attacks; given 1 degree" },
        { "rhythm-too-few", edo + "rhythm r \"x _ x\"; phrase p in m from C4 \"0\" with r;",
          "rhythm 'r' has 2 attacks; given 1 degree" },
        { "rhythm-too-many", edo + "rhythm r \"x _ x\"; phrase p in m from C4 \"0 1 2\" with r;",
          "rhythm 'r' has 2 attacks; given 3 degrees" },
        { "missing-reversed-rhythm", edo + "phrase p in m from C4 \"0\" with retrograde;",
          "declared rhythm after 'with retrograde'" },
        { "rhythm-unknown", edo + "phrase p in m from C4 \"0\" with missing;", "declared rhythm" },
        { "rhythm-invalid", "rhythm r \"x 0\";", "rhythm 'r' slot 2" },
        { "rhythm-orphan", "rhythm r \"x . _\";", "rhythm 'r' slot 3" },
        { "rhythm-empty", "rhythm r \"\";", "at least one slot" },
        { "rhythm-duplicate", "rhythm r \"x\"; rhythm r \".\";", "fresh rhythm name" },
        { "rhythm-named-then", "rhythm then \"x\";",
          "rhythm cannot be named 'then'" },
        { "motif-named-with", "motif with \"0\";", "motif cannot be named 'with'" },
        { "rhythm-named-repeat", "rhythm repeat \"x\";", "rhythm cannot be named 'repeat'" },
        { "motif-named-stretch", "motif stretch \"0\";", "motif cannot be named 'stretch'" },
        { "rhythm-one-attack", edo + "rhythm r \"x\"; phrase p in m from C4 \"\" with r;",
          "rhythm 'r' has 1 attack; given 0 degrees" },
        { "rhythm-non-degree", edo + "rhythm r \"x\"; phrase p in m from C4 \".\" with r;",
          "expected a signed degree" },
        { "tie-first", edo + "phrase p in m from C4 \"_\";",
          "phrase 'p' term 1 slot 1" },
        { "tie-after-rest", "motif knock \"0 . _\";",
          "motif 'knock' term 1 slot 3" },
        { "tie-across-join", edo + "phrase p in m from C4 \"0\" then \"_ 2\";",
          "phrase 'p' term 2 slot 1" },
        { "phrase-param-scale", edo + "chain c { stage s gen::phrase"
          " { phrase = m; }; sink { channel = 1; }; };",
          "'phrase' wants a declared phrase's name" },
        { "tie-in-noteset", edo + "phrase p in m from C4 \"0 _\";"
          "chain c { stage s gen::euclid { notes = p; };"
          " sink { channel = 1; }; };",
          "phrase 'p' has ties; play it with gen::phrase" },
        { "motif-named-invert", "motif invert \"0\";", "named 'invert'" },
        { "motif-named-retrograde", "motif retrograde \"0\";",
          "named 'retrograde'" },
        { "motif-named-then", "motif then \"0\";", "named 'then'" },
        { "motif-named-shift", "motif shift \"0\";", "named 'shift'" },
        { "motif-forward", edo + "phrase p in m from C4 later;"
          " motif later \"0\";", "declared motif" },
        { "motif-duplicate", "motif p \"0\"; motif p \"1\";",
          "fresh motif name" },
        { "motif-range", edo + "motif p \"24\"; phrase low in m from C4 p;"
          " phrase high in m from G5 p;", "outside the keyboard" },
        { "motif-malformed", "motif p \"0 2x\";", "invalid phrase degree" },
        { "inverted-extreme", edo + "motif big \"-2147483648\";"
          " phrase p in m from C4 invert big;", "outside the keyboard" },
        { "inverted-missing", edo + "phrase p in m from C4 invert missing;",
          "declared motif" },
        { "join-trailing", edo + "motif a \"1\";"
          " phrase p in m from C4 a then;", "declared motif" },
        { "join-unknown", edo + "phrase p in m from C4 \"1\" then missing;",
          "declared motif" },
        { "shift-fraction", edo + "phrase p in m from C4 shift 1.5 \"0\";",
          "integer degree count" },
        { "shift-missing", edo + "phrase p in m from C4 shift \"0\";",
          "integer degree count" },
        { "shift-anchor-overflow",
          edo + "phrase p in m from C4 shift 2147483647 \"0\";",
          "anchor outside" },
        { "shift-note-overflow", edo + "phrase p in m from C4 shift 24 \"1\";",
          "outside the keyboard" },
        { "phrase-anchor", edo + "phrase p in m from D4 \"0\";",
          "an anchor, one note in m" },
        { "phrase-rest-anchor", edo + "phrase p in m from \".\" \"0\";",
          "an anchor, one note in m" },
        { "phrase-two-anchors", edo + "phrase p in m from \"C4 G4\" \"0\";",
          "an anchor, one note in m" },
        { "phrase-above", edo + "phrase p in m from C4 \"25\";",
          "phrase degree 25 is outside the keyboard" },
        { "phrase-below", edo + "phrase p in m from C4 \"-23\";",
          "phrase degree -23 is outside the keyboard" },
        { "phrase-huge", edo + "phrase p in m from C4 \"2147483647\";",
          "outside the keyboard" },
        { "phrase-fraction", edo + "phrase p in m from C4 \"1.5\";",
          "invalid phrase degree '1.5'" },
        { "phrase-empty", edo + "phrase p in m from C4 \"\";",
          "at least one" },
        { "phrase-no-mode", "phrase p in m from C4 \"0\";" + edo,
          "a declared scale" },
        { "group-after-motif", "motif a \"0\"; motif b (a (\"1\"));", "close group" },
        { "figure-self", "figure f (motif a) = f(a);", "no figure called 'f'" },
        { "figure-forward", "motif m \"0\"; motif n (g(m)); figure g (motif a) = a;",
          "no figure called 'g'" },
        { "figure-few", "figure f (motif a, motif b) = a then b; motif n (f(\"0\"));",
          "figure 'f' wants 2 motifs; given 1" },
        { "figure-many", "figure f (motif a) = a; motif n (f(\"0\", \"1\"));",
          "figure 'f' wants 1 motif; given 2" },
        { "figure-bare", "figure f (motif a) = a; motif n (f);", "wants its motifs" },
        { "figure-no-argument", "figure f (motif a) = a; motif n (f());", "declared motif" },
        { "figure-rhythm-argument", "rhythm r \"x\"; figure f (motif a) = a; motif n (f(r));",
          "declared motif" },
        { "figure-unclosed", "figure f (motif a) = a; motif n (f(\"0\";", "expected ',' or ')'" },
        { "figure-open-group", "figure f (motif a) = (a;", "close group" },
        { "figure-in-rhythm", "figure f (motif a) = a; rhythm r (f(\"0\"));", "declared rhythm" },
        { "figure-no-parameters", "figure f () = \"0\";", "a parameter is 'motif' and a name" },
        { "figure-parameter-kind", "figure f (rhythm a) = a;", "a parameter is 'motif' and a name" },
        { "figure-parameter-twice", "figure f (motif a, motif a) = a;", "a name nothing else has" },
        { "figure-parameter-declared", "motif a \"0\"; figure f (motif a) = a;",
          "a name nothing else has" },
        { "figure-parameter-word", "figure f (motif then) = then;", "a name nothing else has" },
        { "figure-parameter-outside", "figure f (motif a) = a; motif n (a);", "declared motif" },
        { "figure-named-as-motif", "motif f \"0\"; figure f (motif a) = a;", "figure wants a name" },
        { "motif-named-as-figure", "figure f (motif a) = a; motif f \"0\";", "fresh motif name" },
        { "rhythm-named-as-figure", "figure f (motif a) = a; rhythm f \"x\";", "fresh rhythm name" },
        { "figure-uncalled-mistake", "rhythm r \"x\"; figure f (motif a) = a then \"0 1\" with r;",
          "figure 'f' term 2: rhythm 'r' has 1 attack; given 2 degrees" },
        { "figure-mistake-in-call", edo + "rhythm r \"x x\"; figure f (motif a) = \"0\" then a with r;"
          " figure g (motif b) = f(b then b); phrase p in m from C4 \"0\" then g(\"0 1\");",
          "phrase 'p' term 2, in figure 'g' term 1, in figure 'f' term 2: rhythm 'r' has 2 "
          "attacks; given 4 degrees" },
        { "figure-off-keyboard", edo + "figure f (motif a) = shift 20 a; phrase p in m from C4"
          " f(\"9\");", "outside the keyboard" },
        { "figure-silent-shift", edo + "figure f (motif a) = shift 30 shift -30 a;"
          " phrase p in m from C4 f(\".\");", "anchor outside the keyboard" },
        { "phrase-anchor-off-scale", "scale m \"C4 D4\";"
          " phrase p in m from E4 \"0\";", "an anchor, one note in m" },
        { "phrase-in-rests", "scale m \". .\"; phrase p in m from C4 \"0\";",
          "an anchor, one note in m" },
        { "phrase-in-phrase", "scale m \"C4 D4\"; phrase p in m from C4 \"0 1\";"
          " phrase q in p from C4 \"0\";", "a declared scale" },
        { "phrase-in-scale-above", "scale m \"C4\"; phrase p in m from C4 \"6\";",
          "phrase degree 6 is outside the keyboard" },
        { "phrase-used-first", edo + "chain c { stage s gen::euclid"
          " { notes = p; }; sink { channel = 1; }; };"
          " phrase p in m from C4 \"0\";", "no scale called 'p'" },
        { "phrase-named-as-mode", edo + "phrase m in m from C4 \"0\";",
          "fresh name" },
        { "phrase-named-as-scale", edo + "scale s \"C4\";"
          " phrase s in m from C4 \"0\";", "fresh name" },
        { "phrase-twice", edo + "phrase p in m from C4 \"0\";"
          " phrase p in m from C4 \"1\";", "fresh name" },
        { "scale-named-as-phrase", edo + "phrase p in m from C4 \"0\";"
          " scale p \"C4\";", "is a phrase's name" },
        { "degrees-named-as-phrase", edo + "phrase p in m from C4 \"0\";"
          " scale p degrees t \"0\";", "is a phrase's name" },
        { "phrase-untuned-instrument", edo + "phrase p in m from C4 \"0\";"
          " instrument keys { dsp \"pluck.dsp\"; };"
          " chain c { stage s gen::euclid { notes = p; };"
          " sink { instrument = keys; }; };",
          "requires instrument tuning 't'" },
        { "phrase-swap-untuned", edo + keys +
          "instrument other { dsp \"pluck.dsp\"; };" + phrased,
          "'other' can be swapped in without it" },
        { "phrase-and-mode-two-tunings", edo +
          "tuning u { edo = 17; }; scale n degrees u \"0\";"
          " phrase p in m from C4 \"0\";"
          " chain c { stage s gen::euclid { notes = p; };"
          " stage q xform::quantize { mode = n; };"
          " sink { channel = 1; }; };", "same tuning" },
        { "edo-129", "tuning t { edo = 129; };", "from 1 to 128" },
        { "edo-fraction", "tuning t { edo = 1.5; };", "from 1 to 128" },
        { "edo-and-scale", "tuning t { edo = 19; scale = \"2/1\"; };",
          "twice" },
        { "degree-twice", "tuning t { edo = 19; }; "
          "scale m degrees t \"0 3 3\";", "duplicate" },
        { "degree-past-period", "tuning t { edo = 19; }; "
          "scale m degrees t \"0 19\";", "tuning degree '19'" },
        { "degree-no-tuning", "scale m degrees t \"0\";",
          "previously declared tuning" },
        { "degree-skipping-map", "tuning t { edo = 19; keymap = "
          "\"2 0 127 60 60 261.6255653 2 0 x\"; }; "
          "scale m degrees t \"0\";", "one degree on every key" },
        { "degree-falling", "tuning t { scale = \"200.0 100.0 2/1\"; }; "
          "scale m degrees t \"0\";", "rising" },
        /* Keys closer than 0.01 cent: closer than any tie can be told
           from rounding. */
        { "degree-gap", "tuning t { scale = \"0.000000001 1200.0\"; }; "
          "scale m degrees t \"0 1\";", "at least 0.01 cent apart; keys 0 and 1" },
        { "degree-gap-under", "tuning t { scale = \"0.009 1200.0\"; }; "
          "scale m degrees t \"0\";", "at least 0.01 cent apart" },
        { "degree-gap-midway", "tuning t { scale = "
          "\"0.000000002 0.000000004 1200.0\"; }; "
          "scale m degrees t \"0 2\";", "at least 0.01 cent apart; keys 0 and 1" },
        { "degree-wide-period", "tuning t { scale = \"" +
          [] { std::string s; for (int i = 1; i <= 129; i++)
                   s += (i > 1 ? " " : "") + std::to_string(i * 10) + ".0";
               return s; }() + "\"; }; scale m degrees t \"0\";",
          "at most 128" },
        { "mode-undeclared", std::string(kEdo19) +
          "chain c { stage q xform::quantize { mode = n; };"
          " sink { channel = 1; }; };", "declared degree scale" },
        { "mode-two-tunings", std::string(kEdo19) +
          "tuning u { edo = 17; }; scale n degrees u \"0\";"
          "chain c { stage s gen::euclid { notes = \"C4\"; };"
          " stage q xform::quantize { mode = m; };"
          " stage h xform::harmonize { mode = n; };"
          " sink { channel = 1; }; };", "same tuning" },
        { "mode-untuned-instrument", std::string(kEdo19) +
          "instrument keys { dsp \"pluck.dsp\"; };" + chain,
          "requires instrument tuning 't'" },
        { "mode-swap-untuned", std::string(kEdo19) + keys +
          "instrument other { dsp \"pluck.dsp\"; };" + swapping,
          "'other' can be swapped in without it" },
    };

    for (const Bad &b : bad)
        expectReject(plugins, synth, b.label, b.body, b.says);

    /* A small file that asks for a great deal loads or is refused after a
       bounded number of steps. One loader for them all: a file's limits are
       its own, and the last row must load after the refusals before it. */
    {
        const auto times = [](int count, const std::function<std::string(std::string)> &line)
        {
            std::string all;
            for (int i = 0; i < count; i++)
                all += line(std::to_string(i));
            return all;
        };
        const auto nested = [](int depth, const std::string &inner, const std::string &post)
        {
            std::string all(depth, '(');
            all += inner;
            for (int i = 0; i < depth; i++)
                all += ")" + post;
            return all;
        };
        // f30 calls f29 twice, and so on down: 2^30 calls from a few lines.
        const auto doubling = [&](const std::string &twice)
        {
            return "figure f0 (motif a) = a;" + times(30, [&](std::string n)
                {
                    std::string body = twice;
                    for (size_t at; (at = body.find('@')) != std::string::npos; )
                        body.replace(at, 1, "f" + n);
                    return "figure f" + std::to_string(std::stoi(n) + 1) + " (motif a) = " + body +
                           ";";
                }) + "motif m (f30(\".\"));";
        };
        const auto chained = [&](int count)
        {
            return "figure f0 (motif a) = a then a;" + times(count - 1, [](std::string n)
                { return "figure f" + std::to_string(std::stoi(n) + 1) + " (motif a) = f" + n +
                  "(a);"; }) + "motif m (f" + std::to_string(count - 1) + "(\"0\"));";
        };
        const size_t full = (size_t)1 << 20;
        const std::string big = "motif big (\"0\" repeat 1048576);";
        const std::string half = "motif half (\"0\" repeat 524288);";
        const std::string beats = "rhythm beats (\"x\" repeat 1048576);";
        const std::string silent = "motif silent (\".\" repeat 1048576);";
        // Fills all but `left' million of what a file may hold.
        const auto filled = [&](int left)
        {
            return edo + silent + times(16 - left, [](std::string n)
                { return "phrase f" + n + " in m from C4 silent;"; });
        };
        const auto stages = [](int count, const std::string &stage)
        {
            std::string all = "chain c {";
            for (int i = 0; i < count; i++)
                all += " stage s" + std::to_string(i) + " " + stage;
            return all + " sink { channel = 1; }; };";
        };
        const std::string held = "hold more than 16777216 notes";
        const struct { const char *label; std::string body, says; size_t steps; } hostile[] = {
            { "groups at the depth limit", "motif a (" + nested(63, "\"0\"", "") + ");", "", 200 },
            { "groups past the depth limit", "motif a (" + nested(64, "\"0\"", "") + ");",
              "groups nest more than 64 deep", 200 },
            { "groups opened without end", "rhythm a " + std::string(200000, '(') + ";",
              "groups nest more than 64 deep", 200 },
            { "a thousand names for one motif",
              big + times(1000, [](std::string n) { return "motif c" + n + " (big);"; }),
              "", full + 10 },
            { "a thousand names for one rhythm",
              beats + times(1000, [](std::string n)
                  { return "rhythm c" + n + " ((beats) repeat 1);"; }),
              "", full + 10 },
            { "groups that change nothing", half + "motif a (" +
              nested(60, "half", " stretch 1") + " then \".\");", "", full + 200 },
            { "a thousand inverts", "motif a (" +
              times(1000, [](std::string) { return "invert "; }) + "\"0\");", "", 10 },
            { "motifs past what a file may hold",
              filled(2) + big + "motif a (retrograde big); motif b (retrograde big);",
              held, 5 * full },
            { "rhythms past what a file may hold",
              filled(1) + beats + "rhythm a ((\"x\" repeat 1024) repeat 1024);", held, 3 * full },
            { "silent phrases past what a file may hold",
              filled(0) + "phrase p in m from C4 silent;", held, 100 },
            { "stages past what a file may hold", filled(2) +
              stages(3, "gen::euclid { notes = f0; };"), held, 100 },
            { "played silence past what a file may hold", filled(2) +
              stages(3, "gen::phrase { phrase = f0; };"), held, 100 },
            { "played phrases past what a file may hold", filled(6) + big +
              "phrase p in m from C4 big;" + stages(2, "gen::phrase { phrase = p; };"),
              held, 3 * full },
            // Each fails its length and keeps nothing, after copying a million notes.
            { "refused motifs", big + times(100, [](std::string n)
                { return "motif c" + n + " (big then big);"; }),
              "take more than 67108864 steps", 64 * full },
            { "refused fits", big + beats + times(100, [](std::string n)
                { return "motif c" + n + " (big with beats then big);"; }),
              "take more than 67108864 steps", 64 * full },
            { "refused rhythms", beats + times(100, [](std::string n)
                { return "rhythm c" + n + " (beats then beats);"; }),
              "take more than 67108864 steps", 64 * full },
            { "refused stretches", half + times(100, [](std::string n)
                { return "motif c" + n + " (half stretch 2 then half);"; }),
              "take more than 67108864 steps", 64 * full },
            { "figures that double nothing", doubling("@(@(a))"), "take more than 67108864 steps",
              64 * full },
            { "figures that double a rest", doubling("@(a) then @(a)"), "longer than 1048576 slots",
              64 * full },
            { "figures that double what they are given", "figure f0 (motif a) = a;" +
              times(40, [](std::string n)
                { return "figure f" + std::to_string(std::stoi(n) + 1) + " (motif a) = f" + n +
                  "(a then a);"; }) + "motif m (f40(\"0\"));", "longer than 1048576 slots", 5 * full },
            { "sixty figures deep", chained(60), "", 1000 },
            { "a hundred thousand figures deep", chained(100000), "calls nest more than 64 deep",
              1000 },
            { "calls opened without end", "figure f (motif a) = a; motif m (" +
              times(100000, [](std::string) { return "f("; }) + ");",
              "nest more than 64 deep", 200 },
            { "a thousand calls given one motif", big + "figure f (motif a) = \"0\";" +
              times(1000, [](std::string n) { return "motif c" + n + " (f(big));"; }),
              "", full + 10000 },
            { "one motif handed down by twenty calls", big + "figure f0 (motif a) = \"0\";" +
              times(20, [](std::string n)
                { return "figure f" + std::to_string(std::stoi(n) + 1) + " (motif a) = f" + n +
                  "(a);"; }) + "motif m (f20(big));", "", full + 200 },
            { "a long name in many errors", "rhythm " + std::string(100000, 'r') + " \"x\";"
              " figure f (motif a) = a with " + std::string(100000, 'r') + ";" +
              times(2000, [](std::string n) { return "motif c" + n + " (f(\"0 1\"));"; }),
              "has 1 attack; given 2 degrees", 20000 },
            { "a long name in many arguments", "figure " + std::string(100000, 'f') +
              " (motif a) = a; motif m (" + std::string(100000, 'f') + "(" +
              times(20000, [](std::string) { return "\"0\", "; }) + "\"0\"));",
              "wants 1 motif; given 20001", 10 },
            { "calls that give back what they held", big + "figure f (motif a) = \"0\";" +
              times(30, [](std::string n)
                { return "motif c" + n + " (f(retrograde big));"; }), "", 32 * full },
            { "calls that hold what they are given", big + "figure last (motif a) = \".\";" +
              "figure wide (" + times(39, [](std::string n) { return "motif a" + n + ", "; }) +
              "motif z) = \".\"; motif m (wide(" +
              times(39, [](std::string) { return "retrograde big, "; }) + "big));", held, 20 * full },
            { "calls inside calls that hold what is built", big +
              "figure g0 (motif a) = \"0\";" + times(40, [](std::string n)
                { return "figure g" + std::to_string(std::stoi(n) + 1) +
                  " (motif a) = retrograde a then g" + n + "(a);"; }) +
              "motif most (\"0\" repeat 1048000); motif m (g40(most));", held, 40 * full },
            { "a shift repeated by calls", "figure f0 (motif a) = " +
              times(20000, [](std::string) { return "shift 0 "; }) + "a;" +
              times(24, [](std::string n)
                { return "figure f" + std::to_string(std::stoi(n) + 1) + " (motif a) = f" + n +
                  "(f" + n + "(a));"; }) + "motif m (f24(\".\"));",
              "take more than 67108864 steps", 64 * full },
            { "a full-length phrase", edo + "phrase p in m from C4"
              " (\"0\" repeat 1024) repeat 1024;", "", full + 1000 },
        };

        thcScheduler sched(synth);
        thcGenLoader loader(plugins);
        for (const auto &h : hostile)
        {
            const bool loaded = loader.loadText(h.body, "hostile.gen", &sched);
            bool said = h.says.empty();
            for (const std::string &error : loader.errors())
                said = said || error.find(h.says) != std::string::npos;
            if (loaded != h.says.empty() || !said)
                fail(std::string(h.label) + ": " + (loader.errors().empty() ? "it loaded" :
                                                    loader.errors().back()));
            size_t told = 0;
            for (const std::string &error : loader.errors())
                told += error.size();
            if (told > 8192 + 8 * h.body.size())
                fail(std::string(h.label) + ": " + std::to_string(told) + " bytes of errors");
            if (loader.formSteps() == 0 || loader.formSteps() > h.steps)
                fail(std::string(h.label) + ": took " + std::to_string(loader.formSteps()) +
                     " steps, not 1 to " + std::to_string(h.steps));
        }
    }

    /* A counterpoint's intervals: a list of keys, and only with a mode. */
    const struct { const char *label, *params, *says; } counter[] = {
        { "counter-mode-alone", "mode = m;", "mode and intervals together" },
        { "counter-intervals-alone", "intervals = \"5\";",
          "mode and intervals together" },
        { "counter-empty", "mode = m; intervals = \"\";", "intervals wants" },
        { "counter-twice", "mode = m; intervals = \"5 5p\";",
          "intervals wants" },
        { "counter-fraction", "mode = m; intervals = \"11.5\";",
          "intervals wants" },
        { "counter-negative", "mode = m; intervals = \"-1\";",
          "intervals wants" },
        { "counter-wide", "mode = m; intervals = \"128\";",
          "intervals wants" },
    };

    for (const auto &c : counter)
        expectReject(plugins, synth, c.label,
                     modePiece(kEdo19, "C4", std::string("counterpoint { ") +
                               c.params + " }"), c.says);

    /* The same piece, its instrument tuned, loads: the rule refused the
       tuning and not the instrument. */
    if (playBody(plugins, synth, "tuned instrument", kEdo19 + keys + chain,
                 0.05).empty())
        fail("mode: a chain whose instrument has the mode's tuning");

    /* And one that swaps between two instruments of that tuning. */
    if (playBody(plugins, synth, "tuned swap", kEdo19 + keys +
                 "instrument other { dsp \"pluck.dsp\"; tuning = t; };" +
                 swapping, 0.05).empty())
        fail("mode: a chain swapping between instruments of its tuning");

    if (playBody(plugins, synth, "tuned phrase swap", kEdo19 + keys +
                 "instrument other { dsp \"pluck.dsp\"; tuning = t; };" +
                 phrased, 0.05).empty())
        fail("phrase: a chain swapping between instruments of its tuning");
}

static void
checkVoiceLeading (const std::map<std::string, thcPlugin *> &plugins,
                   thSynth *synth)
{
    {
        const char *need[] = { "harmonize", "euclid", NULL };

        for (int i = 0; need[i] != NULL; i++)
            if (plugins.find(need[i]) == plugins.end())
            {
                fail(std::string("module '") + need[i] +
                     "' is missing; build the plugins first");
                return;
            }
    }

    /* C major from C3, a chord a second, `taper = 1' and no spread so
       the tape is four plain triads. The roots are C F G C: the
       progression every first harmony lesson opens with, and the one
       everybody already knows the answer to -- the C stays put and
       nothing else goes further than a step. */
    const char *shape =
        "chain c {\n"
        "  stage src gen::euclid { steps = 4; fills = 4;"
        "    notes = \"%s\"; period = 1 s; hold = 0.9 s; };\n"
        "  stage h xform::harmonize { scale = \"C3 D3 E3 F3 G3 A3 B3\";"
        "    voices = %d; step = %d; spread = 0 s; taper = 1;"
        "    below = %d; lead = %d; span = %d; };\n"
        "  sink { channel = 1; };\n"
        "};\n";

    char body[1024];

    /* ---- 1, 4. the same notes, and the stack when nobody asks ---- */

    for (int below = 0; below < 2; below++)
    {
        std::vector<std::vector<int> > stacked, led;

        snprintf(body, sizeof(body), shape, "C3 F3 G3 C3", 3, 2, below,
                 0, 12);
        stacked = chordsOf(playBody(plugins, synth, "harmonize-stacked",
                                    body, 3.5));

        snprintf(body, sizeof(body), shape, "C3 F3 G3 C3", 3, 2, below,
                 1, 12);
        led = chordsOf(playBody(plugins, synth, "harmonize-led", body,
                                3.5));

        if (stacked.size() != 4 || led.size() != 4)
        {
            fail("voice leading: expected four chords either way, got " +
                 std::to_string(stacked.size()) + " stacked and " +
                 std::to_string(led.size()) + " led");
            return;
        }

        for (size_t i = 0; i < led.size(); i++)
        {
            std::multiset<int> a, b;

            for (size_t v = 0; v < led[i].size(); v++)
                a.insert(led[i][v] % 12);

            for (size_t v = 0; v < stacked[i].size(); v++)
                b.insert(stacked[i][v] % 12);

            if (a != b)
                fail(below ? "voice leading: a led chord below the melody "
                             "is not the chord the stack spelled"
                           : "voice leading: a led chord is not the chord "
                             "the stack spelled");
        }

        if (below)
            continue;

        /* The stack, unchanged, note for note: F with two degrees of C
           major over it is 53 57 60 and has been since the plugin was
           written. */
        if (stacked[1].size() != 3 || stacked[1][0] != 53 ||
            stacked[1][1] != 57 || stacked[1][2] != 60)
            fail("voice leading: `lead = 0' is no longer the stack it "
                 "always was");

        /* ---- 2, 3. less movement, and a common tone ---- */

        int worstLed = 0, worstStacked = 0;
        const long moveLed = travel(led, &worstLed);
        const long moveStacked = travel(stacked, &worstStacked);

        if (moveLed >= moveStacked)
            fail("voice leading: the led voicings move the voices " +
                 std::to_string(moveLed) + " semitones against the "
                 "stack's " + std::to_string(moveStacked) +
                 "; leading them is supposed to be the point");

        if (worstLed > 5)
            fail("voice leading: a led voice moved " +
                 std::to_string(worstLed) + " semitones, which is further "
                 "than the fourth C F G C asks of anybody");

        bool common = false;

        for (size_t i = 1; i < led.size() && !common; i++)
            for (size_t v = 0; v < led[i].size(); v++)
                if (std::find(led[i - 1].begin(), led[i - 1].end(),
                              led[i][v]) != led[i - 1].end())
                    common = true;

        if (!common)
            fail("voice leading: no voice held its pitch across a chord "
                 "change, and C F G C has a common tone in it");
    }

    /* ---- 5. a chord that does not change does not move ---- */

    /* The drift gate. Every chord is placed relative to the one before
       it, so an error of one octave per chord is a shape this could
       have and nothing else here would catch: four bars of one chord
       must be four bars of one voicing. */
    {
        snprintf(body, sizeof(body), shape, "C3 C3 C3 C3", 3, 2, 0, 1, 12);

        const std::vector<std::vector<int> > same =
            chordsOf(playBody(plugins, synth, "harmonize-still", body,
                              3.5));

        if (same.size() != 4)
            fail("voice leading: expected four chords, got " +
                 std::to_string(same.size()));
        else
            for (size_t i = 1; i < same.size(); i++)
                if (same[i] != same[0])
                    fail("voice leading: one chord, played four times, "
                         "was voiced differently the second time");
    }

    /* ---- 6. `span' is a fence around the root ---- */

    /* Two octaves of roots. With a fence of an octave the voices have
       to follow the root down; with one of four they may stay where
       they are, and staying is what moves them least. Both answers are
       right and the param is the difference between them, which is the
       only way to show it is read at all. */
    {
        for (int span = 12; span <= 48; span += 36)
        {
            snprintf(body, sizeof(body), shape, "C3 C2 C3 C2", 3, 2, 0, 1,
                     span);

            const std::vector<std::vector<int> > c =
                chordsOf(playBody(plugins, synth, "harmonize-span", body,
                                  3.5));

            if (c.size() != 4 || c[1].size() != 3)
            {
                fail("voice leading: the span piece did not play its "
                     "chords");
                continue;
            }

            /* The root is 36 in that chord either way. What is asked
               is where the two voices over the C3 before it went. */
            const bool stayed =
                std::find(c[1].begin(), c[1].end(), 52) != c[1].end() &&
                std::find(c[1].begin(), c[1].end(), 55) != c[1].end();

            if (span == 12)
            {
                for (size_t v = 0; v < c[1].size(); v++)
                    if (abs(c[1][v] - 36) > 12)
                        fail("voice leading: a voice sat " +
                             std::to_string(abs(c[1][v] - 36)) +
                             " semitones from a root that fenced them "
                             "to twelve");
            }
            else if (!stayed)
                fail("voice leading: a fence four octaves wide still "
                     "dragged the voices down after the root");
        }
    }

    /* ---- 7. never a unison with the root ---- */

    /* `step = 7' in a seven-note scale puts the second voice an octave
       over the first, so the chord's other note is the root's own pitch
       class and the register that moves it least is the root's own.
       Least movement is not the only rule: a voice on the root is a
       voice nobody can hear. */
    {
        snprintf(body, sizeof(body), shape, "C3 C4 C3 C4", 2, 7, 0, 1, 12);

        const std::vector<std::vector<int> > c =
            chordsOf(playBody(plugins, synth, "harmonize-unison", body,
                              3.5));

        if (c.size() != 4)
            fail("voice leading: the unison piece did not play its "
                 "chords");
        else
            for (size_t i = 0; i < c.size(); i++)
                if (c[i].size() != 2 || c[i][0] == c[i][1])
                    fail("voice leading: a led voice landed on the root's "
                         "own pitch");
    }
}

/* ---- the graph on the mix (PIECES_PLAN.md 4d) ---------------------------
 *
 * A top-level `effect' statement: the same clause an instrument carries,
 * aimed at the sum of every channel. What the engine does with it is
 * fxcheck's -- that it is fed the mix, that it runs when nothing is playing,
 * that it comes off again. What is asked here is the language's half:
 *
 * 1. The statement is read and the graph is on the mix, with the values the
 *    file wrote actually in its args.
 * 2. A piece that declares none takes off whatever the last one left. A
 *    session opens pieces one after another; a reverb that outlived the
 *    piece that asked for it would be somebody else's.
 * 3. The errors are errors: a chanarg the graph does not declare, two
 *    statements, a file that is not there.
 * 4. The writer leaves the statement alone, byte for byte, when an edit
 *    aimed somewhere else rewrites the file.
 */
static void
checkMasterEffect (const std::map<std::string, thcPlugin *> &plugins,
                   thSynth *synth)
{
    const char *shape =
        "effect \"fx/limiter.dsp\" {\n"
        "    drive   = 2;\n"
        "    ceiling = 0.75;\n"
        "};\n"
        "instrument plink {\n"
        "    dsp \"pluck.dsp\";\n"
        "    amp = 20;\n"
        "};\n"
        "chain c {\n"
        "  stage src gen::euclid { steps = 2; fills = 2; notes = \"A3 C4\";"
        "    period = 1 s; hold = 0.5 s; };\n"
        "  sink { instrument = plink; };\n"
        "};\n";

    /* ---- 1. the statement puts a graph on the mix ---- */

    {
        clearChannels(synth);
        drainSynth();

        const std::string path = thUtil::tempFile("gencheck-master-");

        if (path.empty())
        {
            fail("could not write the master-effect piece");
            return;
        }

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << shape;
        }

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched))
        {
            for (size_t k = 0; k < loader.errors().size(); k++)
                fprintf(stderr, "gencheck: %s\n", loader.errors()[k].c_str());

            fail("the master-effect piece did not load");
        }
        else if (synth->getMasterEffect() == NULL)
            fail("a piece with an `effect' statement left the mix with no "
                 "effect on it");
        else
        {
            thArg *drive = synth->getMasterArg("drive");
            thArg *ceiling = synth->getMasterArg("ceiling");

            if (drive == NULL || ceiling == NULL)
                fail("the master effect's chanargs are not reachable by "
                     "name");
            else if (!near((*drive)[0], 2) || !near((*ceiling)[0], 0.75))
                fail("the master effect's values are not the ones the piece "
                     "wrote (drive " + std::to_string((*drive)[0]) +
                     ", ceiling " + std::to_string((*ceiling)[0]) + ")");

            /* And it plays. A master effect that silenced the piece would
               pass every check above. */
            if (render(sched, 4.0, 0.02).find("N ") == std::string::npos)
                fail("the master-effect piece delivered nothing");
        }

        /* ---- 2. and the next piece takes it off ---- */

        std::string plain = shape;
        const size_t at = plain.find("effect \"fx/limiter.dsp\"");

        plain.erase(at, plain.find("};\n", at) + 3 - at);

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << plain;
        }

        clearChannels(synth);
        drainSynth();

        {
            thcScheduler second(synth);
            thcGenLoader again(plugins);

            if (!again.load(path, &second))
                fail("the piece without a master effect did not load");
            else
            {
                /* The removal is a command, like every other change to what
                   the audio thread is running. */
                drainSynth();

                if (synth->getMasterEffect() != NULL)
                    fail("a piece that declares no master effect left the "
                         "last piece's on the mix");
            }
        }

        remove(path.c_str());
        clearChannels(synth);
        drainSynth();
    }

    /* ---- 3. the three ways to get it wrong ---- */

    expectReject(plugins, synth, "master-effect-no-such-arg",
        "effect \"fx/limiter.dsp\" { nonesuch = 1; };\n"
        "chain c { stage s gen::eno_line { };"
        " sink { channel = 1; }; };",
        "nonesuch");

    expectReject(plugins, synth, "master-effect-twice",
        "effect \"fx/limiter.dsp\";\n"
        "effect \"fx/hall.dsp\";\n"
        "chain c { stage s gen::eno_line { };"
        " sink { channel = 1; }; };",
        "two master effects");

    expectReject(plugins, synth, "master-effect-missing",
        "effect \"fx/nosuchthing.dsp\";\n"
        "chain c { stage s gen::eno_line { };"
        " sink { channel = 1; }; };",
        "nosuchthing");

    clearChannels(synth);
    drainSynth();

    /* ---- 4. the writer leaves it alone ---- */

    /* The statement is nobody's to edit -- what runs on the mix is written
       by hand -- so what the writer owes it is that an edit aimed at a stage
       leaves it exactly as it was. The same promise the arrangement gets,
       and the same gate. */
    {
        const std::string path = thUtil::tempFile("gencheck-master-edit-");

        if (path.empty())
        {
            fail("could not write the master-effect piece");
            return;
        }

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << "# a piece with something on its mix\n"
                << shape;
        }

        const std::string before = slurp(path);
        std::string why;

        editOk(thcGenEdit::setParam(path, "c", 0, "period", "2 s", why), why,
               "editing a stage in a piece with a master effect");

        const std::string after = slurp(path);

        if (after.find("effect \"fx/limiter.dsp\" {\n"
                       "    drive   = 2;\n"
                       "    ceiling = 0.75;\n"
                       "};") == std::string::npos)
            fail("an edit elsewhere rewrote the master effect statement");

        if (after.find("# a piece with something on its mix") ==
            std::string::npos)
            fail("an edit in a piece with a master effect lost a comment");

        if (after.find("period = 2 s") == std::string::npos)
            fail("the edit itself did not happen");

        if (after == before)
            fail("the edit wrote nothing at all");

        /* And it still loads, which is the other half of "byte for byte". */
        clearChannels(synth);
        drainSynth();

        {
            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            if (!loader.load(path, &sched))
                fail("the edited piece with a master effect no longer loads");
        }

        remove(path.c_str());
        clearChannels(synth);
        drainSynth();
    }

    /* ---- the chooser's edit: replace, take off, put on, and it loads -- */

    {
        const std::string path = thUtil::tempFile("gencheck-master-set-");

        std::ofstream(path.c_str(), std::ios::trunc) << shape;

        /* The one it has first: choosing it again keeps its values. */
        struct { const char *dsp; const char *want; } steps[] = {
            { "fx/limiter.dsp", "fx/limiter.dsp" },
            { "fx/space.dsp", "fx/space.dsp" },
            { "", "" },
            { "fx/hall.dsp", "fx/hall.dsp" },
        };

        for (const auto &step : steps)
        {
            std::string why;
            thcGenEdit::Doc doc;

            if (thcGenEdit::setMasterEffect(path, step.dsp, why) !=
                    thcGenEdit::OK ||
                thcGenEdit::describe(path, doc, why) != thcGenEdit::OK ||
                doc.masterEffect != step.want)
            {
                fail(std::string("setMasterEffect(\"") + step.dsp +
                     "\") left '" + doc.masterEffect + "' " + why);
                continue;
            }

            if (&step == steps &&
                slurp(path).find("ceiling = 0.75;") == std::string::npos)
                fail("choosing the effect a piece has dropped its values");

            clearChannels(synth);
            drainSynth();

            thcScheduler sched(synth);
            thcGenLoader loader(plugins);

            if (!loader.load(path, &sched))
                fail(std::string("after setMasterEffect(\"") + step.dsp +
                     "\") the piece no longer loads");
            else if ((synth->getMasterEffect() != NULL) != (*step.want != 0))
                fail(std::string("after setMasterEffect(\"") + step.dsp +
                     "\") the mix's effect is not what the file says");
        }

        remove(path.c_str());
        clearChannels(synth);
        drainSynth();
    }
}

/* ---- a scale pickup before a written note ------------------------------ */

static void
checkRun (const std::map<std::string, thcPlugin *> &plugins,
          thSynth *synth)
{
    if (plugins.find("run") == plugins.end())
    {
        fail("module 'run' is missing; build the plugins first");
        return;
    }

    auto warningsFor = [&](const std::string &source,
                           const std::string &prelude = "")
    {
        std::vector<std::string> warnings;
        const std::string path = thUtil::tempFile("gencheck-ahead-warning-");

        if (path.empty())
        {
            fail("could not write the lookahead warning piece");
            return warnings;
        }

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << prelude
                << "chain c { stage src " << source << ";\n"
                   "  stage pick xform::run { steps = 2; time = 0.5 s;"
                   " prob = 1; };\n"
                   "  sink { channel = 1; }; };\n";
        }

        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);
        thcGenLoader loader(plugins);

        if (!loader.load(path, &sched))
            fail("the lookahead warning piece did not load");
        else
            warnings = loader.warnings();

        std::filesystem::remove(path);
        return warnings;
    };

    {
        const std::vector<std::string> plain = warningsFor(
            "gen::euclid { steps = 4; fills = 1; notes = \"C4\";"
            " period = 1 s; hold = 0.1 s; }");
        const std::vector<std::string> ahead = warningsFor(
            "gen::euclid { steps = 4; fills = 1; notes = \"C4\";"
            " period = 1 s; hold = 0.1 s; ahead = 1; }");
        const std::vector<std::string> phrase = warningsFor(
            "gen::lsystem { axiom = \"rF\"; depth = 0;"
            " notes = \"C4\"; step = 1 s; hold = 0.1 s; }");

        if (plain.size() != 1 ||
            plain[0].find("src") == std::string::npos ||
            plain[0].find("euclid") == std::string::npos ||
            plain[0].find("pick") == std::string::npos ||
            plain[0].find("run") == std::string::npos ||
            !ahead.empty() || !phrase.empty())
            fail("run: warn for a stepwise source, not a source that "
                 "emits ahead");

        if (plain[0].find("set ahead = 1") == std::string::npos)
            fail("run: the warning for a source with an ahead param "
                 "should say to set it");
    }

    /* A knob on `ahead' is not a lookahead: the warning still goes out,
       and telling this file to set a param it already sets would read
       as a bug in the loader rather than as the answer. */
    {
        const std::vector<std::string> bound = warningsFor(
            "gen::euclid { steps = 4; fills = 1; notes = \"C4\";"
            " period = 1 s; hold = 0.1 s; ahead = @look; }",
            "@look = 1;\n");

        if (bound.size() != 1 ||
            bound[0].find("bound") == std::string::npos ||
            bound[0].find("set ahead = 1") != std::string::npos)
            fail("run: a knob-bound ahead should warn, and should not be "
                 "told to set ahead = 1");
    }

    {
        const std::string body =
            "chain c { stage src gen::euclid { steps = 4; fills = 3;"
            " rotate = 1; notes = \"C4 D4 E4\"; fill = \"F4 G4\";"
            " every = 2; period = 0.25 s; hold = 0.1 s; vel = 90;"
            " ahead = %s; }; sink { channel = 1; }; };\n";
        std::string plain = body, ahead = body;

        plain.replace(plain.find("%s"), 2, "0");
        ahead.replace(ahead.find("%s"), 2, "1");

        const std::string plainTape =
            renderBody(plugins, synth, "stepwise ring", plain, 3.1);
        const std::string aheadTape =
            renderBody(plugins, synth, "ahead ring", ahead, 3.1);

        if (plainTape.empty() || plainTape != aheadTape)
            fail("euclid: ahead and stepwise cycles differ in their notes");
    }

    auto firstPickupArrival = [&](int ahead)
    {
        const std::string path = thUtil::tempFile("gencheck-ahead-delivery-");

        if (path.empty())
        {
            fail("could not write the pickup delivery piece");
            return -1.0;
        }

        {
            std::ofstream out(path.c_str(), std::ios::trunc);

            out << "scale cmaj \"C4 D4 E4 F4 G4 A4 B4\";\n"
                   "chain c { stage src gen::euclid { steps = 4;"
                   " fills = 1; rotate = 2; notes = \"C4\";"
                   " period = 1 s; hold = 0.5 s; ahead = " << ahead
                << "; };\n"
                   "stage pick xform::run { scale = cmaj; steps = 2;"
                   " time = 1 s; prob = 1; };\n"
                   "sink { channel = 1; }; };\n";
        }

        clearChannels(synth);
        drainSynth();

        thcScheduler sched(synth);
        thcGenLoader loader(plugins);
        double arrival = -1;

        if (!loader.load(path, &sched))
            fail("the pickup delivery piece did not load");
        else
        {
            sigc::connection conn = sched.sigDelivered.connect(
                [&](const thcEvent &ev)
                {
                    if (ev.type == THC_EV_NOTE && ev.at < 2 && arrival < 0)
                        arrival = sched.now();
                });

            render(sched, 3.1, 0.02);
            conn.disconnect();
        }

        std::filesystem::remove(path);
        return arrival;
    };

    {
        const double ahead = firstPickupArrival(1);
        const double plain = firstPickupArrival(0);

        if (fabs(ahead - 1.0) > 0.03 || fabs(plain - 2.0) > 0.03)
            fail("run: a cycle emitted ahead must deliver its pickup "
                 "before the target, not at the target's wake");
    }

    /* The grammar emits its whole phrase at transport zero. Its two
       rests place C4 at 2 s, early enough for the transformer to send
       a one-second pickup into the scheduler before the target sounds. */
    const std::string line =
        "seed 3;\n"
        "scale cmaj \"C4 D4 E4 F4 G4 A4 B4\";\n"
        "chain c {\n"
        "  stage src gen::lsystem { axiom = \"rrF\"; depth = 0;\n"
        "    notes = \"C4\"; step = 1 s; hold = 0.5 s; vel = 100; };\n"
        "  stage r xform::run { scale = cmaj; time = 1 s; %s };\n"
        "  sink { channel = 1; };\n"
        "};\n";

    auto played = [&](const char *what, const std::string &params)
    {
        std::string body = line;

        body.replace(body.find("%s"), 2, params);

        return playBody(plugins, synth, what, body, 3.1);
    };

    {
        const std::vector<Heard> h =
            played("ascending run", "steps = 7; prob = 1; vel = 70;");
        const int pitch[] = { 48, 50, 52, 53, 55, 57, 59, 60 };
        bool good = h.size() == 8;

        for (size_t i = 0; i < h.size() && good; i++)
        {
            const double at = i < 7 ? 1 + (double)i / 7 : 2;
            const double dur = i < 7 ? 1.0 / 7 : 0.5;
            const int vel = i < 7 ? 70 : 100;

            if (h[i].note != pitch[i] || !near(h[i].at, at) ||
                !near(h[i].dur, dur) || h[i].vel != vel)
                good = false;
        }

        if (!good)
            fail("run: seven scale notes must precede the unchanged "
                 "target at equal intervals");
    }

    {
        const std::vector<Heard> h =
            played("descending run", "steps = -3; prob = 1;");
        const int pitch[] = { 65, 64, 62, 60 };
        bool good = h.size() == 4;

        for (size_t i = 0; i < h.size() && good; i++)
            if (h[i].note != pitch[i] ||
                !near(h[i].at, i < 3 ? 1 + (double)i / 3 : 2) ||
                h[i].vel != 100)
                good = false;

        if (!good)
            fail("run: negative steps descend from above into the target");
    }

    {
        const std::vector<Heard> through =
            played("run bypass", "steps = 7; prob = 0;");
        const std::vector<Heard> plain = playBody(plugins, synth,
            "run plain", "seed 3;\n"
            "chain c { stage src gen::lsystem { axiom = \"rrF\";"
            " depth = 0; notes = \"C4\"; step = 1 s; hold = 0.5 s;"
            " vel = 100; }; sink { channel = 1; }; };\n", 3.1);

        if (through.size() != plain.size() || through.size() != 1 ||
            through[0].note != plain[0].note ||
            through[0].vel != plain[0].vel ||
            !near(through[0].at, plain[0].at) ||
            !near(through[0].dur, plain[0].dur))
            fail("run: prob = 0 must pass the phrase unchanged");
    }

    {
        std::string body = line;

        body.replace(body.find("rrF"), 3, "rrFFFF");
        body.replace(body.find("%s"), 2,
                     "steps = 3; prob = 0.5; vel = 70;");

        const std::string first =
            renderBody(plugins, synth, "run replay", body, 6.0);
        const std::string again =
            renderBody(plugins, synth, "run replay again", body, 6.0);

        if (first.empty() || first != again)
            fail("run: a seeded phrase must replay identically");
    }

    /* No pickup can precede the first instant of a piece. */
    {
        std::string early = line;

        early.replace(early.find("rrF"), 3, "F");
        early.replace(early.find("%s"), 2, "steps = 7; prob = 1;");

        const std::vector<Heard> h =
            playBody(plugins, synth, "early run", early, 0.9);

        if (h.size() != 1 || h[0].note != 60 || !near(h[0].at, 0))
            fail("run: a target at transport zero passes through (heard " +
                 std::to_string(h.size()) +
                 (h.empty() ? "" : ", first " + std::to_string(h[0].note) +
                  " at " + std::to_string(h[0].at)) + ")");
    }

    /* A live knob can carry a non-finite value into a numeric param.
       That must leave the scheduled target alone. */
    {
        const std::string path = thUtil::tempFile("gencheck-run-nan-");

        if (path.empty())
            fail("run: could not write the non-finite probability piece");
        else
        {
            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << "seed 3;\n"
                       "@chance = 1;\n"
                       "scale cmaj \"C4 D4 E4 F4 G4 A4 B4\";\n"
                       "chain c {\n"
                       "  stage src gen::lsystem { axiom = \"rrF\";"
                       " depth = 0; notes = \"C4\"; step = 1 s;"
                       " hold = 0.5 s; vel = 100; };\n"
                       "  stage r xform::run { scale = cmaj; steps = 7;"
                       " time = 1 s; prob = @chance; };\n"
                       "  sink { channel = 1; };\n"
                       "};\n";
            }

            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            clearChannels(synth);
            drainSynth();

            if (!loader.load(path, &sched))
                fail("run: the non-finite probability piece did not load");
            else if (sched.knob("chance") == NULL)
                fail("run: the probability knob is missing");
            else
            {
                sched.knob("chance")->setValue(
                    std::numeric_limits<float>::quiet_NaN());

                const std::vector<Heard> h =
                    notesOf(render(sched, 3.1, 0.02));

                if (h.size() != 1 || h[0].note != 60 ||
                    !near(h[0].at, 2))
                    fail("run: non-finite probability must pass the "
                         "target through");
            }

            std::filesystem::remove(path);
        }
    }

    /* A live key has no known duration. Even after transport has run
       long enough for a pickup, its press and release must stay paired. */
    {
        const std::string path = thUtil::tempFile("gencheck-run-held-");

        if (path.empty())
            fail("run: could not write the held-note piece");
        else
        {
            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << "seed 3;\n"
                       "chain c { input midi;"
                       " stage r xform::run { steps = 7; time = 1 s;"
                       " prob = 1; }; sink { channel = 1; }; };\n";
            }

            clearChannels(synth);
            drainSynth();

            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            if (!loader.load(path, &sched))
                fail("run: the held-note piece did not load");
            else
            {
                int ons = 0, offs = 0;
                sigc::connection conn = sched.sigDelivered.connect(
                    [&ons, &offs](const thcEvent &ev)
                    {
                        if (ev.type == THC_EV_NOTE)
                            ons++;
                        else if (ev.type == THC_EV_NOTEOFF)
                            offs++;
                    });

                sched.start();
                sched.stepTransport(2.0);

                thcEvent ev = {};

                ev.type = THC_EV_NOTE;
        ev.u.note.level = 1;
                ev.at = sched.now();
                ev.channel = 0;
                ev.u.note.note = 60;
                ev.u.note.velocity = 100;
                ev.u.note.duration = 0;
                sched.injectMidiEvent(ev);

                sched.stepTransport(0.1);

                ev.type = THC_EV_NOTEOFF;
                ev.at = sched.now();
                sched.injectMidiEvent(ev);

                sched.stepTransport(0.1);
                sched.stop();
                conn.disconnect();
                drainSynth();

                if (ons != 1 || offs != 1)
                    fail("run: a held note and its release must pass "
                         "through unchanged; heard " +
                         std::to_string(ons) + " on and " +
                         std::to_string(offs) + " off");
            }

            std::filesystem::remove(path);
        }
    }
}

/* xform::cloud: one note into `count' copies across time, pitch and the
 * stereo field. What is checked is each of those three, the taper, that
 * the note itself goes on or does not as `pass' says, and that the same
 * piece clouds the same way twice. */
static void
checkCloud (const std::map<std::string, thcPlugin *> &plugins,
            thSynth *synth)
{
    if (plugins.find("cloud") == plugins.end())
    {
        fail("module 'cloud' is missing; build the plugins first");
        return;
    }

    /* One C4 every four seconds, half a second long. */
    auto clouded = [&](const char *what, const std::string &params)
    {
        return playBody(plugins, synth, what,
            "seed 5;\n"
            "chain c {\n"
            "  stage src gen::euclid { steps = 1; fills = 1; rotate = 0;\n"
            "    notes = \"C4\"; period = 4 s; hold = 0.5 s; vel = 90; };\n"
            "  stage k xform::cloud { " + params + " };\n"
            "  sink { channel = 1; };\n"
            "};\n", 3.9);
    };

    {
        const std::string params =
            "count = 5; time = 2 s; pitch = 12; scale = \"C4 E4 G4\";"
            " taper = 0.5; spread = 0.6;";
        std::vector<Heard> h = clouded("cloud", params);
        std::vector<Heard> again = clouded("cloud again", params);
        bool slots = h.size() == 6, pitches = slots, levels = slots;
        bool field = slots, moved = false;

        for (size_t i = 1; i < h.size() && slots; i++)
        {
            const Heard &c = h[i];
            const int k = (int)i - 1;

            /* The k-th copy in the k-th fifth of two seconds. */
            if (!(c.at >= k * 0.4 - 1e-6 && c.at <= (k + 1) * 0.4 + 1e-6))
                slots = false;

            if (!(c.note >= 48 && c.note <= 72) ||
                (c.note % 12 != 0 && c.note % 12 != 4 && c.note % 12 != 7))
                pitches = false;

            if (!near(c.level, 1 - 0.5 * k / 4.0) || c.vel != 90)
                levels = false;

            if (!(fabs(c.aux[0]) <= 0.6 + 1e-6))
                field = false;

            if (i > 1 && !near(c.aux[0], h[1].aux[0]))
                moved = true;
        }

        if (h.empty() || h[0].note != 60 || !near(h[0].at, 0) ||
            !near(h[0].level, 1) || h[0].aux[0] != 0)
            fail("cloud: with pass = 1 the note itself should go on as it "
                 "came");

        if (!slots)
            fail("cloud: five copies should land one in each fifth of two "
                 "seconds; heard " + std::to_string(h.size()) + " notes");

        if (!pitches)
            fail("cloud: a copy should land on C, E or G within an octave "
                 "of C4");

        if (!levels)
            fail("cloud: the copies' levels should taper from 1 to 0.5 at "
                 "the note's velocity");

        if (!field || !moved)
            fail("cloud: the copies should be placed differently, within "
                 "0.6 either way in aux0");

        bool same = h.size() == again.size();

        for (size_t i = 0; same && i < h.size(); i++)
            if (h[i].note != again[i].note || !near(h[i].at, again[i].at) ||
                h[i].aux[0] != again[i].aux[0])
                same = false;

        if (!same)
            fail("cloud: the same piece should cloud the same way twice");
    }

    /* With no scale the copies are the note in other octaves, and with
       `pass = 0' the note itself is not among them. */
    {
        std::vector<Heard> h = clouded("cloud octaves",
            "count = 8; time = 1 s; pitch = 12; pass = 0;");
        bool octaves = h.size() == 8;

        for (size_t i = 0; i < h.size(); i++)
            if (h[i].note != 48 && h[i].note != 60 && h[i].note != 72)
                octaves = false;

        if (!octaves)
            fail("cloud: with no scale and pass = 0, eight copies of C4 "
                 "should be C3, C4 or C5 and nothing else; heard " +
                 std::to_string(h.size()));
    }
}

/* ---- variation (PIECES_PLAN.md 2) --------------------------------------
 *
 * The three stages that stop a written line repeating itself exactly:
 * xform::vary, which does one of six things to each note; xform::accent,
 * which weights a note by where it falls; and gen::euclid's fill pool,
 * which answers three bars of a riff with a fourth.
 */
static void
checkVariation (const std::map<std::string, thcPlugin *> &plugins,
                thSynth *synth)
{
    {
        const char *need[] = { "vary", "accent", "euclid", NULL };

        for (int i = 0; need[i] != NULL; i++)
            if (plugins.find(need[i]) == plugins.end())
            {
                fail(std::string("module '") + need[i] +
                     "' is missing; build the plugins first");
                return;
            }
    }

    /* Four sixteenths a second, one pitch, one velocity: the line every
       test below varies. `%s' is what the vary stage is asked for. */
    const std::string line =
        "seed 3;\n"
        "scale cmaj \"C4 D4 E4 F4 G4 A4 B4\";\n"
        "chain c {\n"
        "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
        "    notes = \"C4\"; period = 0.5 s; hold = 0.25 s; vel = 90; };\n"
        "  stage v xform::vary { scale = cmaj; grid = 0.5 s; %s };\n"
        "  sink { channel = 1; };\n"
        "};\n";

    auto varied = [&](const char *what, const std::string &params,
                      double seconds)
    {
        std::string body = line;

        body.replace(body.find("%s"), 2, params);

        return playBody(plugins, synth, what, body, seconds);
    };

    /* Nothing asked for, nothing done: the phrase comes out as it went
       in. Held against the same piece with no vary stage at all, which
       is the only statement of "unchanged" worth making. */
    {
        std::vector<Heard> through = varied("vary passthrough", "", 2.1);
        std::vector<Heard> plain = playBody(plugins, synth, "vary plain",
            "seed 3;\n"
            "chain c {\n"
            "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
            "    notes = \"C4\"; period = 0.5 s; hold = 0.25 s;"
            "    vel = 90; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 2.1);

        if (through.size() != plain.size() || through.empty())
            fail("vary: a stage at its defaults changed how many notes "
                 "there are (" + std::to_string(through.size()) + " against "
                 + std::to_string(plain.size()) + ")");
        else
            for (size_t i = 0; i < through.size(); i++)
                if (through[i].note != plain[i].note ||
                    through[i].vel != plain[i].vel ||
                    !near(through[i].at, plain[i].at) ||
                    !near(through[i].dur, plain[i].dur))
                {
                    fail("vary: a stage at its defaults is not a "
                         "pass-through");
                    break;
                }
    }

    /* The timbre: `pan' moves aux0 by up to that much either way, and
       nothing else -- aux1 and aux2 stay at zero, every note of four
       seconds is heard, and the notes are not all placed alike. */
    {
        std::vector<Heard> h = varied("vary pan", "pan = 0.5;", 4.1);
        bool within = !h.empty(), others = true, spread = false;

        for (size_t i = 0; i < h.size(); i++)
        {
            if (!(fabs(h[i].aux[0]) <= 0.5))
                within = false;

            if (h[i].aux[1] != 0 || h[i].aux[2] != 0 || h[i].aux[3] != 0)
                others = false;

            if (i > 0 && !near(h[i].aux[0], h[0].aux[0]))
                spread = true;
        }

        if (!within || !others || !spread || h.size() < 8)
            fail("vary: pan = 0.5 should place every note somewhere in "
                 "aux0 = -0.5..0.5, differently, and touch no other aux; "
                 "heard " + std::to_string(h.size()));
    }

    /* And the timbre has its own dice: the same line with every pitch
       operation at a half, once with the timbre at full width and once
       without, has to come out as the same notes at the same times. If
       the timbre drew from the first generator this would be a different
       line, and so would every piece already written with a vary. */
    {
        const char *ops = "leap = 0.25; push = 0.25; double = 0.25; ";
        std::vector<Heard> plain = varied("vary ops", ops, 6.1);
        std::vector<Heard> dressed = varied("vary ops dressed",
            std::string(ops) + "pan = 1; tone = 1; attack = 1;", 6.1);
        bool same = !plain.empty() && plain.size() == dressed.size();
        bool dressedAll = same;

        for (size_t i = 0; same && i < plain.size(); i++)
        {
            if (plain[i].note != dressed[i].note ||
                plain[i].vel != dressed[i].vel ||
                !near(plain[i].at, dressed[i].at) ||
                !near(plain[i].dur, dressed[i].dur))
                same = false;

            if (plain[i].aux[0] != 0 || plain[i].aux[1] != 0 ||
                plain[i].aux[2] != 0)
                same = false;

            if (dressed[i].aux[0] == 0 && dressed[i].aux[1] == 0 &&
                dressed[i].aux[2] == 0)
                dressedAll = false;
        }

        if (!same)
            fail("vary: turning the timbre up changed which notes a seeded "
                 "line plays, or a line with it off carried an aux");
        else if (!dressedAll)
            fail("vary: pan, tone and attack at 1 left a note undressed");
    }

    /* Two stages compose: a note already carrying aux0 is moved from
       there, and held to -1..1 however far two stages push it. */
    {
        std::vector<Heard> h = varied("vary twice", "pan = 1;", 4.1);
        std::string body = line;

        body.replace(body.find("%s"), 2, "pan = 1;");
        body.replace(body.find("  sink"), 0,
                     "  stage w xform::vary { pan = 1; };\n");

        std::vector<Heard> twice = playBody(plugins, synth, "vary twice",
                                            body, 4.1);
        bool held = !twice.empty(), moved = false;

        for (size_t i = 0; i < twice.size() && i < h.size(); i++)
        {
            if (!(fabs(twice[i].aux[0]) <= 1))
                held = false;

            if (!near(twice[i].aux[0], h[i].aux[0]))
                moved = true;
        }

        if (!held || !moved)
            fail("vary: a second stage should move aux0 on from where the "
                 "first left it, and never past -1..1");
    }

    /* Every probability in turn, at 1, so what each one does is a fact
       about every note rather than about some of them. */
    {
        if (!varied("vary rest", "rest = 1;", 2.1).empty())
            fail("vary: rest = 1 should leave nothing to hear");
    }

    {
        std::vector<Heard> h = varied("vary leap", "leap = 1;", 2.1);

        if (h.empty())
            fail("vary: leap = 1 dropped the line");

        for (size_t i = 0; i < h.size(); i++)
            if (h[i].note != 72 && h[i].note != 48)
            {
                fail("vary: leap = 1 should move every note an octave, "
                     "not to " + std::to_string(h[i].note));
                break;
            }
    }

    {
        std::vector<Heard> h = varied("vary push", "push = 1;", 2.1);
        bool ok = !h.empty();

        for (size_t i = 0; i < h.size(); i++)
        {
            /* Every note is a grid step from where it was written, on
               one side or the other. */
            const double from = h[i].at;
            bool onGrid = false;

            for (double k = 0; k <= 5; k++)
                if (near(from, k * 0.5 + 0.5) || near(from, k * 0.5 - 0.5))
                    onGrid = true;

            if (!onGrid)
                ok = false;
        }

        if (!ok)
            fail("vary: push = 1 should move every note one grid step");
    }

    {
        std::vector<Heard> h = varied("vary double", "double = 1;", 1.3);

        if (h.size() != 6)
            fail("vary: double = 1 should say each of three notes twice; "
                 "heard " + std::to_string(h.size()));
        else if (!near(h[0].at, 0) || !near(h[0].dur, 0.125) ||
                 !near(h[1].at, 0.125) || !near(h[1].dur, 0.125) ||
                 h[1].note != h[0].note)
            fail("vary: a doubled note should be two halves of itself");
    }

    /* And the second half is still sounding a moment after it starts.
     *
     * The tape above says two notes whatever the scheduler then does
     * with them, which is why this is a check of its own. The off
     * derived for the first half falls due at exactly the instant the
     * second half is pressed, and a step that delivered its ons before
     * draining its offs released the note it had just made: thMidiChan
     * keys its voices by pitch, so the off found the new voice rather
     * than the one it was written for. What sounded was one note and a
     * release stub.
     *
     * Asserted on the voice, because the voice is the only place the
     * difference shows -- and through an instrument rather than a bare
     * channel, because a `channel = ' sink delivers to whatever graph is
     * loaded there and a scratch synth has none. */
    {
        clearChannels(synth);

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);
        std::string tmp = thUtil::tempFile("gencheck-double-");

        if (tmp.empty())
            fail("vary: the doubled-note check could not make a scratch "
                 "file");
        else
        {
            {
                std::ofstream out(tmp.c_str(), std::ios::trunc);

                /* One note, a second long, split into two halves that
                   meet at 0.5 s. Long enough that the instant they meet
                   is nowhere near either end of the note. */
                out << "seed 3;\n"
                    << "instrument pad { dsp \"amb01.dsp\"; };\n"
                    << "chain c {\n"
                    << "  stage src gen::euclid { steps = 1; fills = 1;"
                    << " rotate = 0;\n"
                    << "    notes = \"C4\"; period = 4 s; hold = 1 s;"
                    << " vel = 90; };\n"
                    << "  stage v xform::vary { grid = 0.5 s;"
                    << " double = 1; };\n"
                    << "  sink { instrument = pad; };\n"
                    << "};\n";

                if (!out.good())
                    fail("vary: the doubled-note check could not write " +
                         tmp);
            }

            const thcInstrument *pad = NULL;

            if (!loader.load(tmp, &sched))
            {
                for (size_t i = 0; i < loader.errors().size(); i++)
                    fprintf(stderr, "gencheck: %s\n",
                            loader.errors()[i].c_str());

                fail("vary: the doubled-note piece did not load");
            }
            else if ((pad = sched.instrument("pad")) == NULL)
                fail("vary: the doubled-note piece lost its instrument");
            else
            {
                sched.start();

                /* To 0.6 s: past the instant the halves meet, and well
                   short of where the second one ends. */
                for (int i = 0; i < 30; i++)
                {
                    sched.stepTransport(0.02);
                    drainSynth();
                }

                /* Read before stop(), which flushes the offs for
                   everything still sounding -- including the voice this
                   is about. */
                thMidiChan *c = synth->getChannel(pad->channel);
                thMidiNote *v = c != NULL ? c->getNote(60) : NULL;
                thNode *io = v != NULL ? v->synthTree()->IONode() : NULL;
                thArg *trigger = io != NULL ? io->getArg("trigger") : NULL;

                if (trigger == NULL)
                    fail("vary: a doubled note left no voice sounding at "
                         "all halfway through its second half");
                else if ((*trigger)[0] != 1)
                    fail("vary: the second half of a doubled note was "
                         "released the instant it began");

                sched.stop();
                drainSynth();
            }

            std::filesystem::remove(tmp);
        }

        clearChannels(synth);
    }

    {
        std::vector<Heard> h = varied("vary approach",
                                      "approach = 1;", 1.3);

        if (h.size() != 6)
            fail("vary: approach = 1 should put a tone before each of "
                 "three notes; heard " + std::to_string(h.size()));
        else
        {
            /* The neighbor is a scale step away, the note follows it,
               and between them they are the note that was written. */
            if ((h[0].note != 62 && h[0].note != 59) || h[1].note != 60)
                fail("vary: an approach should be the neighboring scale "
                     "degree, then the note");

            if (!near(h[0].at, 0) || !near(h[0].dur, 0.0625) ||
                !near(h[1].at, 0.0625) || !near(h[1].dur, 0.1875))
                fail("vary: an approach should take the front of the "
                     "note and no more");

            if (h[0].vel >= h[1].vel)
                fail("vary: an approach tone should be the lighter of "
                     "the two");
        }
    }

    {
        std::vector<Heard> h = varied("vary ornament",
                                      "ornament = 1;", 1.3);

        if (h.size() != 9)
            fail("vary: ornament = 1 should make three notes of each of "
                 "three; heard " + std::to_string(h.size()));
        else if (h[0].note != 60 || h[2].note != 60 ||
                 (h[1].note != 62 && h[1].note != 59))
            fail("vary: a mordent is the note, its neighbor, the note");
        else if (!near(h[0].at, 0) || !near(h[1].at, 0.0625) ||
                 !near(h[2].at, 0.125) || !near(h[2].dur, 0.125))
            fail("vary: a mordent should fit inside the note it decorates");
    }

    /* Same seed, same variation -- twice from the file, and again after
       a rewind, which is the claim every seeded piece here makes. */
    {
        std::string body = line;

        body.replace(body.find("%s"), 2,
                     "rest = 0.2; leap = 0.2; push = 0.2; double = 0.2;");

        const std::string first =
            renderBody(plugins, synth, "vary replay", body, 8.0);
        const std::string again =
            renderBody(plugins, synth, "vary replay 2", body, 8.0);

        if (first.empty() || first != again)
        {
            fail("vary: two renders of one seed composed differently");
            showDivergence(first, again, "first ", "second");
        }
    }

    /* A held note has no length to divide and no end to move, so it goes
       through whatever the knobs say -- and so does its release. */
    {
        const std::string path = thUtil::tempFile("gencheck-varyheld-");

        if (path.empty())
            fail("could not write the held-note vary piece");
        else
        {
            {
                std::ofstream out(path.c_str(), std::ios::trunc);

                out << "seed 3;\n"
                       "chain c {\n"
                       "  input midi;\n"
                       "  stage v xform::vary { rest = 1; };\n"
                       "  sink { channel = 1; };\n"
                       "};\n";
            }

            clearChannels(synth);
            drainSynth();

            thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
            thcGenLoader loader(plugins);

            if (!loader.load(path, &sched))
                fail("the held-note vary piece did not load");
            else
            {
                int ons = 0, offs = 0;
                sigc::connection conn = sched.sigDelivered.connect(
                    [&ons, &offs](const thcEvent &ev)
                    {
                        if (ev.type == THC_EV_NOTE)
                            ons++;
                        else if (ev.type == THC_EV_NOTEOFF)
                            offs++;
                    });

                sched.start();

                thcEvent ev = {};

                ev.type = THC_EV_NOTE;
        ev.u.note.level = 1;
                ev.at = sched.now();
                ev.channel = 0;
                ev.u.note.note = 60;
                ev.u.note.velocity = 100;
                ev.u.note.duration = 0;
                sched.injectMidiEvent(ev);

                sched.stepTransport(0.1);

                ev.type = THC_EV_NOTEOFF;
                ev.at = sched.now();
                sched.injectMidiEvent(ev);

                sched.stepTransport(0.1);
                sched.stop();
                conn.disconnect();
                drainSynth();

                if (ons != 1 || offs != 1)
                    fail("vary: a held note and its release should pass "
                         "through even at rest = 1; heard " +
                         std::to_string(ons) + " on and " +
                         std::to_string(offs) + " off");
            }

            remove(path.c_str());
        }
    }

    /* accent: the pattern's two levels in the right places. Four notes a
       second under `x.' on a half-second grid is strong, weak, strong,
       weak. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "accent pattern",
            "chain c {\n"
            "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
            "    notes = \"C4\"; period = 0.5 s; hold = 0.2 s;"
            "    vel = 90; };\n"
            "  stage a xform::accent { pattern = \"x.\"; grid = 0.5 s;\n"
            "    strong = 1.2; weak = 0.5; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 2.1);

        if (h.size() != 5)
            fail("accent: expected five notes in 2.1 s, got " +
                 std::to_string(h.size()));
        else if (h[0].vel != 108 || h[1].vel != 45 || h[2].vel != 108 ||
                 h[3].vel != 45 || h[4].vel != 108)
            fail("accent: `x.' should weight every other note, and did "
                 "not");
    }

    /* And the swell: a straight line across the bar, starting again at
       the top of the next one. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "accent swell",
            "chain c {\n"
            "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
            "    notes = \"C4\"; period = 0.5 s; hold = 0.2 s;"
            "    vel = 90; };\n"
            "  stage a xform::accent { bar = 2 s; from = 0.5; to = 1; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 2.1);

        if (h.size() != 5)
            fail("accent: expected five notes under the swell, got " +
                 std::to_string(h.size()));
        else if (h[0].vel != 45 || h[1].vel != 56 || h[2].vel != 68 ||
                 h[3].vel != 79 || h[4].vel != 45)
            fail("accent: the swell should climb across the bar and start "
                 "again at the next one");
    }

    /* euclid's fill: three cycles of the riff and a fourth of something
       else, and the riff picks up where it left off. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "euclid fill",
            "chain c {\n"
            "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
            "    notes = \"C4 D4 E4 F4 G4\"; fill = \"C5\"; every = 4;\n"
            "    period = 0.5 s; hold = 0.2 s; vel = 90; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 9.9);

        if (h.size() != 20)
            fail("euclid fill: expected twenty notes in five cycles, got " +
                 std::to_string(h.size()));
        else
        {
            for (size_t i = 12; i < 16; i++)
                if (h[i].note != 72)
                {
                    fail("euclid fill: the fourth cycle should come from "
                         "the fill pool");
                    break;
                }

            /* The riff's five notes against a ring of four: cycle 0 is
               C D E F, cycle 1 G C D E, cycle 2 F G C D, and cycle 4 --
               the one after the fill -- opens on D, which is the note it
               would have opened on had there been no fill at all. */
            if (h[0].note != 60 || h[4].note != 67 || h[8].note != 65 ||
                h[16].note != 62)
                fail("euclid fill: a fill should not move the pool under "
                     "the cycles around it");
        }
    }

    /* every = 0 is the default and never fills, whatever the pool says. */
    {
        std::vector<Heard> h = playBody(plugins, synth, "euclid no fill",
            "chain c {\n"
            "  stage src gen::euclid { steps = 4; fills = 4; rotate = 0;\n"
            "    notes = \"C4\"; fill = \"C5\";\n"
            "    period = 0.5 s; hold = 0.2 s; vel = 90; };\n"
            "  sink { channel = 1; };\n"
            "};\n", 9.9);

        for (size_t i = 0; i < h.size(); i++)
            if (h[i].note != 60)
            {
                fail("euclid fill: a fill pool with no `every' should "
                     "never be played");
                break;
            }
    }
}

/* A piece somebody plays rather than one that plays itself: chains
 * with `input midi' and no generator anywhere. Nothing to render. */
static bool
playedByHand (thcScheduler &sched)
{
    for (size_t ci = 0; ci < sched.chainCount(); ci++)
    {
        const thcChain *c = sched.chain(ci);

        if (c != NULL && !c->inputMidi)
            return false;
    }

    return true;
}

/* Where a shipped piece may be filed.
 *
 * gen/README.md groups the corpus by hand into these nine sections, and
 * that grouping is a real one -- somebody sat down and decided which piece
 * teaches what. What it was not is anywhere a program could see, so it
 * drifted: three pieces had come to be in no section at all, which is
 * exactly the failure this list turns into a gate.
 *
 * The *format* takes free text -- a piece of one's own may say whatever it
 * likes, and one that says nothing is Uncategorized rather than refused.
 * This is the discipline the shipped corpus is held to, and nothing else.
 * The same bargain scripts/dspcheck makes for a .dsp's category. */
static const char *const kCategories[] = {
    "Start here", "Playing it yourself", "Algorithms", "Timbre as material",
    "Pieces", "Game music", "The floor", "The eighties", "Disco", "Tunings", NULL
};

static bool
knownCategory (const std::string &category)
{
    for (int i = 0; kCategories[i] != NULL; i++)
        if (category == kCategories[i])
            return true;

    return false;
}

static std::string
categoryList (void)
{
    std::string out;

    for (int i = 0; kCategories[i] != NULL; i++)
        out += std::string(i ? ", " : "") + "'" + kCategories[i] + "'";

    return out;
}

static void
checkCorpus (const std::map<std::string, thcPlugin *> &plugins,
             thSynth *synth, const std::string &genFile)
{
    const std::vector<std::filesystem::path> files = piecesBeside(genFile);

    if (files.empty())
    {
        fail("no .gen files beside " + genFile + " -- the sweep swept "
             "nothing");
        return;
    }

    int drifted = 0;

    for (size_t i = 0; i < files.size(); i++)
    {
        const std::string leaf = files[i].filename().string();

        thcScheduler sched(synth);

    sched.setAuditionSynchronous(true);
        thcGenLoader loader(plugins);

        if (!loader.load(files[i].string(), &sched))
        {
            for (size_t k = 0; k < loader.errors().size(); k++)
                fprintf(stderr, "gencheck: %s\n",
                        loader.errors()[k].c_str());

            fail(leaf + " no longer loads");
            continue;
        }

        if (sched.chainCount() == 0)
        {
            fail(leaf + " loaded with no chains at all");
            continue;
        }

        /* And where it is filed. A shipped piece says, and says one of the
           eight; the README's sections are what a menu groups by now, so a
           piece in none of them is a piece nobody finds. */
        if (loader.pieceCategory().empty())
            fail(leaf + " declares no category (one of " + categoryList() +
                 ")");
        else if (!knownCategory(loader.pieceCategory()))
            fail(leaf + " is filed under '" + loader.pieceCategory() +
                 "', which is not one of " + categoryList());

        if (playedByHand(sched))
            continue;

        const std::string first = render(sched, 60.0, 0.05);

        if (first.empty())
            fail(leaf + " loads but delivers nothing in a minute");

        /* Given a knob for its rings' drift, which starts at 0, it plays
           what it played. */
        {
            const std::string copy = thUtil::tempFile("gencheck-drift-");
            SessionModel model;
            thSession grid;
            thSessionEdit edit;
            std::string why, warn;

            std::ofstream(copy.c_str(), std::ios::trunc)
                << slurp(files[i].string());
            edit.kind = thSessionEdit::DRIFT;

            if (model.build(copy, -1, -1, grid, why) &&
                model.propose(edit, why, warn))
            {
                thcScheduler with(synth);
                thcGenLoader again(plugins);

                with.setAuditionSynchronous(true);
                drifted++;

                if (model.apply(copy, edit, why) != thcGenEdit::OK)
                    fail(leaf + " took no knob for drift: " + why);
                else if (!again.load(copy, &with))
                    fail(leaf + " does not load with a knob for drift");
                else
                {
                    const std::string tape = render(with, 60.0, 0.05);

                    if (tape != first)
                    {
                        fail(leaf + " plays differently with its drift on a "
                             "knob at 0");
                        showDivergence(first, tape, "before", "after ");
                    }
                }
            }

            std::filesystem::remove(copy);
        }

        /* And again from the top, on every seeded piece and not only on
           the one checkReplay was handed: a rewind is a load, or it is
           not a replay. orrery used to fail this and airports never did,
           because what parted them was a composer whose param_changed
           reseeds -- gen::evolve -- and only the load announced its
           params (thcParamStore::rebind). Each peer in a jam presses
           Play as a rewind of the piece it loaded, so a rewind that
           composed anything else would part the peers from the first
           bar. */
        if (!loader.hasSeed())
            continue;

        sched.reset();

        const std::string again = render(sched, 60.0, 0.05);

        if (again != first)
        {
            fail(leaf + " composes differently after a rewind");
            showDivergence(first, again, "loaded", "rewound");
        }
    }

    if (drifted == 0)
        fail("no piece here has a ring to give a knob for drift");
}

/* ---- a synth that never renders ----------------------------------------
 *
 * The composer view in the browser is a second scheduler over a second
 * synth, fed the commands the worklet is fed, holding real composer
 * instances for their pictures. That synth must not render -- there is no
 * audio thread behind it -- and must otherwise be the synth the scheduler
 * expects: instruments load, chanargs read back, channels come and go.
 * thSynth::setSilent is that, and this is the claim it rests on: every
 * seeded piece composes the same tape over a silent synth as over a
 * rendering one. A silent synth that dropped a SET_CHANNEL, or answered a
 * chanarg differently, would part the picture from the sound here, before
 * it ever parted them on a page.
 */
static void
checkSilent (const std::map<std::string, thcPlugin *> &plugins,
             thSynth *synth, thSynth *silent, const std::string &genFile)
{
    if (!silent->silent())
    {
        fail("the silent synth is not silent");
        return;
    }

    const std::vector<std::filesystem::path> files = piecesBeside(genFile);

    for (size_t i = 0; i < files.size(); i++)
    {
        const std::string leaf = files[i].filename().string();

        thcScheduler sounding(synth);
        thcScheduler quiet(silent);
        thcGenLoader loadA(plugins);
        thcGenLoader loadB(plugins);

        /* The corpus sweep already said whether it loads at all; what is
           asserted here is that it loads the same over both. */
        const bool okA = loadA.load(files[i].string(), &sounding);
        const bool okB = loadB.load(files[i].string(), &quiet);

        if (okA != okB)
        {
            fail(leaf + (okB ? " loads over a silent synth and not a "
                                "rendering one"
                              : " loads over a rendering synth and not a "
                                "silent one"));
            continue;
        }

        /* Unseeded, a piece draws its seed at load, and two loads are
           two pieces -- the same reason checkCorpus rewinds only the
           seeded ones. The jam plays seeded pieces, and so does this. */
        if (!okA || playedByHand(sounding) || !loadA.hasSeed())
            continue;

        /* The piece's instruments landed. A silent synth still parses
           the .dsp and installs the channel; only the notes stop at the
           door. Only the channels this piece names: the rendering synth
           is the one every check before this shares, and it is carrying
           whatever they left on it. */
        const std::vector<thcInstrument> &insts = quiet.instruments();

        for (size_t k = 0; k < insts.size(); k++)
        {
            const int ch = insts[k].channel;

            if (silent->getChannel(ch) == NULL)
                fail(leaf + ": instrument '" + insts[k].name +
                     "' did not land on channel " + std::to_string(ch) +
                     " of the silent synth");
        }

        const std::string heard = render(sounding, 60.0, 0.05);
        const std::string mirrored = render(quiet, 60.0, 0.05);

        if (heard != mirrored)
        {
            fail(leaf + " composes differently over a silent synth");
            showDivergence(heard, mirrored, "sounding", "silent  ");
        }
    }

    /* The reason the mode exists: a synth stepped without rendering
       dropped commands within one fast-forward. Twenty pieces of a
       minute each, over a ring drained as a mirror drains it, and
       nothing may have fallen off. */
    if (silent->droppedCommands() != 0)
        fail("the silent synth dropped " +
             std::to_string(silent->droppedCommands()) +
             " commands over the sweep");

    /* And it kept its word about the sound. */
    const float *out = silent->getOutput();
    const size_t samples = (size_t)silent->audioChannelCount() *
                           (size_t)silent->getWindowlen();

    for (size_t i = 0; out != NULL && i < samples; i++)
        if (out[i] != 0.0f)
        {
            fail("the silent synth rendered something");
            break;
        }
}

/* ----------------------------------------------------------------------- */

int
main (int argc, char *argv[])
{
    std::string pluginDir;
    std::string genFile;
    std::string part;
    bool json = false;

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)
            pluginDir = argv[++i];
        else if (strcmp(argv[i], "--json") == 0)
            json = true;
        else if (strcmp(argv[i], "--part") == 0 && i + 1 < argc)
            part = argv[++i];
        else
            genFile = argv[i];
    }

    /* The piece list a menu is drawn from, printed, checking nothing.
     *
     * The other half of a parity gate: the browser's module scans its own
     * copy of the same directory through the same class and prints the same
     * bytes, and wasm/web/gencatalogcheck.mjs diffs the two. The argument is
     * a directory here rather than a file, and no plugins are needed --
     * reading a header does not run a piece. */
    if (json)
    {
        GenCatalog catalog;

        catalog.scan(genFile);

        printf("%s\n", genCatalogToJson(catalog).c_str());

        return 0;
    }

    if (pluginDir.empty() || genFile.empty() ||
        (!part.empty() && part != "presets" && part != "corpus" &&
         part != "silent" && part != "rest"))
    {
        fprintf(stderr, "usage: gencheck -p <plugindir> <file.gen>\n"
                "       gencheck --json <gendir>\n"
                "  --part presets|corpus|silent|rest  one part of the checks\n");
        return 2;
    }

    /* One part of the checks, or all of them: ctest runs the parts side by
       side (scripts/CMakeLists.txt), the three longest a part each. */
    const auto in = [&part] (const char *which)
                    { return part.empty() || part == which; };

    if (in("rest"))
        checkNotes();

    std::map<std::string, thcPlugin *> plugins;

    loadComposers(pluginDir, plugins);

    if (plugins.find("eno_line") == plugins.end() ||
        plugins.find("quantize") == plugins.end() ||
        plugins.find("walk") == plugins.end())
    {
        fprintf(stderr, "gencheck: composer modules missing from %s -- "
                "build the plugins first\n", pluginDir.c_str());
        return 2;
    }

    /* Built with the plugin path rather than bare, because a piece can
       now carry its own instrument and "the instrument loaded" means a
       .dsp parsed and dlopen'd its nodes. A synth with nowhere to find
       them would make checkInstruments pass by failing to try. */
    thSynth synth(pluginDir, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    tapeSynth = &synth;

    /* The mirror's kind of synth, beside the real one: see checkSilent.
       Made silent before anything is loaded on it, which is the one
       rule setSilent has. */
    thSynth silent(pluginDir, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    silent.setSilent(true);
    silentSynth = &silent;

    if (in("rest"))
    {
        checkValidation(plugins, &synth);
        checkExpressions(plugins, &synth);
        checkReplay(plugins, &synth, genFile);
        checkLiveEdits(plugins, &synth, genFile);
        checkPlanners(plugins, &synth);
        checkLiveInput(plugins, &synth);
        checkEdits(plugins, &synth, genFile);
        checkInput(plugins, &synth);
        checkGrid(plugins, &synth);
        checkGridPlaying(plugins, &synth);
        checkTempoAndRevival(plugins, &synth);
        checkInstruments(plugins, &synth);
        checkChannelLimit(plugins, &synth);
        checkMidiIn(plugins, &synth);
        checkInstrumentEffects(plugins, &synth);
        checkEffectSide(plugins, &synth);
        checkEffectChanargSink(plugins, &synth);
        checkKnobSink(plugins, &synth);
        checkNodes(plugins, &synth, genFile);
        checkStructureEdits(plugins, &synth, genFile);
        checkGrow(plugins, &synth);
        checkGraft(plugins, &synth);
        checkGrowToward(plugins, &synth);
        checkGrowDepth(plugins, &synth);
        checkGrowQueue(plugins, &synth);
        checkGrowthAcrossEdit(plugins, &synth);
        checkInlineGraph(plugins, &synth);
        checkOneErrorEach(plugins, &synth);
        checkColony(plugins, &synth, genFile);
        checkPhrasing(plugins, &synth);
        checkThrow(plugins, &synth);
        checkStutter(plugins, &synth);
        checkInstrumentText(plugins, &synth);
        checkTunings(plugins, &synth);
        checkSay(plugins, &synth);
        checkHarmonyKit(plugins, &synth);
        checkVoiceLeading(plugins, &synth);
        checkModes(plugins, &synth);
        checkHeldNotes(plugins, &synth);
        checkMidiOut(plugins, &synth);
        checkNoteTap(plugins, &synth);
        checkCompiledHost(plugins, &synth);
        checkHeldKnobs(plugins, &synth);
        checkRetriggerAudio(plugins, &synth);
        checkSeedReachesNoise(plugins, &synth);
        checkFloor(plugins, &synth);
        checkSections(plugins, &synth);
        checkCues(plugins, &synth);
        checkFollow(plugins, &synth);
        checkMuteSolo(plugins, &synth);
        checkChainIdentity(plugins, &synth);
        checkSectionEdits(plugins, &synth);
        checkSectionOrder(plugins, &synth);
        checkSectionsLive(plugins, &synth);
        checkSessionModel();
        checkDrawnControls(plugins, &synth);
        checkDrift(plugins, &synth);
        checkLoopRings(plugins, &synth);
        checkSeek(plugins, &synth);
        checkProbes(plugins, &synth);
        checkChainStart(plugins, &synth);
        checkChainSeed(plugins, &synth);
        checkInstrumentEdits(plugins, &synth);
        checkSectionWrites(plugins, &synth);
        checkRun(plugins, &synth);
        checkVariation(plugins, &synth);
        checkCloud(plugins, &synth);
        checkMasterEffect(plugins, &synth);
    }

    if (in("presets"))
        checkPresets(plugins, &synth);

    if (in("corpus"))
        checkCorpus(plugins, &synth, genFile);

    if (in("silent"))
        checkSilent(plugins, &synth, &silent, genFile);

    /* Freed for the leak checker's sake, not the OS's: a gate that
       runs under sanitizers should not salt the report. The schedulers
       are already gone -- each check scoped its own. */
    for (std::map<std::string, thcPlugin *>::iterator i = plugins.begin();
         i != plugins.end(); ++i)
        delete i->second;

    if (failures == 0)
        printf("gencheck: OK\n");
    else
        printf("gencheck: %d failure%s\n", failures,
               failures == 1 ? "" : "s");

    return failures == 0 ? 0 : 1;
}
