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
 * The drawings, of a knob, a fader and a bar: each a list of circles, arcs and lines naming their colors
 * (cap low high edge ink val), which SVG and cairo can both replay.
 *
 * Angles are radians, clockwise from three o'clock. `part' says what a mark
 * is: only `value' and `pointer' depend on the value, so the rest can be
 * drawn once and kept.
 */

export const SIZES = { l: 76, m: 50, s: 30 };
/* `end' is how far the middle of the cap stops from the top and the bottom. */
export const FADER = { w: 30, h: 104, end: 9 };
export const BAR = { w: 100, h: 4 };

const rad = (deg) => deg * Math.PI / 180;
const angle = (p) => rad(135 + 270 * p);
const LAMP = rad(-115);
const n4 = (x) => typeof x === 'number' ? Math.round(x * 1e4) / 1e4 : x;

function adder (ops)
{
    return (part, op, fields) =>
    {
        const o = { part, op };

        for (const [k, v] of Object.entries(fields))
            o[k] = n4(v);
        ops.push(o);
    };
}

/* A cap on an upright track, whose value rises from the bottom. The cap is
   all `pointer', as all of it moves. */
export function faderOps ({ p, p0 = 0, pd, ticks = [], locked = false })
{
    const { w, h, end } = FADER;
    const c = w / 2;
    const y = (q) => h - end - (h - 2 * end) * q;
    const ops = [];
    const add = adder(ops);
    const line = (part, x1, y1, x2, y2, stroke, wide) =>
        add(part, 'line', { x1, y1, x2, y2, stroke, w: wide });

    line('track', c, y(0), c, y(1), 'edge', 1.2);
    if (Math.abs(p - p0) > 0.002)
        line('value', c, y(p0), c, y(p), 'val', 4);
    for (const t of ticks)
        line('tick', c + 7, y(t), c + 10, y(t), 'edge', 1);
    line('default', c + 7, y(pd), c + 12, y(pd), 'ink', 1.6);

    if (!locked)
    {
        line('pointer', c - 9.5, y(p), c + 9.5, y(p), 'edge', 13);
        line('pointer', c - 8.5, y(p), c + 8.5, y(p), 'cap', 11);
    }
    line('pointer', c - 8.5, y(p), c + 8.5, y(p), 'ink', 2);

    return ops;
}

/* A strip that fills from the left, stretched to whatever it lies under. */
export function barOps ({ p, p0 = 0, pd })
{
    const { w, h } = BAR;
    const ops = [];
    const add = adder(ops);
    const line = (part, x1, x2, stroke) =>
        add(part, 'line', { x1, y1: h / 2, x2, y2: h / 2, stroke, w: h });

    if (Math.abs(p - p0) > 0.002)
        line('value', w * p0, w * p, 'val');

    const at = Math.min(w * pd, w - 1.5);

    line('default', at, at + 1.5, 'ink');

    return ops;
}

export function knobOps (size, { p, p0 = 0, pd, ticks = [], locked = false })
{
    const c = SIZES[size] / 2;
    const ring = c - 4.5;
    const wide = { l: 5, m: 4, s: 3 }[size];
    const ops = [];
    const add = adder(ops);
    const circle = (part, x, y, r, paint) =>
        add(part, 'circle', { x, y, r, ...paint });
    const arc = (part, r, a0, a1, stroke, w) =>
        add(part, 'arc', { x: c, y: c, r, a0, a1, stroke, w });
    const ray = (part, a, r0, r1, stroke, w, more) =>
        add(part, 'line', { x1: c + r0 * Math.cos(a), y1: c + r0 * Math.sin(a),
                            x2: c + r1 * Math.cos(a), y2: c + r1 * Math.sin(a),
                            stroke, w, ...more });

    arc('track', ring, angle(0), angle(1), 'edge', 1.2);

    if (Math.abs(p - p0) > 0.002)
        arc('value', ring, angle(Math.min(p, p0)), angle(Math.max(p, p0)),
            'val', wide);

    for (const t of ticks)
        ray('tick', angle(t), ring + 1, ring + 3.5, 'edge', 1);

    ray('default', angle(pd), ring + 0.5, ring + 4.2, 'ink', 1.6);

    if (locked)
    {
        circle('pointer', c + ring * Math.cos(angle(p)),
               c + ring * Math.sin(angle(p)), 3.2, { fill: 'ink' });
        return ops;
    }

    const r = ring - wide / 2 - (size === 's' ? 2 : 2.5);
    const rim = Math.max(2, r * 0.2);

    circle('cap', c, c, r, { fill: 'low' });

    /* `high' is mostly clear, so arcs laid over one another brighten toward
       the lamp. */
    for (let i = 0; i < 9; i++)
    {
        const half = 2.3 - 0.2 * i;

        arc('cap', r - rim / 2, LAMP - half, LAMP + half, 'high', rim);
    }

    circle('cap', c, c, r, { stroke: 'edge', w: 1 });
    circle('cap', c, c, r - rim, { fill: 'cap' });

    ray('pointer', angle(p), r * 0.2, r - (size === 's' ? 1 : r * 0.26), 'ink',
        { l: 3.6, m: 3, s: 2.4 }[size], { round: true });

    return ops;
}
