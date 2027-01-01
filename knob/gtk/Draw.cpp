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

#include "Draw.h"

#include <algorithm>
#include <cmath>

namespace turnknob
{

static double rad (double degrees)
{
    return degrees * std::acos(-1.0) / 180;
}

static double angle (double p)
{
    return rad(135 + 270 * p);
}

double pixels (Size size)
{
    return size == Size::L ? 76 : size == Size::M ? 50 : 30;
}

static Op line (double x1, double y1, double x2, double y2, Color stroke,
                double w, bool round = false)
{
    return { Op::LINE, x1, y1, 0, 0, 0, x2, y2, Color::NONE, stroke, w,
             round };
}

/* A cap on an upright track, whose value rises from the bottom. */
Ops faderOps (const Marks &m, bool locked)
{
    const double c = FADER.w / 2;
    const auto y = [] (double q)
    {
        return FADER.h - FADER.end - (FADER.h - 2 * FADER.end) * q;
    };
    Ops ops;

    ops.push_back(line(c, y(0), c, y(1), Color::EDGE, 1.2));
    if (std::fabs(m.p - m.p0) > 0.002)
        ops.push_back(line(c, y(m.p0), c, y(m.p), Color::VAL, 4));
    for (double t : m.ticks)
        ops.push_back(line(c + 7, y(t), c + 10, y(t), Color::EDGE, 1));
    ops.push_back(line(c + 7, y(m.pd), c + 12, y(m.pd), Color::INK, 1.6));

    const double at = y(m.p);

    if (!locked)
    {
        ops.push_back(line(c - 9.5, at, c + 9.5, at, Color::EDGE, 13));
        ops.push_back(line(c - 8.5, at, c + 8.5, at, Color::CAP, 11));
    }
    ops.push_back(line(c - 8.5, at, c + 8.5, at, Color::INK, 2));

    return ops;
}

/* A strip that fills from the left. */
Ops barOps (const Marks &m)
{
    const double at = std::min(BAR.w * m.pd, BAR.w - 1.5);
    const auto strip = [] (double x1, double x2, Color stroke)
    {
        return line(x1, BAR.h / 2, x2, BAR.h / 2, stroke, BAR.h);
    };
    Ops ops;

    if (std::fabs(m.p - m.p0) > 0.002)
        ops.push_back(strip(BAR.w * m.p0, BAR.w * m.p, Color::VAL));
    ops.push_back(strip(at, at + 1.5, Color::INK));

    return ops;
}

Ops knobOps (Size size, const Marks &m, bool locked)
{
    const bool small = size == Size::S;
    const double c = pixels(size) / 2;
    const double ring = c - 4.5;
    const double wide = size == Size::L ? 5 : small ? 3 : 4;
    Ops ops;
    const auto disc = [&] (double x, double y, double r, Color fill,
                           Color stroke = Color::NONE, double w = 0)
    {
        ops.push_back({ Op::CIRCLE, x, y, r, 0, 0, 0, 0, fill, stroke, w,
                        false });
    };
    const auto arc = [&] (double r, double a0, double a1, Color stroke,
                          double w)
    {
        ops.push_back({ Op::ARC, c, c, r, a0, a1, 0, 0, Color::NONE, stroke,
                        w, false });
    };
    const auto ray = [&] (double a, double r0, double r1, Color stroke,
                          double w, bool round = false)
    {
        ops.push_back(line(c + r0 * std::cos(a), c + r0 * std::sin(a),
                           c + r1 * std::cos(a), c + r1 * std::sin(a),
                           stroke, w, round));
    };

    arc(ring, angle(0), angle(1), Color::EDGE, 1.2);

    if (std::fabs(m.p - m.p0) > 0.002)
        arc(ring, angle(std::min(m.p, m.p0)), angle(std::max(m.p, m.p0)),
            Color::VAL, wide);

    for (double t : m.ticks)
        ray(angle(t), ring + 1, ring + 3.5, Color::EDGE, 1);

    ray(angle(m.pd), ring + 0.5, ring + 4.2, Color::INK, 1.6);

    if (locked)
    {
        disc(c + ring * std::cos(angle(m.p)), c + ring * std::sin(angle(m.p)),
             3.2, Color::INK);
        return ops;
    }

    const double r = ring - wide / 2 - (small ? 2 : 2.5);
    const double rim = std::max(2.0, r * 0.2);
    const double lamp = rad(-115);

    disc(c, c, r, Color::LOW);

    /* The highlight is mostly clear, so arcs laid over one another brighten
       toward the lamp. */
    for (int i = 0; i < 9; i++)
    {
        const double half = 2.3 - 0.2 * i;

        arc(r - rim / 2, lamp - half, lamp + half, Color::HIGH, rim);
    }

    disc(c, c, r, Color::NONE, Color::EDGE, 1);
    disc(c, c, r - rim, Color::CAP);

    ray(angle(m.p), r * 0.2, r - (small ? 1 : r * 0.26), Color::INK,
        size == Size::L ? 3.6 : small ? 2.4 : 3, true);

    return ops;
}

}
