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
 * A control is { min, max, step, decimals, unit, unitLong, default, travel,
 * widens }. A position p is 0..1 along the travel. The acts at the end are
 * what a person and the program do to its value, and what is heard of it.
 */

const FULL_PX = 250;
const MOUSE_SLOP_PX = 2;
const TOUCH_SLOP_PX = 6;
const FINE = 0.1;
/* A finger this far to the side of its drag turns at full speed, and
   this far turns at a tenth. */
const NEAR_PX = 40;
const FAR_PX = 160;
const WHEEL_NOTCH_PX = 40;
const WHEEL_LINE_PX = 100 / 3;
export const WHEEL_SETTLES_MS = 300;
export const TAP_AGAIN_MS = 400;
export const TAP_NEAR_PX = 30;

export const clamp = (x, lo, hi) => Math.min(hi, Math.max(lo, x));
export const places = (d) => clamp(Math.round(d.decimals) || 0, 0, 12);

/* Rounded as it shows, and held in the range unless that is only advice. */
function toDecimals (d, v)
{
    const r = Number(v.toFixed(places(d)));

    return d.widens ? r : clamp(r, d.min, d.max);
}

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

        return { value: atLeast(d, v, dir,
                                toDecimals(d, d.min + n * d.step), d.step) };
    }

    const by = page ? 0.1 : shift ? 0.001 : 0.01;
    /* The hair more makes a step of exactly half the rounding grid go the
       way it was pressed, down as well as up. */
    const next = turn(d, posOf(d, v) + dir * by * (1 + 1e-9), shift);

    return { value: atLeast(d, v, dir, next, Infinity) };
}

/* Rounding, a travel that is very flat here, or a step finer than what shows
   can swallow a key; it moves by the smallest change that shows. */
function atLeast (d, v, dir, next, step)
{
    const smallest = 10 ** -places(d);

    return (next - v) * dir < Math.min(step, smallest) * (1 - 1e-6)
        ? toDecimals(d, v + dir * smallest) : next;
}

/* A drag from a press at (x, y) in screen pixels. It holds its own position,
   unrounded, so that a slow drag is not lost to rounding. `up' is for a fader:
   the pixels its cap travels, which it is dragged along. */
export function dragStart (d, v, { x, y, touch = false, up = 0 })
{
    return { x, y, touch, up, p: posOf(d, v), moved: 0, moving: false };
}

/* The pointer is now at (x, y): { drag, value }, with no value while the
   pointer has not clearly moved. */
export function dragMove (d, drag, { x, y, fine = false })
{
    const dx = x - drag.x;
    const dy = y - drag.y;
    const moved = drag.up ? -dy : drag.touch ? dx : dx - dy;
    const across = Math.abs(drag.up ? dx : dy);
    const slop = drag.touch ? TOUCH_SLOP_PX : MOUSE_SLOP_PX;

    /* A finger going more across than along is scrolling. */
    const start = drag.touch ? Math.max(slop, across) : slop;

    if (!drag.moving && Math.abs(moved) <= start)
        return { drag };

    const from = drag.moving ? drag.moved : Math.sign(moved) * start;
    let speed = 1;

    if (drag.touch)
    {
        const away = clamp((across - NEAR_PX) / (FAR_PX - NEAR_PX), 0, 1);

        speed = 1 - away * (1 - FINE);
    }

    if (fine)
        speed = FINE;

    const p = clamp(drag.p + (moved - from) * speed / (drag.up || FULL_PX), 0, 1);

    return { drag: { ...drag, p, moved, moving: true },
             value: turn(d, p, speed < 1) };
}

/* A wheel event's distance in pixels, up positive. `mode' is its deltaMode:
   0 for pixels. */
export function wheelPixels ({ x, y, shift = false, mode = 0 })
{
    /* With Shift a browser may report a wheel as sideways. */
    const raw = shift ? -(y || x) : Math.abs(y) >= Math.abs(x) ? -y : x;

    return raw * (mode ? WHEEL_LINE_PX : 1);
}

/* A mouse's notch is one step however far the system says it went; a
   touchpad's small moves add up to one. */
export function wheelStep (held, delta)
{
    const sum = (held * delta < 0 ? 0 : held) +
        clamp(delta, -WHEEL_NOTCH_PX, WHEEL_NOTCH_PX);

    return Math.abs(sum) < WHEEL_NOTCH_PX
        ? { held: sum, dir: 0 } : { held: 0, dir: Math.sign(sum) };
}

/* What one of another unit is in the control's. */
const OTHER_UNITS = { 'ms s': 1000, 's ms': 0.001, 'khz hz': 0.001 };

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
    else if (Object.hasOwn(OTHER_UNITS, `${unit} ${said}`))
        times = OTHER_UNITS[`${unit} ${said}`];
    else
        return null;

    const v = Number(m[1].replace(',', '.')) * times;

    return Number.isFinite(v) ? toDecimals(d, v) : null;
}

/* What leaving the text box means: undefined if nobody touched `was', null
   if it is no number, or the number. */
export const typed = (d, was, text) =>
    text === was ? undefined : parse(d, text);

/* Never with an exponent, however small. */
export function number (d, v)
{
    const s = v.toFixed(places(d));
    const short = s.includes('.') ? s.replace(/\.?0+$/, '') : s;

    return short === '-0' ? '0' : short;
}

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

/* A tap is { type, at (ms), x, y, moved }. */
export const isSecondTap = (last, now) =>
    last?.type === 'touch' && now.type === 'touch' && !last.moved &&
    !now.moved && now.at - last.at < TAP_AGAIN_MS &&
    Math.hypot(now.x - last.x, now.y - last.y) < TAP_NEAR_PX;

/*
 * The acts. A state is what a knob holds beside its control, and every act
 * returns { state, events }: the next state, and the events to fire, in
 * order. A state that did not change is the same object.
 */

export const newState = () => ({ value: undefined, low: Infinity,
                                 high: -Infinity, locked: false, act: null,
                                 wheel: 0 });

/* The value as it was given, which may lie outside the range. */
const heldOf = (d, s) => s.value ?? d.default;

export const shown = (d, s) =>
    d.widens ? heldOf(d, s) : clamp(heldOf(d, s), d.min, d.max);

/* The control as turns, keys and the drawing see it: one that widens
   reaches out to every value it has held. */
export function rangeOf (d, s)
{
    if (!d.widens)
        return d;

    const held = heldOf(d, s);
    let min = Math.min(d.min, d.default, held, s.low);

    /* Widening by whole steps keeps the detents where they were. */
    if (d.step && min < d.min)
        min = d.min - Math.ceil((d.min - min) / d.step - 1e-9) * d.step;

    return { ...d, min, max: Math.max(d.max, d.default, held, s.high),
             widens: false };
}

const still = (state) => ({ state, events: [] });
const holding = (s, v) => ({ ...s, value: v, low: Math.min(s.low, v ?? s.low),
                             high: Math.max(s.high, v ?? s.high) });

/* `kind' is drag, wheel, typing, key or reset. An act still open ends. */
export function begin (s, d, kind)
{
    const done = end(s, d);

    if (done.state.locked)
        return done;
    return { state: { ...done.state, act: { kind, from: heldOf(d, done.state),
                                            was: done.state.value,
                                            dead: false } },
             events: done.events };
}

/* A value a person made, during an act. */
export function set (s, d, v)
{
    const range = rangeOf(d, s);

    if (!s.act || s.act.dead || !(range.max >= range.min) ||
        v === heldOf(d, s) || v === shown(d, s))
        return still(s);
    return { state: holding(s, v), events: ['input'] };
}

/* Escape, or a finger taken back: the value from before, and the rest of the
   act does nothing. */
export function undo (s, d)
{
    if (!s.act || s.act.dead)
        return still(s);

    const state = { ...s, value: s.act.was, act: { ...s.act, dead: true } };

    return { state, events: shown(d, state) === shown(d, s) ? [] : ['input'] };
}

export function end (s, d)
{
    if (!s.act)
        return still(s);
    return { state: { ...s, act: null },
             events: heldOf(d, s) === s.act.from ? [] : ['change'] };
}

/* A value from the program, or undefined for the default. A hand on the knob
   wins. */
export function code (s, v)
{
    if (['drag', 'typing', 'wheel'].includes(s.act?.kind) || v === s.value)
        return still(s);
    return still(holding(s, v));
}

/* Locking ends an act, keeping what was heard of it. */
export function lock (s, d, locked)
{
    const done = locked ? end(s, d) : still(s);

    return { state: { ...done.state, locked }, events: done.events };
}

/* A wheel or touchpad moved `pixels' over a focused knob. The act this begins
   ends WHEEL_SETTLES_MS after the last of them. */
export function wheel (s, d, pixels, fine = false)
{
    if (s.locked || (s.act && s.act.kind !== 'wheel'))
        return still(s);

    const first = s.act ? still(s) : begin(s, d, 'wheel');
    const step = wheelStep(first.state.wheel, pixels);
    const state = { ...first.state, wheel: step.held };

    if (!step.dir)
        return { state, events: first.events };

    const next = set(state, d, keyAction(rangeOf(d, state), shown(d, state),
        step.dir > 0 ? 'ArrowUp' : 'ArrowDown', fine).value);

    return { state: next.state, events: [...first.events, ...next.events] };
}

/* The knob lost focus. */
export function blur (s, d)
{
    const done = s.act?.kind === 'wheel' ? end(s, d) : still(s);

    return done.state.wheel
        ? { state: { ...done.state, wheel: 0 }, events: done.events } : done;
}
