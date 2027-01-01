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

#ifndef TURN_KNOB_DRAW_H
#define TURN_KNOB_DRAW_H

/*
 * The drawings, of a knob, a fader and a bar: draw.js in C++, a list of circles,
 * arcs and lines naming their colors. Angles are radians, clockwise from
 * three o'clock.
 */

#include "Rules.h"

namespace turnknob
{

enum class Size { L, M, S };
enum class Color { NONE, CAP, LOW, HIGH, EDGE, INK, VAL };

double pixels (Size size);

struct Box { double w, h, end; };
/* `end' is how far the middle of the cap stops from the top and the bottom. */
constexpr Box FADER = { 30, 104, 9 };
constexpr Box BAR = { 100, 4, 0 };

struct Op
{
    enum Shape { CIRCLE, ARC, LINE } shape;
    double x, y;                /* the middle, or where a line starts */
    double r, a0, a1;
    double x2, y2;
    Color fill, stroke;
    double w;
    bool round;
};

typedef std::vector<Op> Ops;

Ops knobOps (Size size, const Marks &m, bool locked);
Ops faderOps (const Marks &m, bool locked);
/* To be stretched to whatever it lies under. */
Ops barOps (const Marks &m);

}

#endif /* TURN_KNOB_DRAW_H */
