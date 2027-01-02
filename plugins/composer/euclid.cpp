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

/* euclid -- a Euclidean rhythm: `fills' onsets spread as evenly as
 * possible over `steps' steps (Bjorklund's algorithm; the arithmetic
 * form below is equivalent and needs no lists). E(3,8) is the tresillo,
 * E(5,8) the cinquillo -- most of the world's ostinatos fall out of two
 * integers.
 *
 * `period' is the length of ONE step, and the unit decides the clock as
 * always: `period = 0.25 beats' is a sixteenth-note grid that follows
 * tempo automation; `period = 0.18 s' free-runs against everything else,
 * which in this framework is a feature.
 *
 * This is also the first plugin with a composer_draw: the ring every
 * Euclidean sequencer draws, because it is the honest picture of the
 * pattern. It reads instance state directly -- everything is the GUI
 * thread; that is the whole tier-two visualizer story.
 */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#ifndef THC_NO_DRAW
#include <cairo.h>
#endif

#include "thcomposer.h"
#include "thcEuclid.h"
#include "thcDrift.h"

/* M_PI is not in C++ and UCRT hides it; thMath.h is the one place that
 * knows that. See its header for why there are two answers and not one. */
#include "thMath.h"
#include "thcdraw.h"

/* THE POOL IS A SEQUENCER. With `fills' equal to `steps' every step is
 * an onset and the pool is simply played in order, one note per step,
 * wrapping when it runs out -- so a pool of a hundred and twenty-eight
 * sixteenths is eight bars of arpeggio, and a pool of five notes under
 * each chord of a four-bar progression is a bass line (orrery.gen). A
 * `.' in the pool is a rest: it takes its onset and sounds nothing, so
 * the pool carries the rhythm too, and a ring with every step filled
 * plus a pool with rests in it is a step sequencer with no other name.
 * The rest resolves as -1 at the file boundary, like every pitch; the
 * only thing this plugin knows is that a note below zero is not
 * played.
 *
 * AND EVERY `every'-TH CYCLE IS A FILL. A second pool, `fill', and the
 * cycle count: with `every = 4' the fourth time round the ring takes its
 * pitches from `fill' instead of `notes', which is a drum fill -- or a
 * turnaround, or the bar of the riff that answers the other three --
 * written in the stage that plays it rather than as a second chain under
 * a gate. `every = 0', the default, never fills.
 *
 * A FILL IS AN OVERLAY. The main pool goes on turning through a fill
 * cycle exactly as though it had played it, so every cycle that is not a
 * fill plays the note it would have played had there been no fill at
 * all. That is what makes `every' safe to add to a piece that is already
 * written: a pool of a hundred and twenty-eight notes laid over an
 * eight-bar progression stays with the chords, where a pool that stood
 * still through each fill would walk away from them a bar at a time. The
 * fill pool keeps its own place, and moves only on a fill, so a pool of
 * two bars' worth alternates between two fills rather than repeating
 * one.
 *
 * AND THE PATTERN CAN DRIFT. With `drift' above zero each time round has
 * that chance of one change to the pattern, of which at most `most' stand
 * at once (thcDrift.h). `changes' is where a drift is written down: the
 * ring starts from it, and drifts on from there or, with `drift = 0',
 * stays. A fill cycle is played as written. */

enum { P_STEPS, P_FILLS, P_ROTATE, P_NOTES, P_FILL, P_EVERY, P_VEL,
       P_HOLD, P_PERIOD, P_AHEAD, P_DRIFT, P_MOST, P_CHANGES, P_SCALE,
       P_COUNT };

static int paramIndex[P_COUNT];

extern "C" THINK_PLUGIN_API int
composer_init (thcComposerInfo *info)
{
    static const thcParamDef defs[P_COUNT] = {
        { "steps",  "steps in the cycle", THC_PARAM_INT,
          1, 64, 16, NULL, NULL },
        { "fills",  "onsets spread across the steps", THC_PARAM_INT,
          0, 64, 4, NULL, NULL },
        { "rotate", "move every onset this many steps earlier", THC_PARAM_INT,
          0, 63, 0, NULL, NULL },
        { "notes",  "pitch pool, cycled through the onsets",
          THC_PARAM_NOTESET, 0, 0, 0, "60", NULL },
        { "fill",   "pitch pool for the fill cycles",
          THC_PARAM_NOTESET, 0, 0, 0, "60", NULL },
        { "every",  "play the fill pool every nth cycle; 0 never",
          THC_PARAM_INT, 0, 64, 0, NULL, NULL },
        { "vel",    "velocity", THC_PARAM_INT, 1, 127, 96, NULL, NULL },
        { "hold",   "time before note-off", THC_PARAM_FLOAT,
          0.01, 60, 0.25, NULL, "s" },
        { "period", "length of one step", THC_PARAM_FLOAT,
          0.02, 60, 0.25, NULL, "s" },
        { "ahead", "emit a cycle at its start; knob and chanarg values are "
          "read once per cycle", THC_PARAM_INT,
          0, 1, 0, NULL, NULL },
        { "drift", "chance each time round that the pattern changes a little",
          THC_PARAM_FLOAT, 0, 1, 0, NULL, NULL },
        { "most", "how many hits may stand changed at once",
          THC_PARAM_INT, 1, 64, 3, NULL, NULL },
        { "changes", "changes to start from: 5>6 moves the hit on step 5 to "
          "6, 9:+2 plays the one on 9 two notes up",
          THC_PARAM_STRING, 0, 0, 0, "", NULL },
        { "scale", "pitch set a changed note moves in; the ring's own notes "
          "if empty", THC_PARAM_NOTESET, 0, 0, 0, "", NULL },
    };

    for (int i = 0; i < P_COUNT; i++)
        paramIndex[i] = info->register_param(info->host, &defs[i]);

    info->set_flags(info->host,
                    THC_GENERATOR | THC_EMITS_AHEAD | THC_INPUT_EDITS);
    info->set_desc(info->host,
        "A Euclidean rhythm: fills onsets over steps steps.");

    return 0;
}

struct State {
    const thcParams *params;
    int              pos;       /* current step, for tick and for draw   */
    int              onsetNum;  /* which onset we are at, cycles the pool*/
    std::vector<int> pool;
    int              poolLen;

    /* The fill pool and its own place in the queue, and which time round
       the ring this is -- counted from the first, so `every = 4' fills
       on cycles 3, 7, 11 and the first three bars are the riff. */
    std::vector<int> fill;
    int              fillLen;
    int              fillNum;
    int              cycle;

    /* The ring as a control: fills and a rotation set by a gesture on
       the picture, or -1 where the param says. What a press on the ring
       began from -- the step it landed on and the rotation then -- so a
       drag turns the ring by the steps it has crossed. */
    int              fillsSet, rotateSet;
    int              grabStep, grabRotate;
    std::string      captured;

    /* The pattern `pattern' is laid out from, and where it has drifted to.
       `dropped' is a gesture having laid it out afresh, over `changes'. */
    struct Layout {
        int  steps, fills, rotate;
        bool operator== (const Layout &o) const
        { return steps == o.steps && fills == o.fills && rotate == o.rotate; }
    };

    thcDrift         pattern;
    Layout           laid;
    bool             dropped;
    int              drifted;   /* the cycle last asked whether to change */

    /* For composer_ring: when this cycle began, how long a step is, and
       where in each pool it began. */
    double           cycleAt, stepLen;
    int              cycleOnset, cycleFill;
    std::mt19937     rng;
    std::vector<int> own;       /* the pool's pitches, each once, rising */
    bool             inScale[12];
    bool             hasScale;

    Layout layout (void) const;
    void layPattern (void);
    void layAfresh (void) { dropped = true; layPattern(); }
    void reparseScale (void);
    void wander (void);
    int shifted (int note, int offset) const;
    bool onset (int step, bool onFill, int &offset) const;

    int fills (void) const;
    int rotate (void) const;

    void reparseNotes (void);
    void reparseFill (void);

    /* Is this cycle a fill? Asked by tick and by the draw, so the ring
       and the sound cannot disagree about it. */
    bool filling (void) const;
};

/* One pool, from a resolved list of MIDI numbers. */
static int
parsePool (const char *s, std::vector<int> &out)
{
    out.clear();

    while (s && *s)
    {
        int n = atoi(s);

        if ((n >= 0 && n <= 127) || n == -1)   /* -1 is a rest        */
            out.push_back(n);

        if ((s = strchr(s, ',')))
            s++;
    }

    return (int)out.size();
}

void
State::reparseNotes (void)
{
    poolLen = parsePool(params->get_string(params->ctx,
                                           paramIndex[P_NOTES]), pool);

    own.clear();

    for (int n : pool)
        if (n >= 0)
            own.push_back(n);

    std::sort(own.begin(), own.end());
    own.erase(std::unique(own.begin(), own.end()), own.end());
}

void
State::reparseScale (void)
{
    std::vector<int> set;

    parsePool(params->get_string(params->ctx, paramIndex[P_SCALE]), set);
    std::fill(inScale, inScale + 12, false);
    hasScale = false;

    for (int n : set)
        if (n >= 0)
            hasScale = inScale[n % 12] = true;
}

void
State::reparseFill (void)
{
    fillLen = parsePool(params->get_string(params->ctx,
                                           paramIndex[P_FILL]), fill);
}

int
State::fills (void) const
{
    return fillsSet >= 0 ? fillsSet
                         : thcParamInt(params, paramIndex[P_FILLS],
                                       -10000, 10000);
}

int
State::rotate (void) const
{
    return rotateSet >= 0 ? rotateSet
                          : thcParamInt(params, paramIndex[P_ROTATE],
                                        -10000, 10000);
}

bool
State::filling (void) const
{
    const int every = thcParamInt(params, paramIndex[P_EVERY], 0, 0x7fffffff);

    return every > 0 && fillLen > 0 && (cycle + 1) % every == 0;
}

State::Layout
State::layout (void) const
{
    return { thcParamInt(params, paramIndex[P_STEPS], 1, 64), fills(),
             rotate() };
}

/* The pattern as the params have it now, `changes' included. */
void
State::layPattern (void)
{
    std::vector<int> homes;

    laid = layout();

    for (int i = 0; i < laid.steps; i++)
        if (thcEuclidOnsetAt(i, laid.steps, laid.fills, laid.rotate))
            homes.push_back(i);

    pattern.lay(laid.steps, homes);

    if (!dropped)
        pattern.read(params->get_string(params->ctx, paramIndex[P_CHANGES]));
}

/* Once at the top of each cycle but the first. */
void
State::wander (void)
{
    if (pos != 0 || cycle == drifted)
        return;

    drifted = cycle;

    const double chance = params->get(params->ctx, paramIndex[P_DRIFT]);

    if (!(chance > 0) ||
        std::uniform_real_distribution<double>(0, 1)(rng) >= chance)
        return;

    /* Among its own notes a full turn round them is no change at all. */
    const int reach = hasScale ? (int)thcDrift::REACH
        : std::max(0, std::min((int)thcDrift::REACH, (int)own.size() - 1));

    pattern.wander(rng, thcParamInt(params, paramIndex[P_MOST], 1, 64), reach,
                   [this](size_t i, int offset)
                   {
                       const int note = poolLen > 0
                           ? pool[(onsetNum + i) % poolLen] : -1;

                       return note < 0 ? note : shifted(note, offset);
                   });
}

/* Whether `step' carries a hit, and how far its note has moved. */
bool
State::onset (int step, bool onFill, int &offset) const
{
    offset = 0;

    if (onFill)
        return thcEuclidOnsetAt(step, laid.steps, laid.fills, laid.rotate);

    const thcDrift::Hit *h = pattern.hitAt(step);

    if (h != NULL)
        offset = h->offset;

    return h != NULL;
}

/* `note' moved `offset' places: up or down the scale, or round the ring's
 * own pitches, which wrap. */
int
State::shifted (int note, int offset) const
{
    if (offset == 0)
        return note;

    if (!hasScale)
    {
        const int n = (int)own.size();
        const int at = (int)(std::lower_bound(own.begin(), own.end(), note) -
                             own.begin());

        return own[((at + offset) % n + n) % n];
    }

    for (int left = std::abs(offset), by = offset > 0 ? 1 : -1; left > 0;
         left--)
    {
        int next = note + by;

        while (next >= 0 && next <= 127 && !inScale[next % 12])
            next += by;

        if (next < 0 || next > 127)
            break;

        note = next;
    }

    return note;
}

extern "C" THINK_PLUGIN_API void *
composer_create (const thcParams *params)
{
    State *st = new State;

    st->params = params;
    st->pos = 0;
    st->onsetNum = 0;
    st->fillNum = 0;
    st->cycle = 0;
    st->fillsSet = st->rotateSet = -1;
    st->grabStep = -1;
    st->grabRotate = 0;
    st->dropped = false;
    st->drifted = 0;
    st->cycleAt = st->stepLen = 0;
    st->cycleOnset = st->cycleFill = 0;
    st->rng.seed(params->seed);
    st->reparseNotes();
    st->reparseFill();
    st->reparseScale();
    st->layPattern();

    return st;
}

extern "C" THINK_PLUGIN_API void
composer_param_changed (void *state, int index)
{
    State *st = static_cast<State *>(state);

    if (index == paramIndex[P_NOTES])
        st->reparseNotes();
    else if (index == paramIndex[P_FILL])
        st->reparseFill();
    else if (index == paramIndex[P_SCALE])
        st->reparseScale();
    else if (index == paramIndex[P_CHANGES])
    {
        st->dropped = false;
        st->layPattern();
    }

    /* The param said something new: that is what the ring shows now,
       over whatever a gesture set. */
    else if (index == paramIndex[P_FILLS])
        st->fillsSet = -1;
    else if (index == paramIndex[P_ROTATE])
        st->rotateSet = -1;
}

extern "C" THINK_PLUGIN_API double
composer_tick (void *state, const thcTransport *t, thcEventSink *out)
{
    State *st = static_cast<State *>(state);
    const thcParams *p = st->params;
    auto get = [&](int i) { return p->get(p->ctx, paramIndex[i]); };

    const int steps = thcParamInt(p, paramIndex[P_STEPS], 1, 64);

    if (st->pos >= steps)
        st->pos = 0;

    if (!(st->laid == st->layout()))
        st->layPattern();

    st->wander();

    if (st->pos == 0)
    {
        st->cycleOnset = st->onsetNum;
        st->cycleFill = st->fillNum;
    }

    st->stepLen = get(P_PERIOD);
    st->cycleAt = t->now - st->pos * st->stepLen;

    if (thcParamInt(p, paramIndex[P_AHEAD], -1, 1) != 0)
    {
        /* A change to ahead during a stepwise cycle sends only the steps
           still to come. All of their params are sampled at this wake. */
        const int remaining = steps - st->pos;
        const double rawPeriod = get(P_PERIOD);
        const double period = std::isfinite(rawPeriod) && rawPeriod > 0
            ? rawPeriod : 0.001;
        const int velocity = thcParamInt(p, paramIndex[P_VEL], -10000, 10000);
        const double hold = get(P_HOLD);
        const bool onFill = st->filling();
        const int poolLen = onFill ? st->fillLen : st->poolLen;

        /* Both conditions hold for the whole cycle, so they are asked
           once rather than once a step: the pool cannot be reparsed
           between two steps that leave together, and the transport
           cannot stop inside a wake it is driving. */
        if (t->running && poolLen > 0)
            for (int i = 0; i < remaining; i++)
            {
                int offset;

                if (!st->onset(st->pos + i, onFill, offset))
                    continue;

                int note = onFill ? st->fill[st->fillNum % poolLen]
                                  : st->pool[st->onsetNum % poolLen];

                st->onsetNum++;

                if (onFill)
                    st->fillNum++;

                if (note < 0)
                    continue;

                note = st->shifted(note, offset);

                thcEvent ev = {};

                ev.type = THC_EV_NOTE;
                ev.at = t->now + i * period;
                ev.channel = 0;
                ev.u.note.note = note;
                ev.u.note.velocity = velocity;
                ev.u.note.duration = hold;

                out->emit(out->ctx, &ev);
            }

        st->pos = 0;
        st->cycle++;

        return t->now + remaining * period;
    }

    const bool onFill = st->filling();
    int offset;

    if (t->running && (onFill ? st->fillLen : st->poolLen) > 0 &&
        st->onset(st->pos, onFill, offset))
    {
        const int note = onFill ? st->fill[st->fillNum % st->fillLen]
                                : st->pool[st->onsetNum % st->poolLen];

        /* Both queues move, and a rest takes its turn in each: the main
           one because a fill is an overlay and not an interruption (see
           the top of this file), the fill's own only while it plays. */
        st->onsetNum++;

        if (onFill)
            st->fillNum++;

        if (note >= 0)
        {
            thcEvent ev = {};

            ev.type = THC_EV_NOTE;
            ev.u.note.level = 1;
            ev.at = t->now;
            ev.channel = 0;                /* the sink routes            */
            ev.u.note.note = st->shifted(note, offset);
            ev.u.note.velocity =
                thcParamInt(p, paramIndex[P_VEL], -10000, 10000);
            ev.u.note.duration = get(P_HOLD);

            out->emit(out->ctx, &ev);
        }
    }

    st->pos = (st->pos + 1) % steps;

    if (st->pos == 0)
        st->cycle++;

    return t->now + get(P_PERIOD);
}

extern "C" THINK_PLUGIN_API int
composer_ring (void *state, thcRing *out)
{
    /* As composer_draw: on a copy, laid out from the params as they are. */
    State now = *static_cast<State *>(state);

    if (!(now.laid == now.layout()))
        now.layPattern();

    /* A cycle sent whole, or whose last step has gone, has been counted
       already, and is the one heard until the next wake. */
    if (now.pos == 0 && now.cycle > 0)
        now.cycle--;

    const bool onFill = now.filling();
    const std::vector<int> &notes = onFill ? now.fill : now.pool;
    const int first = onFill ? now.cycleFill : now.cycleOnset;

    out->steps = now.laid.steps;
    out->at = now.cycleAt;
    out->period = now.stepLen > 0 ? now.stepLen : 0;
    out->turns = 1;
    out->hitCount = 0;

    for (const thcDrift::Hit &h : now.pattern.hits)
    {
        const int n = out->hitCount++;
        const int note = notes.empty() ? -1
                                       : notes[(first + n) % notes.size()];
        const bool moved = !onFill && note >= 0;

        out->hits[n] = { onFill ? h.home : h.at, h.home,
                         moved ? now.shifted(note, h.offset) : note, note };
    }

    return 1;
}

/* The ring: one dot per step, filled where an onset falls, the current
 * step haloed. Step 0 at twelve o'clock, time running clockwise. */
#ifndef THC_NO_DRAW
extern "C" THINK_PLUGIN_API void
composer_draw (void *state, cairo_t *cr, double w, double h)
{
    State *st = static_cast<State *>(state);
    const thcParams *p = st->params;

    const int steps = thcParamInt(p, paramIndex[P_STEPS], 1, 64);
    int fills = st->fills();
    const bool ahead = thcParamInt(p, paramIndex[P_AHEAD], -1, 1) != 0;

    double cx = w / 2, cy = h / 2;
    double radius = (w < h ? w : h) / 2 - 8;

    if (radius < 4)
        return;

    /* The params may have moved since the last tick laid the pattern out.
       On a copy: what is drawn must never decide what is played. */
    State now = *st;

    if (!(now.laid == now.layout()))
        now.layPattern();

    thcInk(cr, 0.15);
    cairo_set_line_width(cr, 1);
    cairo_arc(cr, cx, cy, radius, 0, 2 * M_PI);
    cairo_stroke(cr);

    double dot = radius / 6;

    if (dot < 2) dot = 2;
    if (dot > 5) dot = 5;

    for (int i = 0; i < steps; i++)
    {
        double a = 2 * M_PI * i / steps - M_PI / 2;
        double x = cx + radius * cos(a);
        double y = cy + radius * sin(a);

        int offset;

        if (now.onset(i, now.filling(), offset))
        {
            /* A fill cycle is a different ring: the onsets are the same
               onsets and the notes on them are not, and the picture
               should not claim otherwise. */
            if (now.filling())
                thcColor(cr, 0.45, 0.8, 1.0, 0.9, 0.05, 0.38, 0.66);
            else
                thcMark(cr, 0.9);
            cairo_arc(cr, x, y, dot, 0, 2 * M_PI);
            cairo_fill(cr);
        }
        else
        {
            thcInk(cr, 0.35, 0.55);
            cairo_arc(cr, x, y, dot * 0.6, 0, 2 * M_PI);
            cairo_stroke(cr);
        }

        /* The step about to fire wears the halo: pos has already been
           advanced past the step that just sounded.

           A cycle emitted ahead is on no step at all -- the whole ring
           left at its start and pos sits at zero until the next one --
           so the ring wears no halo rather than one that says the music
           is at the top of the pattern for as long as the pattern
           lasts. */
        if (!ahead && i == st->pos)
        {
            thcInk(cr, 0.8);
            cairo_arc(cr, x, y, dot + 2.5, 0, 2 * M_PI);
            cairo_stroke(cr);
        }
    }

    /* A hit that has drifted wears a ring, and is joined to the step it was
       written on. */
    if (!now.filling())
        for (const thcDrift::Hit &hit : now.pattern.hits)
        {
            if (!hit.changed())
                continue;

            const double a = 2 * M_PI * hit.at / steps - M_PI / 2;
            const double b = 2 * M_PI * hit.home / steps - M_PI / 2;
            const double x = cx + radius * cos(a), y = cy + radius * sin(a);

            thcColor(cr, 1.0, 0.76, 0.28, 0.95, 0.69, 0.35, 0.0);
            cairo_arc(cr, x, y, dot + 1.5, 0, 2 * M_PI);
            cairo_stroke(cr);

            if (hit.at != hit.home)
            {
                cairo_move_to(cr, x, y);
                cairo_line_to(cr, cx + radius * cos(b), cy + radius * sin(b));
                cairo_stroke(cr);
            }
        }

    /* How many of how many, in the middle, which is also where a press
       adds or takes away a hit. */
    if (radius >= 20)
    {
        char t[16];
        cairo_text_extents_t ext;

        snprintf(t, sizeof(t), "%d/%d", fills < steps ? fills : steps,
                 steps);
        cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, radius / 3.5 < 9 ? 9 : radius / 3.5);
        cairo_text_extents(cr, t, &ext);
        thcInk(cr, 0.45, 0.68);
        cairo_move_to(cr, cx - ext.width / 2 - ext.x_bearing,
                      cy - ext.height / 2 - ext.y_bearing);
        cairo_show_text(cr, t);
    }
}
#endif

/* The ring as a control, in draw's own coordinates. A press in the middle
 * adds a hit, or with the other button takes one away; a press on the
 * ring grabs it, and dragging round turns the pattern by the steps
 * crossed. Both change what plays from the next step, as the params
 * would, and composer_capture hands them back as the params' text. */
extern "C" THINK_PLUGIN_API void
composer_input (void *state, const thcInputEvent *ev)
{
    State *st = static_cast<State *>(state);
    const thcParams *p = st->params;
    const int steps = thcParamInt(p, paramIndex[P_STEPS], 1, 64);

    const double cx = ev->w / 2, cy = ev->h / 2;
    const double radius = (ev->w < ev->h ? ev->w : ev->h) / 2 - 8;
    const double dx = ev->x - cx, dy = ev->y - cy;
    const double dist = sqrt(dx * dx + dy * dy);

    if (radius < 4)
        return;

    /* The step a point is nearest, round the ring from twelve o'clock. */
    double a = atan2(dy, dx) + M_PI / 2;

    if (a < 0)
        a += 2 * M_PI;

    const int step = (int)lround(a / (2 * M_PI) * steps) % steps;

    if (ev->type == THC_IN_RELEASE)
    {
        st->grabStep = -1;
        return;
    }

    if (ev->type == THC_IN_DRAG)
    {
        /* Only once the drag has crossed a step: a grab that wobbled
           within one is not a turn. */
        if (st->grabStep < 0 || (step == st->grabStep && st->rotateSet < 0))
            return;

        const int was = st->rotate();

        st->rotateSet = ((st->grabRotate - (step - st->grabStep)) % steps +
                         steps) % steps;

        if (st->rotateSet != was)
            st->layAfresh();

        return;
    }

    /* A press begins a gesture: whatever grab the last one left, its
       release lost off the edge of the picture, is over. */
    st->grabStep = -1;

    if (dist < radius * 0.6)
    {
        const int now = st->fills() < steps ? st->fills() : steps;
        const int next = ev->button == 3 ? (now > 0 ? now - 1 : 0)
                                         : (now < steps ? now + 1 : steps);

        /* At either end, a press is no change, and sets nothing. */
        if (next != now)
        {
            st->fillsSet = next;
            st->layAfresh();
        }

        return;
    }

    st->grabStep = step;
    st->grabRotate = st->rotate();
}

/* What a gesture set, as the params' text: fills and rotate, each only
 * where the ring has moved it off what the param says. A gesture that laid
 * the pattern out afresh empties `changes' too; where the pattern has
 * drifted to is not a gesture's, and is composer_keep's to say. */
extern "C" THINK_PLUGIN_API const char *
composer_capture (void *state, int index)
{
    State *st = static_cast<State *>(state);
    int value;

    if (index == paramIndex[P_CHANGES])
    {
        const char *kept = st->params->get_string(st->params->ctx, index);

        return st->dropped && kept != NULL && *kept ? "" : NULL;
    }

    if (index == paramIndex[P_FILLS] && st->fillsSet >= 0)
        value = st->fillsSet;
    else if (index == paramIndex[P_ROTATE] && st->rotateSet >= 0)
        value = st->rotateSet;
    else
        return NULL;

    st->captured = std::to_string(value);

    return st->captured.c_str();
}

/* Where the pattern has drifted to, as `changes'' text: empty for one that
 * has come back from the changes the piece has written. */
extern "C" THINK_PLUGIN_API const char *
composer_keep (void *state, int index)
{
    State *st = static_cast<State *>(state);

    if (index != paramIndex[P_CHANGES])
        return NULL;

    /* Of the ring as it is now: its numbers may have been edited since the
       last tick. On a copy, as composer_draw: a picture asks this too. */
    State now = *st;

    if (!(now.laid == now.layout()))
        now.layPattern();

    const char *written = st->params->get_string(st->params->ctx, index);

    st->captured = now.pattern.text();
    if (st->captured.empty() && (written == NULL || *written == '\0'))
        return NULL;

    return st->captured.c_str();
}

extern "C" THINK_PLUGIN_API void
composer_destroy (void *state)
{
    delete static_cast<State *>(state);
}
