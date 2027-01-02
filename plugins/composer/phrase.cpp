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

/* phrase -- a declared phrase played as written, ties and all.
 *
 * A note set has one key or a rest per onset, so a tie has nowhere to
 * go in one and the loader refuses a tied phrase there. This stage takes
 * the phrase itself: the loader hands it the slot count and each note's
 * key, first slot and length in slots (THC_PARAM_PHRASE), so `0 _ 2 .'
 * is a root two slots long, a third one slot long and a slot of rest,
 * and two attacks on one key stay two attacks.
 *
 * The tick wakes once a slot, as euclid wakes once a step, so a `step'
 * written in beats follows a tempo change from the next slot on. A
 * note's length is fixed in seconds when it is played, as in every
 * stage. `gate' is the part of each note that sounds, so repeated
 * attacks on one key can be detached; at 0 the phrase goes on counting
 * without a sound. The loop is the whole phrase, rests at either end
 * included, and a phrase of rests sleeps. With `once' the stage sleeps
 * after the first time through.
 *
 * DETERMINISM. Nothing random; the phrase is the phrase.
 */

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "thcomposer.h"

enum { P_PHRASE, P_STEP, P_GATE, P_VEL, P_ACCENT, P_ONCE, P_COUNT };

static int paramIndex[P_COUNT];

extern "C" THINK_PLUGIN_API int
composer_init (thcComposerInfo *info)
{
    static const thcParamDef defs[P_COUNT] = {
        { "phrase", "a declared phrase, ties and all", THC_PARAM_PHRASE,
          0, 0, 0, "", NULL },
        { "step",   "length of one slot", THC_PARAM_FLOAT,
          0.001, 60, 0.25, NULL, "s" },
        { "gate",   "part of each note that sounds, 0 to 1",
          THC_PARAM_FLOAT, 0, 1, 1, NULL, NULL },
        { "vel",    "velocity", THC_PARAM_INT, 1, 127, 84, NULL, NULL },
        { "accent", "velocity added at an accented attack", THC_PARAM_INT,
          0, 127, 20, NULL, NULL },
        { "once",   "1: play the phrase one time and stop", THC_PARAM_INT,
          0, 1, 0, NULL, NULL },
    };

    for (int i = 0; i < P_COUNT; i++)
        paramIndex[i] = info->register_param(info->host, &defs[i]);

    info->set_flags(info->host, THC_GENERATOR);
    info->set_desc(info->host,
        "Play a declared phrase, looped or once, each note held for its "
        "slots.");

    return 0;
}

struct State {
    const thcParams *params;

    /* Per slot, the length in slots of the note that starts on it, and
       its key; a length of 0 is no attack. */
    std::vector<long> length;
    std::vector<int> key;
    std::vector<bool> accented;
    bool sounds = false;
    size_t pos = 0;
    bool played = false;    /* to its end; kept because a knob that moves
                               wakes a stage that has gone to sleep */

    void reparse (void);
};

/* "slots key start length key start length ... | accented slots ...",
   written by the loader from a phrase it resolved, so the triples are
   whole and in range; the checks here keep a hand-written value from
   reaching past the slots. */
void
State::reparse (void)
{
    const char *s = params->get_string(params->ctx, paramIndex[P_PHRASE]);
    char *end = NULL;
    const long slots = s != NULL ? strtol(s, &end, 10) : 0;

    length.assign(slots > 0 ? (size_t)slots : 0, 0);
    key.assign(length.size(), 0);
    accented.assign(length.size(), false);
    sounds = false;

    for (s = end; !length.empty(); )
    {
        long v[3];
        int i;

        for (i = 0; i < 3; i++, s = end)
        {
            v[i] = strtol(s, &end, 10);

            if (end == s)
                break;
        }

        if (i < 3)
            break;

        if (v[1] >= 0 && v[1] < slots && v[2] > 0 && v[0] >= 0 &&
            v[0] <= 127)
        {
            key[v[1]] = (int)v[0];
            length[v[1]] = v[2];
            sounds = true;
        }
    }

    if (s && s[std::strspn(s, " \t\r\n")] == '|')
    {
        s = std::strchr(s, '|') + 1;
        while (true)
        {
            const long slot = strtol(s, &end, 10);
            if (end == s)
                break;
            s = end;
            if (slot >= 0 && slot < slots && length[slot] > 0)
                accented[slot] = true;
        }
    }

    pos = length.empty() ? 0 : pos % length.size();
}

extern "C" THINK_PLUGIN_API void *
composer_create (const thcParams *params)
{
    State *st = new State;

    st->params = params;
    st->reparse();

    return st;
}

extern "C" THINK_PLUGIN_API void
composer_destroy (void *state)
{
    delete static_cast<State *>(state);
}

extern "C" THINK_PLUGIN_API void
composer_param_changed (void *state, int index)
{
    if (index == paramIndex[P_PHRASE])
        static_cast<State *>(state)->reparse();
}

extern "C" THINK_PLUGIN_API double
composer_tick (void *state, const thcTransport *t, thcEventSink *out)
{
    State *st = static_cast<State *>(state);
    const thcParams *p = st->params;
    auto get = [&](int i) { return p->get(p->ctx, paramIndex[i]); };

    if (!st->sounds || (st->played && get(P_ONCE) >= 0.5))
        return THC_NEVER;

    const double rawStep = get(P_STEP);
    const double step = std::isfinite(rawStep) && rawStep > 0
        ? rawStep : 0.001;
    const double gate = get(P_GATE);

    if (t->running && st->length[st->pos] > 0 && gate > 0)
    {
        thcEvent ev = {};

        ev.type = THC_EV_NOTE;
        ev.at = t->now;
        ev.channel = 0;                /* the sink routes            */
        ev.u.note.note = st->key[st->pos];
        int velocity = thcParamInt(p, paramIndex[P_VEL], 1, 127);
        if (st->accented[st->pos])
            velocity += thcParamInt(p, paramIndex[P_ACCENT], 0, 127);
        ev.u.note.velocity = std::min(velocity, 127);
        ev.u.note.level = 1;
        ev.u.note.duration = step * st->length[st->pos] *
                             (gate < 1 ? gate : 1);

        out->emit(out->ctx, &ev);
    }

    st->pos = (st->pos + 1) % st->length.size();
    st->played = st->played || st->pos == 0;

    return t->now + step;
}
