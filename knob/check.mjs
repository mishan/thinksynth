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
 * check.mjs -- cases.json against rules.js and draw.js, and what must hold
 * for any control.
 *
 *   node knob/check.mjs
 */

import assert from 'node:assert/strict';
import fs from 'node:fs';
import * as rules from './rules.js';
import { barOps, faderOps, knobOps, SIZES } from './draw.js';

const cases = JSON.parse(fs.readFileSync(new URL('cases.json', import.meta.url)));
const control = (name) =>
{
    assert.ok(cases.controls[name], `no control ${name}`);
    return cases.controls[name];
};
let failures = 0;

/* Runs `body' over every item, and says which first did not hold. */
function check (what, items, body)
{
    try
    {
        assert.ok(items.length > 0, 'nothing to check');
        for (const item of items)
            try
            {
                body(item);
            }
            catch (e)
            {
                e.message = `${JSON.stringify(item).slice(0, 200)}\n${e.message}`;
                throw e;
            }
        process.stdout.write(`ok    ${what} (${items.length})\n`);
    }
    catch (e)
    {
        failures++;
        process.stdout.write(`FAIL  ${what}\n      ${e.message.replace(/\n/g, '\n      ')}\n`);
    }
}

const near = (a, b, within = 1e-9) =>
    assert.ok(Math.abs(a - b) <= within, `${a} is not ${b}`);

check('position to value and back', cases.position, ([name, v, p]) =>
{
    near(rules.posOf(control(name), v), p);
    near(rules.valueAt(control(name), p), v, 1e-6);
});

check('where a turn lands', cases.turn, ([name, p, fine, v]) =>
    assert.equal(rules.turn(control(name), p, fine), v));

check('what keys do', cases.keys, ([name, v, key, shift, action]) =>
    assert.deepEqual(rules.keyAction(control(name), v, key, shift), action));

check('drags', cases.drags, ({ control: name, start, touch, up, moves }) =>
{
    const d = control(name);
    let drag = rules.dragStart(d, start, { x: 0, y: 0, touch, up });

    moves.forEach((move, i) =>
    {
        const next = rules.dragMove(d, drag, move);

        drag = next.drag;
        assert.equal(next.value ?? null, move.value, `move ${i}`);
    });
});

check('wheel and touchpad', cases.wheel, ([held, delta, after, dir]) =>
    assert.deepEqual(rules.wheelStep(held, delta), { held: after, dir }));

check('typed text', cases.typed, ([name, text, v]) =>
    assert.equal(rules.parse(control(name), text), v));

check('what leaving the text box means', cases.left, ([name, was, text, v]) =>
    assert.equal(rules.typed(control(name), was, text),
                 v === 'untouched' ? undefined : v));

check('a wheel event in pixels', cases.pixels, ([event, pixels]) =>
    near(rules.wheelPixels(event), pixels));

check('a second tap', cases.taps, ([last, now, is]) =>
    assert.equal(rules.isSecondTap(last, now), is));

check('acts', cases.acts, ({ control: name, start, steps }) =>
{
    let d = control(name);
    let state = rules.code(rules.newState(), start ?? undefined).state;

    steps.forEach(([op, arg, shown, events], i) =>
    {
        let done = { state, events: [] };

        if (op === 'begin')
            done = rules.begin(state, d, arg);
        else if (op === 'set')
            done = rules.set(state, d, arg);
        else if (op === 'code')
            done = rules.code(state, arg);
        else if (op === 'lock')
            done = rules.lock(state, d, arg);
        else if (op === 'wheel')
            done = rules.wheel(state, d, arg);
        else if (op === 'min' || op === 'max')
            d = { ...d, [op]: arg };
        else if (op === 'range')
        {
            const range = rules.rangeOf(d, state);

            assert.deepEqual([range.min, range.max], arg, `step ${i}`);
        }
        else
            done = rules[op](state, d);
        state = done.state;
        assert.deepEqual([rules.shown(d, state), done.events], [shown, events],
                         `step ${i}: ${op} ${arg}`);
    });
});

check('the value as text', cases.text, ([name, v, short, long]) =>
{
    assert.equal(rules.format(control(name), v), short);
    assert.equal(rules.format(control(name), v, true), long);
});

check('where the marks go', cases.marks, ([name, v, p0, pd, ticks]) =>
{
    const m = rules.marks(control(name), v);

    near(m.p0, p0);
    near(m.pd, pd);
    assert.equal(m.ticks.length, ticks);
});

const draw = (shape, size, spec) =>
    shape === 'fader' ? faderOps(spec) : shape === 'bar' ? barOps(spec)
        : knobOps(size, spec);

check('drawings', cases.drawings, ({ shape, size, spec, ops }) =>
{
    const got = draw(shape, size, spec);

    assert.equal(got.length, ops.length, 'number of ops');
    got.forEach((op, i) =>
    {
        assert.deepEqual(Object.keys(op), Object.keys(ops[i]), `op ${i}`);
        for (const [k, v] of Object.entries(op))
            if (typeof v === 'number')
                near(v, ops[i][k], 2e-4);
            else
                assert.equal(v, ops[i][k], `op ${i} ${k}`);
    });
});

/* A grid of controls, and values all along each, typed ones between the
   steps included. */
const grid = [];

for (const [min, max] of [[0, 1], [0, 100], [-1, 1], [-24, 24], [20, 20000],
                          [0, 5000], [1, 16], [0, 600], [0.1, 0.7]])
    for (const step of [0, 1, 3, 0.25])
        for (const decimals of [0, 1, 3])
            for (const travel of ['even', 'ratio', 'cubed'])
            {
                /* Steps finer than what shows, or coarser than the range,
                   describe no control. */
                if (step && (step > max - min ||
                             Number(step.toFixed(decimals)) !== step ||
                             Number(min.toFixed(decimals)) !== min))
                    continue;
                if (Number(min.toFixed(decimals)) !== min ||
                    Number(max.toFixed(decimals)) !== max)
                    continue;
                grid.push({ min, max, step, decimals, travel, unit: '',
                            unitLong: '', default: min });
            }

const PS = [-0.5, 0, 1e-6, 0.001, 0.01, 0.1, 0.25, 0.333, 0.5, 0.501, 0.75,
            0.9, 0.99, 0.999999, 1, 1.5];
const valuesOf = (d) =>
    [...new Set(PS.flatMap((p) =>
    {
        const shown = Number(rules.valueAt(d, p).toFixed(d.decimals));

        return [rules.turn(d, p, false), rules.turn(d, p, true),
                rules.clamp(shown, d.min, d.max)];
    }))];
const KEYS = ['ArrowUp', 'ArrowDown', 'PageUp', 'PageDown'];
const press = (d, v, key, shift) => rules.keyAction(d, v, key, shift).value;
const inRange = (d, v) =>
    assert.ok(v >= d.min && v <= d.max, `${v} is out of range`);

check('every value is in range', grid, (d) =>
{
    for (const p of PS)
        for (const fine of [false, true])
            inRange(d, rules.turn(d, p, fine));
    for (const v of valuesOf(d))
        for (const key of [...KEYS, 'Home', 'End', 'Delete'])
            inRange(d, press(d, v, key, false));
    for (const text of ['-1e9', '-999999', '999999', '0', '7.77'])
    {
        const v = rules.parse(d, text);

        if (v !== null)
            inRange(d, v);
    }
});

check('a key changes the value, its own way, unless at that end', grid, (d) =>
{
    for (const v of valuesOf(d))
        for (const key of KEYS)
            for (const shift of [false, true])
            {
                const next = press(d, v, key, shift);
                const dir = key.endsWith('Up') ? 1 : -1;

                if (v === (dir > 0 ? d.max : d.min))
                    assert.equal(next, v, `${key} at an end from ${v}`);
                else
                    assert.ok((next - v) * dir > 0, `${key} from ${v}: ${next}`);
            }
});

check('a position survives the trip through its value', grid, (d) =>
{
    for (const p of PS)
    {
        const q = rules.clamp(p, 0, 1);

        near(rules.posOf(d, rules.valueAt(d, p)), q, 1e-9);
    }
});

/* The spacing of the values a turn can land on around v. */
const rounding = (d, v, fine) =>
{
    const ten = (x) => x > 0 ? 10 ** Math.floor(Math.log10(x) + 1e-9) : 0;

    return rules.travelOf(d) === 'even'
        ? ten((d.max - d.min) / (fine ? 500 : 60))
        : ten(Math.abs(v)) / (fine ? 1000 : 100);
};

check('up then down comes back within one step', grid, (d) =>
{
    for (const v of valuesOf(d))
        for (const shift of [false, true])
        {
            const up = press(d, v, 'ArrowUp', shift);

            /* An end cuts the way up short, and the way back is whole. */
            if (up === d.max)
                continue;

            const back = press(d, up, 'ArrowDown', shift);
            const p = rules.posOf(d, v);
            const by = shift ? 0.001 : 0.01;
            /* One step is the key's own distance here, or what a turn or
               the display rounds to, where that is coarser. */
            const step = d.step || Math.max(10 ** -d.decimals,
                rounding(d, up, shift),
                Math.abs(rules.valueAt(d, p + by) - v),
                Math.abs(v - rules.valueAt(d, p - by)));

            assert.ok(Math.abs(back - v) <= step * (1 + 1e-9),
                      `${v} up ${up} down ${back}, step ${step}`);
        }
});

const drawn = [...Object.keys(SIZES).map((size) => ({ shape: 'knob', size })),
               { shape: 'fader' }, { shape: 'bar' }]
    .flatMap((one) => [false, true].map((locked) => ({ ...one, locked })));

check('only the pointer and the value move', drawn, ({ shape, size, locked }) =>
{
    const still = (p) => draw(shape, size, { p, p0: 0.5, pd: 0.25,
                                         ticks: [0, 0.5, 1], locked })
        .filter((o) => o.part !== 'pointer' && o.part !== 'value');
    const first = still(0);

    if (shape === 'knob')
        assert.equal(first.some((o) => o.part === 'cap'), !locked);
    for (let i = 0; i <= 100; i++)
        assert.deepEqual(still(i / 100), first, `at ${i / 100}`);
});

check('ops use only the named colors and shapes', drawn, ({ shape, size, locked }) =>
{
    const colors = [undefined, 'cap', 'low', 'high', 'edge', 'ink', 'val'];

    for (const o of draw(shape, size, { p: 0.7, pd: 0, ticks: [0, 1], locked }))
    {
        assert.ok(['circle', 'arc', 'line'].includes(o.op), o.op);
        assert.ok(colors.includes(o.fill) && colors.includes(o.stroke),
                  `${o.fill} ${o.stroke}`);
    }
});

process.stdout.write(failures ? `${failures} failed\n` : 'all passed\n');
process.exitCode = failures ? 1 : 0;
