#!/usr/bin/env node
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
 * linkpagetest.mjs -- the solo page's Share, and the links it makes opened.
 *
 *   node linkpagetest.mjs [BUILD_DIR]
 *
 * sharecheck.mjs is the encoding's; this is what the page does with one.
 */

import { browser, check, errors, suite, top, url } from './pagesuite.mjs';

import fs from 'node:fs';
import path from 'node:path';

import { holdSynth, pickMode, play, started, stop } from './controls.mjs';
import { decode as decodeShare, encode as encodeShare } from './share.js';

/* A piece that names channels and declares no instrument for any of them,
   so the page has to aim them and offers a menu per channel. */
const AIMED_PIECE = 'fern.gen';

await suite(async () =>
{
    /* A piece as a link: Share, and the page that opens one. */
    {
        const AT = '#share=';
        const linkTo = async (it) => url + AT + await encodeShare(it);
        const stored = 'thinksynth:piece';
        const mine = { name: 'Mine', text: 'name "Mine";\n' };

        /* A page of its own, `address' opened and, unless `start' is
           false, its synth loaded: `begin' then lets it. What Share copies
           is window.copied. */
        const letGo = new Map();
        const visit = async (address, { start = true, context = null,
                                        refuse = false, session = null,
                                        without = [], ...options } = {}) =>
        {
            const ctx = context ?? await browser.newContext(options);
            const pg = await ctx.newPage();

            pg.on('pageerror', (e) => errors.push(e.message));
            await pg.addInitScript(([refuse, key, session, without]) =>
            {
                for (const name of without)
                    delete window[name];

                Object.defineProperty(navigator, 'clipboard', { value: {
                    writeText: async (text) =>
                    {
                        if (refuse)
                            throw new DOMException('no', 'NotAllowedError');

                        window.copied = text;
                    } } });

                if (session !== null)
                    localStorage.setItem(key, JSON.stringify(session));
            }, [refuse, stored, session, without]);

            if (!start)
                letGo.set(pg, await holdSynth(pg));

            await pg.goto(address);
            /* init() has run once the piece menu is wired and, for a
               link, said what it made of it: the synth's loading says
               more over that, unless it is held. */
            await pg.waitForFunction(
                (link) => document.getElementById('range').textContent !== '' &&
                          (!link || /link/i.test(
                              document.getElementById('status').textContent)),
                !start && address.includes(AT), { polling: 100 });

            if (start)
                await begin(pg);

            return pg;
        };
        const settle = (pg) => pg.evaluate(() => window.solo.settled());
        const begin = async (pg) =>
        {
            letGo.get(pg)?.();
            await started(pg);
            await pg.waitForFunction(
                () => !('unstarted' in document.body.dataset), null,
                { timeout: 30000, polling: 100 });
            await settle(pg);
        };
        const choose = async (pg, select, value) =>
        {
            await pg.selectOption(select, value);
            await settle(pg);
        };
        const chooseMode = async (pg, value) =>
        {
            await pickMode(pg, value);
            await settle(pg);
        };
        /* The .gen box's text set, and typed at, which is what tells the
           page it is not what was loaded. */
        const setText = async (pg, text) =>
        {
            await pg.$eval('#gen', (box, v) => { box.value = v; }, text);
            await pg.click('#loadpiece');
            await settle(pg);
        };
        const type = async (pg, text) =>
        {
            await pg.$eval('#gen', (box) => box.focus());
            await pg.keyboard.press('Control+End');
            await pg.keyboard.type(text);
            await settle(pg);
        };
        const share = async (pg) =>
        {
            await settle(pg);
            await pg.evaluate(() => { window.copied = undefined; });

            /* In the menu on a phone. */
            if (await pg.isVisible('#menubutton'))
                await pg.click('#menubutton');

            await pg.click('#share');
            await pg.waitForTimeout(100);
            return pg.evaluate(() => window.copied ?? null);
        };
        const follow = async (pg, it) => pg.evaluate(
            (hash) => { location.hash = hash; }, AT + await encodeShare(it));
        const holds = (pg) => pg.evaluate(() => window.solo.loaded());
        const shareState = (pg) => pg.$eval('#share',
                                            (b) => [b.disabled, b.title]);
        const row = (pg, channel) => pg.$eval(
            `[aria-label="Channel ${channel}"]`, (s) => s.value);
        /* What a graph added to the piece's instrument writes. */
        const editGraph = async (pg) =>
        {
            await pg.evaluate(() =>
            {
                document.getElementById('nodeview').open = true;
            });
            await pg.waitForFunction(() => window.solo.node()?.boxes > 0, null,
                                     { polling: 100 });
            await pg.click('#nodeadd');
            await pg.click('#nodepicklist [data-plugin="osc::simple"]');
            await settle(pg);
        };
        const shipped = async (name) =>
            fs.readFileSync(path.join(top, 'gen', name), 'utf8');
        const read = (link) => decodeShare(link.slice(link.indexOf(AT) +
                                                      AT.length), shipped);
        const statusOf = (pg) => pg.textContent('#status');
        const genOf = (pg) => pg.evaluate(() => window.solo.genText());
        const pieceName = (pg) => pg.$eval(
            '#piece', (m) => m.selectedOptions[0]?.textContent);
        /* The first notes from the top. */
        const notes = async (pg) =>
        {
            await pg.click('#rewind');
            await play(pg);
            await pg.waitForFunction(
                () => window.solo.notes().filter((n) => n.at < 4).length > 0 &&
                      window.solo.transport().now > 5, null,
                { timeout: 30000, polling: 100 });

            const got = await pg.evaluate(() => window.solo.notes()
                .filter((n) => n.at < 4)
                .map((n) => `${n.at.toFixed(4)} ${n.note} ${n.channel}`)
                .sort());

            await stop(pg);
            return got;
        };
        const sound = async (pg, channel) =>
        {
            await choose(pg, '#paramchan', { value: String(channel) });

            return {
                loaded: (await holds(pg))[channel],
                values: await pg.evaluate(() => window.solo.chanParams().rows
                    .map((r) => [r.id, r.value])),
            };
        };

        /* Share, and the link opened by somebody else. */
        for (const [what, mode, set] of [
            ['a sequence with a preset on a track', 'seq', async (pg) =>
            {
                await choose(pg, '#paramchan', { value: '3' });

                const preset = await pg.$eval('#parampatch',
                                              (s) => s.options[1].value);

                await choose(pg, '#parampatch', preset);
                return { channels: [3], voices: { 3: preset } };
            }],
            ['an unseeded shipped piece with a graph chosen', 'piece',
             async (pg) =>
            {
                await chooseMode(pg, 'piece');
                await choose(pg, '#piece', AIMED_PIECE);
                await choose(pg, '[aria-label="Channel 3"]', 'organ0.dsp');
                /* One the piece's sinks do not name, which stays here. */
                await choose(pg, '[aria-label="Channel 1"]', 'organ0.dsp');
                return { channels: [2], voices: { 2: 'organ0.dsp' } };
            }],
        ])
        {
            const from = await visit(url);
            const { channels, voices } = await set(from);
            const link = await share(from);
            const it = link === null ? null : await read(link);
            const to = await visit(url + link.slice(link.indexOf('#')),
                                   { start: false });
            const before = await statusOf(to);

            await begin(to);

            const same = await genOf(to) === await genOf(from);
            const heard = [await notes(from), await notes(to)];
            const sounds = [await sound(from, channels[0]),
                            await sound(to, channels[0])];
            const again = await share(to);
            const label = mode === 'seq' ? null : await pieceName(to);

            /* A shipped piece's link names it. */
            check(link?.startsWith(url.split('?')[0] + AT +
                                   (mode === 'seq' ? '1.' : '2.')) &&
                  (mode === 'seq' || link.length < url.length + 120) &&
                  it.mode === mode && Number.isInteger(it.seed) &&
                  JSON.stringify(it.voices) === JSON.stringify(voices) &&
                  /from a link/.test(before) && same &&
                  await to.$eval('#mode', (m) => m.value) === mode &&
                  heard[0].length > 0 &&
                  JSON.stringify(heard[0]) === JSON.stringify(heard[1]) &&
                  sounds[0].values.length > 0 &&
                  JSON.stringify(sounds[0]) === JSON.stringify(sounds[1]) &&
                  again === link &&
                  (label === null || / \(from a link\)$/.test(label)) &&
                  !to.url().includes('#'),
                  `a link opens as it was shared, ${what}: ` +
                  JSON.stringify({ voices: it?.voices, seed: it?.seed, same,
                                   notes: heard.map((n) => n.length),
                                   heard: JSON.stringify(heard[0]) ===
                                          JSON.stringify(heard[1]),
                                   alike: again === link, label }));
            await from.context().close();
            await to.context().close();
        }

        /* What plays a sequence's tracks is in its text: for Undo, for a
           file, and for the next visit. */
        {
            const pg = await visit(url);
            const TRACK = '#tracks .track:nth-child(4) select.trackpick';
            const now = async () =>
            {
                await settle(pg);

                return { plays: (await holds(pg))[3],
                         menu: await pg.$eval(TRACK, (m) => m.value),
                         text: await genOf(pg) };
            };
            const TITLES = { 'ebass.dsp': 'Electric Bass',
                             'organ0.dsp': 'Organ 0', 'juno.dsp': 'Juno' };
            const on = (it, dsp) => it.plays === TITLES[dsp] &&
                it.menu === dsp &&
                it.text.includes(`instrument track4 { dsp "${dsp}"; };`);
            const said = (it) => `${it.plays} ${it.menu}`;

            const fresh = await now();

            await choose(pg, TRACK, 'organ0.dsp');

            const chosen = await now();

            await pg.click('#undo');

            const undone = await now();

            await pg.click('#redo');

            const redone = await now();

            check(on(fresh, 'ebass.dsp') && on(chosen, 'organ0.dsp') &&
                  undone.text === fresh.text && on(undone, 'ebass.dsp') &&
                  redone.text === chosen.text && on(redone, 'organ0.dsp'),
                  'a track\'s instrument is written into the sequence, and ' +
                  'Undo and Redo change it: ' +
                  [fresh, chosen, undone, redone].map(said).join(', '));

            /* While it plays, without a stop. */
            await play(pg);
            await pg.waitForFunction(() => window.solo.transport().now > 1,
                                     null, { timeout: 30000, polling: 100 });

            const before = await pg.evaluate(() => window.solo.transport());

            await choose(pg, TRACK, 'juno.dsp');
            await pg.waitForFunction(
                () => window.solo.loaded()[3] === 'Juno',
                null, { timeout: 15000, polling: 100 }).catch(() => {});

            const live = await now();
            const running = await pg.waitForFunction(
                (at) => window.solo.transport().now > at, before.now + 0.5,
                { timeout: 15000, polling: 100 })
                .then(() => true, () => false);
            const after = await pg.evaluate(() => window.solo.transport());

            await stop(pg);
            check(on(live, 'juno.dsp') && running,
                  `and one chosen while it plays goes on: ${said(live)}, ` +
                  `${before.now} s then ${after.now} s`);

            /* The next visit, which begins where this one stopped. */
            await pg.waitForTimeout(1500);
            await pg.reload();
            await begin(pg);

            const again = await now();

            check(again.text === live.text && on(again, 'juno.dsp'),
                  `a reload keeps the sequence: ${said(again)}`);

            await pg.click('#newsequence');

            const blank = await now();

            await pg.click('#undo');

            const back = await now();

            check(blank.text === fresh.text && on(blank, 'ebass.dsp') &&
                  back.text === live.text && on(back, 'juno.dsp'),
                  'New starts a sequence over, and Undo brings the last one ' +
                  `back: ${said(blank)}, ${said(back)}`);

            /* A saved one is opened as a sequence from any mode. */
            await pg.click('#newsequence');
            await settle(pg);
            await chooseMode(pg, 'piece');
            await pg.setInputFiles('#openfile', {
                name: 'mine.gen', mimeType: 'text/plain',
                buffer: Buffer.from(live.text) });
            await pg.waitForFunction(
                () => document.getElementById('mode').value === 'seq', null,
                { timeout: 15000 }).catch(() => {});

            const opened = await now();

            check(opened.text === live.text && on(opened, 'juno.dsp') &&
                  await pg.$eval('#mode', (m) => m.value) === 'seq',
                  `a saved sequence opens as one: ${said(opened)}`);

            /* And one with something written above its first line. */
            const noted = '# mine\n' + live.text;

            await chooseMode(pg, 'piece');
            await pg.setInputFiles('#openfile', {
                name: 'noted.gen', mimeType: 'text/plain',
                buffer: Buffer.from(noted) });
            await pg.waitForFunction(
                () => window.solo.genText().startsWith('# mine'), null,
                { timeout: 15000 }).catch(() => {});
            await settle(pg);

            const notedIn = await pg.$eval('#mode', (m) => m.value);

            check(notedIn === 'seq' && await genOf(pg) === noted,
                  `and so does one with a note above it: ${notedIn}`);

            /* A pick changes its own track and leaves the rest as set. */
            const knob = async (channel, value) =>
            {
                const box = pg.locator('#params [data-row="bar"] .value');

                await choose(pg, '#paramchan', { value: String(channel) });
                await pg.locator('[name="paramsas"][value="list"]')
                    .evaluate((r) => r.click());
                await settle(pg);

                if (value !== undefined)
                {
                    await box.fill(value);
                    await box.dispatchEvent('change');
                    await settle(pg);
                }

                await pg.evaluate(() => window.solo.pollChanParams());
                return box.inputValue();
            };
            const home = () => pg.evaluate(() => Number(
                window.solo.chanParams().rows.find((r) => r.id === 'bar')
                    .home.toFixed(4)));
            const knobSet = await knob(4, '0.62');

            await pg.$eval(TRACK, (menu) =>
            {
                for (const dsp of ['organ0.dsp', 'ebass.dsp'])
                {
                    menu.value = dsp;
                    menu.dispatchEvent(new Event('change'));
                }
            });

            const picked = await now();
            const knobAfter = await knob(4);
            const homeAfter = await home();

            check(knobSet === '0.62' && knobAfter === '0.62' &&
                  on(picked, 'ebass.dsp'),
                  'two picks in a row end on the second, and leave another ' +
                  `track's knob: ${said(picked)}, ${knobAfter}`);

            /* What else an instrument says is heard. */
            await setText(pg, picked.text.replace('dsp "rhodes.dsp";',
                                                  'dsp "rhodes.dsp"; ' +
                                                  'bar = 0.81;'));

            const written = await knob(4);
            const homeWritten = await home();

            check(written === '0.81' && homeAfter === 0.35 &&
                  homeWritten === 0.81,
                  "a value in a track's instrument is played, and is what " +
                  `its knob resets to: ${written}, ${homeAfter} then ${
                      homeWritten}`);

            /* Typed and not loaded is not New's to throw away. */
            await type(pg, '\n# typed');

            const typed = await genOf(pg);

            await pg.click('#newsequence');
            await settle(pg);
            check(typed.endsWith('# typed') && await genOf(pg) === typed,
                  `New leaves text not loaded yet: ${await statusOf(pg)}`);

            /* A text whose tracks name channels, back under a live Undo. */
            const old = fresh.text.replace(/^instrument .*\n\n?/gm, '')
                .replace(/instrument = track(\d)/g, 'channel = $1');

            await setText(pg, old);

            const oldOn = (await holds(pg)).slice(0, 5).join();

            await pg.click('#newsequence');
            await settle(pg);
            await play(pg);
            await pg.waitForFunction(() => window.solo.transport().now > 0.5,
                                     null, { polling: 100 });
            await pg.click('#undo');
            await settle(pg);
            await pg.waitForTimeout(1000);

            const oldBack = (await holds(pg)).slice(0, 5).join();

            await stop(pg);
            check(!/^instrument/m.test(old) && await genOf(pg) === old && oldOn === oldBack &&
                  !/^,|,,|,$/.test(oldBack),
                  'an older sequence is played as it was, and after an ' +
                  `Undo to it while playing: ${oldOn}; ${oldBack}`);

            /* What was put on the one before is not on a new one. */
            await pg.click('#newsequence');
            await choose(pg, '#paramchan', { value: '3' });

            const dressing = async () => ({
                menu: await pg.$eval('#parampatch', (m) => m.value),
                scale: (await pg.evaluate(
                    () => window.solo.tuningOf(3))).scale,
                file: await pg.evaluate(() => window.solo.patchText(3)) });
            const preset = await pg.$eval('#parampatch',
                                          (m) => m.options[1].value);

            await choose(pg, '#parampatch', preset);

            const chooser = pg.waitForEvent('filechooser');

            await pg.click('#tuningnow');
            await pg.click('#tuningscl');
            await (await chooser).setFiles({
                name: 'half.scl', mimeType: 'text/plain',
                buffer: Buffer.from('half\n2\n150.0\n2/1\n') });
            await pg.waitForFunction(
                () => /half/.test(
                    document.getElementById('tuningnow').textContent), null,
                { timeout: 15000 });

            const dressed = await dressing();

            await pg.click('#newsequence');
            await settle(pg);
            await choose(pg, '#paramchan', { value: '3' });

            const bared = await dressing();

            check(dressed.menu === preset && dressed.scale !== '' &&
                  dressed.file !== '' &&
                  Object.values(bared).every((v) => v === ''),
                  'New leaves the last one\'s preset, tuning and patch ' +
                  `file behind: ${JSON.stringify([dressed.menu, bared])}`);
            await pg.context().close();
        }

        /* A link's preset, while the other patches are still on their way. */
        {
            const preset = 'bass/ElectricBass.patch';
            const from = await visit(url);
            const text = await genOf(from);

            await from.context().close();

            const ctx = await browser.newContext({ serviceWorkers: 'block' });
            const held = [];

            /* The synth's loading itself waits for the defaults, so what it
               asks for goes through. */
            await ctx.route('**/*.patch', async (r) =>
            {
                if (r.request().url().endsWith(preset) ||
                    await r.request().frame().evaluate(
                        () => 'unstarted' in document.body.dataset))
                    await r.continue();
                else
                    held.push(r);
            });

            const pg = await visit(await linkTo({ mode: 'seq', text,
                                                  voices: { 3: preset } }),
                                   { context: ctx });
            const file = await pg.evaluate(() => window.solo.patchText(3));

            check(held.length > 0 && /title Electric Bass/.test(file),
                  'a link\'s preset is played before the other patches are ' +
                  `read: ${held.length} held, ${file.length} bytes`);
            await Promise.all(held.map((r) => r.abort()));
            await ctx.close();
        }

        /* Somebody else's sequence, changed: not in place of one's own. */
        {
            const TRACK = '#tracks .track:nth-child(4) select.trackpick';
            const pg = await visit(url);

            await choose(pg, TRACK, 'organ0.dsp');

            const own = await genOf(pg);

            await pg.waitForTimeout(1500);
            pg.on('dialog', (d) => d.accept().catch(() => {}));
            await follow(pg, { mode: 'seq', voices: {}, text:
                own.replace('organ0.dsp', 'juno.dsp') });
            await pg.waitForFunction(
                (menu) => document.querySelector(menu)?.value === 'juno.dsp',
                TRACK, { timeout: 15000, polling: 100 });
            await settle(pg);
            await choose(pg, TRACK, 'rhodes.dsp');

            const said = await statusOf(pg);

            await pg.waitForTimeout(1500);

            const kept = await pg.evaluate(() => JSON.parse(
                localStorage.getItem('thinksynth:sequence')).text);

            /* And New after it, whose Undo is the visitor's own. */
            await pg.click('#newsequence');
            await settle(pg);
            await pg.click('#undo');

            await settle(pg);
            const undone = await genOf(pg);

            await pg.waitForTimeout(1500);
            await pg.reload();
            await begin(pg);

            check(kept === own && undone === own && /^Press Save to keep this sequence/.test(said) &&
                  await genOf(pg) === own,
                  'a sequence from a link, changed, says how to keep it and ' +
                  `leaves the visitor's own for the next visit: ${said} ` +
                  `${kept === own} ${undone === own}`);
            await pg.context().close();
        }

        const theirs = { mode: 'piece', voices: {}, text:
            'name "Theirs";\ntempo 120;\n' +
            'instrument org { dsp "organ0.dsp"; };\n' +
            'chain a { stage s gen::eno_line { period = 0.1 s; ' +
            'hold = 0.05 s; }; sink { instrument = org; }; };\n' };

        /* A file that is no piece leaves the one there was. */
        {
            const pg = await visit(url);

            await chooseMode(pg, 'piece');

            const was = await genOf(pg);
            const said = [];

            for (const [name, bytes] of [
                ['cat.png', Buffer.from([0x89, 0x50, 0x4e, 0x47, 0, 1, 2])],
                ['notes.txt', Buffer.from('chain mail, 2 m\n')]])
            {
                await pg.setInputFiles('#openfile', {
                    name, mimeType: 'text/plain', buffer: bytes });
                await pg.waitForFunction(
                    (n) => document.getElementById('status').textContent
                        .startsWith(n), name, { timeout: 5000 })
                    .catch(() => {});
                await settle(pg);
                said.push(await statusOf(pg));
            }

            check(await genOf(pg) === was &&
                  said.every((s) => / is not a piece/.test(s)),
                  `a file that is no piece is not opened: ${said.join(' ')}`);
            await pg.context().close();
        }

        /* The canvases take the page's theme, and change with it while
           it is open. */
        {
            const pg = await visit(url, {
                colorScheme: 'light', viewport: { width: 1300, height: 900 } });

            await chooseMode(pg, 'piece');
            await setText(pg,
                'name "Theme";\ninstrument org { dsp "organ0.dsp"; };\n' +
                'chain t1 { stage s gen::grid { notes = "C4"; steps = 4; ' +
                'rows = 1; cells = "x..."; period = 0.25 beats; }; ' +
                'sink { instrument = org; }; };\n');
            await pg.evaluate(() =>
            {
                document.getElementById('nodeview').open = true;
            });

            /* How much of what is seen is light, and how much dark: each
               pixel over whatever is behind the canvas. */
            const shades = (selector) => pg.$eval(selector, (c) =>
            {
                const rgba = (e) =>
                    getComputedStyle(e).backgroundColor.match(/[\d.]+/g)
                        .map(Number);
                let e = c;

                while (rgba(e)[3] === 0 && e.parentElement !== null)
                    e = e.parentElement;

                const under = rgba(e);
                const d = c.getContext('2d')
                    .getImageData(0, 0, c.width, c.height).data;
                let light = 0, dark = 0;

                for (let i = 0; i < d.length; i += 4)
                {
                    const a = d[i + 3] / 255;
                    const [r, g, b] = [0, 1, 2].map((k) =>
                        d[i + k] * a + under[k] * (1 - a));
                    const y = 0.2126 * r + 0.7152 * g + 0.0722 * b;

                    light += y > 200;
                    dark += y < 60;
                }

                return { light: light * 4 / d.length,
                         dark: dark * 4 / d.length };
            });

            for (const scheme of ['light', 'dark'])
            {
                await pg.emulateMedia({ colorScheme: scheme });

                const seen = {};

                for (const [what, selector] of [
                    ['composer', '#composer'], ['roll', '#rollcanvas'],
                    ['graph', '#nodecanvas'],
                    ['track', '#tracks .trackgrid']])
                {
                    /* Drawn only while on the screen. */
                    await pg.$eval(selector, (c) =>
                        c.scrollIntoView({ block: 'center' }));

                    for (let k = 0; k < 50; k++)
                    {
                        await pg.waitForTimeout(100);
                        seen[what] = await shades(selector);

                        if (seen[what][scheme] > 0.6)
                            break;
                    }
                }

                check(Object.values(seen).every((s) => s[scheme] > 0.6),
                      `in ${scheme}, the canvases are ${scheme}: ` +
                      Object.entries(seen).map(([what, s]) =>
                          `${what} ${s[scheme].toFixed(2)}`).join(', '));
            }

            await pg.context().close();
        }

        /* A channel wears one color, in the canvases' list and in the
           page's: thirteen tracks, the last back at the first's. */
        {
            const text = 'name "Colors";\n' +
                [...Array(13).keys()].map((c) =>
                    `chain t${c + 1} { stage s gen::grid { notes = "C4"; ` +
                    'steps = 4; rows = 1; cells = "x..."; ' +
                    'period = 0.25 beats; }; ' +
                    `sink { channel = ${c + 1}; }; };\n`).join('');
            const pg = await visit(url, {
                colorScheme: 'dark', viewport: { width: 1300, height: 900 } });

            await setText(pg, text);

            /* Drawn only while they are on the screen. */
            await pg.evaluate(() => scrollTo(0, 0));

            /* The first step's cell in each, on whichever row it is. */
            const read = () => pg.evaluate(() =>
                [...document.querySelectorAll('#tracks .track')].map((row) =>
                {
                    const c = row.querySelector('canvas');
                    const d = c.getContext('2d').getImageData(
                        Math.round(c.width / 8), 0, 1, c.height).data;
                    const lit = [...Array(c.height).keys()].find(
                        (y) => d[y * 4 + 3] === 255) ?? 0;

                    return { cell: `rgb(${[...d.slice(lit * 4, lit * 4 + 3)]
                                 .join(', ')})`,
                             row: getComputedStyle(row).borderLeftColor };
                }));

            for (const scheme of ['light', 'dark'])
            {
                await pg.emulateMedia({ colorScheme: scheme });

                let colors = [];

                for (let k = 0; k < 50 && !(colors.length === 13 &&
                    colors.every((c) => c.cell === c.row)); k++)
                {
                    await pg.waitForTimeout(100);
                    colors = await read();
                }

                check(colors.length === 13 &&
                      colors.every((c) => c.cell === c.row) &&
                      new Set(colors.map((c) => c.row)).size === 12 &&
                      colors[12].row === colors[0].row,
                      'a track\'s cells and its row are its channel\'s ' +
                      `color in ${scheme}: ${JSON.stringify(colors)}`);
            }

            /* What shows the current channel follows it. */
            const shown = () => pg.evaluate(() =>
                ['keychan', 'paramchan', 'params', 'keys'].map((id) =>
                    document.getElementById(id).dataset.color).join());
            const pick = async (c) =>
            {
                await choose(pg, '#paramchan', { value: String(c) });
                return shown();
            };
            const picks = [await pick(4), await pick(12)];

            await chooseMode(pg, 'patch');

            const patch = await pg.evaluate(() =>
                document.getElementById('keys').dataset.color);

            check(picks.join(' ') === '5,5,5,5 1,1,1,1' && patch === '1',
                  'the keys and the controls wear the current channel\'s ' +
                  `color: ${picks.join(' ')}, a patch's ${patch}`);

            const plates = async (colorScheme) =>
            {
                await pg.emulateMedia({ colorScheme });
                return pg.evaluate(() =>
                {
                    const probe = document.createElement('div');

                    probe.append(document.createElement('span'));
                    probe.firstChild.className = 'chan';
                    document.body.append(probe);

                    const light = (rgb) =>
                    {
                        const [r, g, b] = rgb.match(/\d+/g).map((v) =>
                            v / 255 <= 0.04045 ? v / 255 / 12.92
                                : ((v / 255 + 0.055) / 1.055) ** 2.4);

                        return 0.2126 * r + 0.7152 * g + 0.0722 * b;
                    };
                    const worst = Math.min(...[...Array(12).keys()].map((k) =>
                    {
                        probe.dataset.color = k + 1;

                        const s = getComputedStyle(probe.firstChild);

                        return (light(s.color) + 0.05) /
                               (light(s.backgroundColor) + 0.05);
                    }));

                    probe.remove();
                    return worst;
                });
            };
            const contrast = [await plates('light'), await plates('dark')];

            check(contrast.every((c) => c >= 4.5 && c < 21),
                  'a channel\'s number can be read on its color: ' +
                  contrast.map((c) => c.toFixed(1)).join(', '));
            await pg.context().close();
        }

        /* A browser that holds the sound until a press: the page loads
           whole and silent, and the first press is heard. */
        for (const [what, options, act] of [
            ['a tap on a key', { hasTouch: true, isMobile: true,
                                 viewport: { width: 400, height: 800 } },
             (pg) => pg.tap('#keys', { position: { x: 40, y: 90 } })],
            ['a click on a key', {},
             (pg) => pg.click('#keys', { position: { x: 40, y: 90 } })],
            ['a typed key', {}, (pg) => pg.keyboard.press('z')],
            ['Play', {}, (pg) => play(pg)],
        ])
        {
            const ctx = await browser.newContext({ serviceWorkers: 'block',
                                                   ...options });
            const pg = await ctx.newPage();

            pg.on('pageerror', (e) => errors.push(e.message));
            await pg.addInitScript(() =>
            {
                const Real = window.AudioContext;
                const connect = AudioNode.prototype.connect;

                /* Not navigator.userActivation: page.evaluate() counts as a
                   press to that. */
                let pressed = false;

                for (const type of ['pointerdown', 'touchend', 'keydown'])
                    addEventListener(type, (e) =>
                    {
                        if (e.pointerType !== 'touch')
                            pressed = true;
                    }, { capture: true });

                window.AudioContext = class extends Real
                {
                    constructor (o)
                    {
                        super(o);
                        super.suspend();
                        window.heard = { ctx: this, ear: this.createAnalyser(),
                                         peak: 0 };
                    }

                    resume ()
                    {
                        return pressed
                            ? super.resume() : new Promise(() => {});
                    }
                };
                AudioNode.prototype.connect = function (to, ...rest)
                {
                    if (to === window.heard?.ctx.destination)
                        connect.call(this, window.heard.ear);

                    return connect.call(this, to, ...rest);
                };
                setInterval(() =>
                {
                    if (window.heard === undefined)
                        return;

                    const wave = new Float32Array(2048);

                    window.heard.ear.getFloatTimeDomainData(wave);
                    window.heard.peak = Math.max(window.heard.peak,
                                                 ...wave.map(Math.abs));
                }, 20);
            });
            await pg.goto(url.replace('?panes=0', ''));
            await pg.waitForFunction(
                () => !document.getElementById('loadpiece').disabled,
                null, { timeout: 60000, polling: 100 });
            await settle(pg);
            await pg.waitForFunction(() => window.solo.tracks().length > 0,
                                     null, { timeout: 5000, polling: 100 })
                .catch(() => {});

            const before = await pg.evaluate(() => ({
                state: window.heard.ctx.state, at: window.heard.ctx.currentTime,
                tracks: window.solo.tracks().length,
                params: document.querySelectorAll('#params [data-row]').length,
            }));

            /* A phone has the keys behind a tab. */
            await pg.evaluate(() => window.solo.pane('present', 'keyboard',
                                                     { focus: false }));
            await act(pg);
            await pg.waitForFunction(() => window.heard.peak > 0.01, null,
                                     { timeout: 5000, polling: 50 })
                .catch(() => {});

            const peak = await pg.evaluate(() => window.heard.peak);

            check(before.state === 'suspended' && before.at === 0 &&
                  before.tracks === 5 && before.params > 0 && peak > 0.01,
                  `with the sound held, the page loads and ${what} is ` +
                  `heard: ${JSON.stringify({ ...before, peak })}`);
            await ctx.close();
        }

        /* Try again where the browser has no name for the system's accent. */
        {
            const ctx = await browser.newContext({ serviceWorkers: 'block' });
            const pg = await ctx.newPage();

            await pg.route('**/style.css', async (r) =>
            {
                const got = await r.fetch();

                await r.fulfill({ response: got, body: (await got.text())
                    .replaceAll('AccentColor', 'NoSuchColor') });
            });
            await pg.goto(url);

            const ratio = await pg.$eval('#retry', (b) =>
            {
                const cx = new OffscreenCanvas(1, 1).getContext('2d');
                const light = (color) =>
                {
                    cx.fillStyle = color;
                    cx.fillRect(0, 0, 1, 1);

                    const [r, g, bl] = [...cx.getImageData(0, 0, 1, 1).data]
                        .map((v) => (v / 255 <= 0.04045 ? v / 255 / 12.92
                            : ((v / 255 + 0.055) / 1.055) ** 2.4));

                    return 0.2126 * r + 0.7152 * g + 0.0722 * bl;
                };
                const css = getComputedStyle(b);
                const [x, y] = [light(css.color), light(css.backgroundColor)]
                    .sort((a, c) => c - a);

                return (x + 0.05) / (y + 0.05);
            });

            check(ratio >= 4.5,
                  'Try again can be read where the system\'s accent has no name: ' +
                  `${ratio.toFixed(2)}:1`);
            await ctx.close();
        }

        /* A shipped piece changed here: still a short link, naming it, and
           the same text at the other end. */
        {
            const from = await visit(url);

            await chooseMode(from, 'piece');
            await choose(from, '#piece', 'ebb.gen');
            const [first, ...rest] = (await genOf(from)).split('\n');

            await setText(from, [first, '# changed here', ...rest,
                                 '# and here\n'].join('\n'));

            const link = await share(from);
            const to = await visit(link);
            const same = await genOf(to) === await genOf(from);
            const again = await share(to);

            check(link?.includes(AT + '2.') && link.length < url.length + 150 &&
                  same && again === link,
                  'a shipped piece changed here goes as its changes: ' +
                  JSON.stringify({ length: link?.length, same,
                                   alike: again === link }));
            await from.context().close();
            await to.context().close();
        }

        /* The last session: kept until the piece is changed. */
        {
            const pg = await visit(await linkTo(theirs),
                                   { start: false, session: mine });
            const held = pg.url().includes(AT);

            await begin(pg);
            await pg.waitForTimeout(1500);

            const kept = () => pg.evaluate(
                (key) => JSON.parse(localStorage.getItem(key)), stored);
            const after = await kept();
            const dropped = !pg.url().includes('#');

            await setText(pg, theirs.text + '# mine now\n');
            await pg.waitForTimeout(1500);

            const edited = await kept();

            await pg.click('#undo');
            await settle(pg);
            await pg.waitForTimeout(1500);

            const undone = await kept();

            check(held && dropped && after.text === mine.text &&
                  edited.text === theirs.text + '# mine now\n' &&
                  edited.name === 'Theirs (from a link)' &&
                  undone.text === theirs.text,
                  'a link leaves the last session alone until its piece is ' +
                  'changed, and keeps what Undo goes back to: ' +
                  JSON.stringify({ held, dropped, after: after.name,
                                   edited: edited.name,
                                   undone: undone.text === theirs.text }));
            await pg.context().close();
        }

        /* And nor does the piece the other mode had, on the way to it. */
        {
            const pg = await visit(url, { session: mine });

            await chooseMode(pg, 'piece');
            await chooseMode(pg, 'seq');
            await follow(pg, theirs);
            await settle(pg);
            await pg.waitForTimeout(1500);

            const took = await genOf(pg) === theirs.text;
            const kept = await pg.evaluate(
                (key) => JSON.parse(localStorage.getItem(key)).name, stored);

            check(took && kept === 'Mine',
                  'a link followed from the sequence leaves the last ' +
                  `session alone: ${JSON.stringify({ took, kept })}`);
            await pg.context().close();
        }

        /* Nor a first link's piece, on the way to a second. */
        {
            const pg = await visit(await linkTo(theirs),
                                   { start: false, session: mine });

            await chooseMode(pg, 'seq');
            await begin(pg);
            await follow(pg, { ...theirs,
                               text: theirs.text.replace('Theirs', 'Second') });
            await settle(pg);
            await pg.waitForTimeout(1500);

            const name = await pieceName(pg);
            const kept = await pg.evaluate(
                (key) => JSON.parse(localStorage.getItem(key)).name, stored);

            check(name === 'Second (from a link)' && kept === 'Mine',
                  'a second link does not save the first one\'s piece: ' +
                  JSON.stringify({ name, kept }));
            await pg.context().close();
        }

        /* What is chosen while a link is changing the mode: a piece is kept,
           and the mode is the link's. */
        for (const [what, from, to, choice] of [
            ['a piece', 'seq', 'piece',
             (pg) => pg.selectOption('#piece', 'ebb.gen')],
            ['the mode before', 'piece', 'seq', (pg) => pickMode(pg, 'piece')],
        ])
        {
            const pg = await visit(url);
            const text = to === 'piece' ? theirs.text
                                        : await genOf(pg) + '# theirs\n';

            await chooseMode(pg, 'piece');
            await chooseMode(pg, from);

            const mine = await genOf(pg);

            await pg.evaluate(() => window.solo.holdAim());
            await follow(pg, { ...theirs, mode: to, text });
            await pg.waitForFunction(() => window.solo.aimHeld(), null,
                                     { polling: 100 });
            await choice(pg);
            await pg.evaluate(() => window.solo.releaseAim());
            await settle(pg);

            const took = await genOf(pg) === text;
            const now = [await pg.inputValue('#mode'),
                         await pg.inputValue('#piece')];

            await chooseMode(pg, from);

            const intact = await genOf(pg) === mine;

            check(now[0] === to && intact && !pg.url().includes('#') &&
                  (to === 'piece' ? !took && now[1] === 'ebb.gen' : took),
                  `${what} chosen while a link changes the mode: ` +
                  JSON.stringify({ now, took, intact }));
            await pg.context().close();
        }

        /* A piece chosen while a link waits for something slow. */
        {
            const pg = await visit(url, { start: false,
                                          serviceWorkers: 'block' });
            const held = '**/dsp/organ0.dsp';
            let release;
            const gate = new Promise((go) => { release = go; });

            await chooseMode(pg, 'patch');
            await pg.route(held, async (r) =>
            {
                await gate;
                await r.continue();
            });

            const asked = pg.waitForRequest(held);

            await pg.selectOption('#patch', 'organ0.dsp');
            await asked;
            await follow(pg, theirs);
            await pg.waitForTimeout(100);
            await pickMode(pg, 'piece');
            await pg.selectOption('#piece', 'ebb.gen');
            await pg.waitForFunction(
                () => /name "Ebb"/.test(window.solo.genText()), null,
                { polling: 100 });
            release();
            await begin(pg);

            /* The link lets go once it is read, which settled() is not
               waiting for: the piece chosen since is. */
            await pg.waitForFunction(() => location.hash === '', null,
                                     { timeout: 15000, polling: 100 })
                .catch(() => {});
            await settle(pg);

            const chosen = await pg.inputValue('#piece');
            const ebb = /name "Ebb"/.test(await genOf(pg));

            check(ebb && chosen === 'ebb.gen' && !pg.url().includes('#'),
                  'a piece chosen while a link waits is kept: ' +
                  JSON.stringify({ chosen, ebb }));
            await pg.context().close();
        }

        /* Another piece chosen while the link's is loading. */
        {
            const context = await browser.newContext({
                serviceWorkers: 'block' });
            const held = '**/dsp/ladder.dsp';
            let release;
            const gate = new Promise((go) => { release = go; });

            await context.addInitScript(() =>
            {
                const Real = window.AudioContext;

                window.AudioContext = class extends Real
                {
                    constructor (...args)
                    {
                        super(...args);
                        window.audio = this;
                    }
                };
            });

            const pg = await visit(url, { context });

            await chooseMode(pg, 'piece');
            await pg.route(held, async (r) =>
            {
                await gate;
                await r.continue();
            });

            const asked = pg.waitForRequest(held);

            await follow(pg, { ...theirs, voices: { 0: 'ladder.dsp' }, text:
                theirs.text.replace('instrument = org', 'channel = 1') });
            await asked;
            await pg.selectOption('#piece', 'ebb.gen');
            release();
            await settle(pg);

            const name = await pieceName(pg);
            const audio = await pg.evaluate(() => window.audio.state);

            check(name === 'Ebb' && audio === 'running',
                  'a piece chosen while a link loads plays: ' +
                  JSON.stringify({ name, audio }));
            await pg.context().close();
        }

        /* Off while what would be sent is not what is heard. */
        {
            const pg = await visit(url, { start: false });
            const state = () => pg.$eval('#share',
                                         (b) => [b.disabled, b.title]);
            const unstarted = await state();

            await begin(pg);
            await chooseMode(pg, 'piece');

            const loaded = await state();

            await type(pg, '# typed');

            const typed = await state();

            await pg.click('#loadpiece');
            await settle(pg);

            const reloaded = await state();

            await setText(pg, theirs.text);

            const fresh = await state();

            await editGraph(pg);

            const unkept = await state();

            await pg.click('#nodeundo');
            await settle(pg);

            const undone = await state();

            await editGraph(pg);
            await pg.click('#loadpiece');
            await settle(pg);
            await pg.click('#nodeundo');
            await settle(pg);

            const heard = await state();

            await pg.click('#loadpiece');
            await settle(pg);

            const unheard = await state();

            check(unstarted[0] && !loaded[0] && typed[0] &&
                  /Load the changes/.test(typed[1]) && !reloaded[0] &&
                  !fresh[0] && unkept[0] &&
                  /organ0\.dsp was edited here.*Save the piece, then reload/.test(unkept[1]) &&
                  !undone[0] && heard[0] &&
                  /organ0\.dsp still plays as it was edited/.test(heard[1]) &&
                  !unheard[0],
                  'Share is off before a piece, with text not loaded and ' +
                  `with a graph edited and not kept: ${JSON.stringify(
                      { unstarted, loaded, typed, reloaded, fresh, unkept,
                        undone, heard, unheard })}`);
            await pg.context().close();
        }

        /* A link followed in a page already open. */
        for (const [what, changed, answer] of [
            ['with nothing changed it opens unasked', false, null],
            ['over a changed piece it asks, and no changes nothing', true,
             false],
            ['and yes opens it', true, true],
        ])
        {
            const pg = await visit(url);
            const asked = [];

            pg.on('dialog', (d) =>
            {
                asked.push(d.message());
                return answer ? d.accept() : d.dismiss();
            });
            await chooseMode(pg, 'piece');

            if (changed)
            {
                await setText(pg, await genOf(pg) + '# changed\n');
            }

            const before = [await genOf(pg), await pieceName(pg),
                            await pg.isDisabled('#undo')];

            await pg.evaluate((hash) => { location.hash = hash; },
                              AT + await encodeShare(theirs));
            await settle(pg);

            const after = [await genOf(pg), await pieceName(pg),
                           await pg.isDisabled('#undo')];
            const took = after[0] === theirs.text &&
                         after[1] === 'Theirs (from a link)' && after[2];

            check(asked.length === (changed ? 1 : 0) &&
                  asked.every((q) => /will be lost/.test(q)) &&
                  (answer === false
                       ? JSON.stringify(after) === JSON.stringify(before)
                       : took) &&
                  !pg.url().includes('#'),
                  `a link followed ${what}: ` +
                  JSON.stringify({ asked: asked.length, took,
                                   name: after[1] }));
            await pg.context().close();
        }

        /* A link that will not open. */
        const whole = await encodeShare(theirs);

        for (const [what, data, said] of [
            ['not base64', '1.@@@', /broken/],
            ['cut short', whole.slice(0, -8), /broken/],
            ['from a later version', '3.abcd', /newer thinksynth; reload/],
            ['for a piece the site does not have', await encodeShare(
                theirs, '', { name: 'nowhere.gen', text: theirs.text }),
             /piece this site does not have/],
            ['made from another version of a piece', await encodeShare(
                theirs, '', { name: 'ebb.gen', text: theirs.text }),
             /another version of ebb\.gen/],
        ])
        {
            const pg = await visit(url + AT + data, { start: false });
            const message = await statusOf(pg);

            await begin(pg);

            const still = await pg.waitForFunction(
                (m) => window.solo.node() !== null &&
                       document.getElementById('status').textContent === m,
                message, { timeout: 15000, polling: 100 })
                .then(() => true, () => false);
            const mode = await pg.$eval('#mode', (m) => m.value);
            const usual = mode === 'seq' &&
                          (await genOf(pg)).startsWith('# A sequence') &&
                          await pg.isEnabled('#play');

            check(said.test(message) && still && usual &&
                  pg.url().endsWith(data),
                  `a link ${what} says so, before the synth loads and ` +
                  `after, and the page opens as usual: ${message}`);
            await pg.context().close();
        }

        /* What a stranger wrote is shown, not run, and names only what the
           site has. */
        {
            const markup = '<img src=x onerror=window.pwned=1>';
            const asked = [];
            const context = await browser.newContext();

            context.on('request', (r) => asked.push(r.url()));

            const pg = await visit(await linkTo({
                mode: 'piece',
                text: theirs.text.replace('Theirs', markup) +
                      'chain b { stage s gen::eno_line { period = 0.1 s; ' +
                      'hold = 0.05 s; }; sink { channel = 2; }; };\n',
                voices: { 1: '../nowhere.dsp', 0: 'sampled_drums.dsp' },
            }), { context });
            const name = await pieceName(pg);
            const images = await pg.$$eval('#piece img, #status img',
                                           (i) => i.length);
            const ran = await pg.evaluate(() => window.pwned === 1);
            const message = await statusOf(pg);
            const loaded = await pg.evaluate(() => window.solo.loaded());
            const log = await pg.textContent('#log');

            check(name === `${markup} (from a link)` && images === 0 && !ran &&
                  /not everything it asked for/.test(message) &&
                  /channel 2: no instrument called \.\.\/nowhere\.dsp/
                      .test(log) &&
                  loaded[1] !== '' && /organ/i.test(loaded[0]) &&
                  !asked.some((u) => u.includes('nowhere')),
                  'a link\'s markup is text, its unknown instrument is the ' +
                  'default and said, and its piece keeps its own: ' +
                  JSON.stringify({ name, images, ran, message, loaded }));
            await context.close();
        }

        /* The visitor's own instruments stay theirs. */
        {
            const pg = await visit(url);
            const rows = () => Promise.all([3, 4].map((c) =>
                pg.$eval(`[aria-label="Channel ${c}"]`, (s) => s.value)));
            const third = async () => (await holds(pg))[2];

            await chooseMode(pg, 'piece');
            await choose(pg, '#piece', AIMED_PIECE);
            await choose(pg, '[aria-label="Channel 3"]', 'organ0.dsp');
            await choose(pg, '[aria-label="Channel 4"]', 'organ0.dsp');

            const fern = await genOf(pg);

            await pg.evaluate((hash) => { location.hash = hash; },
                              AT + await encodeShare({
                                  mode: 'piece', text: fern + '# theirs\n',
                                  voices: { 2: 'ladder.dsp' } }));
            await settle(pg);

            const there = (await rows())[0];
            const playing = await third();

            await choose(pg, '[aria-label="Channel 4"]', 'ladder.dsp');
            const sent = (await read(await share(pg))).voices;

            await chooseMode(pg, 'seq');

            const away = await third();

            await chooseMode(pg, 'piece');

            const back = await rows();

            await choose(pg, '#piece', 'ebb.gen');
            await choose(pg, '#piece', AIMED_PIECE);

            const left = await rows();

            check(there === 'ladder.dsp' &&
                  JSON.stringify(back) === '["ladder.dsp","ladder.dsp"]' &&
                  away !== playing &&
                  JSON.stringify(sent) ===
                      '{"2":"ladder.dsp","3":"ladder.dsp"}' &&
                  JSON.stringify(left) === '["organ0.dsp","organ0.dsp"]',
                  'a link plays its own instruments and what is chosen ' +
                  'there, and leaving it gives back the visitor\'s: ' +
                  JSON.stringify({ there, playing, sent, away, back, left }));
            await pg.context().close();
        }

        /* Where the link goes when it cannot be copied, or is too long. */
        {
            const pg = await visit(url, { refuse: true });

            await chooseMode(pg, 'piece');
            await share(pg);

            const told = await statusOf(pg);
            const field = await pg.$eval('#sharelink', (f) =>
                [f.hidden, f.value.includes('#share=2.'),
                 f.selectionEnd - f.selectionStart === f.value.length]);

            let state = 7;
            const noise = Array.from({ length: 60000 }, () =>
                String.fromCharCode(
                    97 + (state = (state * 48271) % 2147483647) % 26))
                .join('');

            await setText(pg, await genOf(pg) + `# ${noise}\n`);

            const stale = await pg.$eval('#sharelink', (f) => f.hidden);

            await share(pg);

            const message = await statusOf(pg);

            check(told === 'Copy the link from the box.' &&
                  !field[0] && field[1] && field[2] && stale &&
                  /too long for a link; use Save/.test(message),
                  'a link that cannot be copied is selected in a field, and ' +
                  `one too long says to Save: ${JSON.stringify(
                      { field, stale, message })}`);
            await pg.context().close();
        }

        /* A phone's share sheet, dismissed or not. */
        {
            const pg = await visit(`${url}&phone=1`, {
                viewport: { width: 400, height: 800 }, hasTouch: true,
                isMobile: true });

            await chooseMode(pg, 'piece');
            await pg.evaluate(() =>
            {
                navigator.share = async (data) =>
                {
                    window.sheet = data.url;

                    throw new DOMException('dismissed', 'AbortError');
                };
            });

            const was = await statusOf(pg);
            const copied = await share(pg);
            const sheet = await pg.evaluate(() => window.sheet ?? '');

            check(sheet.includes('#share=2.') && copied === null &&
                  await statusOf(pg) === was,
                  'on a phone Share opens the sheet, and dismissing it says ' +
                  'nothing');
            await pg.context().close();
        }

        /* A link over text that was typed and never loaded. */
        for (const [what, started, typed, away, picked] of [
            ['before the synth, over a box typed in', false, true, false],
            ['before the synth, over a box left alone', false, false, false],
            ['before the synth, over a piece just chosen', false, false, false,
             true],
            ['over text typed in the other mode', true, true, true],
            ['after a look at the other mode', true, false, true],
        ])
        {
            const pg = await visit(url, { start: started });
            let asked = 0;

            pg.on('dialog', (d) =>
            {
                asked++;
                return d.dismiss();
            });
            await chooseMode(pg, 'piece');

            if (typed)
                await type(pg, '# typed');
            else if (picked)
                await choose(pg, '#piece', 'airports.gen');

            const before = await genOf(pg);

            if (away)
                await chooseMode(pg, 'seq');

            await follow(pg, theirs);

            if (started)
                await settle(pg);
            else
                await begin(pg);

            if (away && asked > 0)
                await chooseMode(pg, 'piece');

            const after = await genOf(pg);

            check(asked === (typed ? 1 : 0) &&
                  after === (typed ? before : theirs.text),
                  `a link ${what} ${typed ? 'asks' : 'opens unasked'}: ` +
                  JSON.stringify({ asked, kept: after === before }));
            await pg.context().close();
        }

        /* A second link while the first is loading. */
        for (const [what, data] of [
            ['is opened', await encodeShare({
                ...theirs, text: theirs.text.replace('Theirs', 'Second') })],
            ['that will not open stays in the address', '3.abcd'],
        ])
        {
            const pg = await visit(url);

            await chooseMode(pg, 'piece');
            await pg.evaluate(() => window.solo.holdAim());
            await follow(pg, theirs);
            await pg.waitForFunction(() => window.solo.aimHeld(), null,
                                     { polling: 100 });
            await pg.evaluate((hash) => { location.hash = hash; }, AT + data);
            await pg.evaluate(() => window.solo.releaseAim());
            await settle(pg);

            const name = await pieceName(pg);
            const left = new URL(pg.url()).hash;

            check(data === '3.abcd'
                      ? name === 'Theirs (from a link)' && left === AT + data
                      : name === 'Second (from a link)' && left === '',
                  `a second link ${what}: ` +
                  JSON.stringify({ name, left: left.slice(0, 20) }));
            await pg.context().close();
        }

        /* The link's mode says how it opens, and the mark has to agree. */
        {
            const from = await visit(url);
            const written = await genOf(from);

            for (const [what, mode, text, opens] of [
                ['a sequence\'s text sent as a piece', 'piece', written,
                 'piece'],
                ['a piece sent as a sequence', 'seq', theirs.text, 'piece'],
            ])
            {
                const pg = await visit(await linkTo({ mode, text,
                                                      voices: {} }));
                const got = await pg.$eval('#mode', (m) => m.value);

                check(got === opens && await genOf(pg) === text,
                      `${what} opens as a ${opens}: ${got}`);
                await pg.context().close();
            }

            for (const [what, set] of [
                ['a text the sequence\'s mode holds without the mark',
                 async () => setText(from,
                                     written.slice(written.indexOf('\n')))],
                ['a marked text held as a piece', async () =>
                {
                    await chooseMode(from, 'piece');
                    await setText(from, written);
                }],
            ])
            {
                await set();

                const link = await share(from);
                const sent = await read(link);
                const to = await visit(link);
                const heard = [(await holds(from)).slice(0, 5),
                               (await holds(to)).slice(0, 5)];

                check(sent.mode === 'piece' &&
                      await to.$eval('#mode', (m) => m.value) === 'piece' &&
                      JSON.stringify(heard[0]) === JSON.stringify(heard[1]),
                      `${what} is sent and opened as a piece, with the same ` +
                      `instruments: ${sent.mode} ${JSON.stringify(heard)}`);
                await to.context().close();
            }

            await from.context().close();
        }

        /* A .dsp chosen from a menu is the site's; a patch's is the edited
           one. */
        {
            const pg = await visit(url);

            await chooseMode(pg, 'piece');
            await setText(pg, theirs.text);
            await editGraph(pg);
            await choose(pg, '#piece', AIMED_PIECE);
            await choose(pg, '[aria-label="Channel 3"]', 'organ0.dsp');

            const graph = await shareState(pg);

            await choose(pg, '#paramchan', { value: '2' });
            await choose(pg, '#parampatch', await pg.$eval(
                '#parampatch', (s) => s.options[1].value));

            const patched = await shareState(pg);

            check(!graph[0] && patched[0] && /organ0\.dsp/.test(patched[1]),
                  'an edited graph turns Share off under a patch, not where ' +
                  `the site's file plays: ${JSON.stringify(
                      { graph, patched })}`);
            await pg.context().close();
        }

        /* Mutes go with the piece they were set on. */
        {
            const pg = await visit(url);

            await chooseMode(pg, 'piece');
            await pg.evaluate(() =>
            {
                document.getElementById('composerview').open = true;
            });
            await settle(pg);
            await pg.waitForFunction(() => window.solo.pieces() > 0 &&
                                           window.solo.chipOf(0, 0), null,
                                     { polling: 100 });

            const ebb = await genOf(pg);

            await pg.locator('#composerscroll').scrollIntoViewIfNeeded();

            const chip = await pg.evaluate(() => window.solo.chipOf(0, 0));
            const box = await pg.locator('#composerscroll').boundingBox();
            const muted = async () => (await pg.evaluate(
                () => window.solo.mix())).map((c) => c.muted);

            await pg.mouse.click(box.x + chip.x, box.y + chip.y);
            await pg.waitForTimeout(500);

            const before = await muted();

            await follow(pg, { mode: 'piece', voices: {},
                               text: ebb + '# theirs\n' });
            await settle(pg);
            await pg.waitForTimeout(500);

            const after = await muted();

            check(before.includes(true) && !after.includes(true),
                  'a link\'s piece starts with nothing muted: ' +
                  JSON.stringify({ before, after }));
            await pg.context().close();
        }

        /* What a sequence's load said is still up after the synth has loaded. */
        {
            const from = await visit(url);
            const pg = await visit(await linkTo({
                mode: 'seq', text: await genOf(from),
                voices: { 0: 'nowhere.dsp' } }), { start: false });

            await begin(pg);

            const message = await statusOf(pg);

            check(/not everything it asked for/.test(message),
                  `a linked sequence's trouble stays said: ${message}`);
            await from.context().close();
            await pg.context().close();
        }

        /* A link followed while the synth, or a piece chosen, is still on its
           way: held, and then opened over it. */
        for (const [what, held, ready, act] of [
            ['while the synth loads', '**/dsp/organ0.dsp', async () => {},
             async (pg) => letGo.get(pg)()],
            ['while a piece is fetched', '**/gen/airports.gen',
             async (pg) =>
            {
                await begin(pg);
                await chooseMode(pg, 'piece');
            },
             (pg) => pg.selectOption('#piece', 'airports.gen')],
        ])
        {
            const pg = await visit(url, { start: false,
                                          serviceWorkers: 'block' });
            let release;
            const gate = new Promise((go) => { release = go; });

            await ready(pg);
            await pg.route(held, async (r) =>
            {
                await gate;
                await r.continue();
            });

            const asked = pg.waitForRequest(held);

            await act(pg);
            await asked;
            await follow(pg, theirs);
            await pg.waitForTimeout(500);

            const early = await genOf(pg) === theirs.text;

            release();
            await pg.waitForFunction(
                () => !('unstarted' in document.body.dataset), null,
                { timeout: 30000, polling: 100 });
            await pg.waitForTimeout(500);
            await settle(pg);

            const took = await genOf(pg) === theirs.text;

            check(!early && took,
                  `a link followed ${what} waits for it: ` +
                  JSON.stringify({ early, took }));
            await pg.context().close();
        }

        /* Before the synth, a linked sequence and the piece mode's text each
           keep the box to their own mode. */
        {
            const from = await visit(url);
            const pg = await visit(await linkTo({
                mode: 'seq', text: await genOf(from), voices: {} }),
                                   { start: false });

            await chooseMode(pg, 'piece');
            await choose(pg, '#piece', 'airports.gen');

            const chosen = await genOf(pg);

            await begin(pg);

            check(chosen.length > 0 && await genOf(pg) === chosen,
                  'a piece chosen before the synth loads, over a linked ' +
                  'sequence, is the one it plays');
            await from.context().close();
            await pg.context().close();
        }

        /* A sequence's link, in a page already playing one. */
        {
            const pg = await visit(url);
            const sent = (await genOf(pg)) + '# theirs\n';

            pg.on('dialog', (d) => d.accept());
            await setText(pg, (await genOf(pg)) + '# mine\n');
            await play(pg);
            await pg.waitForTimeout(1500);
            await stop(pg);
            await pg.waitForTimeout(300);

            const at = () => pg.evaluate(() => window.solo.transport().now);
            const was = [await pg.isDisabled('#undo'), await at()];

            await follow(pg, { mode: 'seq', text: sent, voices: {} });
            await settle(pg);
            await pg.waitForTimeout(300);

            const is = [await pg.isDisabled('#undo'), await at()];

            check(!was[0] && was[1] > 1 && is[0] && is[1] < 0.5 &&
                  await genOf(pg) === sent,
                  'a sequence\'s link takes over an open page from the top, ' +
                  `with nothing to undo: ${JSON.stringify({ was, is })}`);
            await pg.context().close();
        }

        /* A link's instruments go when another link or a file takes its
           place. */
        for (const [what, next] of [
            ['another link', async (pg, text) =>
                follow(pg, { mode: 'piece', text, voices: {} })],
            ['a file', async (pg, text) => pg.setInputFiles('#openfile', {
                name: 'mine.gen', mimeType: 'text/plain',
                buffer: Buffer.from(text) })],
        ])
        {
            const source = await visit(url);

            await chooseMode(source, 'piece');
            await choose(source, '#piece', AIMED_PIECE);

            const fern = await genOf(source);
            const usual = await row(source, 3);
            const pg = await visit(await linkTo({
                mode: 'piece', text: fern, voices: { 2: 'ladder.dsp' } }));
            const theirRow = await row(pg, 3);

            await next(pg, fern + '# another\n');
            await settle(pg);

            const now = await row(pg, 3);

            /* And nor does the piece chosen after it. */
            await choose(pg, '#piece', AIMED_PIECE);

            const later = await row(pg, 3);

            check(theirRow === 'ladder.dsp' && usual !== theirRow &&
                  now === usual && later === usual,
                  `${what} does not keep a link's instruments: ` +
                  JSON.stringify({ usual, theirRow, now, later }));
            await source.context().close();
            await pg.context().close();
        }

        /* No sheet on a desktop, and no Share where it cannot be made. */
        {
            const pg = await visit(url);

            await pg.evaluate(() =>
            {
                navigator.share = async () => { window.sheet = true; };
            });

            const copied = await share(pg);
            const sheet = await pg.evaluate(() => window.sheet === true);
            const old = await visit(await linkTo(theirs), {
                start: false, without: ['CompressionStream',
                                        'DecompressionStream'] });
            const message = await statusOf(old);

            check(copied !== null && !sheet && await old.isHidden('#share') &&
                  /too old/.test(message),
                  'a desktop copies the link, and a browser without ' +
                  `deflate-raw has no Share and is told: ${message}`);
            await pg.context().close();
            await old.context().close();
        }
    }
}, 'links still open as they were shared');
