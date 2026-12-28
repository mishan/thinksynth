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

/*
 * live.js -- a page to listen on whose sound is made as it plays: the SDK
 * under a page's own knobs, with two settings to flip between.
 * livepage.mjs puts one together; docs/SDK.md says what page.js exports.
 */

import page from './page.js';
import { createEngine } from './sdk/thinksynth.js';

const GAP_S = 0.7;
/* One voice alone peaks near a quarter of full scale. */
const GAIN = 3;

/* Typed on a phone or not, what a quoted string in a .gen can hold. */
const plainText = (t) => t.replace(/[\u2018\u2019]/g, "'")
    .replace(/["\\#\s]+/g, ' ').trim();

live(page);

function live ({ title, intro = '', texts, groups, piece, start = {} })
{
    const knobs = groups.flatMap((g) => g.knobs);
    const plain = Object.fromEntries(knobs.map((k) => [k.name, k.def]));
    const sets = { A: { ...plain, ...start.A }, B: { ...plain, ...start.B } };
    const root = document.getElementById('live');
    let which = 'A', playing = false, turn = 0, started = 0;
    let engine = null, graphs = null, ready = null;

    const make = (tag, props = {}, ...kids) => {
        const e = Object.assign(document.createElement(tag), props);

        e.append(...kids);
        return e;
    };
    const status = make('p', { id: 'status' });
    status.setAttribute('role', 'status');
    const say = (t) => { status.textContent = t; };

    const pick = make('select', { id: 'pick' },
        ...texts.map((t) => make('option', { value: t, textContent: t })));
    const own = make('textarea', { id: 'own', rows: 2, value: texts[0] });

    pick.onchange = () => { own.value = pick.value; again(); };
    own.onchange = () => again();

    const button = (textContent, onclick, pressed) => {
        const b = make('button', { type: 'button', textContent, onclick });

        if (pressed !== undefined)
            b.setAttribute('aria-pressed', String(pressed));
        return b;
    };
    const press = (b, on) => b.setAttribute('aria-pressed', String(on));

    const play = button('Play', () => (playing ? stop() : run()));
    const loop = button('Loop', () => press(loop, !looping()), true);
    const looping = () => loop.getAttribute('aria-pressed') === 'true';
    const tab = { A: button('Setting A', () => choose('A'), true),
                  B: button('Setting B', () => choose('B'), false) };

    const shown = new Map();
    const text = (k, v) => `${+v.toFixed(3)}${k.unit ? ` ${k.unit}` : ''}`;
    const knobRow = (k) => {
        const id = `k-${k.name}`;
        const input = make('input', { id, type: 'range', min: k.min,
                                      max: k.max, step: k.step });
        const out = make('span');

        input.oninput = () => {
            sets[which][k.name] = +input.value;
            show();
            if (k.now)
                turnNow();
        };
        shown.set(k.name, { k, input, out });
        return make('div', { className: 'knob' },
                    make('label', { htmlFor: id, textContent: k.label }), out,
                    input, ...(k.help ? [make('small', { textContent: k.help })] : []));
    };

    /* Every knob heard at once, as set: only a piece that has started has
       them, and starting one sets them again. */
    const turnNow = () => {
        if (playing && started === turn)
            for (const k of knobs)
                if (k.now)
                    engine.knob(k.name, sets[which][k.name], { now: true });
    };

    const settings = make('pre');
    const copied = () => `${own.value.trim()}\n` + ['A', 'B'].map((n) =>
        `${n}${n === which ? ' (playing)' : ''}: `
        + knobs.map((k) => `${k.name}=${+sets[n][k.name].toFixed(3)}`).join(' ')).join('\n');

    function show ()
    {
        for (const { k, input, out } of shown.values())
        {
            const v = sets[which][k.name];

            input.value = v;
            out.textContent = text(k, v) + (v === k.def ? '' : ' (changed)');
            input.setAttribute('aria-valuetext', text(k, v));
        }
        settings.textContent = copied();
    }

    function choose (n)
    {
        which = n;
        press(tab.A, n === 'A');
        press(tab.B, n === 'B');
        show();
        again();
    }

    const again = () => { show(); if (playing) run(); };

    function stop ()
    {
        turn++;
        playing = false;
        play.textContent = 'Play';
        engine?.stop();
        say('');
    }

    async function setUp ()
    {
        const ctx = new AudioContext({ latencyHint: 'interactive' });

        try
        {
            /* Asked for in the tap itself, or a phone stays silent. */
            ctx.resume();
            say('Loading the synth...');
            const output = new GainNode(ctx, { gain: GAIN });

            output.connect(ctx.destination);
            graphs = await (await fetch('graphs.json')).json();
            engine = await createEngine(ctx, { output, onLog: (m) => console.log(m) });
            engine.on('ahead', (notes) => {
                for (const n of notes)
                    engine.last = Math.max(engine.last ?? 0, n.at + n.duration);
            });
        }
        catch (e)
        {
            ready = null;
            ctx.close();
            throw e;
        }
    }

    async function run ()
    {
        const mine = ++turn;

        playing = true;
        play.textContent = 'Stop';
        try
        {
            await (ready ??= setUp());
            if (mine !== turn)
                return;
            engine.stop();
            const gen = piece(plainText(own.value), sets[which]);
            const ends = /^\s*section\s+end\s*;/m.test(gen);

            await engine.load(gen, { graphs });
            if (mine !== turn)
                return;
            engine.last = 0;
            await engine.start();
            if (mine !== turn)
            {
                if (!playing)
                    engine.stop();
                return;
            }
            started = mine;
            turnNow();
            say(`Playing setting ${which}`);

            /* Composed that far too: on a slow machine no note yet is not
               no note. */
            const watch = setInterval(() => {
                if (mine !== turn)
                    clearInterval(watch);
                else if (engine.ended || (!ends && engine.last > 0 &&
                    Math.min(engine.heard(), engine.written()) >
                    engine.last + GAP_S))
                {
                    clearInterval(watch);
                    looping() ? run() : stop();
                }
            }, 60);
        }
        catch (e)
        {
            if (mine !== turn)
                return;
            stop();
            say(`It did not play: ${e.message}`);
        }
    }

    document.title = title;
    root.append(
        make('h1', { textContent: title }), make('p', { textContent: intro }),
        make('label', { htmlFor: 'pick', textContent: 'Sentence' }), pick,
        make('label', { htmlFor: 'own', textContent: 'Or type your own' }), own,
        make('div', { className: 'bar' }, make('div', { className: 'row' }, play, loop),
             make('div', { className: 'row' }, tab.A, tab.B), status),
        ...groups.flatMap((g) => [make('h2', { textContent: g.title }),
                                  ...g.knobs.map(knobRow)]),
        make('div', { className: 'row' },
             button('Reset this setting', () => {
                 Object.assign(sets[which], plain, start[which]);
                 again();
             })),
        make('h2', { textContent: 'Settings to send back' }), settings,
        make('div', { className: 'row' }, button('Copy settings', async () => {
            try { await navigator.clipboard.writeText(copied()); say('Copied'); }
            catch { getSelection().selectAllChildren(settings); say('Selected: copy it from here'); }
        })));
    show();
}
