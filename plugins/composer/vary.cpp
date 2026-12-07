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

/* vary -- a written line, never quite the same twice.
 *
 * A grammar or a pool plays the same bar for ever, and `chance' and
 * `ratchet' only ever nick the drums: one drops a note and the other
 * rolls it. What a *line* wants is the handful of things a player does
 * to one without changing what it is -- leave a note out, take one an
 * octave up, land a little early, say one twice, lean into one from the
 * note beside it, flick a mordent on it.
 *
 * Each note gets exactly one of them, chosen by one draw against the
 * probabilities, in the order below; everything left over is the note as
 * written. Every probability defaults to 0, so a stage nobody has asked
 * anything of is a pass-through -- which is what makes this safe to put
 * under a line before deciding what it should do.
 *
 *   rest      the note is not played
 *   leap      the note, an octave away
 *   push      the note, a `grid' step early or late
 *   double    the note twice, each half as long
 *   approach  a neighbor from `scale' leaned on first
 *   ornament  a mordent from `scale': the note, its neighbor, the note
 *
 * AND A TIMBRE for every note, beside the one thing above: `pan', `tone'
 * and `attack' move the note's aux0, aux1 and aux2 by up to that much
 * either way, uniformly. Every note, and held ones too, since a note's aux
 * is written when it starts and asks nothing of how long it lasts. They
 * are offsets, added to whatever the note already carried and held to -1
 * to 1, so two stages compose; what a graph does with them is the graph's
 * (see AUXPREFIX in think.h) -- the shipped ones read aux0 as a pan, -1
 * left to 1 right, aux1 as brightness and aux2 as how slow the attack is.
 *
 * NO HELD NOTES for the six above. A note that carries its own duration
 * is a note this can divide, shorten and place; a held one (duration <= 0,
 * live input's spelling of "who knows") has no length yet and no end to
 * move, and a dropped press would owe its release the bookkeeping
 * xform::form spells out. Held notes and their offs go through as they
 * came, timbre aside, which is also why there is no state here beyond the
 * last pitch.
 *
 * TWO DRAWS PER NOTE, always -- which one, and which way -- whatever the
 * probabilities say. Drawing only when a knob is up would mean that
 * turning one reseeded every note after it, and `chance' says why that
 * is the wrong kind of surprise.
 *
 * THREE MORE FOR THE TIMBRE, always, from a second generator. Not the
 * first: three draws more a note on it would move every draw after, so
 * every piece already written with a `vary' under it would come out
 * different. The second is seeded from the same seed, so a piece still
 * varies the same way twice.
 *
 * DETERMINISM is the instance seed, so the same piece varies the same
 * way twice. Everything else is a function of the note.
 */

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <random>
#include <vector>

#include "thcomposer.h"
#include "thcMode.h"

enum { P_SCALE, P_GRID, P_REST, P_LEAP, P_PUSH, P_DOUBLE, P_APPROACH,
       P_ORNAMENT, P_PAN, P_TONE, P_ATTACK, P_MODE, P_COUNT };

static int paramIndex[P_COUNT];

extern "C" THINK_PLUGIN_API int
composer_init (thcComposerInfo *info)
{
    static const thcParamDef defs[P_COUNT] = {
        { "scale",    "pitch set the neighbors come from",
          THC_PARAM_NOTESET, 0, 0, 0, "48,50,52,53,55,57,59", NULL },
        { "grid",     "how far a pushed note moves", THC_PARAM_FLOAT,
          0.01, 60, 0.25, NULL, "s" },
        { "rest",     "chance a note is left out", THC_PARAM_FLOAT,
          0, 1, 0, NULL, NULL },
        { "leap",     "chance a note moves an octave", THC_PARAM_FLOAT,
          0, 1, 0, NULL, NULL },
        { "push",     "chance a note lands a grid step early or late",
          THC_PARAM_FLOAT, 0, 1, 0, NULL, NULL },
        { "double",   "chance a note is played twice, half as long",
          THC_PARAM_FLOAT, 0, 1, 0, NULL, NULL },
        { "approach", "chance a note is led into from its neighbor",
          THC_PARAM_FLOAT, 0, 1, 0, NULL, NULL },
        { "ornament", "chance a note carries a mordent",
          THC_PARAM_FLOAT, 0, 1, 0, NULL, NULL },
        { "pan",      "how far either way a note's aux0 (pan) moves",
          THC_PARAM_FLOAT, 0, 1, 0, NULL, NULL },
        { "tone",     "how far either way a note's aux1 (brightness) moves",
          THC_PARAM_FLOAT, 0, 1, 0, NULL, NULL },
        { "attack",   "how far either way a note's aux2 (attack) moves",
          THC_PARAM_FLOAT, 0, 1, 0, NULL, NULL },
        { "mode",  "a degree scale the piece declares, in place of scale",
          THC_PARAM_MODE, 0, 0, 0, "", NULL },
    };

    for (int i = 0; i < P_COUNT; i++)
        paramIndex[i] = info->register_param(info->host, &defs[i]);

    info->set_flags(info->host, THC_TRANSFORMER);
    info->set_desc(info->host,
        "Vary a written line: rests, leaps, pushes, doubles and ornaments, "
        "and a pan, tone and attack per note.");

    return 0;
}

struct State {
    const thcParams *params;
    thcMode mode;
    std::mt19937     rng;
    std::mt19937     timbre;            /* see the head */

    /* The scale, as given. Neighbors are found modulo 12 against it,
       the way xform::quantize snaps: pitch classes are the scale, and
       which octave a neighbor lands in is the note's business. */
    std::vector<int> pool;
    int poolLen;

    /* The last pitch that went out, for the direction an approach comes
       from -- which is the only thing here that looks past one note, and
       it looks backwards, so nothing waits for anything. */
    int  last;
    bool haveLast;

    void reparse (void);
    int  neighbor (int note, bool above) const;
};

void
State::reparse (void)
{
    mode.load(params->get_string(params->ctx, paramIndex[P_MODE]));

    const char *s = params->get_string(params->ctx, paramIndex[P_SCALE]);

    pool.clear();
    while (s && *s)
    {
        int n = atoi(s);

        if (n >= 0 && n <= 127)
            pool.push_back(n);

        if ((s = strchr(s, ',')))
            s++;
    }

    poolLen = (int)pool.size();
}

/* The nearest member of the scale strictly above or below `note',
 * searching every octave of the set's pitch classes.
 *
 * A semitone when there is no scale to ask. That is the leading tone,
 * which is the approach anybody plays by ear, and it means a stage with
 * no `scale' written on it still does something musical rather than
 * nothing. */
int
State::neighbor (int note, bool above) const
{
    /* A mode's members are keys, not pitch classes. With none on that
       side, the note itself: a mode has no semitone to fall back on. */
    if (mode.period)
    {
        for (int key = note + (above ? 1 : -1); key >= 0 && key <= 127;
             key += above ? 1 : -1)
            if (mode.member[key])
                return key;

        return note;
    }

    int best = -1;

    for (int i = 0; i < poolLen; i++)
    {
        const int pc = pool[i] % 12;

        for (int oct = 0; oct <= 10; oct++)
        {
            const int cand = oct * 12 + pc;

            if (cand < 0 || cand > 127)
                continue;

            if (above ? (cand > note && (best < 0 || cand < best))
                      : (cand < note && (best < 0 || cand > best)))
                best = cand;
        }
    }

    if (best < 0)
        best = above ? note + 1 : note - 1;

    return best < 0 ? 0 : best > 127 ? 127 : best;
}

extern "C" THINK_PLUGIN_API void *
composer_create (const thcParams *params)
{
    State *st = new State;

    st->params = params;
    st->rng.seed(params->seed);

    /* Its own stream from the same seed: seed_seq mixes the seed with a
       second word, so the two generators share no sequence. */
    {
        std::seed_seq mix{ (unsigned)params->seed, 0x74696d62u };

        st->timbre.seed(mix);
    }
    st->last = 0;
    st->haveLast = false;
    st->reparse();

    return st;
}

extern "C" THINK_PLUGIN_API void
composer_param_changed (void *state, int index)
{
    if (index == paramIndex[P_SCALE] ||
        index == paramIndex[P_MODE])
        static_cast<State *>(state)->reparse();
}

extern "C" THINK_PLUGIN_API void
composer_destroy (void *state)
{
    delete static_cast<State *>(state);
}

/* A velocity that stays a velocity. */
static int
vel (double v)
{
    const int i = (int)floor(v + 0.5);

    return i < 1 ? 1 : i > 127 ? 127 : i;
}

/* `aux' moved by up to `width' either way, held to -1..1. `draw' is the
   uniform 0..1 already taken, whatever the width, for the head's reason. */
static float
nudge (float aux, double width, double draw)
{
    const double v = aux + width * (2 * draw - 1);

    return (float)(v < -1 ? -1 : v > 1 ? 1 : v);
}

extern "C" THINK_PLUGIN_API void
composer_receive (void *state, const thcEvent *in, thcEventSink *out)
{
    State *st = static_cast<State *>(state);
    const thcParams *p = st->params;
    auto get = [&](int i) { return p->get(p->ctx, paramIndex[i]); };

    if (in->type != THC_EV_NOTE)
    {
        out->emit(out->ctx, in);
        return;
    }

    /* The timbre first, on every note, so that whatever happens to the
       note below happens to the note with its timbre on. A width of zero
       leaves the aux exactly as it came: the offset is a zero added. */
    thcEvent placed = *in;
    const thcEvent *ev = &placed;

    {
        std::uniform_real_distribution<double> uni(0.0, 1.0);
        const double dp = uni(st->timbre);
        const double dt = uni(st->timbre);
        const double da = uni(st->timbre);
        const double wp = get(P_PAN), wt = get(P_TONE), wa = get(P_ATTACK);

        if (wp > 0)
            placed.u.note.aux[0] = nudge(in->u.note.aux[0], wp, dp);

        if (wt > 0)
            placed.u.note.aux[1] = nudge(in->u.note.aux[1], wt, dt);

        if (wa > 0)
            placed.u.note.aux[2] = nudge(in->u.note.aux[2], wa, da);
    }

    /* See the header: only a note that knows how long it is. */
    if (ev->u.note.duration <= 0)
    {
        out->emit(out->ctx, ev);
        return;
    }

    std::uniform_real_distribution<double> uni(0.0, 1.0);
    const double roll = uni(st->rng);
    const bool   up = uni(st->rng) < 0.5;

    const int    note = ev->u.note.note;
    const double dur = ev->u.note.duration;
    const int    was = st->last;
    const bool   haveWas = st->haveLast;

    /* What the line did, for the approach that comes after: the pitch
       that went out, where one went out. A note left out leaves the
       melody where it was -- there is nothing to have moved towards. */

    /* One draw against the probabilities in turn. A file whose numbers
       add to more than one starves the ones at the end, which is the
       honest reading of "a note is one thing or another" and is what a
       piece hears the moment it tries it. */
    double edge = get(P_REST);

    if (roll < edge)
        return;                                 /* rest                 */

    if (roll < (edge += get(P_LEAP)))
    {
        thcEvent copy = *ev;

        /* Away from the keyboard's edge rather than off it: an octave
           that would leave MIDI goes the other way instead, because a
           leap nobody can hear is a note deleted by accident. A mode
           leaps its period, and one wider than half the keyboard may
           fit neither way, which leaves the note where it was. */
        const int period = st->mode.period ? st->mode.period : 12;
        const int hi = note + period, lo = note - period;

        copy.u.note.note = up ? (hi <= 127 ? hi : lo >= 0 ? lo : note)
                              : (lo >= 0 ? lo : hi <= 127 ? hi : note);

        st->last = copy.u.note.note;
        st->haveLast = true;

        out->emit(out->ctx, &copy);
        return;
    }

    if (roll < (edge += get(P_PUSH)))
    {
        thcEvent copy = *ev;
        const double grid = get(P_GRID);

        /* Early, unless early is before the piece began. A note pushed
           earlier than the moment its generator emitted it cannot be
           un-emitted -- the scheduler delivers what is already due as
           soon as it can -- so an anticipation is only ever as early as
           the phrase it belongs to was written ahead. That is exactly
           the case a grammar gives it, and the one a step sequencer
           does not. */
        if (up || ev->at - grid < 0)
            copy.at = ev->at + grid;
        else
            copy.at = ev->at - grid;

        st->last = note;
        st->haveLast = true;

        out->emit(out->ctx, &copy);
        return;
    }

    if (roll < (edge += get(P_DOUBLE)))
    {
        thcEvent copy = *ev;

        copy.u.note.duration = dur / 2;
        out->emit(out->ctx, &copy);

        copy.at = ev->at + dur / 2;
        out->emit(out->ctx, &copy);

        st->last = note;
        st->haveLast = true;
        return;
    }

    if (roll < (edge += get(P_APPROACH)))
    {
        /* Leaned into from the side the line is already moving in --
           rising, and the approach comes from below. With nothing to
           compare against, the draw decides. The tone takes the front
           of the note rather than the silence before it: the beat is
           where the phrase put it, and stealing from the note ahead
           cannot collide with the note behind. */
        const bool fromBelow = haveWas && was != note ? was < note : up;
        const double grid = get(P_GRID);
        double lead = dur / 4;

        if (lead > grid / 2)
            lead = grid / 2;

        thcEvent a = *ev;

        a.u.note.note = st->neighbor(note, !fromBelow);
        a.u.note.duration = lead;
        a.u.note.velocity = vel(ev->u.note.velocity * 0.85);
        out->emit(out->ctx, &a);

        thcEvent copy = *ev;

        copy.at = ev->at + lead;
        copy.u.note.duration = dur - lead;
        out->emit(out->ctx, &copy);

        st->last = note;
        st->haveLast = true;
        return;
    }

    if (roll < (edge += get(P_ORNAMENT)))
    {
        /* The mordent: the note, its neighbor, the note again, inside
           the note's own length, so the phrase is undisturbed. */
        const double third = dur / 4;
        thcEvent copy = *ev;

        copy.u.note.duration = third;
        out->emit(out->ctx, &copy);

        copy.at = ev->at + third;
        copy.u.note.note = st->neighbor(note, up);
        out->emit(out->ctx, &copy);

        copy.at = ev->at + 2 * third;
        copy.u.note.note = note;
        copy.u.note.duration = dur - 2 * third;
        out->emit(out->ctx, &copy);

        st->last = note;
        st->haveLast = true;
        return;
    }

    st->last = note;
    st->haveLast = true;

    out->emit(out->ctx, ev);
}
