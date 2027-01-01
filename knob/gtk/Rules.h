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

#ifndef TURN_KNOB_RULES_H
#define TURN_KNOB_RULES_H

/*
 * How a knob behaves: rules.js in C++, under the same names, so that the two
 * can be read side by side. knob/gtkcheck.mjs asks both the same things.
 */

#include <optional>
#include <string>
#include <vector>

namespace turnknob
{

constexpr int WHEEL_SETTLES_MS = 300;
constexpr int TAP_AGAIN_MS = 400;

enum class Travel { EVEN, RATIO, CUBED };

/* A position p is 0..1 along the travel. */
struct Control
{
    double min = 0, max = 1;
    double step = 0;            /* the detents, 0 for none */
    int decimals = 2;
    double home = 0;            /* what a reset goes back to */
    Travel travel = Travel::EVEN;
    bool widens = false;        /* min and max are only advice */
    std::string unit, unitLong;
};

Travel travelOf (const Control &d);
double posOf (const Control &d, double v);
double valueAt (const Control &d, double p);

/* The value a turn to p lands on. */
double turn (const Control &d, double p, bool fine = false);

enum class Key { UP, DOWN, PAGE_UP, PAGE_DOWN, HOME, END, RESET };

double keyed (const Control &d, double v, Key key, bool shift = false);

/* A drag, in pixels. It holds its own position, unrounded, so that a slow
   drag is not lost to rounding. `up' is for a fader: the pixels its cap
   travels, which it is dragged along. */
struct Drag
{
    double x = 0, y = 0;
    bool touch = false;
    double up = 0;
    double p = 0;
    double moved = 0;
    bool moving = false;
};

Drag dragStart (const Control &d, double v, double x, double y,
                bool touch = false, double up = 0);

/* The pointer is now at (x, y). No value while it has not clearly moved. */
std::optional<double> dragMove (const Control &d, Drag &drag, double x,
                                double y, bool fine = false);

/* `pixels' more of a wheel or touchpad: -1, 0 or 1 steps, and in `held' what
   is short of one. */
int wheelStep (double &held, double pixels);

/* The number a person typed. */
std::optional<double> parse (const Control &d, const std::string &text);

std::string number (const Control &d, double v);
std::string format (const Control &d, double v, bool spoken = false);

/* Where the drawing's marks go (Draw.h). */
struct Marks
{
    double p = 0, p0 = 0, pd = 0;
    std::vector<double> ticks;
};

Marks marks (const Control &d, double v);

struct Tap
{
    bool touch = false;
    double at = 0;              /* ms */
    double x = 0, y = 0;
    bool moved = false;
};

bool isSecondTap (const Tap &last, const Tap &now);

/* The acts: what a person and the program do to a knob's value. Each changes
   the state and returns what is to be heard of it, in order. */
enum class Event { INPUT, CHANGE };
typedef std::vector<Event> Events;

struct Act
{
    enum Kind { DRAG, WHEEL, TYPING, KEY, RESET } kind;
    double from;
    std::optional<double> was;
    bool dead;                  /* undone; the rest of it does nothing */
};

struct State
{
    std::optional<double> value;
    std::optional<double> low, high;    /* the furthest it has held */
    bool locked = false;
    std::optional<Act> act;
    double wheel = 0;
};

double shown (const Control &d, const State &s);

/* The control as turns, keys and the drawing see it: one that widens
   reaches out to every value it has held. */
Control rangeOf (const Control &d, const State &s);

/* An act still open ends. */
Events begin (State &s, const Control &d, Act::Kind kind);
Events set (State &s, const Control &d, double v);
/* Escape, or a finger taken back: the value from before. */
Events undo (State &s, const Control &d);
Events end (State &s, const Control &d);
/* A value from the program, or none for the default. A hand on the knob
   wins. */
void code (State &s, std::optional<double> v);
Events lock (State &s, const Control &d, bool locked);
Events wheel (State &s, const Control &d, double pixels, bool fine = false);
Events blur (State &s, const Control &d);

}

#endif /* TURN_KNOB_RULES_H */
