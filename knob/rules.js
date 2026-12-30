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
 * How a knob behaves, as pure functions, so that another front end can be
 * written to the same cases (cases.json).
 *
 * A control is { min, max, step, decimals, unit, unitLong, default, travel }.
 * A position p is 0..1 along the travel.
 */

const FULL_PX = 250;
const MOUSE_SLOP_PX = 2;
const TOUCH_SLOP_PX = 6;
const FINE = 0.1;
/* A finger this far above or below where it started turns at full speed, and
   this far turns at a tenth. */
const NEAR_PX = 40;
const FAR_PX = 160;
const WHEEL_NOTCH_PX = 40;

export const clamp = (x, lo, hi) => Math.min(hi, Math.max(lo, x));
const toDecimals = (d, v) => clamp(Number(v.toFixed(d.decimals)), d.min, d.max);

export function travelOf (d)
{
    if (d.travel === 'ratio' && d.min > 0)
        return 'ratio';
    if (d.travel === 'cubed' && d.min === 0)
        return 'cubed';
    return 'even';
}

export function posOf (d, v)
{
    if (!(d.max > d.min))
        return 0;

    const x = clamp(v, d.min, d.max);
    const travel = travelOf(d);

    if (travel === 'ratio')
        return clamp(Math.log(x / d.min) / Math.log(d.max / d.min), 0, 1);

    const even = (x - d.min) / (d.max - d.min);

    return travel === 'cubed' ? Math.cbrt(even) : even;
}

export function valueAt (d, p)
{
    if (p <= 0)
        return d.min;
    if (p >= 1)
        return d.max;

    const travel = travelOf(d);

    if (travel === 'ratio')
        return d.min * (d.max / d.min) ** p;

    return travel === 'cubed' ? d.max * p ** 3 : d.min + (d.max - d.min) * p;
}

/* The value a turn to p lands on. */
export function turn (d, p, fine = false)
{
    if (p <= 0 || !(d.max > d.min))
        return d.min;
    if (p >= 1)
        return d.max;

    let v = valueAt(d, p);

    if (d.step)
        v = d.min + Math.round((v - d.min) / d.step) * d.step;
    else if (travelOf(d) !== 'even')
        v = Number(v.toPrecision(fine ? 4 : 3));
    else
    {
        /* Part of the range, not of the value, so a range with a zero in
           it is as fine there as anywhere. The nudge keeps an exact power
           of ten from falling to the one below. */
        const part = (d.max - d.min) / (fine ? 500 : 60);
        const grid = 10 ** Math.floor(Math.log10(part) + 1e-9);

        v = Math.round(v / grid) * grid;
    }

    return toDecimals(d, v);
}

/* What a key does to the value v: { value }, { type: true } to open the text
   box, or null for a key that is not the knob's. */
export function keyAction (d, v, key, shift = false)
{
    if (key === 'Home')
        return { value: d.min };
    if (key === 'End')
        return { value: d.max };
    if (key === 'Delete' || key === 'Backspace')
        return { value: clamp(d.default, d.min, d.max) };
    if (key === 'Enter')
        return { type: true };

    const dir = { ArrowUp: 1, ArrowRight: 1, PageUp: 1,
                  ArrowDown: -1, ArrowLeft: -1, PageDown: -1 }[key];

    if (dir === undefined)
        return null;

    const page = key.startsWith('Page');

    if (d.step)
    {
        const steps = page
            ? Math.max(1, Math.round((d.max - d.min) / 10 / d.step)) : 1;
        const n = Math.round((v - d.min) / d.step + dir * steps);

        return { value: toDecimals(d, d.min + n * d.step) };
    }

    const by = page ? 0.1 : shift ? 0.001 : 0.01;
    const smallest = 10 ** -d.decimals;
    /* The hair more makes a step of exactly half the rounding grid go the
       way it was pressed, down as well as up. */
    let next = turn(d, posOf(d, v) + dir * by * (1 + 1e-9), shift);

    /* Rounding, or a travel that is very flat here, can swallow the step. */
    if ((next - v) * dir < smallest * (1 - 1e-6))
        next = toDecimals(d, v + dir * smallest);

    return { value: next };
}

/* A drag from a press at (x, y) in screen pixels. It holds its own position,
   unrounded, so that a slow drag is not lost to rounding. */
export function dragStart (d, v, { x, y, touch = false })
{
    return { x, y, touch, p: posOf(d, v), moved: 0, moving: false };
}

/* The pointer is now at (x, y): { drag, value }, with no value while the
   pointer has not clearly moved. */
export function dragMove (d, drag, { x, y, fine = false })
{
    const dx = x - drag.x;
    const dy = y - drag.y;
    const moved = drag.touch ? dx : dx - dy;
    const slop = drag.touch ? TOUCH_SLOP_PX : MOUSE_SLOP_PX;

    /* A finger going more up or down than sideways is scrolling. */
    const start = drag.touch ? Math.max(slop, Math.abs(dy)) : slop;

    if (!drag.moving && Math.abs(moved) <= start)
        return { drag };

    const from = drag.moving ? drag.moved : Math.sign(moved) * start;
    let speed = 1;

    if (drag.touch)
    {
        const away = clamp((Math.abs(dy) - NEAR_PX) / (FAR_PX - NEAR_PX), 0, 1);

        speed = 1 - away * (1 - FINE);
    }

    if (fine)
        speed = FINE;

    const p = clamp(drag.p + (moved - from) * speed / FULL_PX, 0, 1);

    return { drag: { ...drag, p, moved, moving: true },
             value: turn(d, p, speed < 1) };
}

/* A wheel event's distance in pixels, up positive. A mouse's notch is one
   step however far the system says it went; a touchpad's small moves add
   up to one. */
export function wheelStep (held, delta)
{
    const sum = held + clamp(delta, -WHEEL_NOTCH_PX, WHEEL_NOTCH_PX);

    return Math.abs(sum) < WHEEL_NOTCH_PX
        ? { held: sum, dir: 0 } : { held: 0, dir: Math.sign(sum) };
}

/* The number a person typed, or null. A comma is a decimal point, as some
   phones' number pads have no other, except in 1,500, which could be either. */
export function parse (d, text)
{
    const m = /^\s*([-+]?(?:\d+(?:[.,]\d*)?|[.,]\d+))\s*(.*?)\s*$/.exec(text);

    if (m === null || /^[-+]?[1-9]\d{0,2},\d{3}$/.test(m[1]))
        return null;

    const said = m[2].toLowerCase();
    const unit = d.unit.toLowerCase();
    let times;

    if (said === '' || said === unit || said === d.unitLong.toLowerCase())
        times = 1;
    else if (said === 'k' || said === `k${unit}`)
        times = 1000;
    else if (said === 's' && unit === 'ms')
        times = 1000;
    else
        return null;

    return toDecimals(d, Number(m[1].replace(',', '.')) * times);
}

export const number = (d, v) => String(Number(v.toFixed(d.decimals)));

export function format (d, v, long = false)
{
    const unit = long ? d.unitLong || d.unit : d.unit;

    return unit ? `${number(d, v)} ${unit}` : number(d, v);
}

/* Where the drawing's marks go (draw.js). */
export function marks (d, v)
{
    const ticks = [];
    const steps = d.step ? Math.floor((d.max - d.min) / d.step + 1e-6) : 0;

    if (steps >= 1 && steps <= 24)
        for (let i = 0; i <= steps; i++)
            ticks.push(posOf(d, d.min + i * d.step));

    return { p: posOf(d, v),
             p0: d.min < 0 && d.max > 0 ? posOf(d, 0) : 0,
             pd: posOf(d, d.default), ticks };
}
