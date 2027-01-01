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
 * gtkcheck.mjs -- the C++ rules and drawing (gtk/) against rules.js and
 * draw.js: everything cases.json asks, then random questions.
 *
 *   node knob/gtkcheck.mjs path/to/knobanswers [seed]
 */

import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import * as rules from './rules.js';
import { barOps, faderOps, knobOps } from './draw.js';

const cases = JSON.parse(fs.readFileSync(new URL('cases.json', import.meta.url)));
const seed = Number(process.argv[3] ?? Date.now() % 1e9);
const RANDOM = 4000;

/* mulberry32 */
let state = seed;
const random = () =>
{
    state = state + 0x6d2b79f5 | 0;

    let t = Math.imul(state ^ state >>> 15, 1 | state);

    t = t + Math.imul(t ^ t >>> 7, 61 | t) ^ t;
    return ((t ^ t >>> 14) >>> 0) / 2 ** 32;
};
const pick = (list) => list[Math.floor(random() * list.length)];
const upTo = (n) => Math.floor(random() * n);

const asked = [];               /* { kind, line, want, near, or } */
const field = (v) => typeof v === 'boolean' ? Number(v)
    : typeof v === 'number' ? v : encodeURIComponent(v);
const of = (d) => [d.min, d.max, d.step, rules.places(d), d.default, d.travel,
                   Boolean(d.widens), d.unit, d.unitLong];

/* `near' is how far apart two numbers may be; 0 is for what a person sees.
   `or' holds other answers that are right. */
function ask (kind, question, want, near = 0, or = [])
{
    asked.push({ kind, line: [kind, ...question].map(field).join('\t'),
                 want: want.map((v) => v ?? 'none'), near, or });
}

const KEYS = ['ArrowUp', 'ArrowDown', 'PageUp', 'PageDown', 'Home', 'End',
              'Delete'];
const POSITION = 1e-9;
const askPos = (d, v) => ask('pos', [...of(d), v], [rules.posOf(d, v)], POSITION);
const askAt = (d, p) =>
    ask('at', [...of(d), p], [rules.valueAt(d, p)],
        1e-9 * Math.max(1, Math.abs(d.min), Math.abs(d.max)));
const askTurn = (d, p, fine) =>
    ask('turn', [...of(d), p, fine], [rules.turn(d, p, fine)]);
const askKey = (d, v, key, shift) =>
    ask('key', [...of(d), v, key, shift],
        [rules.keyAction(d, v, key, shift).value]);
const askParse = (d, text) => ask('parse', [...of(d), text], [rules.parse(d, text)]);
const askText = (d, v) =>
    ask('text', [...of(d), v], [rules.format(d, v), rules.format(d, v, true)]
        .map(encodeURIComponent));
const askTap = (a, b) =>
    ask('tap', [a, b].flatMap((t) => [t.type === 'touch', t.at, t.x, t.y, t.moved]),
        [Number(rules.isSecondTap(a, b))]);

function askWheel (held, pixels)
{
    const next = rules.wheelStep(held, pixels);

    ask('wheelstep', [held, pixels], [next.held, next.dir], POSITION);
}

function askMarks (d, v)
{
    const m = rules.marks(d, v);

    ask('marks', [...of(d), v], [m.p, m.p0, m.pd, ...m.ticks], POSITION);
}

function askDrag (d, start, { touch = false, up = 0, moves })
{
    const from = (v) =>
    {
        let drag = rules.dragStart(d, v, { x: 0, y: 0, touch, up });

        return moves.map((move) =>
        {
            const next = rules.dragMove(d, drag, move);

            drag = next.drag;
            return next.value;
        });
    };

    /* A value on the very edge between two roundings goes either way by the
       last bit of a cube root, which no two libraries agree on. */
    ask('drag', [...of(d), start, touch, up,
                 ...moves.flatMap((m) => [m.x, m.y, m.fine ?? false])],
        from(start), 0, [1 - 1e-12, 1 + 1e-12].map((by) => from(start * by)));
}

function askActs (d, start, steps)
{
    let now = d;
    let s = rules.newState();
    const question = [];
    const want = [];

    for (const [op, arg] of [['code', start], ...steps])
    {
        let done = { state: s, events: [] };

        if (op === 'min' || op === 'max')
            now = { ...now, [op]: arg };
        else if (op === 'code')
            done = rules.code(s, arg ?? undefined);
        else if (op !== 'range')
            done = rules[op](s, now, arg);
        s = done.state;

        const range = rules.rangeOf(now, s);

        question.push(op, op === 'range' ? '' : arg ?? 'none');
        want.push(rules.shown(now, s), range.min, range.max,
                  done.events.map((e) => e[0]).join('') + '.');
    }
    ask('acts', [...of(d), ...question], want);
}

function askDrawing (shape, spec)
{
    const { p, p0 = 0, pd, ticks = [], locked = false } = spec;
    const ops = shape === 'fader' ? faderOps(spec) : shape === 'bar' ? barOps(spec)
        : knobOps(shape, spec);

    ask('draw', [shape, locked, p, p0, pd, ...ticks], ops.flatMap((o) =>
        [o.op, o.fill ?? 'none', o.stroke ?? 'none', Number(o.round ?? false),
         o.x ?? o.x1, o.y ?? o.y1, o.r ?? 0, o.a0 ?? 0, o.a1 ?? 0, o.x2 ?? 0,
         o.y2 ?? 0, o.w ?? 0]), 2e-4);
}

/* ---- what cases.json asks ---- */

const control = (name) => cases.controls[name];

for (const [name, v, p] of cases.position)
{
    askPos(control(name), v);
    askAt(control(name), p);
}
for (const [name, p, fine] of cases.turn)
    askTurn(control(name), p, fine);
for (const [name, v, key, shift] of cases.keys)
    if (KEYS.includes(key))
        askKey(control(name), v, key, shift);
for (const { control: name, start, ...drag } of cases.drags)
    askDrag(control(name), start, drag);
for (const [held, delta] of cases.wheel)
    askWheel(held, delta);
for (const [name, text] of cases.typed)
    askParse(control(name), text);
for (const [name, v] of cases.text)
    askText(control(name), v);
for (const [name, v] of cases.marks)
    askMarks(control(name), v);
for (const [last, now] of cases.taps)
    if (last !== null)
        askTap(last, now);
for (const { control: name, start, steps } of cases.acts)
    askActs(control(name), start, steps);
for (const { shape, size, spec } of cases.drawings)
    askDrawing(shape ?? size, spec);

/* ---- random ones ---- */

const UNITS = [['', ''], ['ms', 'milliseconds'], ['s', 'seconds'],
               ['Hz', 'hertz'], ['kHz', ''], ['%', 'percent'], ['\u00b5s', '']];

function someControl ()
{
    const [min, max] = pick([[0, 1], [0, 100], [-1, 1], [-24, 24], [20, 20000],
        [0, 5000], [1, 16], [0, 600], [0.1, 0.7], [0, 127], [-100, 0], [5, 5],
        [0, upTo(1e6) / 1000], [-upTo(1000) / 8, 1 + upTo(1000) / 8]]);
    const [unit, unitLong] = pick(UNITS);

    return { min, max, step: random() < 0.3 ? pick([1, 3, 0.25, 0.5, 0.1]) : 0,
             decimals: upTo(8), travel: pick(['even', 'ratio', 'cubed']),
             default: someValue(min, max), widens: random() < 0.3, unit,
             unitLong };
}

/* Halves, quarters and eighths among them, whose roundings are exact ties. */
function someValue (min, max)
{
    const v = min - 0.1 + random() * (max - min + 0.2);

    return pick([v, Math.round(v * 8) / 8, Math.round(v * 64) / 64,
                 Math.round(v), min, max, Number(v.toFixed(3))]);
}

const somePlace = () => pick([random(), random(), upTo(65) / 64, 0, 1, -0.1, 1.1]);
const someNumber = () => pick(['', '-', '+']) +
    pick([String(upTo(3000)), `${upTo(20)}.${upTo(2000)}`, `.${upTo(100)}`,
          `${upTo(20)},${upTo(2000)}`, `${upTo(9)}.`, `${upTo(20)}.${upTo(8) * 125}`,
          '', '.', '0,125', '007', '1.2.3', '0x10', '1e3']);
const someText = () => pick(['', ' ', '\u00a0']) + someNumber() +
    pick(['', ' ']) + pick(['', '', 'k', 'K', 'khz', 'Hz', 'ms', 's', ' S', '%',
                            '\u00b5S', '\u00b5s ', 'hertz', 'inf', 'mm']);

for (let i = 0; i < RANDOM; i++)
{
    const d = someControl();
    const v = someValue(d.min, d.max);
    const within = rules.clamp(v, d.min, d.max);

    askPos(d, v);
    askAt(d, somePlace());
    askTurn(d, somePlace(), random() < 0.5);
    askKey(d, within, pick(KEYS), random() < 0.5);
    askParse(d, someText());
    askText(d, v);
    askMarks(d, v);
    askWheel(upTo(80) - 40, upTo(240) - 120);
    askTap({ type: pick(['touch', 'mouse']), at: 0, x: 0, y: 0, moved: random() < 0.2 },
           { type: 'touch', at: upTo(600), x: upTo(40), y: upTo(40), moved: random() < 0.2 });

    const moves = [];
    let x = 0, y = 0;

    for (let n = 1 + upTo(8); n > 0; n--)
    {
        x += upTo(81) - 40;
        y += upTo(121) - 60;
        moves.push({ x, y, fine: random() < 0.2 });
    }
    askDrag(d, within, { touch: random() < 0.5, up: pick([0, 0, 86]), moves });

    const steps = [];

    for (let n = 1 + upTo(12); n > 0; n--)
        steps.push(pick([
            () => ['begin', pick(['drag', 'wheel', 'typing', 'key', 'reset'])],
            () => ['set', someValue(d.min, d.max)],
            () => ['set', someValue(d.min, d.max)],
            () => ['code', random() < 0.2 ? null : someValue(d.min - 5, d.max + 5)],
            () => ['lock', random() < 0.4],
            () => ['wheel', upTo(161) - 80],
            () => ['undo', null], () => ['end', null], () => ['blur', null]])());
    askActs(d, random() < 0.5 ? null : v, steps);

    const p0 = pick([0, 0.5]);

    askDrawing(pick(['l', 'm', 's', 'fader', 'bar']),
               { p: pick([random(), 0, 1, p0]), p0, pd: random(),
                 ticks: pick([[], [0, 0.5, 1]]), locked: random() < 0.3 });
}

/* ---- the answers ---- */

const run = spawnSync(process.argv[2],
                      { input: asked.map((a) => a.line).join('\n') + '\n',
                        encoding: 'utf8', maxBuffer: 2 ** 28 });

if (run.status !== 0)
{
    process.stdout.write(`FAIL  ${process.argv[2]}: ${run.error ?? run.stderr}\n`);
    process.exit(1);
}

const answers = run.stdout.split(/\r?\n/).slice(0, -1);
const wrong = new Map();
const same = (want, got, near) => typeof want === 'number' && got !== ''
    ? Math.abs(Number(got) - want) <= near : String(want) === got;

asked.forEach(({ kind, line, want, near, or }, i) =>
{
    const got = answers[i]?.split('\t') ?? [];

    if (got.length !== want.length ||
        !want.every((w, k) => same(w, got[k], near) ||
                             or.some((o) => same(o[k], got[k], near))))
        wrong.set(kind, [...wrong.get(kind) ?? [],
                         `${line}\n      js  ${want}\n      c++ ${got}`]);
});
for (const kind of new Set(asked.map((a) => a.kind)))
{
    const n = asked.filter((a) => a.kind === kind).length;
    const bad = wrong.get(kind) ?? [];

    process.stdout.write(bad.length === 0 ? `ok    ${kind} (${n})\n`
        : `FAIL  ${kind}: ${bad.length} of ${n}\n      ` +
          `${bad.slice(0, 3).join('\n      ').slice(0, 2500)}\n`);
}
process.stdout.write(`seed ${seed}\n`);
process.exitCode = wrong.size > 0 || answers.length !== asked.length ? 1 : 0;
