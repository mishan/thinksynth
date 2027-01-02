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

/* grid -- the pattern you click.
 *
 * Rows are degrees on a pitch ladder, columns are steps, and a playhead
 * walks left to right forever. It is the oldest instrument in this
 * family and the one nothing here had: `gen::euclid' makes a rhythm out
 * of two integers, `gen::lsystem' makes a phrase out of a grammar, and
 * both are ways of not saying which notes you want. This one says them.
 *
 * THE PATTERN IS A STRING, spelled the way `gen::life' spells its board
 * and for the same reason -- a piece can ship one, `composer_capture'
 * can hand a clicked one back as the same text, and the whole thing
 * round-trips through the file with no opaque blob and no ABI for
 * saving state:
 *
 *   .   nothing on this step
 *   x   a note (O, # and 1 also work: patterns come from other hands)
 *   X   the same note, harder, by `accent' more velocity
 *   -   a tie: the note in this row goes on sounding through this step
 *   /   ends a row
 *
 * Rows are written top-down, highest degree first, because that is the
 * picture -- what the draw shows and what a click lands on. They are
 * stored bottom-up, because row 0 being the lowest note is what makes
 * the ladder read like a staff. `|' and spaces are ignored, so a bar
 * line may be written where one falls and a sixteen-step row can be read
 * without counting: "x..x|..x.|x...|..x." is the same pattern as
 * "x..x..x.x.....x." and easier to argue with.
 *
 * ONE COLUMN PER TICK, and this is the decision the plugin turns on.
 * `gen::steps' and `gen::life' emit a whole row or a whole generation at
 * once, a bar ahead, which is what puts a shape in the piano roll's
 * ghosted future -- and it means a cell you click is heard up to a bar
 * later. A grid is the thing somebody is clicking *while it plays*, so
 * this one emits the step it is on and sleeps until the next: a click
 * lands on the next step, and the playhead in the picture is where the
 * sound is rather than where the planning got to. Put a `gen::euclid'
 * or an `xform::run' in a chain that wants lookahead; they are still
 * the stages for it.
 *
 * TIES ARE LENGTH, not a second note. A step whose cell is `-' emits
 * nothing; the note that reaches it was emitted longer. So `x---' is
 * one note four steps long, which a sequence of note-offs could not say
 * and which is what the `hold' param alone never gave anyone: hold is a
 * length for every note in the pattern, and a tie is a length for this
 * one. A tie with no note in front of it in its row is silence, the way
 * a tie after a rest is in every other notation.
 *
 * And a tie is a drag rather than a mark to type, because length is the
 * one edit a grid has that a cell cannot express on its own: press a
 * note and pull it to the right and it lasts that far, pull it back and
 * it does not. Nothing in the picture has to be aimed at more finely
 * than a cell for that -- there is no edge to catch, which at a row
 * twenty pixels tall matters more than the elegance of one.
 *
 * AND IT LISTENS. A note arriving from upstream lights the cell it
 * names -- the ladder mapping run backwards for the row, the playhead
 * run backwards for the column -- so a chain with `input midi' in front
 * of a grid is a recorder: play a phrase and it draws itself on the
 * grid, quantized to the step it landed nearest, and then loops. That
 * is the same edit a click makes, arriving from the hands instead.
 * `listen = 0' turns it off, which is what a written pattern wants.
 *
 * FOUR PATTERNS. `cells' and `cells2' to `cells4'; `pattern' says which
 * plays and is edited. An unwritten one is `cells' until something draws
 * on it.
 *
 * DETERMINISM. There is no randomness here at all, and no use of the
 * instance seed: the pattern is the pattern. A grid nobody touched
 * replays exactly; a grid somebody clicked replays given the same
 * clicks, which is what makes a click a command in a room rather than a
 * secret.
 */

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifndef THC_NO_DRAW
#include <cairo.h>
#endif

#include "thcomposer.h"
#include "thcMode.h"
#include "thcdraw.h"

enum { P_CELLS, P_STEPS, P_ROWS, P_NOTES, P_PERIOD, P_HOLD, P_VEL,
       P_ACCENT, P_LISTEN, P_PASS, P_MODE, P_CELLS2, P_CELLS3, P_CELLS4,
       P_PATTERN, P_COUNT };

static int paramIndex[P_COUNT];

#define MAX_STEPS 64
#define MAX_ROWS  32
#define PATTERNS  4

static const int cellsParam[PATTERNS] =
    { P_CELLS, P_CELLS2, P_CELLS3, P_CELLS4 };

/* What a cell holds. Stored rather than re-derived from the text so a
   click has somewhere to land. */
enum { CELL_OFF = 0, CELL_HIT, CELL_ACCENT, CELL_TIE };

extern "C" THINK_PLUGIN_API int
composer_init (thcComposerInfo *info)
{
    static const thcParamDef defs[P_COUNT] = {
        /* The default is a bass figure rather than an empty grid,
           because an empty grid is silent and a plugin that does
           nothing until it is configured is one nobody hears. Four on
           the floor with the fifth on the offbeats, over the default
           ladder, which is C major pentatonic across two octaves. */
        { "cells",  "the pattern: . nothing, x a note, X accented, "
          "- a tie, / ends a row",
          THC_PARAM_STRING, 0, 0, 0,
          "................/"
          "................/"
          "........x......./"
          "..............x./"
          "..x...x...x...x./"
          "................/"
          "................/"
          "x...x...x...x...", NULL },
        { "steps",  "steps in the pattern", THC_PARAM_INT,
          1, MAX_STEPS, 16, NULL, NULL },
        { "rows",   "rows; each one is a degree of the ladder",
          THC_PARAM_INT, 1, MAX_ROWS, 8, NULL, NULL },
        { "notes",  "pitch ladder; row 0 is the bottom",
          THC_PARAM_NOTESET, 0, 0, 0, "48,50,52,55,57,60,62,64", NULL },
        { "period", "length of one step", THC_PARAM_FLOAT,
          0.02, 60, 0.25, NULL, "s" },
        { "hold",   "time before note-off, before any ties",
          THC_PARAM_FLOAT, 0.01, 60, 0.2, NULL, "s" },
        { "vel",    "velocity", THC_PARAM_INT, 1, 127, 96, NULL, NULL },
        { "accent", "extra velocity on an X cell", THC_PARAM_INT,
          0, 127, 24, NULL, NULL },

        /* Lighting rather than toggling is the default for the reason
           gen::life gives: a line repeats itself, and a repeated note
           that toggled would spend half its visits switching a cell
           back off -- a phrase that draws nothing on average. */
        { "listen", "what an arriving note does: 0 nothing, 1 light "
          "that cell, 2 toggle it", THC_PARAM_INT, 0, 2, 1, NULL, NULL },
        { "pass",   "1: the note that lit a cell is also heard",
          THC_PARAM_INT, 0, 1, 1, NULL, NULL },
        { "mode",   "a degree scale the piece declares; its ladder starts "
          "at the first note", THC_PARAM_MODE, 0, 0, 0, "", NULL },
        { "cells2", "pattern 2, as cells; empty plays cells",
          THC_PARAM_STRING, 0, 0, 0, "", NULL },
        { "cells3", "pattern 3, as cells; empty plays cells",
          THC_PARAM_STRING, 0, 0, 0, "", NULL },
        { "cells4", "pattern 4, as cells; empty plays cells",
          THC_PARAM_STRING, 0, 0, 0, "", NULL },
        { "pattern", "which pattern plays and is edited", THC_PARAM_INT,
          1, PATTERNS, 1, NULL, NULL },
    };

    for (int i = 0; i < P_COUNT; i++)
        paramIndex[i] = info->register_param(info->host, &defs[i]);

    info->set_flags(info->host,
                    THC_GENERATOR | THC_TRANSFORMER | THC_INPUT_EDITS);
    info->set_desc(info->host,
        "A step grid: click the pattern, or play notes into it.");

    return 0;
}

/* ---- the pattern ------------------------------------------------------- */

struct Pattern {
    std::vector<char> cells;     /* steps * rows, row 0 at the bottom   */
    std::string text;            /* what cells was built from           */
    std::string captured;        /* what composer_capture last returned */

    /* Set by a click or by a note landing, cleared once the param has
       been re-read: the grid and the text no longer agree, and the one
       in front of somebody is the grid. */
    bool touched = false;
};

struct State {
    const thcParams *params;

    int steps, rows;
    Pattern pattern[PATTERNS];
    int current = 0;
    int playedSteps = 0;         /* the length the last tick played     */

    std::vector<int>  ladder;
    std::string       ladderText;
    thcMode           mode;

    /* Where the playhead is, and the step the last tick played: which
       column it was and when it began, so an arriving note's time can
       be turned back into a column. `pos' is not that column -- it has
       already moved on to the step about to play -- and measuring from
       it put every recorded note one step to the right. */
    int    pos;
    int    posStep;
    double posAt;
    double posPeriod = 0;    /* that step's length; 0 before one played */

    /* A step in beats and a bar in beats, as the last tick heard them,
       for the picture's beat and bar lines; 0 before one has. */
    double stepBeats = 0, meter = 0;

    /* What the gesture under way is doing, and where it started.
     *
     * PAINT and ERASE write one value everywhere they go, so dragging
     * back over your own line does not undo it. LENGTHEN is the drag
     * that starts on a note: it does not write cells, it sets that
     * note's length, which is the one edit a grid has that a cell
     * cannot express on its own. */
    enum Gesture { NONE = 0, PAINT, ERASE, LENGTHEN };

    int  gesture;
    int  paintX, paintY;      /* the last cell PAINT/ERASE wrote      */
    char paintTo;
    int  anchorX, anchorY;    /* the note LENGTHEN is stretching      */
    bool moved;               /* the pointer left the anchor's cell   */
};

static double
getp (State *st, int i)
{
    return st->params->get(st->params->ctx, paramIndex[i]);
}

static int
idx (const State *st, int x, int y)
{
    return y * st->steps + x;
}

static bool
written (const Pattern &p)
{
    return p.touched || !p.text.empty();
}

/* The pattern whose cells play: the first until the current is written. */
static int
playing (const State *st)
{
    return written(st->pattern[st->current]) ? st->current : 0;
}

static const std::vector<char> &
shown (const State *st)
{
    return st->pattern[playing(st)].cells;
}

/* The same to write, which makes it the pattern's own. */
static std::vector<char> &
drawn (State *st)
{
    Pattern &p = st->pattern[st->current];

    if (st->current && !written(p))
        p.cells = st->pattern[0].cells;

    p.touched = true;
    return p.cells;
}

/* One character of the pattern. Everything that is not a cell has been
   filtered out before this is asked. */
static char
cellOf (char c)
{
    switch (c)
    {
    case '.': case '0': return CELL_OFF;
    case 'X':           return CELL_ACCENT;
    case '-': case '_': return CELL_TIE;
    default:            return CELL_HIT;
    }
}

static char
charOf (char cell)
{
    switch (cell)
    {
    case CELL_ACCENT: return 'X';
    case CELL_TIE:    return '-';
    case CELL_HIT:    return 'x';
    default:          return '.';
    }
}

/* Text to grid. Short rows are padded empty and long ones truncated,
 * because the size is the params' business: a pattern pasted in from a
 * wider grid should still land, one row at a time, rather than fail.
 */
static void
parseCells (const State *st, std::vector<char> &cells,
            const std::string &text)
{
    cells.assign((size_t)st->steps * st->rows, CELL_OFF);

    int x = 0, row = 0;

    for (size_t i = 0; i < text.size() && row < st->rows; i++)
    {
        const char c = text[i];

        if (c == '/' || c == '\n')
        {
            row++;
            x = 0;
            continue;
        }

        /* Bar lines and spaces are for the reader. A row that used them
           to group its steps has to come out the same length as one
           that did not, so they cost a column nothing. */
        if (c == '|' || c == ' ' || c == '\t' || c == '\r')
            continue;

        if (x < st->steps)
            cells[idx(st, x, st->rows - 1 - row)] = cellOf(c);

        x++;
    }
}

static std::string
cellsToString (const State *st, const std::vector<char> &cells)
{
    std::string out;

    for (int row = 0; row < st->rows; row++)
    {
        const int y = st->rows - 1 - row;

        if (row)
            out += '/';

        for (int x = 0; x < st->steps; x++)
            out += charOf(cells[idx(st, x, y)]);
    }

    return out;
}

/* Degrees only, which is to say 0..127: a `.' in a note list resolves to
   -1 at load and is not a degree, and every ladder in the tree filters
   what it is handed the same way. */
static void
parseLadder (State *st, const char *text)
{
    st->ladder.clear();

    const char *p = text;

    while (p && *p)
    {
        char *end = NULL;
        const long v = strtol(p, &end, 10);

        if (end == p)
            break;

        if (v >= 0 && v <= 127)
            st->ladder.push_back((int)v);

        p = (*end == ',') ? end + 1 : end;
    }

    if (st->ladder.empty())
        st->ladder.push_back(60);
}

/* Rebuilt when the size or the written pattern changed -- but never on
 * top of a pattern somebody clicked, which is the one thing here that
 * has no other copy.
 */
static void
refreshPattern (const State *st, Pattern &q, const std::string &text,
                int oldSteps, int oldRows)
{
    const bool resized = (st->steps != oldSteps || st->rows != oldRows);

    if (!resized && text == q.text && !q.cells.empty())
        return;

    /* A pattern that was clicked, and a param that has since changed.
     *
     * Two different things arrive here and they want opposite answers.
     * The host writing back what this plugin just handed it -- a
     * Capture -- must not reparse: the text and the grid already agree.
     * Anything else is somebody stating a pattern in the file or the
     * panel, and that wins, because a click that outranked every later
     * edit would be a pattern nobody could correct.
     *
     * Telling them apart is exact rather than heuristic, because the
     * plugin remembers the last text it gave out. */
    if (!resized && q.touched && text == q.captured)
    {
        q.text = text;
        return;
    }

    /* A grid somebody drew on, resized by a param, with nobody having
     * restated the pattern: what was drawn is kept, as far as it fits.
     *
     * Reparsing here would be the one case where a size change throws a
     * pattern away -- the text is still the text the file shipped, so a
     * grid taken from six rows to one and back would come back as the
     * file's pattern rather than the one in front of somebody. `rows'
     * moves on its own now: the page sets it when the instrument under a
     * track turns out to ignore the note it is sent, and that is a
     * reshaping of the picture, not a discarding of it.
     *
     * What fits is the bottom-left of it, because row 0 is the lowest
     * note and step 0 is the first: a shorter grid is the bottom of the
     * ladder and a taller one has empty rows above, which is where a
     * ladder grows. Rows that no longer exist are gone rather than
     * remembered -- the alternative is state with no way into the file
     * and no way to see it.
     */
    if (resized && q.touched && text == q.text && !q.cells.empty())
    {
        std::vector<char> kept((size_t)st->steps * st->rows, CELL_OFF);

        const int cols = st->steps < oldSteps ? st->steps : oldSteps;
        const int keptRows = st->rows < oldRows ? st->rows : oldRows;

        for (int y = 0; y < keptRows; y++)
            for (int x = 0; x < cols; x++)
                kept[(size_t)y * st->steps + x] =
                    q.cells[(size_t)y * oldSteps + x];

        q.cells.swap(kept);
        return;
    }

    q.text = text;
    q.touched = false;

    parseCells(st, q.cells, text);
}

static void
refresh (State *st)
{
    const thcParams *p = st->params;
    const int steps = thcParamInt(p, paramIndex[P_STEPS], 1, MAX_STEPS);
    const int rows = thcParamInt(p, paramIndex[P_ROWS], 1, MAX_ROWS);
    const int current =
        thcParamInt(p, paramIndex[P_PATTERN], 1, PATTERNS) - 1;

    const char *notes =
        st->params->get_string(st->params->ctx, paramIndex[P_NOTES]);
    const std::string notesText = notes ? notes : "";

    if (notesText != st->ladderText || st->ladder.empty())
    {
        st->ladderText = notesText;
        parseLadder(st, notesText.c_str());
    }

    /* A gesture belongs to the pattern it began on. */
    if (current != st->current)
    {
        st->current = current;
        st->gesture = State::NONE;
    }

    const int oldSteps = st->steps, oldRows = st->rows;

    st->steps = steps;
    st->rows = rows;

    for (int k = 0; k < PATTERNS; k++)
    {
        const char *cells = st->params->get_string(st->params->ctx,
                                                   paramIndex[cellsParam[k]]);

        refreshPattern(st, st->pattern[k], cells ? cells : "",
                       oldSteps, oldRows);
    }

    if (st->pos >= st->steps)
        st->pos = 0;

    if (st->posStep >= st->steps)
        st->posStep = 0;
}

extern "C" THINK_PLUGIN_API void *
composer_create (const thcParams *params)
{
    State *st = new State;

    st->params = params;
    st->steps = st->rows = 0;
    st->pos = 0;
    st->posStep = 0;
    st->posAt = 0;
    st->gesture = State::NONE;
    st->paintX = st->paintY = -1;
    st->paintTo = CELL_OFF;
    st->anchorX = st->anchorY = -1;
    st->moved = false;

    st->mode.load(params->get_string(params->ctx, paramIndex[P_MODE]));
    refresh(st);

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
    State *st = static_cast<State *>(state);

    if (index == paramIndex[P_MODE])
        st->mode.load(st->params->get_string(st->params->ctx, index));

    refresh(st);
}

/* ---- playing it -------------------------------------------------------- */

/* The pitch of row y: the ladder, climbing in octaves past its top, the
   same wrapping every ladder in this tree does -- so a grid taller than
   its scale is a wider range rather than a truncated one.
 *
 * Up to 127, where MIDI stops. A tall grid over a short ladder climbs
 * off the end of it -- `rows = 32' over one note is thirty-two octaves
 * -- and a row past the top has no pitch rather than a wrapped or a
 * clipped one. -1 says so, which is the answer `gen::ca' and
 * `gen::lsystem' give to the same question.
 *
 * Under a mode the rows are its members instead, counted up from the one
 * nearest the first note, as in those two. */
static int
noteOf (const State *st, int y)
{
    if (st->mode.period)
        return st->mode.ladder(st->ladder[0], y);

    const size_t n = st->ladder.size();
    const int note = st->ladder[y % n] + 12 * (int)(y / n);

    return note < 0 || note > 127 ? -1 : note;
}

/* How many steps the note starting at column x in row y is held for: its
 * own, plus every tie that follows it. The scan stops at the end of the
 * pattern rather than wrapping, because a note tied past the last step
 * would have to be shortened again the moment somebody changed the
 * first one, and "the tie runs to the end" is a rule that survives an
 * edit. */
static int
tiedLength (const State *st, int x, int y)
{
    int n = 1;

    while (x + n < st->steps &&
           shown(st)[idx(st, x + n, y)] == CELL_TIE)
        n++;

    return n;
}

extern "C" THINK_PLUGIN_API double
composer_tick (void *state, const thcTransport *t, thcEventSink *out)
{
    State *st = static_cast<State *>(state);

    refresh(st);

    const double period = getp(st, P_PERIOD);

    st->stepBeats = period * t->tempo / 60.0;
    st->meter = t->meter;

    if (st->steps <= 0 || st->rows <= 0 || !t->running)
        return t->now + period;

    const thcParams *p = st->params;
    const int vel = thcParamInt(p, paramIndex[P_VEL], -10000, 10000);
    const int accent = thcParamInt(p, paramIndex[P_ACCENT], -10000, 10000);
    const double hold = getp(st, P_HOLD);

    /* A length changed while playing: the step a pattern that had always
       been that long would be on, so that step 1 stays on the bar line. */
    if (st->playedSteps && st->playedSteps != st->steps && st->stepBeats > 0)
        st->pos = (int)(std::llround(t->beat / st->stepBeats) % st->steps);

    st->playedSteps = st->steps;

    /* Which step this is and where it started, for receive to measure
       against. Both, because `pos' advances below: a note arriving after
       it has belongs to the step that just played. */
    st->posStep = st->pos;
    st->posAt = t->now;
    st->posPeriod = period;

    for (int y = 0; y < st->rows; y++)
    {
        const char cell = shown(st)[idx(st, st->pos, y)];

        if (cell != CELL_HIT && cell != CELL_ACCENT)
            continue;

        const int note = noteOf(st, y);

        if (note < 0)
            continue;                      /* past the top of MIDI      */

        /* A tie only lengthens the note it follows, so a hit that lands
           on one somebody drew mid-run is still this step's note. */
        const int held = tiedLength(st, st->pos, y);

        int v = cell == CELL_ACCENT ? vel + accent : vel;

        if (v > 127) v = 127;
        if (v < 1) v = 1;

        thcEvent ev = {};

        ev.type = THC_EV_NOTE;
        ev.at = t->now;
        ev.channel = 0;                    /* the sink routes           */
        ev.u.note.note = note;
        ev.u.note.velocity = v;
        ev.u.note.duration = hold + (held - 1) * period;

        out->emit(out->ctx, &ev);
    }

    st->pos = (st->pos + 1) % st->steps;

    return t->now + period;
}

/* The pattern with its ends joined, a turn from step 1 to step 1. */
extern "C" THINK_PLUGIN_API int
composer_ring (void *state, thcRing *out)
{
    /* On a copy, as the params may have moved since the last tick. */
    State now = *static_cast<State *>(state);

    refresh(&now);

    out->steps = now.steps;
    out->period = now.posPeriod > 0 ? now.posPeriod : 0;
    out->at = now.posAt - now.posStep * out->period;
    out->rows = now.rows;
    out->low = 127;
    out->high = 0;
    out->hitCount = 0;

    for (int y = 0; y < now.rows; y++)
        if (const int note = noteOf(&now, y); note >= 0)
        {
            out->low = std::min(out->low, note);
            out->high = std::max(out->high, note);
        }

    const double period = getp(&now, P_PERIOD);
    const double hold = period > 0 ? getp(&now, P_HOLD) / period : 0;

    for (int x = 0; x < now.steps; x++)
        for (int y = 0; y < now.rows; y++)
        {
            const char cell = shown(&now)[idx(&now, x, y)];
            const int note = noteOf(&now, y);

            if ((cell != CELL_HIT && cell != CELL_ACCENT) || note < 0 ||
                out->hitCount == THC_RING_MAX)
                continue;

            const double length = tiedLength(&now, x, y) - 1 + hold;

            out->hits[out->hitCount++] = { x, x, note, note,
                                           length > 1 ? length : 0,
                                           cell == CELL_ACCENT };
        }

    return 1;
}

/* ---- being played into -------------------------------------------------- */

/* Which row plays this pitch: noteOf run backwards.
 *
 * Exact rather than nearest, because "nearest" would make every wrong
 * note land somewhere and the grid fill up with a line's accidents. A
 * note the ladder cannot spell is a note this stage has no row for, and
 * dropping it is what keeps the picture a picture of the scale. Put a
 * `gen::quantize' upstream if you want every note to land; that is the
 * piece's decision to state, not this plugin's to assume.
 */
static int
rowOf (const State *st, int note)
{
    if (note < 0)
        return -1;                       /* and noteOf's own -1 is not  */

    for (int y = 0; y < st->rows; y++)
        if (noteOf(st, y) == note)
            return y;

    return -1;
}

extern "C" THINK_PLUGIN_API void
composer_receive (void *state, const thcEvent *ev, thcEventSink *out)
{
    State *st = static_cast<State *>(state);

    const int listen =
        thcParamInt(st->params, paramIndex[P_LISTEN], -10000, 10000);

    if (ev->type == THC_EV_NOTE && listen != 0 &&
        st->steps > 0 && st->rows > 0)
    {
        const int y = rowOf(st, ev->u.note.note);

        if (y >= 0)
        {
            const double period = getp(st, P_PERIOD);

            /* And the column: the playhead run backwards. Step posStep
               began at posAt, so a note at `at' is that many periods
               along from it -- rounded to the *nearest* step rather
               than the one it fell inside, because somebody playing
               along is trying to hit the beat and landing a little
               either side of it. That is what quantizing means, and it
               is the whole difference between a recorder and a log.

               posStep rather than pos, and the two are never the same:
               a tick stamps posAt for the step it is playing and then
               leaves pos on the next one. Measuring the offset from one
               step and counting it from another is an off-by-one in
               whichever order a receive and a tick arrive, and it put
               every recorded phrase a step to the right of what was
               played.

               The range check is about the cast: converting a NaN or a
               value past LONG_MAX to long is undefined, and `at' is a
               double that arrived from a plugin. Anything outside the
               bound lands on the step the playhead is on, which is a
               cell in the right row at a defensible time. */
            int x = st->posStep;
            const double into = ev->at - st->posAt;

            if (period > 0 && into > -1e9 && into < 1e9 &&
                std::fabs(into / period) < 1e15)
            {
                const long col = st->posStep
                                 + (long)std::floor(into / period + 0.5);

                x = (int)(((col % st->steps) + st->steps) % st->steps);
            }

            char *cell = &drawn(st)[idx(st, x, y)];

            *cell = (listen == 2 && *cell != CELL_OFF) ? CELL_OFF
                                                       : CELL_HIT;
        }
    }

    /* `pass' is about the notes this stage eats, and nothing else: a
       stage consuming what it is for is a design, and one consuming
       every chanarg and structure edit that happens through it is a
       hole in the pipeline. The off goes with its on, because the
       scheduler hands an unmatched off to delNote and that silences
       whatever else is sounding at that pitch. */
    if ((ev->type != THC_EV_NOTE && ev->type != THC_EV_NOTEOFF) ||
        thcParamInt(st->params, paramIndex[P_PASS], -1, 1) != 0)
        out->emit(out->ctx, ev);
}

/* ---- being clicked ----------------------------------------------------- */

/* Where the grid sits inside the area composer_draw was given.
 *
 * The whole of it, and cells that are not square -- which is the
 * difference between this and a Life board. A board with rectangular
 * cells reads wrong because a glider stops looking like a glider;
 * sixteen steps of a pattern across a pane that is wider than it is
 * tall are simply sixteen columns, and squaring them would leave the
 * pane mostly empty for the sake of a symmetry nothing here has.
 */
static void
layout (const State *st, double w, double h, double &cw, double &ch)
{
    cw = w / st->steps;
    ch = h / st->rows;
}

/* The note at (x, y) is `steps' steps long: the cells after it become
 * ties, and any tie past the end goes back to nothing.
 *
 * Length rather than "write a tie here" because that is what a person
 * dragging means, and because the two edits a tie needs -- growing and
 * shrinking -- are one operation this way. It stops at the end of the
 * pattern and at the next thing in the row: a note cannot be stretched
 * through the one after it, which would otherwise silently delete it.
 */
static void
setLength (State *st, int x, int y, int steps)
{
    if (x < 0 || y < 0 || x >= st->steps || y >= st->rows)
        return;

    const char here = shown(st)[idx(st, x, y)];

    if (here != CELL_HIT && here != CELL_ACCENT)
        return;

    std::vector<char> &cells = drawn(st);

    for (int i = x + 1; i < st->steps; i++)
    {
        const char cell = cells[idx(st, i, y)];

        if (i - x < steps)
        {
            if (cell != CELL_OFF && cell != CELL_TIE)
                break;               /* another note: stop short of it */

            cells[idx(st, i, y)] = CELL_TIE;
        }
        else
        {
            if (cell != CELL_TIE)
                break;               /* the tail has ended            */

            cells[idx(st, i, y)] = CELL_OFF;
        }
    }
}

/* Whether a cell is still there. The size is a param, and a param can
   change between the press that anchored a gesture and the drag or the
   release that finishes it -- so the anchor is checked rather than
   trusted, because the alternative is a write past the end of a vector
   that shrank. */
static bool
inGrid (const State *st, int x, int y)
{
    return x >= 0 && x < st->steps && y >= 0 && y < st->rows;
}

/* Nothing becomes a note, a note becomes an accent, an accent becomes
 * nothing again. Three states is one more than a Life board has and it
 * is the one the ear asks for first: a pattern with nothing louder in it
 * than anything else is a pattern with no beat.
 */
static void
cycle (State *st, int x, int y)
{
    char *cell = &drawn(st)[idx(st, x, y)];

    if (*cell == CELL_HIT)
        *cell = CELL_ACCENT;
    else if (*cell == CELL_ACCENT)
    {
        setLength(st, x, y, 1);          /* the tail goes with it      */
        *cell = CELL_OFF;
    }
    else
        *cell = CELL_HIT;
}

extern "C" THINK_PLUGIN_API void
composer_input (void *state, const thcInputEvent *ev)
{
    State *st = static_cast<State *>(state);

    refresh(st);

    if (st->steps <= 0 || st->rows <= 0)
        return;

    /* A release ends the gesture wherever it landed, which is why it is
       answered before the picture is measured at all: a drag holding a
       pointer capture reports coordinates outside the canvas, and a
       release out there that returned early would leave the gesture
       standing for the next drag to continue. */
    if (ev->type == THC_IN_RELEASE)
    {
        /* A press and a release in one cell, with no drag between: the
           cycle. A gesture that went anywhere has already said what it
           meant. */
        if (st->gesture == State::LENGTHEN && !st->moved &&
            inGrid(st, st->anchorX, st->anchorY))
            cycle(st, st->anchorX, st->anchorY);

        st->gesture = State::NONE;
        st->paintX = st->paintY = -1;
        st->anchorX = st->anchorY = -1;
        return;
    }

    /* A drag no press here began.
     *
     * The desktop canvas never sends one -- it gates drags on the press
     * it owns -- but a gesture is a command that goes round the mesh and
     * arrives at its time, and it has more than one sender now. A stage
     * edits on gestures it saw the start of; a pointer that was doing
     * something else when it crossed this picture is not an edit, and
     * without this it painted with whatever the last gesture's color
     * happened to be. */
    if (ev->type != THC_IN_PRESS && st->gesture == State::NONE)
        return;

    if (ev->w <= 0 || ev->h <= 0)
        return;

    double cw, ch;

    layout(st, ev->w, ev->h, cw, ch);

    const int x = (int)(ev->x / cw);
    const int row = (int)(ev->y / ch);

    if (x < 0 || row < 0 || x >= st->steps || row >= st->rows)
        return;

    const int y = st->rows - 1 - row;    /* drawn top-down, stored up   */

    /* A press decides what the whole gesture is, and the drag carries it
     * out. Which of the three it is comes from the cell it landed on,
     * because that is the only thing a person can aim at:
     *
     *   empty, primary      paint notes wherever the drag goes
     *   a note, primary     stretch that note: the drag is its length
     *   anything, other     erase, which is what a right-drag means
     *                       everywhere else in this tree
     *
     * The cycle -- nothing, a note, an accent, nothing again -- is what a
     * press and release in one cell means, so it happens on the release
     * rather than the press. Otherwise the drag that lengthens a note
     * would have accented it on the way past, and a pattern would change
     * twice for one gesture.
     *
     * A tie is not on the cycle and never was: it belongs to the note in
     * front of it rather than to the cell it is in. Pressing one splits
     * the note it was holding, which is how a held note is cut short by
     * hand.
     */
    if (ev->type == THC_IN_PRESS)
    {
        const char was = shown(st)[idx(st, x, y)];

        st->moved = false;
        st->anchorX = x;
        st->anchorY = y;

        if (ev->button != 1)
        {
            st->gesture = State::ERASE;
            st->paintTo = CELL_OFF;
        }
        else if (was == CELL_HIT || was == CELL_ACCENT)
        {
            st->gesture = State::LENGTHEN;
            st->paintX = st->paintY = -1;
            return;                      /* the release decides       */
        }
        else
        {
            st->gesture = State::PAINT;
            st->paintTo = CELL_HIT;
        }
    }

    if (st->gesture == State::LENGTHEN)
    {
        /* Only along its own row: a drag that wanders up or down is
           still about the note it started on, and the alternative is a
           note whose length changes because a hand moved vertically. */
        if (y != st->anchorY || !inGrid(st, st->anchorX, st->anchorY))
            return;

        /* A drag still inside the cell it was pressed in has not said
           anything yet: the release decides, and setting the length
           here would rub out the tail of the note somebody is about to
           find they merely clicked on. Once the drag has left, coming
           back to the anchor is a shortening and does mean one step. */
        if (x == st->anchorX && !st->moved)
            return;

        st->moved = true;

        setLength(st, st->anchorX, st->anchorY,
                  x > st->anchorX ? x - st->anchorX + 1 : 1);
        drawn(st);
        return;
    }

    if (ev->type != THC_IN_PRESS && st->paintX == x && st->paintY == y)
        return;                          /* same cell, still dragging   */

    if (x != st->anchorX || y != st->anchorY)
        st->moved = true;

    st->paintX = x;
    st->paintY = y;

    /* Erasing a note takes its tail with it. A tie whose note has gone
       is silence that looks like sound -- the draw goes on showing a bar
       nothing plays -- and nobody would think to rub out the four cells
       after the one they meant. */
    if (st->paintTo == CELL_OFF)
        setLength(st, x, y, 1);

    drawn(st)[idx(st, x, y)] = st->paintTo;
}

/* The patterns as text, for the host to write back into the file. Only
   the cells params have anything to say; everything else about this
   plugin is already in the file, unchanged. Beside the cells playing, only
   a pattern somebody drew on, so that a click in one never writes or
   shortens another. */
extern "C" THINK_PLUGIN_API const char *
composer_capture (void *state, int index)
{
    State *st = static_cast<State *>(state);

    for (int k = 0; k < PATTERNS; k++)
    {
        if (index != paramIndex[cellsParam[k]])
            continue;

        /* What is playing now, which is what capture means -- and the grid
           is only guaranteed current after a refresh. tick, draw and input
           all call one, so in practice it has usually happened; in practice
           is not a contract. */
        refresh(st);

        Pattern &p = st->pattern[k];

        if (k != playing(st) && !p.touched)
            return NULL;

        p.captured = cellsToString(st, p.cells);

        return p.captured.c_str();
    }

    return NULL;
}

/* ---- draw -------------------------------------------------------------- */

#ifndef THC_NO_DRAW
extern "C" THINK_PLUGIN_API void
composer_draw (void *state, cairo_t *cr, double w, double h)
{
    State *st = static_cast<State *>(state);

    refresh(st);

    if (st->steps <= 0 || st->rows <= 0 || w <= 0 || h <= 0)
        return;

    double cw, ch;

    layout(st, w, h, cw, ch);

    const bool outline = cw >= 5 && ch >= 5;

    for (int row = 0; row < st->rows; row++)
    {
        const int y = st->rows - 1 - row;

        for (int x = 0; x < st->steps; x++)
        {
            const char cell = shown(st)[idx(st, x, y)];
            const double px = x * cw;
            const double py = row * ch;

            if (cell == CELL_OFF)
            {
                if (outline)
                {
                    cairo_save(cr);
                    thcInk(cr, 0.07);
                    cairo_rectangle(cr, px + 0.5, py + 0.5,
                                    cw - 1, ch - 1);
                    cairo_stroke(cr);
                    cairo_restore(cr);
                }

                continue;
            }

            /* A tie is drawn as the tail of the note it belongs to
               rather than as a cell of its own -- inset top and bottom,
               full width, so a held note reads as one long bar across
               the steps it covers. That is the picture the text is
               trying to be. */
            if (cell == CELL_TIE)
            {
                /* Starting a pixel to the left of its own cell, so the
                   tie and the note it belongs to are one shape rather
                   than a note and a bar with a seam between them. */
                cairo_rectangle(cr, px - 1, py + ch * 0.3,
                                cw + 1, ch * 0.4);
                cairo_fill(cr);
                continue;
            }

            cairo_rectangle(cr, px + 0.5, py + 0.5, cw - 1, ch - 1);
            cairo_fill(cr);

            /* A white middle, which reads on any channel's color. */
            if (cell == CELL_ACCENT)
            {
                cairo_save(cr);
                cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
                cairo_rectangle(cr, px + cw * 0.25, py + ch * 0.25,
                                cw * 0.5, ch * 0.5);
                cairo_fill(cr);
                cairo_restore(cr);
            }
        }
    }

    /* Beats faint and bars bright, over the cells rather than under
       them: drawn first, the empty cells' own outlines covered them.
       Where they fall is the last tick's tempo and meter, when a step
       is a whole fraction of a beat or a beat or more; otherwise -- no
       tick yet, a piece in seconds, a step of 0.3 beats -- a line every
       fourth step, as a sixteenth's beat is. */
    const double eps = 1e-6;
    const double perBeat = st->stepBeats > 0 ? 1 / st->stepBeats : 0;
    const bool long_ = st->stepBeats > 1 - eps;
    const bool timed = st->meter > 0 &&
        (long_ || (perBeat > 0 &&
                   std::fabs(perBeat - std::round(perBeat)) < eps));

    for (int x = 1; x < st->steps; x++)
    {
        const double beats = x * st->stepBeats;
        const bool bar = timed &&
            std::fabs(beats / st->meter - std::round(beats / st->meter)) <
                eps;
        const bool beat = timed
            ? !long_ && std::fabs(beats - std::round(beats)) < eps
            : x % 4 == 0;

        if (!bar && !(beat && cw >= 3))
            continue;

        thcInk(cr, bar ? 0.55 : 0.2);
        cairo_set_line_width(cr, bar ? 1.5 : 1);
        cairo_move_to(cr, x * cw + 0.5, 0);
        cairo_line_to(cr, x * cw + 0.5, h);
        cairo_stroke(cr);
    }

    /* The playhead, at the left of the column about to sound -- pos has
       already moved past the step that just did -- white with a dark edge,
       or the reverse on a light ground, which no cell or line is, so it
       cannot be read as part of the pattern. */
    for (const bool edge : { true, false })
    {
        if (edge)
            thcColor(cr, 0, 0, 0, 0.9, 1, 1, 1, 0.9);
        else
            thcInk(cr, 1);

        cairo_set_line_width(cr, edge ? 5 : 2);
        cairo_move_to(cr, st->pos * cw + 1, 0);
        cairo_line_to(cr, st->pos * cw + 1, h);
        cairo_stroke(cr);
    }
}
#endif
