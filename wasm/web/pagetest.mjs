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
 * pagetest.mjs -- the solo page's hands, dials and pictures, in a browser.
 *
 *   cd wasm/web && npm ci && npx playwright install chromium
 *   node pagetest.mjs [BUILD_DIR]
 *
 * The other harnesses here go round the page: browsertest.mjs builds the
 * synth the way host.js does and compares samples, piececheck.mjs never
 * opens a browser at all. Nothing ran main.js. So the two things the solo
 * page and the room page share -- the computer keyboard as a musical one,
 * and the knobs a piece declared as sliders (keyboard.js, panel.js) --
 * were only ever exercised by hand, on the page a change to either is
 * most likely to break.
 *
 * A parameter panel is here for the half of it that needs a browser: that
 * the module's description of a channel's controls became elements, and
 * that moving one reaches the arg -- and the same for a composer stage's
 * params, which the popover beside a stage box now takes as well as shows.
 * What a description says, and that it is the same description the desktop
 * draws, is scripts/panelcheck's and wasm/web/panelcheck.mjs's.
 *
 * Small on purpose: the octave, the sliders, the channel's parameter panel,
 * a key down and up, and a key typed into a text box, which must play
 * nothing. A MIDI keyboard, through a stand-in for Web MIDI. Then the two
 * canvases this page has: the composer view, and the
 * instrument's graph. What sounds is browsertest.mjs's business and
 * jamtest.mjs's; this is about the page.
 *
 * And then the composer view, which is the one thing here with a whole
 * second engine behind it: the piece's picture is drawn by the mirror --
 * another instance of the module, in a worker, fed the messages the
 * worklet is fed -- and comes over as a list of ops the page replays on a
 * Canvas2D. What is checked is the round trip a finger makes: the picture
 * arrives and is replayed, a stage whose picture is a control can be
 * enlarged, a drag on it leaves as a command and comes back as a board
 * that has changed, and Escape puts it back. The transport is left stopped
 * for that, so that nothing but the drag could have changed what is drawn.
 *
 * Exit status is the number of failures.
 */

/* Under scripts/headless.sh unless THINK_TEST_HEADLESS=0: see headless.mjs. */
import './headless.mjs';

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

import { chromium, firefox } from 'playwright';

import { axeFindings } from './a11y.mjs';
import { holdSynth, pickMode, play, started, stop } from './controls.mjs';
import { serve } from './serve.mjs';
import { decode as decodeShare, encode as encodeShare } from './share.js';

const here = path.dirname(fileURLToPath(import.meta.url));
const top = path.join(here, '..', '..');
const build = path.resolve(process.argv[2] ?? path.join(top, 'build-web'));

const PIECE = 'airports.gen';

/* One with a picture that is a control: gen::life, which is what the
   composer view's gestures are tried on. */
const COMPOSER_PIECE = 'colony.gen';

/* A piece that names channels and declares no instrument for any of them,
   so the page has to aim them and offers a menu per channel. */
const AIMED_PIECE = 'fern.gen';

let failures = 0;

function check (cond, what)
{
    if (cond)
        process.stdout.write(`ok    ${what}\n`);
    else
    {
        failures++;
        process.stdout.write(`FAIL  ${what}\n`);
    }
}

if (!fs.existsSync(path.join(build, 'main.js')))
{
    process.stdout.write(`pagetest: no site in ${build}; build it first ` +
                         '-- see wasm/web/CMakeLists.txt.\n');
    process.exit(1);
}

const site = await serve(build, 0, '127.0.0.1', null);

/* The document rather than the tiled layout. Both are the page -- panes.js
   adopts what is in the markup and puts it back, and below 60em or under
   a finger the tiled one is not offered at all -- and this harness is
   about what the page plays rather than where it puts it. panecheck.mjs
   is the other one, and takes the same page across that threshold and
   back. */
const url = `http://127.0.0.1:${site.address().port}/index.html?panes=0`;
const errors = [];

const browser = await chromium.launch(
    { args: ['--autoplay-policy=no-user-gesture-required'] });

try
{
    const page = await (await browser.newContext()).newPage();

    page.on('pageerror', (e) => errors.push(e.message));
    page.on('console', (m) =>
    {
        if (m.type() === 'error')
            errors.push(m.text());
    });

    /* Web MIDI, faked: headless Chromium has no devices to offer. One input
       at load, and window.fakeMidi to send from it, pull it out and plug
       another in. Ports stay in the map when disconnected, as a browser's
       do. */
    await page.addInitScript(() =>
    {
        const access = { inputs: new Map(), outputs: new Map(),
                         onstatechange: null };
        const fake = {
            asked: null,

            plug (id, name)
            {
                const port = { id, name, type: 'input', state: 'connected',
                               onmidimessage: null, close: async () => {} };

                access.inputs.set(id, port);
                access.onstatechange?.({ port });
            },

            unplug (id)
            {
                const port = access.inputs.get(id);

                port.state = 'disconnected';
                access.onstatechange?.({ port });
            },

            send (id, bytes)
            {
                access.inputs.get(id).onmidimessage?.(
                    { data: new Uint8Array(bytes) });
            },

            /* An output, which records what is sent to it: the bytes, the
               time they were scheduled for, and when they were handed
               over. Closed until the first send opens it, which a browser
               announces as a state change, as a real one does. */
            plugOut (id, name)
            {
                const port = {
                    id, name, type: 'output', state: 'connected',
                    connection: 'closed',
                    send (bytes, at)
                    {
                        if (port.connection === 'closed')
                        {
                            port.connection = 'open';
                            access.onstatechange?.({ port });
                        }

                        window.midiSent.push({ port: name,
                                               bytes: [...bytes],
                                               at: at ?? performance.now(),
                                               handed: performance.now() });
                    },
                };

                access.outputs.set(id, port);
                access.onstatechange?.({ port });
            },
        };

        /* A camera, faked the same way: a canvas the harness draws on,
           streamed. Painted 60 times a second whether or not it changed,
           as a camera's frames come, and never twice alike, as a sensor's
           noise makes a camera's: a flicker in one corner, too small to
           strike a zone, without which a still picture is a stalled feed.
           freeze() stops the frames, as a camera taken by another app
           does. */
        const lens = document.createElement('canvas');
        let square = null, painting = null, flicker = false, moving = false;
        let painted = 0;
        const paint = () =>
        {
            const g = lens.getContext('2d');

            g.fillStyle = '#282828';
            g.fillRect(0, 0, lens.width, lens.height);
            flicker = !flicker;
            g.fillStyle = flicker ? '#383838' : '#282828';
            g.fillRect(0, 0, 4, 4);
            if (square !== null)
            {
                /* A hand still moving in its zone, which keeps its note:
                   three shades in turn, so no frame matches the one
                   thMotion compares it with, 30 ms back. */
                g.fillStyle = moving ? ['#dcdcdc', '#a0a0a0', '#646464'][painted++ % 3]
                                     : '#dcdcdc';
                g.fillRect(square[0] * lens.width - 60,
                           square[1] * lens.height - 60, 120, 120);
            }
        };

        lens.width = 640;
        lens.height = 480;
        window.fakeCamera = {
            /* A bright square centered here, as fractions of the camera's
               picture, which is the player's mirrored; null for none. */
            show (at, move = false) { square = at; moving = move; },
            freeze () { clearInterval(painting); },
        };
        /* The camera's worker, with its replies held back while
           camReplies is an array, and handed on by camReplay(): a reply
           the page has not read yet when it lets its notes go. */
        window.camReplies = null;
        window.Worker = class extends window.Worker
        {
            constructor (url, options)
            {
                if (window.camWorkerRefused && String(url).includes('camworker'))
                    throw new DOMException('refused', 'SecurityError');
                super(url, options);
                if (!String(url).includes('camworker'))
                    return;

                let read = null;

                Object.defineProperty(this, 'onmessage',
                                      { set (f) { read = f; }, get () { return read; } });
                this.addEventListener('message', (e) =>
                {
                    if (window.camReplies !== null)
                        window.camReplies.push(e);
                    else
                        read?.(e);
                });
                window.camReplay = () =>
                {
                    const held = window.camReplies;

                    window.camReplies = null;
                    for (const e of held)
                        read?.(e);
                };
            }
        };
        navigator.mediaDevices.getUserMedia = async (asked) =>
        {
            if (!asked.video)
                throw new DOMException('no such device', 'NotFoundError');
            paint();
            painting = setInterval(paint, 1000 / 60);
            window.fakeCamera.stream = lens.captureStream(60);
            return window.fakeCamera.stream;
        };

        window.midiSent = [];
        fake.plug('k1', 'Fake Keys');
        fake.plugOut('o1', 'Fake Synth');
        window.fakeMidi = fake;

        /* And the chanarg commands the page posts to the worklet, which is
           where a sustain pedal goes. */
        window.chanargs = [];
        window.midis = [];

        const post = MessagePort.prototype.postMessage;

        MessagePort.prototype.postMessage = function (m, ...rest)
        {
            if (m?.type === 'chanarg')
                window.chanargs.push(
                    { channel: m.channel, name: m.name, value: m.values[0] });
            else if (m?.type === 'midion' || m?.type === 'midioff')
                window.midis.push(`${m.type} ${m.channel} ${m.note}`);

            return post.call(this, m, ...rest);
        };
        navigator.requestMIDIAccess = async (options) =>
        {
            fake.asked = options;
            return access;
        };
    });

    const loadSynth = await holdSynth(page);

    await page.goto(url);
    await page.waitForFunction(
        () => document.getElementById('range').textContent !== '');

    /* The octave, before anything has started: the keys are drawn and the
       buttons move them whether or not there is a synth. */
    const range = await page.textContent('#range');

    check(/^C3/.test(range), `the range shows at load: ${range}`);

    await page.click('#up');

    const up = await page.textContent('#range');

    check(/^C4/.test(up), `an octave up: ${up}`);

    await page.click('#down');
    check(await page.textContent('#range') === range, 'and an octave back');

    /* The microphone cannot be asked for until there is a node to connect
       it to. */
    check(await page.isDisabled('#mic') &&
          await page.isDisabled('#midi'),
          'the microphone and MIDI wait for a synth');

    /* And Live in is out of the way while nothing in play listens: the
       sequence the page opens on does not, and Voice, whose vocoder reads
       the microphone, does. */
    const liveShown = () => page.evaluate(() =>
        String(document.getElementById('livein').checkVisibility()));

    const liveBefore = await liveShown();

    await pickMode(page, 'piece');
    await page.selectOption('#piece', 'voice.gen');
    await page.waitForFunction(
        () => document.getElementById('livein').checkVisibility(),
        null, { timeout: 30000 }).catch(() => {});

    const liveVoice = await liveShown();

    await page.selectOption('#piece', 'ebb.gen');
    await pickMode(page, 'seq');
    await page.waitForFunction(
        () => !document.getElementById('livein').checkVisibility(),
        null, { timeout: 30000 }).catch(() => {});

    check(liveBefore === 'false' && liveVoice === 'true' &&
          await liveShown() === 'false',
          'Live in shows only for what listens: ' +
          `${liveBefore} on the sequence, ${liveVoice} on Voice`);

    check(await page.$eval('#nodeview .tools', (t) => t.hidden),
          'before the synth loads the graph\'s toolbar is not shown over no graph');

    /* The synth, then a piece, and the knobs it declared. */
    loadSynth();
    await started(page);
    check(true, 'the synth started');

    /* And after it: the microphone is offerable -- on 127.0.0.1, which is
       a secure context, so micAvailable() is true and the button is live.
       Clicking it is mictest.mjs's, which has a browser launched with a fake
       device to answer with; here the claim is only that the page put the
       two controls in the right state. */
    check(!(await page.isDisabled('#mic')) &&
          !(await page.isDisabled('#midi')),
          'the microphone is offered once there is a synth');

    /* Evolve is the composer's, which is being rebuilt. On the page as it
       comes to rest: a panel still being laid out is not what anyone
       meets. */
    await page.evaluate(() => window.solo.settled());

    const axe = await axeFindings(page, ['#evolve']);

    check(axe.length === 0, 'axe finds nothing wrong with the started page' +
          axe.map((f) => `\n      ${f}`).join(''));

    await page.emulateMedia({ colorScheme: 'dark' });

    const dark = await axeFindings(page, ['#evolve'])
        .finally(() => page.emulateMedia({ colorScheme: 'light' }));

    check(dark.length === 0, 'and nothing in the dark scheme either' +
          dark.map((f) => `\n      ${f}`).join(''));

    /* A desktop zoomed to 200% is a phone's width; what it is told, and
       what it can set, stays on the page. */
    const wide = page.viewportSize();

    await page.setViewportSize({ width: 600, height: wide.height });

    const kept = await page.evaluate(() =>
        ['#keysstate', '#midistatus', 'label:has(#rollbychain)']
            .map((s) => getComputedStyle(document.querySelector(s)).display)
            .join());

    await page.setViewportSize(wide);
    check(!kept.includes('none'),
          'and at a desktop\'s 200%, its statuses and the hints with a ' +
          `control in them are still shown: ${kept}`);

    /* And on a phone, where the hints that only explain do go: the same
       statuses and controls stay, and the sequencer's hint goes. */
    const phone = await browser.newContext(
        { viewport: { width: 400, height: 800 }, hasTouch: true,
          isMobile: true });
    const onPhone = await phone.newPage().then(async (p) =>
    {
        await p.goto(url);

        return p.evaluate(() =>
            ['#keysstate', '#midistatus', 'label:has(#rollbychain)',
             '#seqhint']
                .map((s) => getComputedStyle(document.querySelector(s))
                                .display)
                .join());
    }).finally(() => phone.close());

    check(/^(?!none)\w+,(?!none)\w+,(?!none)\w+,none$/.test(onPhone),
          'and on a phone, the statuses and the controls stay and an ' +
          `explanation goes: ${onPhone}`);

    /* ---- the sequencer, in the document ---- */

    /* The mode the page opens on, and the pane it opens on, untiled.
     *
     * Every other claim about the tracks is panecheck's, and panecheck is
     * about a layout: it adopts the pane into a leaf and CSS of its own
     * takes over. So the one thing it cannot see is whether the section
     * is showing in the document the layout is built from -- and it was
     * not. The markup said `hidden' where a pane that starts closed says
     * `data-pane-off', and nothing clears `hidden': panes.js will not
     * touch it on purpose, because a page that uses the attribute for
     * ordinary hiding would otherwise lose panes to the layout for good.
     * Both attributes are `display: none !important', so the Sequencer
     * was a pane with nothing in it in every window narrower than the
     * tiler turns on at.
     */
    check(await page.evaluate(
              () => document.getElementById('mode').value === 'seq' &&
                    document.getElementById('seqview').checkVisibility()),
          'the page opens on the sequencer, and it is showing');

    await page.evaluate(() => window.solo.settled());
    await page.waitForFunction(() => window.solo.tracks().length > 0,
                               null, { timeout: 60000 });

    const seqTracks = await page.evaluate(() => window.solo.tracks());

    check(seqTracks.length === 5,
          `the sequence is five tracks: ${seqTracks.length}`);

    /* A menu on every one of them, which is what the mode is for: its
       piece declares no instruments, so every channel is the page's to
       aim. A shipped piece's tracks have a name there instead. */
    check(await page.$$eval('#tracks .trackpick', (m) => m.length) === 5,
          'and each one has a menu for what plays it');

    /* A kit and two voices, the kit first: what plays each track is the
       sequence's own default and not the desktop's first-run four, and
       the keys go to the last voice rather than to the kick. */
    check(await page.$$eval('#tracks .trackpick',
                            (m) => m.map((s) => s.value).join(' ')) ===
              'kit_kick.dsp kit_snare.dsp kit_hat.dsp ebass.dsp rhodes.dsp' &&
          await page.inputValue('#keychan') === '4',
          'the tracks open on a kit, a bass and a Rhodes, and the keys go ' +
          'to the Rhodes');

    check(await page.evaluate(() => window.solo.drawing().seq),
          'and they are asking for frames');

    /* ---- a track from the keys ---- */

    /* Tabbed to, a track's cursor walks its cells and puts a note in one,
       accents it and clears it, the same press a click is: so it lands in
       the piece's cells as a click does, and is said aloud. */
    {
        const marks = () => page.evaluate(() =>
        {
            const cells = [...window.solo.genText()
                .matchAll(/cells *= *"([^"]*)"/g)].map((m) => m[1]).join();

            return [(cells.match(/x/g) ?? []).length,
                    (cells.match(/X/g) ?? []).length];
        });
        const said = () => page.textContent('#seqview [role="status"]');
        const press = async (key, from) =>
        {
            await page.keyboard.press(key);
            await page.waitForFunction(
                (f) => window.solo.genText() !== f, from,
                { timeout: 10000 }).catch(() => {});
            return [await marks(), await said()];
        };

        const grid = '#tracks .track:nth-child(5) .trackgrid';

        await page.focus(grid);
        await page.waitForTimeout(800);
        await page.keyboard.press('End');

        const [x0, X0] = await marks();
        const atEnd = await said();
        const [[x1], one] = await press('Enter',
            await page.evaluate(() => window.solo.genText()));
        const [[, X2], two] = await press('Enter',
            await page.evaluate(() => window.solo.genText()));
        const [[x3, X3], three] = await press('Delete',
            await page.evaluate(() => window.solo.genText()));

        /* And a note one step back held over the step after it, and let
           go of again. */
        const ties = () => page.evaluate(() => ([...window.solo.genText()
            .matchAll(/cells *= *"([^"]*)"/g)].map((m) => m[1]).join()
            .match(/-/g) ?? []).length);
        const t0 = await ties();

        await page.keyboard.press('ArrowLeft');
        await press('Enter', await page.evaluate(() => window.solo.genText()));
        const [, longer] = await press('Shift+ArrowRight',
            await page.evaluate(() => window.solo.genText()));
        const t1 = await ties();
        const [, shorter] = await press('Shift+ArrowLeft',
            await page.evaluate(() => window.solo.genText()));
        const t2 = await ties();

        await press('Delete', await page.evaluate(() => window.solo.genText()));

        check(t1 === t0 + 1 && /step 15: note, held 2 steps$/.test(longer) &&
              t2 === t0 && /step 15: note$/.test(shorter),
              'and Shift with an arrow holds a note a step longer and ' +
              `shorter: ${longer} | ${shorter}`);

        check(/step 16: empty$/.test(atEnd) &&
              x1 === x0 + 1 && / note$/.test(one) &&
              X2 === X0 + 1 && / accent$/.test(two) &&
              x3 === x0 && X3 === X0 && / empty$/.test(three),
              'a track tabbed to puts a note in a cell from the keys, ' +
              'accents it and clears it, in the piece and aloud: ' +
              `${atEnd} | ${one} | ${two} | ${three}`);

        await page.evaluate(() => document.activeElement.blur());
    }

    /* ---- a drum track is one row ---- */

    /* An instrument that ignores the note it is sent sounds the same on
     * every row, so a ladder over one is a ladder that does nothing. The
     * page sets that track's grid to a single row -- a command, because
     * the grid is playing and `rows' is a param that is heard.
     *
     * Kick 909 and Tom 808 are both `category "Drums"'. The kick ignores
     * the note and the tom does not, which is the whole reason the rule
     * reads the graph rather than the category, and is why both are here.
     */
    const rowsOf = (n) => page.evaluate(
        (i) => window.solo.tracks()[i]?.rows ?? -1, n);

    const settle = async (i, want) =>
    {
        await page.waitForFunction(
            ([j, r]) => window.solo.tracks()[j]?.rows === r,
            [i, want], { timeout: 30000 }).catch(() => {});

        return rowsOf(i);
    };

    check(await settle(0, 1) === 1,
          'the kick track, which ignores the note, opens one row tall');

    /* ---- the current channel, from a track ---- */

    /* A press on a track, or a key its grid uses, makes its channel the
       current one: the keys, Patch params, and exactly the tracks on it
       marked, in the heading and in what the track says of itself. */
    {
        const state = () => page.evaluate(() =>
        {
            const tracks = [...document.querySelectorAll('#tracks .track')]
                .map((t) =>
                {
                    const n = t.querySelector('.chan');

                    return { chan: Number(n.textContent.replace('▸', '')) - 1,
                             pointer: n.textContent.startsWith('▸'),
                             said: t.querySelector('[id^="trackis"]')?.textContent ?? '' };
                });

            return { keys: Number(document.getElementById('keychan').value),
                     params: Number(document.getElementById('paramchan').value),
                     tracks };
        });
        const agree = (st, c) => st.keys === c && st.params === c &&
            st.tracks.every((t) => t.pointer === (t.chan === c) &&
                                   (t.said !== '') === (t.chan === c));
        const settle = () => page.evaluate(() => window.solo.settled());
        const tracks = await page.$$('#tracks .track');

        /* A press on another track's menu picks its channel and leaves the
           menu where it was, to open. */
        const menu = await page.$('#tracks .track:nth-child(2) select.trackpick');

        await menu.dispatchEvent('pointerdown');
        await settle();

        check(await menu.evaluate((m) => m.isConnected),
              'a press on a track\'s menu leaves the menu in place');

        await tracks[1].dispatchEvent('pointerdown');
        await settle();

        const byPress = await state();

        await page.focus('#tracks .track:nth-child(3) canvas');
        await page.keyboard.press('ArrowRight');
        await settle();

        const byKey = await state();
        const told = await page.textContent('#seqview [role="status"]');

        check(agree(byPress, byPress.tracks[1].chan) &&
              agree(byKey, byKey.tracks[2].chan) &&
              told.includes(`channel ${byKey.tracks[2].chan + 1}`),
              'a press on a track or a key in it makes its channel current, ' +
              `marked and said: ${JSON.stringify([byPress, byKey, told])}`);

        /* A press on another track while one has the keys: a move with
           no cell said after it. */
        await page.focus('#tracks .track:nth-child(3) canvas');
        await tracks[1].dispatchEvent('pointerdown');
        await settle();
        await page.evaluate(() => document.activeElement?.blur());
        await page.selectOption('#keychan', { value: '4' });
        await settle();

        /* The keys moved with no track in focus: a key on the track
           already on channel 5 says its cell, and no channel the keys
           left. */
        await page.focus('#tracks .track:nth-child(5) canvas');
        await page.keyboard.press('ArrowRight');
        await settle();

        const later = await page.textContent('#seqview [role="status"]');

        check(!later.includes('The keys play channel') ||
              later.includes('The keys play channel 5.'),
              `a key on a track says no channel the keys have left: ${later}`);
    }

    /* A tuning set on a sequence's channel stays when the sequence is
       reloaded and its channels aimed again. */
    {
        const settle = () => page.evaluate(() => window.solo.settled());
        const at61 = () => page.evaluate(() => window.solo.pitchOf(4, 61));
        const chooser = page.waitForEvent('filechooser');

        await page.evaluate(() =>
        {
            document.getElementById('paramview').open = true;
        });
        await page.selectOption('#paramchan', { value: '4' });
        await settle();
        await page.click('#tuningnow');
        await page.click('#tuningscl');
        await (await chooser).setFiles({
            name: 'half.scl', mimeType: 'text/plain',
            buffer: Buffer.from('half sharp\n2\n150.0\n2/1\n') });
        await page.waitForFunction(
            () => document.getElementById('tuningnow').textContent ===
                  'Tuning: half sharp', null, { timeout: 15000 })
            .catch(() => {});
        await settle();

        /* A map as well, which leaves the key where it was. */
        const map = page.waitForEvent('filechooser');

        await page.click('#tuningkbm');
        await (await map).setFiles({
            name: 'whole.kbm', mimeType: 'text/plain',
            buffer: Buffer.from('0\n0\n127\n60\n60\n261.6255653005986\n2\n') });
        await page.waitForFunction(
            () => !document.getElementById('tuningnokbm').disabled, null,
            { timeout: 15000 }).catch(() => {});
        await settle();

        const of = () => page.evaluate(async () =>
            JSON.stringify(await window.solo.tuningOf(4)));
        const wasOf = await of();
        const tuned = await at61();
        const loads = await page.evaluate(() => window.solo.pieces());

        /* The sequence's text loaded again, a comment added: a reload
           that aims every channel again. */
        await page.evaluate(() =>
        {
            const gen = document.getElementById('gen');

            gen.value += '\n# again\n';
            gen.dispatchEvent(new Event('input'));
            document.getElementById('loadpiece').click();
        });
        await page.waitForFunction((n) => window.solo.pieces() > n, loads,
                                   { timeout: 30000 }).catch(() => {});
        await settle();

        const after = await at61();
        const isOf = await of();
        await page.$eval('#tuning12', (b) => b.click());
        await settle();

        check(tuned === 61.5 && after === 61.5 && isOf === wasOf &&
              JSON.parse(isOf).keymap !== '',
              'a tuning on a sequence\'s channel stays through a reload that ' +
              `aims its channels again: ${tuned} ${after} ${wasOf} ${isOf}`);
    }

    await page.selectOption('#tracks .track:nth-child(4) select.trackpick',
                            'kick909.dsp');
    await page.evaluate(() => window.solo.settled());

    check(await settle(3, 1) === 1,
          'a track aimed at Kick 909, which ignores the note, is one row');

    /* And the strip is the height one row asks for rather than six.
     *
       Waited for rather than read straight off: the row count comes back
       in a message and the canvas is resized in the draw loop after it,
       so the element is a frame behind the number above. */
    const heights = () => page.$$eval('#tracks .trackgrid',
        (all) => all.map((c) => Math.round(c.getBoundingClientRect().height)));

    await page.waitForFunction(() =>
    {
        const all = [...document.querySelectorAll('#tracks .trackgrid')];

        return all.length > 4 &&
               all[3].getBoundingClientRect().height <
               all[4].getBoundingClientRect().height;
    }, null, { timeout: 30000 }).catch(() => {});

    const strips = await heights();

    check(strips[3] < strips[4],
          `and its strip is shorter than a pitched one: ${strips[3]} ` +
          `against ${strips[4]}`);

    await page.selectOption('#tracks .track:nth-child(2) select.trackpick',
                            'tom808.dsp');
    await page.evaluate(() => window.solo.settled());

    check(await settle(1, 6) === 6,
          'the snare track aimed at Tom 808, which is a drum that reads ' +
          'the note, gets a ladder');

    await page.selectOption('#tracks .track:nth-child(4) select.trackpick',
                            'ts1.dsp');
    await page.evaluate(() => window.solo.settled());

    check(await settle(3, 6) === 6,
          'and a synth back on it gives its rows back');

    /* ---- and the box keeps the page's own sequence ---- */

    /* Going to look at a piece and coming back must come back to the
     * sequence, and "does the box hold a gen::grid" was not the way to
     * ask: gen/scratch.gen is five of them. Opening it and returning
     * played a shipped piece as the sequence -- no menus, because
     * scratch declares its own instruments, and nothing the mode is
     * about.
     */
    /* And the other way: the page opened on the sequence, so entering a
       piece must load the piece the menu names rather than the sequence
       still in the box -- or the menu says ebb.gen over the sequence, and
       choosing ebb.gen does nothing because the menu already says so. */
    await pickMode(page, 'piece');
    await page.evaluate(() => window.solo.settled());

    check(await page.evaluate(() =>
              document.getElementById('piece').value === 'ebb.gen' &&
              /^name "Ebb";/m.test(document.getElementById('gen').value) &&
              /Loaded Ebb/.test(
                  document.getElementById('status').textContent)),
          'entering a piece loads the one the menu names: ebb.gen');

    /* And its keys go to channel 1, where Ebb listens, not to the
       sequence's Rhodes on 5, which Ebb has nothing on. */
    check(await page.inputValue('#keychan') === '0',
          'a piece keeps its own keys channel: 1, not the sequence\'s 5');

    await page.selectOption('#piece', 'scratch.gen');
    await page.evaluate(() => window.solo.settled());

    await pickMode(page, 'seq');
    await page.evaluate(() => window.solo.settled());
    await page.waitForFunction(() => window.solo.tracks().length > 0,
                               null, { timeout: 60000 });

    check(await page.evaluate(() => window.solo.tracks().length) === 5 &&
          await page.$$eval('#tracks .trackpick', (m) => m.length) === 5,
          'and scratch.gen, which is grids too, does not become the ' +
          'sequence');

    check(await page.evaluate(() => window.solo.drawing().seq),
          'and the tracks draw again on the way back');

    /* A key played into a track is on the roll, as played and apart from
       what the track made of it: held while it is down, ended once it is
       let go. The roll learns of it from the worklet's next tape, so it
       is asked until it says. */
    const rollHas = async (note, held) =>
    {
        for (let i = 0; i < 40; i++)
        {
            const played = await page.evaluate(() => window.solo.rollPlayed());

            if (played?.some(([, , n, h]) => n === note && h === held))
                return true;

            await new Promise((r) => setTimeout(r, 100));
        }

        return false;
    };

    await page.keyboard.press('Escape');
    await page.keyboard.down('z');

    const keyNote = (await page.evaluate(() => window.solo.sounding()))[0]
        ?.note;
    const keyHeld = await rollHas(keyNote, true);

    await page.keyboard.up('z');

    check(keyHeld && await rollHas(keyNote, false),
          `a key played into a track is on the roll as played: ${keyNote}`);

    /* ---- the tempo ---- */

    /* A sequencer with no tempo is a sequencer that plays at one speed,
     * and the page had none at all -- the number was in the text it wrote
     * and nowhere a person could reach.
     *
     * What is checked is what is *played*, off the note tape, because a
     * control that moved a number in a box and nothing else would pass
     * every check that asks the box. The sequence's first track is four on
     * the floor over `period = 0.25 beats', so the gap between its onsets
     * is one beat: 60/112 at the tempo the page writes, and twice that at
     * half of it. Its onsets alone, on channel 1: the hat plays between
     * the beats.
     */
    check(await page.evaluate(
              () => document.getElementById('tempo').value === '112' &&
                    !document.getElementById('tempo').disabled),
          'the sequence offers its tempo, at what the piece says: 112');

    /* The median gap between the kick's onsets, which is a beat. Median
       rather than the first gap, so what is wanted is the spacing that
       repeats. */
    const beat = async () =>
    {
        await page.waitForFunction(
            () => window.solo.notes().filter((n) => n.channel === 0)
                      .length >= 6,
            null, { timeout: 30000 });

        const at = await page.evaluate(
            () => window.solo.notes().filter((n) => n.channel === 0)
                      .map((n) => n.at).sort((a, b) => a - b));
        const gaps = at.slice(1)
                       .map((v, i) => v - at[i])
                       .filter((g) => g > 1e-6)
                       .sort((a, b) => a - b);

        return gaps[Math.floor(gaps.length / 2)];
    };

    const asked = await page.textContent('#status');

    await play(page);

    const fast = await beat();

    check(Math.abs(fast - 60 / 112) < 0.02,
          `and a beat is that long: ${fast.toFixed(3)}s, 60/112 is ` +
          `${(60 / 112).toFixed(3)}`);
    check(asked.endsWith(' Press Play.') &&
          await page.textContent('#status') ===
              asked.replace(' Press Play.', ''),
          'and the status line stops asking for Play once it plays: ' +
          `"${asked}", then "${await page.textContent('#status')}"`);

    /* One button for both, and the next press is the other one before any
       tape has said the first was heard. */
    const twice = await page.evaluate(() =>
    {
        const button = document.getElementById('play');
        const said = [button.textContent];

        for (let i = 0; i < 2; i++)
        {
            button.click();
            said.push(button.textContent);
        }

        return said.join(' ');
    });
    const barAt = await page.textContent('#position');

    await page.waitForFunction(
        (was) => document.getElementById('position').textContent !== was,
        barAt, { timeout: 5000 });

    const barNow = await page.textContent('#position');

    check(twice === 'Stop Play Stop' && /\d+\.\d+$/.test(barNow),
          `Play and Stop are one button (${twice}), and the bar and beat ` +
          `move while it plays: ${barAt} -> ${barNow}`);

    await stop(page);
    await page.click('#rewind');
    await page.fill('#tempo', '56');
    await page.dispatchEvent('#tempo', 'change');
    await page.evaluate(() => window.solo.settled());
    await play(page);

    const slow = await beat();

    check(Math.abs(slow - 60 / 56) < 0.04,
          `half the tempo is twice the beat: ${slow.toFixed(3)}s, 60/56 ` +
          `is ${(60 / 56).toFixed(3)}`);

    await stop(page);

    /* And it is written down. A tempo that moved what was playing and
       left the document saying something else would come back at the
       document's the moment anything reloaded -- a mode switch is
       enough. */
    check(/tempo\s+56\s*;/.test(
              await page.$eval('#gen', (e) => e.value)),
          'and the piece\'s own text says so');

    await pickMode(page, 'patch');
    await page.evaluate(() => window.solo.settled());

    check(await page.evaluate(
              () => document.getElementById('tempo').disabled),
          'a patch has no tempo, and the control says so');

    await pickMode(page, 'seq');
    await page.evaluate(() => window.solo.settled());

    check(await page.evaluate(
              () => document.getElementById('tempo').value === '56'),
          'and coming back to the sequence comes back at 56');

    /* A number past either end of the range, which a number input will
       hold quite happily. Taken to the end rather than ignored: a box
       left reading 500 over a piece still going at 56 is a control saying
       something that is not so, and nothing on the strip says which of
       the two is playing. */
    await page.fill('#tempo', '500');
    await page.dispatchEvent('#tempo', 'change');
    await page.evaluate(() => window.solo.settled());

    check(await page.evaluate(
              () => document.getElementById('tempo').value === '300'),
          'a tempo past the top of the range is taken to the top');

    check(/tempo\s+300\s*;/.test(
              await page.$eval('#gen', (e) => e.value)),
          'and that is what the text says too');

    /* And a box somebody emptied is not an instruction. */
    await page.fill('#tempo', '');
    await page.dispatchEvent('#tempo', 'change');
    await page.evaluate(() => window.solo.settled());

    check(await page.evaluate(
              () => document.getElementById('tempo').value === '300'),
          'an empty box goes back to what is playing');

    await page.fill('#tempo', '56');
    await page.dispatchEvent('#tempo', 'change');
    await page.evaluate(() => window.solo.settled());

    /* A piece written entirely in seconds is one the tempo cannot reach,
       which is most of the corpus. Offered where it means something and
       dimmed where it does not, the way the desktop's spinner has always
       been (ComposerWindow.cpp). */
    await pickMode(page, 'piece');
    await page.selectOption('#piece', 'ebb.gen');
    await page.evaluate(() => window.solo.settled());

    check(await page.evaluate(() =>
          {
              const box = document.getElementById('tempo');

              return box.disabled &&
                     /seconds/.test(
                         document.getElementById('tempolabel').title);
          }),
          'a piece written in seconds dims it, and says why');

    /* ---- and the speed, which every piece has ---- */

    /* The control that reaches the piece the tempo cannot. A tempo scales
     * beat-valued durations and leaves `period = 0.25 s' where it is, so
     * dimming the box and saying so is only half an answer: the other
     * half is a control that turns the transport itself.
     *
     * Measured against the wall clock, because that is what it means. The
     * clock reads transport seconds, so at 2x twice as many of them pass
     * in a second of real time -- and the piece under it is ebb.gen,
     * whose every duration is in seconds and which the tempo above could
     * not move at all.
     */
    check(await page.evaluate(
              () => !document.getElementById('speed').disabled),
          'and the speed beside it is live where the tempo is not');

    /* Transport seconds per real second. The clock reads to a tenth, so
       the window is long enough that a tenth is not the answer. */
    const advance = async (x) =>
    {
        const clock = () => page.evaluate(() =>
        {
            const [m, sec] =
                document.getElementById('clock').textContent.split(':');

            return Number(m) * 60 + Number(sec);
        });

        await page.fill('#speed', String(x));
        await page.dispatchEvent('#speed', 'input');
        await page.waitForTimeout(250);

        const a = await clock();

        await page.waitForTimeout(1500);

        return (await clock() - a) / 1.5;
    };

    await play(page);

    const atOne = await advance(1);
    const atTwo = await advance(2);
    const atHalf = await advance(0.5);

    check(Math.abs(atTwo / atOne - 2) < 0.3,
          `twice the speed is twice the clock: ${atTwo.toFixed(2)} ` +
          `against ${atOne.toFixed(2)} transport seconds a second`);

    check(Math.abs(atHalf / atOne - 0.5) < 0.2,
          `and half is half: ${atHalf.toFixed(2)} against ` +
          `${atOne.toFixed(2)}`);

    /* And turning it does not move the playhead.
     *
     * The clock is pinned to the output as a line -- a transport time at
     * a frame, and a slope -- and a speed change turns that line through
     * where it has got to. Setting the slope without moving the pin
     * would rescale the whole run back to its origin, and the piece would
     * skip or repeat a stretch of itself on every nudge. Ten seconds in
     * at 1x, a change to 3x would land the playhead at 30. */
    await advance(1);

    const wasAt = await page.evaluate(
        () => document.getElementById('clock').textContent);

    await page.fill('#speed', '3');
    await page.dispatchEvent('#speed', 'input');
    await page.waitForTimeout(120);

    const nowAt = await page.evaluate(
        () => document.getElementById('clock').textContent);

    const secs = (t) =>
    {
        const [m, sec] = t.split(':');

        return Number(m) * 60 + Number(sec);
    };

    check(secs(nowAt) - secs(wasAt) < 1,
          `and turning it does not move the playhead: ${wasAt} to ` +
          `${nowAt}`);

    const reading = await page.evaluate(
        () => document.getElementById('speedis').textContent);

    check(reading === '3.00\u00d7',
          `the reading says where the slider is: ${reading}`);

    /* And the clock the page would stamp a command with is still the
     * clock the module is running.
     *
     * Transport zero, the speed and the frame the output has reached are
     * one line, and clock.js walks it from the other end (TransportClock)
     * to turn a transport time into a frame. Turning the speed pins that
     * line where the clock has got to, so transport zero stops being the
     * frame the run was started at -- and a tape message that carried the
     * pin instead of the zero, or the zero without the speed, would leave
     * every stamp off by whatever the slider was moved to. Checked at 3x,
     * where a factor of three is not a rounding error. */
    const line = await page.evaluate(() => window.solo.transport());

    check(Math.abs((line.frame - line.origin) * line.speed / line.rate -
                   line.now) < 0.05,
          `and the tape's clock is one line: (${Math.round(line.frame)} - ` +
          `${Math.round(line.origin)}) * ${line.speed} / ${line.rate} is ` +
          `${((line.frame - line.origin) * line.speed /
              line.rate).toFixed(2)}, now is ${line.now.toFixed(2)}`);

    await stop(page);

    /* It belongs to the listener rather than to the piece: no statement
       writes it, nothing reads it back out of a file, and choosing
       another piece leaves it where it was put. */
    await page.fill('#speed', '1.5');
    await page.dispatchEvent('#speed', 'input');
    await page.selectOption('#piece', 'colony.gen');
    await page.evaluate(() => window.solo.settled());

    check(await page.evaluate(
              () => document.getElementById('speed').value === '1.5'),
          'and it survives a piece being chosen: it is not the piece\'s');

    await page.fill('#speed', '1');
    await page.dispatchEvent('#speed', 'input');

    await pickMode(page, 'seq');
    await page.evaluate(() => window.solo.settled());

    /* ---- the instrument's parameters ---- */

    /* The panel this page has never had. Patch mode, because that is the
       simplest thing it can be over: one .dsp on one channel, loaded by
       Start.

       What is checked here is the half that needs a browser -- that the
       module's description became elements, and that moving one of them
       reaches the arg. That the description itself is right, and is the
       same description the desktop draws, is panelcheck's and
       panelcheck.mjs's. */
    await page.waitForSelector('#params .panelrow', { timeout: 60000 });

    const chanPanel = await page.evaluate(() => window.solo.chanParams());
    const drawn = await page.evaluate(() => ({
        rows: document.querySelectorAll('#params .panelrow').length,
        groups: document.querySelectorAll('#params .panelgroup').length,
        sliders: document.querySelectorAll(
            '#params input[type="range"]').length,
    }));

    check(chanPanel !== null && drawn.rows === chanPanel.rows.length,
          `the channel's parameters drew: ${drawn.rows} rows of ` +
          `${chanPanel?.rows?.length}`);

    check(drawn.groups === chanPanel.groups.length,
          `and a foldable block per group: ${drawn.groups} of ` +
          `${chanPanel.groups.length} (${chanPanel.groups.join(', ')})`);

    /* Every row of the .dsp this page loads is a slider; a selector would
       be a <select> and is counted out here so the claim stays exact. */
    const ranges = chanPanel.rows.filter((r) => r.kind === 0).length;

    check(drawn.sliders === ranges,
          `and a slider for each of the ${ranges} that is one`);

    /* A nudge, with the keyboard, because that is a real input event from
       the browser rather than a synthesised one.
     *
       Then the poll, which pushes what the module holds back into the
       widgets. That is the assertion: if the edit had not reached the arg
       the slider would snap back to where it was, since the page draws
       what the module says and never what it typed. */
    await page.evaluate(() =>
        document.querySelectorAll('#params input[type="range"]')[0].focus());

    const wasParam = await page.evaluate(() =>
        document.querySelectorAll('#params input[type="range"]')[0].value);

    await page.keyboard.press('ArrowRight');
    await page.keyboard.press('ArrowRight');

    const nudged = await page.evaluate(() =>
        document.querySelectorAll('#params input[type="range"]')[0].value);

    await page.evaluate(() => window.solo.pollChanParams());

    const polled = await page.evaluate(() =>
    {
        const range = document.querySelectorAll(
            '#params input[type="range"]')[0];

        return { value: range.value,
                 shown: range.nextElementSibling.value };
    });

    check(nudged !== wasParam && polled.value === nudged,
          `moving one reaches the arg and survives the poll: ` +
          `${wasParam} -> ${nudged}, and the module says ${polled.value}`);

    check(Number(polled.shown) === Number(nudged),
          `and the number box beside it agrees: ${polled.shown}`);

    /* And the poll does not type over the person.
     *
       The module's value arrives four times a second whether or not anyone
       asked, and it used to be written into every box on the panel. A number
       takes longer than a quarter second to type, so the digits were being
       replaced by the value that was still there -- an edit that could not be
       made at all rather than one that failed. Half a number is left in the
       box here, deliberately unconfirmed. */
    await page.evaluate(() =>
        document.querySelector('#params .value').focus());

    await page.keyboard.press('Control+A');
    await page.keyboard.type('0.12');

    await page.evaluate(() => window.solo.pollChanParams());
    await page.evaluate(() => window.solo.pollChanParams());

    const typing = await page.evaluate(() =>
        document.querySelector('#params .value').value);

    check(typing === '0.12',
          `a half-typed number survives the poll: "${typing}"`);

    /* While it is being typed into, the box is not showing the module: it
       holds what was typed and the module still holds something else. */
    const apart = await page.evaluate(() =>
    {
        const box = document.querySelector('#params .value');

        return { shown: box.value, range: box.previousElementSibling.value };
    });

    check(Number(apart.shown) !== Number(apart.range),
          `and holds what was typed, not what the module has: box ` +
          `${apart.shown}, slider ${apart.range}`);

    /* And it is let go of the moment it stops being typed into. Leaving the
       box is what confirms the number, so this is the edit landing and the
       box going back to showing what the module has -- which is the same
       thing, and is why the two agree again. */
    await page.evaluate(() => document.querySelector('#params .value').blur());
    await page.evaluate(() => window.solo.pollChanParams());

    const together = await page.evaluate(() =>
    {
        const box = document.querySelector('#params .value');

        return { shown: box.value, range: box.previousElementSibling.value };
    });

    check(Number(together.shown) === Number(together.range),
          `and the box follows the arg again once it is left alone: box ` +
          `${together.shown}, slider ${together.range}`);

    /* A time's slider is not even, so what it says and where it is are two
       things, and both have to outlast the poll. */
    const time = (await page.evaluate(() => window.solo.chanParams())).rows
        .find((r) => r.kind === 0 && r.units === 'ms' && r.hi >= 1000);
    const middle = time.lo > 0 ? Math.sqrt(time.lo * time.hi) : time.hi / 8;
    const timed = `#params [data-row="${time.id}"] input[type="range"]`;
    const reads = () => page.$eval(timed, (r) => ({
        box: Number(r.nextElementSibling.value), along: Number(r.value),
        said: r.getAttribute('aria-valuetext') }));
    const polledAt = async () =>
    {
        await page.evaluate(() => document.activeElement.blur());
        await page.evaluate(() => window.solo.pollChanParams());

        return reads();
    };

    await page.fill(timed, '0.5');

    const mid = await polledAt();

    check(Math.abs(mid.box - middle) < middle / 100 &&
          Math.abs(mid.along - 0.5) < 0.005 &&
          mid.said === `${mid.box} ms`,
          `half way along ${time.label}, ${time.lo} to ${time.hi} ms, is ` +
          `${Math.round(middle)}: ${JSON.stringify(mid)}`);

    await page.focus(timed);
    await page.keyboard.press('Home');

    const least = await reads();

    await page.keyboard.press('ArrowRight');
    await page.keyboard.press('ArrowRight');

    const risen = await polledAt();

    check(least.box === time.lo && risen.box > time.lo &&
          risen.box < 0.02 * time.hi,
          `and the arrow keys leave its foot: ${JSON.stringify(risen)}`);

    await pickMode(page, 'piece');
    await page.selectOption('#piece', PIECE);

    /* There are three loads on the way here, and every one of them ends
       by replacing every element in the knobs row: the mode switch loads
       what piece mode is about to play, choosing a piece loads that, and
       Load loads it again -- deliberately, since Load re-reads the .gen
       in the source box, which is editable.

       This used to wait for "a slider that is not the one the first load
       drew", on the reasoning that there were two. There are three, and
       the handle the wait compares against can already be stale when the
       wait first runs, in which case it returns at once having waited for
       nothing. Then the third load lands in the middle of the nudge
       below, the focused slider is replaced under it, the arrow key goes
       to <body>, and the value has not moved -- which is what CI printed,
       on a machine slow enough to let the load get that far behind.

       So the page is asked instead. It knows what it has queued; nothing
       out here can know it by counting. */
    await page.waitForSelector('#knobs input[type="range"]',
                               { timeout: 60000 });
    await page.click('#loadpiece');
    await page.evaluate(() => window.solo.settled());

    /* Drawn by panel.js off the module's own description of them
       (src/KnobPanel.cpp), so a row carries the number a command names it
       by as its id and the value spelled at the resolution its range asks
       for -- not at whatever three significant figures came to. */
    const knobs = await page.evaluate(() =>
        [...document.querySelectorAll('#knobs .panelrow')].map((line) =>
        {
            const range = line.querySelector('input[type="range"]');

            return { label: line.querySelector('label').textContent,
                     value: range.value,
                     shown: range.nextElementSibling.value };
        }));

    check(knobs.length > 0 &&
          knobs.every((k) => k.shown !== '' && k.label !== ''),
          `${PIECE}'s knobs drew, each with its label and its value: ` +
          knobs.map((k) => `${k.label}=${k.shown}`).join(', '));

    /* Moving a slider moves the number beside it -- the box a remote
       peer's move writes to on the room page as well.
     *
       With the keyboard, because that is a real input event from the
       browser: fill() sets the value itself and synthesises one, which
       is a weaker claim about a range input and a poor one to debug.
       Both numbers go in the message, since a slider that did not move
       and a number that did not follow it are different bugs. */
    const firstKnob = '#knobs .panelrow input[type="range"]';

    await page.focus(firstKnob);

    const was = await page.inputValue(firstKnob);

    await page.keyboard.press('ArrowRight');

    let now = await page.inputValue(firstKnob);

    /* At the top of its range there is nowhere rightwards to go. */
    if (now === was)
    {
        await page.keyboard.press('ArrowLeft');
        now = await page.inputValue(firstKnob);
    }

    const shown = await page.evaluate(
        (sel) => document.querySelector(sel).nextElementSibling.value,
        firstKnob);

    check(now !== was && Number(shown) === Number(now),
          `a nudge moves the slider and the number beside it: ` +
          `${was} -> ${now}, showing ${shown}`);

    /* An emptied box is not a knob set to zero.
     *
       A knob is delivered by a stamped command and not by tw_panel_edit, so
       nothing between the box and the write reads what is in it: Number('')
       is 0, and 0 is outside the range of plenty of a piece's knobs. Nor is
       a number typed past the end of the range applied unheld while the
       slider beside it clamps. */
    const knobBox = '#knobs .panelrow .value';

    await page.fill(knobBox, '');
    await page.evaluate((sel) => document.querySelector(sel).blur(), knobBox);
    await new Promise((r) => setTimeout(r, 300));

    const emptied = await page.evaluate((sel) =>
    {
        const box = document.querySelector(sel);

        return { shown: box.value,
                 range: box.previousElementSibling.value };
    }, knobBox);

    check(Number(emptied.range) === Number(now) &&
          Number(emptied.shown) === Number(now),
          `emptying a knob's box moves nothing: still ${emptied.shown}`);

    /* And past the end of its travel it goes to the end and not past it. */
    const knobMax = await page.evaluate((sel) =>
        document.querySelector(sel).previousElementSibling.max, knobBox);

    await page.fill(knobBox, String(Number(knobMax) * 10 + 1));
    await page.evaluate((sel) => document.querySelector(sel).blur(), knobBox);
    await new Promise((r) => setTimeout(r, 300));

    const past = await page.evaluate((sel) =>
    {
        const box = document.querySelector(sel);

        return { shown: box.value,
                 range: box.previousElementSibling.value };
    }, knobBox);

    check(Number(past.shown) === Number(knobMax) &&
          Number(past.range) === Number(knobMax),
          `and a number past its end is held to it: ${past.shown} of ` +
          `${knobMax}`);

    /* A computer key holds an on-screen key and lets it go.
     *
       The Escape is how the page hands the keyboard back from a box that
       is being typed into, and it is all this needs now. It used to
       reach in and blur whatever had the focus, because a slider dragged
       or a list chosen from kept the letters for itself; neither does
       any more (keyfocus.js). */
    await page.keyboard.press('Escape');
    await page.keyboard.down('z');
    await new Promise((r) => setTimeout(r, 200));

    const held = await page.evaluate(
        () => document.querySelectorAll('#keys .held').length);

    await page.keyboard.up('z');
    await new Promise((r) => setTimeout(r, 200));

    const released = await page.evaluate(
        () => document.querySelectorAll('#keys .held').length);

    check(held === 1 && released === 0,
          'a computer key holds one key on screen and lets it go ' +
          `(${held} down, ${released} up)`);

    /* And the same key typed into a text box plays nothing. */
    await page.evaluate(() =>
    {
        const d = document.getElementById('piecesource');

        d.hidden = false;
        d.open = true;
    });
    await page.click('#gen');
    await page.keyboard.down('z');
    await new Promise((r) => setTimeout(r, 200));

    const typed = await page.evaluate(
        () => document.querySelectorAll('#keys .held').length);

    await page.keyboard.up('z');
    check(typed === 0,
          'and a key typed into the source is editing, not a note');

    /* And a list touched with the pointer does not take them.
     *
       Choosing a piece or a patch left the focus on the <select>, and
       from then on every letter went to the list -- a keyboard that had
       to be won back by finding somewhere harmless to click. The Escape
       is for the browser's own popup, which the click opens and which
       owns the keyboard while it is up; the list keeps the focus after
       it, which is the state that used to be silent. What the rule is,
       and what happens to a list that is tabbed to rather than clicked,
       is keycheck.mjs's. */
    await page.keyboard.press('Escape');
    await page.click('#piece');
    await page.keyboard.press('Escape');

    await page.keyboard.down('z');
    await new Promise((r) => setTimeout(r, 200));

    const afterList = await page.evaluate(() => ({
        held: document.querySelectorAll('#keys .held').length,
        focused: document.activeElement?.id ?? '',
    }));

    await page.keyboard.up('z');

    check(afterList.held === 1,
          'and a key after the piece list is a note, with the list still ' +
          `focused (${afterList.focused || 'nothing'})`);

    /* ---- a MIDI keyboard ---- */

    await page.click('#midi');
    await page.waitForFunction(
        () => document.getElementById('midistatus').textContent !== 'asking...');

    check(await page.textContent('#midistatus') === 'Fake Keys' &&
          await page.evaluate(() => window.fakeMidi.asked?.sysex === false),
          'MIDI in asks without sysex and names the input: ' +
          await page.textContent('#midistatus'));

    const midiSend = (bytes) =>
        page.evaluate((b) => window.fakeMidi.send('k1', b), bytes);
    const sounding = () => page.evaluate(() => window.solo.sounding());
    const keyChannel = Number(await page.inputValue('#keychan'));

    /* Channel 4 on the wire, and the page's channel in the synth. */
    await midiSend([0x93, 60, 37]);
    await midiSend([0x93, 60, 90]);

    const midiDown = await sounding();

    check(midiDown.length === 1 && midiDown[0].note === 60 &&
          midiDown[0].velocity === 37 && midiDown[0].count === 1 &&
          midiDown[0].channel === keyChannel,
          'a MIDI note on plays its note at its velocity on the page\'s ' +
          'channel, and a repeat is dropped: ' + JSON.stringify(midiDown));

    /* The focus moving is the computer keys' loss and not the MIDI
       keyboard's: its note off arrives wherever the focus is. */
    await page.evaluate(() => window.dispatchEvent(new Event('blur')));
    await page.keyboard.press('Escape');

    check((await sounding()).length === 1,
          'and it stays down across a blur and an Escape');

    await midiSend([0x93, 60, 0]);

    check((await sounding()).length === 0,
          'a note on at velocity 0 lets it go');

    /* The sustain pedal, onto the key channel's SusPedal. */
    const pedals = () => page.evaluate(() => window.chanargs
        .filter((c) => c.name === 'SusPedal')
        .map((c) => `${c.channel}:${c.value}`).join(' '));

    await midiSend([0xb3, 64, 127]);
    await midiSend([0xb3, 64, 0]);

    check(await pedals() === `${keyChannel}:127 ${keyChannel}:0`,
          'the sustain pedal goes down and up on the key channel\'s ' +
          `SusPedal: ${await pedals()}`);

    /* Channel pressure, and the expression and mod wheel unmapped, onto
       the key channel's chanargs of their names. */
    const controls = () => page.evaluate(() => window.chanargs
        .filter((c) => ['Pressure', 'Expression', 'ModWheel'].includes(c.name))
        .map((c) => `${c.name} ${c.channel}:${c.value}`).join(', '));

    await midiSend([0xd3, 64]);
    await midiSend([0xb3, 11, 100]);
    await midiSend([0xb3, 1, 20]);

    check(await controls() === `Pressure ${keyChannel}:64, ` +
          `Expression ${keyChannel}:100, ModWheel ${keyChannel}:20`,
          'channel pressure, expression and the mod wheel go on the key ' +
          `channel's Pressure, Expression and ModWheel: ${await controls()}`);

    await midiSend([0xb3, 64, 127]);

    await midiSend([0x80, 60, 0]);
    await midiSend([0x90, 62, 100]);
    await page.evaluate(() => window.fakeMidi.unplug('k1'));

    check((await sounding()).length === 0 &&
          (await pedals()).endsWith(`${keyChannel}:127 ${keyChannel}:0`) &&
          /no MIDI inputs/.test(await page.textContent('#midistatus')),
          'an unplugged keyboard lets go of what it held, pedal included: ' +
          await page.textContent('#midistatus'));

    await page.evaluate(() => window.fakeMidi.plug('k2', 'Other Keys'));
    await page.evaluate(() => window.fakeMidi.send('k2', [0x90, 64, 100]));

    check((await sounding()).length === 1 &&
          await page.textContent('#midistatus') === 'Other Keys',
          'one plugged in later is listened to');

    /* Routes, set through the harness's hook: MIDI channel 2 split onto
       engine channels 4 and 7, channel 3 layered onto 5 and 8, channel 1
       still the key channel's. Each off goes where its on went after the
       routes are taken away, and the pedal comes up where it went down. */
    {
        const k2 = (bytes) =>
            page.evaluate((b) => window.fakeMidi.send('k2', b), bytes);
        const routed = () => page.evaluate(() => window.solo.routed().join(','));

        await page.evaluate(() => window.solo.midiRoutes('machine', [
            { midi: 1, engine: 3, lo: 0, hi: 59 },
            { midi: 1, engine: 6, lo: 60, hi: 127 },
            { midi: 2, engine: 4 }, { midi: 2, engine: 7 }]));
        await k2([0x91, 59, 100]);
        await k2([0x91, 60, 100]);
        await k2([0x92, 64, 100]);
        await k2([0xb1, 64, 127]);

        const on = await routed();
        const down = await pedals();
        const base = (await sounding()).map((h) => h.note).join(',');

        await page.evaluate(() => window.solo.midiRoutes('machine', []));
        await k2([0x81, 59, 0]);
        await k2([0x81, 60, 0]);
        await k2([0x82, 64, 0]);
        await k2([0xb1, 64, 0]);

        const off = await routed();
        const up = await pedals();

        check(on === '3 59,4 64,6 60,7 64' && base === '64' &&
              down.endsWith('3:127 6:127') && off === '' &&
              up.endsWith('3:127 6:127 3:0 6:0'),
              'routed MIDI channels play their split and their layer, and ' +
              'let go where they went after the routes are gone: ' +
              JSON.stringify({ on, base, off, up: up.slice(-24) }));

        /* Channel pressure, expression and the mod wheel follow a routed
           MIDI channel as its pedal does: channel 2 layered onto 4 and 7,
           channel 3 routed off, so it sends nowhere. */
        await page.evaluate(() => window.solo.midiRoutes('machine', [
            { midi: 2, engine: 4 }, { midi: 2, engine: 7 },
            { midi: 3, engine: -1 }]));

        const before = (await controls()).length;

        await k2([0xd2, 50]);
        await k2([0xb2, 11, 90]);
        await k2([0xb2, 1, 30]);
        await k2([0xd3, 60]);
        await k2([0xb3, 11, 60]);

        const sent = (await controls()).slice(before).replace(/^, /, '');

        await page.evaluate(() => window.solo.midiRoutes('machine', []));
        check(sent === 'Pressure 4:50, Pressure 7:50, Expression 4:90, ' +
              'Expression 7:90, ModWheel 4:30, ModWheel 7:30',
              'channel pressure, expression and the mod wheel go where a ' +
              `routed MIDI channel's notes go, and nowhere for one routed off: ${sent}`);

        /* A key and a pedal held before a route names their channel: the
           key struck again is dropped, its off lets go of the one there
           is, and the pedal comes up on the key channel as well as where
           the route reaches. */
        await k2([0x93, 65, 100]);
        await k2([0xb3, 64, 127]);
        await page.evaluate(() => window.solo.midiRoutes('machine',
                                                        [{ midi: 3, engine: 9 }]));
        await k2([0x93, 65, 100]);

        const twice = await routed();

        await k2([0x83, 65, 0]);
        await k2([0xb3, 64, 0]);
        await page.evaluate(() => window.solo.midiRoutes('machine', []));

        const held = (await sounding()).map((h) => h.note).join(',');
        const kc = Number(await page.inputValue('#keychan'));
        const lifted = await pedals();

        check(twice === '' && held === '64' &&
              lifted.endsWith(`${kc}:127 9:0 ${kc}:0`),
              'a key and a pedal held before a route takes their channel ' +
              'let go where they went: ' +
              JSON.stringify({ twice, held, lifted: lifted.slice(-20) }));

        /* A key on the key channel and a routed one on the same channel
           and note: one voice, on with the first and off with the
           last. */
        const kc2 = Number(await page.inputValue('#keychan'));
        const voice = () => page.evaluate((k) => window.midis
            .filter((m) => m.endsWith(` ${k} 62`)).join(','), kc2);

        await page.evaluate(() => { window.midis.length = 0; });
        await page.evaluate((k) => window.solo.midiRoutes('machine',
            [{ midi: 5, engine: k }]), kc2);
        await k2([0x90, 62, 100]);
        await k2([0x95, 62, 100]);
        await k2([0x80, 62, 0]);

        const between = await voice();

        await k2([0x85, 62, 0]);
        await page.evaluate(() => window.solo.midiRoutes('machine', []));

        const after = await voice();

        check(between === `midion ${kc2} 62` &&
              after === `midion ${kc2} 62,midioff ${kc2} 62`,
              'a note held on one channel by a key and a routed key is one ' +
              'voice, off with the last: ' + JSON.stringify({ between, after }));

        /* Two keyboards' pedals routed onto one engine channel: it comes
           up when the last of them does, whether it lets up or goes. */
        await page.evaluate(() => window.fakeMidi.plug('k3', 'Third Keys'));
        await page.evaluate(() => window.solo.midiRoutes('machine',
                                                        [{ midi: 4, engine: 10 }]));
        await k2([0xb4, 64, 127]);
        await page.evaluate(() => window.fakeMidi.send('k3', [0xb4, 64, 127]));
        await k2([0xb4, 64, 0]);

        const stillDown = await pedals();

        await page.evaluate(() => window.fakeMidi.unplug('k3'));

        const gone = await pedals();

        await page.evaluate(() => window.solo.midiRoutes('machine', []));
        check(stillDown.endsWith('10:127 10:127') &&
              gone.endsWith('10:127 10:127 10:0'),
              'a pedal two keyboards route onto one channel comes up with ' +
              'the last of them: ' +
              JSON.stringify({ stillDown: stillDown.slice(-16),
                               gone: gone.slice(-20) }));

        /* A piece's `midiin' split: MIDI channel 2 below C4 to `low', from
           C4 up to `high'; loading a piece without one puts channel 2
           back on the key channel. */
        const was = await page.$eval('#gen', (e) => e.value);
        const load = async (text) =>
        {
            await page.evaluate((t) =>
            {
                document.getElementById('gen').value = t;
            }, text);
            await page.click('#loadpiece');
            await page.evaluate(() => window.solo.settled());
        };

        await load('tempo 120;\n' +
                   'instrument low { dsp "organ0.dsp";' +
                   ' midiin = 2 { high = B3; }; };\n' +
                   'instrument high { dsp "organ0.dsp";' +
                   ' midiin = 2 { low = C4; }; };\n' +
                   'chain c { stage g gen::euclid { steps = 4; fills = 1;' +
                   ' notes = "C4"; period = 0.5 s; hold = 0.1 s; };' +
                   ' sink { instrument = low; }; };\n');

        await k2([0x91, 59, 100]);
        await k2([0x91, 60, 100]);

        const split = await routed();

        await k2([0x81, 59, 0]);
        await k2([0x81, 60, 0]);
        await load('tempo 120;\n' +
                   'chain c { stage g gen::euclid { steps = 4; fills = 1;' +
                   ' notes = "C4"; period = 0.5 s; hold = 0.1 s; };' +
                   ' sink { channel = 1; }; };\n');
        await k2([0x91, 61, 100]);

        const plain = await routed();
        const keyed = (await sounding()).map((h) => h.note).join(',');

        await k2([0x81, 61, 0]);

        /* A key played while a load is aiming goes to the new piece's
           instrument: `second' on channel 2 in the first piece, `solo'
           on channel 1 in the one loading. */
        await load('tempo 120;\n' +
                   'instrument first { dsp "organ0.dsp"; };\n' +
                   'instrument second { dsp "organ0.dsp"; midiin = 2; };\n' +
                   'chain c { stage g gen::euclid { steps = 4; fills = 1;' +
                   ' notes = "C4"; period = 0.5 s; hold = 0.1 s; };' +
                   ' sink { instrument = first; }; };\n');
        await page.evaluate(() => window.solo.holdAim());
        await page.evaluate(() =>
        {
            document.getElementById('gen').value =
                'tempo 120;\n' +
                'instrument solo { dsp "organ0.dsp"; midiin = 2; };\n' +
                'chain c { stage g gen::euclid { steps = 4; fills = 1;' +
                ' notes = "C4"; period = 0.5 s; hold = 0.1 s; };' +
                ' sink { instrument = solo; }; };\n';
        });
        await page.click('#loadpiece');
        await page.waitForFunction(() => window.solo.aimHeld(), null,
                                   { timeout: 15000 });
        await k2([0x91, 62, 100]);

        const midLoad = await routed();

        await k2([0x81, 62, 0]);
        await page.evaluate(() => window.solo.releaseAim());
        await page.evaluate(() => window.solo.settled());
        check(midLoad === '0 62',
              'a key played while a piece is loading plays the new piece: ' +
              midLoad);

        /* Patch graph shows the current channel's instrument, live on that
           channel, whichever of two playing one file it is. */
        {
            const chain = (n, to) => `chain ${n} { stage g gen::euclid { ` +
                'steps = 4; fills = 1; notes = "C4"; period = 0.5 s; ' +
                `hold = 0.1 s; }; sink { instrument = ${to}; }; };\n`;
            const seen = [];
            const keysWere = await page.inputValue('#keychan');
            const three = 'tempo 120;\n' +
                'instrument one { dsp "organ0.dsp"; };\n' +
                'instrument two { dsp "amb01.dsp"; };\n' +
                'instrument three { dsp "organ0.dsp"; };\n' +
                chain('a', 'one') + chain('b', 'two') + chain('c', 'three');

            await load(three);

            for (const inst of await page.evaluate(() =>
                     window.solo.instruments()))
            {
                await page.selectOption('#paramchan',
                                        { value: String(inst.channel) });
                await page.evaluate(() => window.solo.settled());
                seen.push({ ...inst,
                            graph: await page.inputValue('#nodefile'),
                            on: await page.evaluate(() =>
                                window.solo.node()?.channel) });
            }

            check(seen.length === 3 &&
                  seen.every((s) => s.graph === s.dsp && s.on === s.channel),
                  'Patch graph shows the current channel\'s instrument, live ' +
                  `on that channel: ${JSON.stringify(seen)}`);

            /* ...and a file picked in its File list stays through a load of
               the same piece, as after a graph edit. */
            const other = seen[seen.length - 1].dsp === 'amb01.dsp'
                ? 'organ0.dsp' : 'amb01.dsp';

            /* The pane is in the drawer here, so as its change would. */
            await page.$eval('#nodefile', (s, v) =>
            {
                s.value = v;
                s.dispatchEvent(new Event('change'));
            }, other);
            await load(three);

            const kept = await page.inputValue('#nodefile');

            check(kept === other,
                  'a file picked in the graph\'s File list stays through a ' +
                  `load of the same piece: picked ${other}, shown ${kept}`);

            await page.selectOption('#paramchan', { value: keysWere });
            await page.evaluate(() => window.solo.settled());
        }

        await load(was);

        /* Each half on a channel of its own: the two instruments'. */
        const halves = split.split(',').map((h) => h.split(' '));
        const lo = halves.find((h) => h[1] === '59');
        const hi = halves.find((h) => h[1] === '60');

        check(halves.length === 2 && lo && hi && lo[0] !== hi[0] &&
              plain === '' && keyed.split(',').includes('61'),
              'a piece\'s midiin split routes MIDI in, and a piece without ' +
              'one gives the channel back: ' +
              JSON.stringify({ split, plain, keyed }));
    }

    await page.click('#midi');

    check((await sounding()).length === 0 &&
          await page.textContent('#midi') === 'MIDI in',
          'and closing MIDI in lets go of it');

    /* ---- the session grid ----
     *
     * The piece's form read from its text: a column per section, a row
     * per chain and knob. A chain's cell turned off and back on comes
     * back at its level; typed values and a knob's value taken out go
     * into the text; a row's name makes its channel current. Playing, a
     * heading cues its section for the end of the one playing, with
     * Shift for the next bar, said when it starts; stopped, it goes
     * there. Muting the chain a cue knob follows asks first. */
    {
        const modeWas = await page.$eval('#mode', (e) => e.value);

        await pickMode(page, 'piece');
        await page.evaluate(() => window.solo.settled());

        const was = await page.$eval('#gen', (e) => e.value);
        const keysWere = await page.$eval('#keychan', (e) => e.value);
        const load = async (text) =>
        {
            await page.evaluate((t) =>
            {
                document.getElementById('gen').value = t;
            }, text);
            await page.click('#loadpiece');
            await page.evaluate(() => window.solo.settled());
        };
        const settled = () => page.evaluate(() => window.solo.settled());
        const gen = () => page.evaluate(() => window.solo.genText());
        const line = async (name) =>
            (await gen()).match(new RegExp(`^section ${name} .*$`, 'm'))?.[0];
        const cell = (r, c) => `#sessiongrid [data-r="${r}"][data-c="${c}"]`;
        const grid = () => page.$eval('#sessiongrid', (g) =>
            g.querySelector('caption').textContent + ' | ' +
            [...g.querySelectorAll('tr')].map((tr) =>
                [...tr.children].map((c) => c.textContent).join(' '))
                .join(' | '));
        const kick = 'chain kick { stage g gen::euclid { steps = 4; ' +
                     'fills = 4; notes = "C2"; period = 0.5 s; ' +
                     'hold = 0.1 s; }; sink { channel = 3; }; };\n';

        await load('tempo 120;\n@k = 0.5;\n' +
                   'section intro 3 bars { kick = 0.75; @k = 0.25; };\n' +
                   'section verse 1 bars { };\n' +
                   'section chorus 1 bars hold { };\nsection end;\n' + kick);

        const read = await grid();

        check(read === 'Ends after chorus |  intro3 bars verse1 bars ' +
                       'chorus1 bars, hold | kick 0.75 1 1 | @k 0.25  ',
              `the session grid reads the piece's form: ${read}`);

        await page.click(cell(1, 1));
        await settled();

        const off = await line('intro');

        await page.click(cell(1, 1));
        await settled();

        const on = await line('intro');

        check(/kick = 0;/.test(off) && /kick = 0\.75;/.test(on),
              `a chain's cell turned off comes back at its level: ${off} ` +
              `then ${on}`);

        await page.click(cell(2, 2));
        await page.keyboard.type('0.6');
        await page.keyboard.press('Enter');
        await settled();
        await page.focus(cell(2, 1));
        await page.keyboard.press('Delete');
        await settled();
        await page.focus(cell(1, 3));
        await page.keyboard.press('Enter');
        await page.keyboard.type('1.2');
        await page.keyboard.press('Enter');
        await settled();

        const typed = [await line('intro'), await line('verse'),
                       await line('chorus')];

        /* Opened on a value finer than the cell shows and let go of
           with Enter: the value as it was, not as shown. */
        await page.focus(cell(1, 2));
        await page.keyboard.press('Enter');
        await page.keyboard.type('0.12345');
        await page.keyboard.press('Enter');
        await settled();
        await page.focus(cell(1, 2));
        await page.keyboard.press('Enter');
        await page.keyboard.press('Enter');
        await settled();
        typed.push(await line('verse'));

        check(!/@k/.test(typed[0]) && /\{ @k = 0\.6; \}/.test(typed[1]) &&
              /kick = 1\.2;/.test(typed[2]) &&
              /kick = 0\.12345;/.test(typed[3]),
              'a value typed into a cell, and a knob\'s taken out with ' +
              'Delete, go into the text, and one opened and kept stays ' +
              `as it was: ${JSON.stringify(typed)}`);

        /* Arrows from the knob's first cell: up to the chain, right to
           its next section; one cell in the tab order. */
        await page.focus(cell(2, 1));
        await page.keyboard.press('ArrowUp');
        await page.keyboard.press('ArrowRight');

        const moved = await page.evaluate(() =>
            [document.activeElement.dataset.r, document.activeElement.dataset.c,
             document.querySelectorAll('#sessiongrid [tabindex="0"]').length]
                .join(','));

        check(moved === '1,2,1',
              `the arrows move between the grid's cells: ${moved}`);

        await page.click(cell(2, 0));
        await settled();

        const knobKeys = await page.$eval('#keychan', (e) => e.value);

        await page.click(cell(1, 0));
        await settled();

        const picked = await page.$eval('#keychan', (e) => e.value);
        const marked = await page.textContent(cell(1, 0));

        check(knobKeys === keysWere && picked === '2' && marked === '▸ kick',
              'a chain\'s name makes its channel current, and a knob\'s ' +
              `does not: ${JSON.stringify({ knobKeys, picked, marked })}`);

        /* Stopped, a heading goes there; playing, chorus cued for the end
           of intro's three bars, at 6 s, and with Shift for the next bar
           line after the click: 2 s a bar. */
        await page.click(cell(0, 2));
        await settled();

        const seeked = await page.waitForFunction(
            () => window.solo.transport()?.section === 1, null,
            { polling: 20, timeout: 5000 }).then(() => 1, () => -1);
        const lands = async (shift) =>
        {
            await page.click('#rewind');
            await page.waitForFunction(
                () => (window.solo.transport()?.now ?? 1) < 0.2, null,
                { polling: 20, timeout: 10000 });
            await play(page);
            await page.waitForFunction(
                () => (window.solo.transport()?.now ?? 0) > 0.3, null,
                { polling: 20, timeout: 10000 });
            const clicked = await page.evaluate(
                () => window.solo.transport().now);

            await page.click(cell(0, 3), { modifiers: shift ? ['Shift'] : [] });

            const cued = await page.waitForFunction(
                () => window.solo.transport()?.sectionCued === 2, null,
                { polling: 20, timeout: 5000 }).then(() => true, () => false);
            const shown = await page.waitForFunction(
                () => document.querySelector('#sessiongrid th.cued') !== null,
                null, { timeout: 5000 }).then(() => true, () => false);
            const barSays = await page.textContent('#position');
            const at = await page.waitForFunction(() =>
            {
                const t = window.solo.transport();

                return t?.section === 2 ? t.now : false;
            }, null, { polling: 20, timeout: 10000 })
                .then((h) => h.jsonValue(), () => -1);

            await page.waitForFunction(() => /chorus starts/.test(
                document.getElementById('sessionsaid').textContent),
                null, { timeout: 5000 }).catch(() => {});

            const said = await page.textContent('#sessionsaid');

            await stop(page);
            await settled();

            return { cued, shown, at: +at.toFixed(1), said, barSays,
                     bar: Math.ceil(clicked / 2) * 2 };
        };
        const end = await lands(false);
        const bar = await lands(true);

        check(seeked === 1 && end.cued && end.shown && end.at >= 5.9 &&
              end.at < 6.5 && bar.cued && bar.at >= bar.bar - 0.1 &&
              bar.at < bar.bar + 0.5 && bar.bar < 6 &&
              end.said === 'chorus starts' &&
              /^intro 1\.[1-4] then chorus$/.test(end.barSays),
              'a heading cues its section, for the end of the one playing ' +
              'or with Shift the next bar, and stopped goes there: ' +
              JSON.stringify({ seeked, end, bar }));

        /* A value typed while the piece plays on into the next section,
           which marks the headings again: it goes in on Enter. */
        await page.click('#rewind');
        await page.waitForFunction(
            () => (window.solo.transport()?.now ?? 1) < 0.2, null,
            { polling: 20, timeout: 10000 });
        await play(page);
        await page.click(cell(2, 3));
        await page.keyboard.type('0.4');
        await page.waitForFunction(
            () => window.solo.transport()?.section === 1, null,
            { polling: 20, timeout: 10000 });
        await page.keyboard.press('Enter');
        await settled();
        await stop(page);
        await settled();

        const across = await line('chorus');

        check(/@k = 0\.4;/.test(across ?? ''),
              `a value typed as the sections change goes in: ${across}`);

        /* The section above the grid: each edit to the one the keyboard
           is in, read back from the text. After every one the grid's
           columns are the text's sections in order, and the keyboard is
           on the section the edit names. */
        await load('tempo 120;\n' +
                   'section intro 1 bars { kick = 0.5; };\n' +
                   'section verse 1 bars { };\nsection chorus 1 bars { };\n' +
                   kick);

        const sections = async () =>
            [...(await gen()).matchAll(/^section (?!end;|loop )(\S+) (.*)$/gm)]
                .map((m) => `${m[1]} ${m[2]}`);
        const onto = async (name) =>
        {
            await page.click(cell(0, (await page.$$eval(
                '#sessiongrid thead th', (h) => h.map((t) =>
                    t.querySelector('.name').textContent)))
                .indexOf(name) + 1));
            await settled();
        };
        const field = async (id, value) =>
        {
            await page.fill(id, value);
            await page.press(id, 'Enter');
            await settled();
        };
        const press = async (id) =>
        {
            await page.click(id, { timeout: 5000 }).catch(() => {});
            await settled();
        };
        const ending = async (value) =>
        {
            await page.selectOption('#sessionend', value);
            await settled();
        };
        const steps = [
            ['rename', async () => { await onto('intro');
                                     await field('#sessionname', 'opening'); },
             'opening',
             ['opening 1 bars { kick = 0.5; };', 'verse 1 bars { };',
              'chorus 1 bars { };']],
            ['length', async () => { await onto('verse');
                                     await field('#sessionlength', '2 bars'); },
             'verse', ['opening 1 bars { kick = 0.5; };', 'verse 2 bars { };',
                       'chorus 1 bars { };']],
            ['hold', async () => { await onto('chorus');
                                   await press('#sessionhold'); },
             'chorus', ['opening 1 bars { kick = 0.5; };', 'verse 2 bars { };',
                        'chorus 1 bars hold { };']],
            ['duplicate', async () => { await onto('opening');
                                        await press('#sessiondup'); },
             'opening2', ['opening 1 bars { kick = 0.5; };',
                        'opening2 1 bars { kick = 0.5; };', 'verse 2 bars { };',
                        'chorus 1 bars hold { };']],
            ['later', () => press('#sessionright'), 'opening2',
             ['opening 1 bars { kick = 0.5; };', 'verse 2 bars { };',
              'opening2 1 bars { kick = 0.5; };', 'chorus 1 bars hold { };']],
            ['earlier to the top', async () => {
                await press('#sessionleft'); await press('#sessionleft'); },
             'opening2', ['opening2 1 bars { kick = 0.5; };',
                        'opening 1 bars { kick = 0.5; };', 'verse 2 bars { };',
                        'chorus 1 bars hold { };']],
            ['add after', async () => { await onto('verse');
                                        await press('#sessionadd'); },
             'part', ['opening2 1 bars { kick = 0.5; };',
                      'opening 1 bars { kick = 0.5; };', 'verse 2 bars { };',
                      'part 1 bars { };', 'chorus 1 bars hold { };']],
            ['remove', () => press('#sessionremove'), 'chorus',
             ['opening2 1 bars { kick = 0.5; };',
              'opening 1 bars { kick = 0.5; };', 'verse 2 bars { };',
              'chorus 1 bars hold { };']],
            ['remove the last', () => press('#sessionremove'), 'verse',
             ['opening2 1 bars { kick = 0.5; };',
              'opening 1 bars { kick = 0.5; };', 'verse 2 bars { };']],
            ['a name left, not entered', async () => {
                await page.fill('#sessionname', 'coda');
                await page.focus(cell(1, 1));
                await settled(); },
             'verse', ['opening2 1 bars { kick = 0.5; };',
                       'opening 1 bars { kick = 0.5; };',
                       'verse 2 bars { };']],
        ];
        const went = [];

        for (const [what, act, keyed, want] of steps)
        {
            await act();

            const now = await sections();
            const shown = await page.$$eval('#sessiongrid thead th .name',
                (h) => h.map((t) => t.textContent));
            const at = await page.$eval('#sessionname', (e) => e.value);

            if (now.join('|') !== want.join('|') ||
                shown.join('|') !== now.map((l) => l.split(' ')[0]).join('|') ||
                at !== keyed)
                went.push({ what, now, shown, at });
        }

        check(went.length === 0,
              'each edit to a section goes into the text, the grid shows ' +
              `the text's sections and the keyboard follows: ` +
              JSON.stringify(went));

        const ends = [];

        for (const name of ['opening2', 'verse'])
        {
            await onto(name);
            ends.push(await page.$eval('#sessionleft', (e) => e.disabled),
                      await page.$eval('#sessionright', (e) => e.disabled));
        }

        check(ends.join() === 'true,false,false,true',
              'a section moves no earlier than first or later than last: ' +
              ends.join());

        await ending('ends');

        const ended = /^section end;$/m.test(await gen());

        await ending('loop:verse');

        const looped = /^section loop verse;$/m.test(await gen());

        await ending('cycles');

        const cycles = !/^section (end|loop)\b/m.test(await gen());
        const caption = await page.textContent('#sessiongrid caption');

        check(ended && looped && cycles &&
              caption === 'Repeats from the first',
              'how the list ends is chosen under the grid: ' +
              JSON.stringify({ ended, looped, cycles, caption }));

        /* The one section taken out leaves nothing to go to, and the
           next piece's grid starts on its first section. */
        await load('tempo 120;\nsection a 1 bars { };\n' + kick);
        await onto('a');
        await press('#sessionremove');

        const emptied = await page.textContent('#sessiongrid');

        await load('tempo 120;\nsection x 1 bars { };\n' +
                   'section a 1 bars { };\n' + kick);

        const first = await page.$eval('#sessionname', (e) => e.value);

        check(emptied === 'This piece has no sections.' && first === 'x',
              'the last section taken out, the next piece starts on its ' +
              `first: ${JSON.stringify({ emptied, first })}`);

        /* With `cue @act': muting the chain that writes it asks; no
           leaves the piece as it was, yes mutes it. */
        await load('tempo 120;\n@act = 0;\n' +
                   'section a 1 bars { };\nsection b 1 bars { };\n' +
                   'chain conductor { stage g gen::euclid { steps = 4; ' +
                   'fills = 1; notes = "C2"; period = 0.5 s; ' +
                   'hold = 0.1 s; }; sink { knob = @act; }; };\n' +
                   kick + 'cue @act 1 bars;\n');

        const asked = [];
        const answer = (yes) => (d) =>
        {
            asked.push(d.message());
            return yes ? d.accept() : d.dismiss();
        };
        let reply = answer(false);
        const dialog = (d) => reply(d);

        let kept, muted;

        page.on('dialog', dialog);

        try
        {
            await page.click(cell(1, 1));
            await settled();
            kept = await line('a');
            reply = answer(true);
            await page.click(cell(1, 1));
            await settled();
            muted = await line('a');
        }
        finally
        {
            page.off('dialog', dialog);
        }

        check(asked.length === 2 && /@act/.test(asked[0]) &&
              kept === 'section a 1 bars { };' &&
              /conductor = 0;/.test(muted),
              'muting the chain a cue knob follows asks first: ' +
              JSON.stringify({ asked, kept, muted }));

        /* And under the cue, what would renumber the sections is
           refused and said, and a rename is not. */
        const before = await gen();
        const said = (re) => page.waitForFunction((r) => new RegExp(r).test(
            document.getElementById('sessionsaid').textContent), re.source,
            { timeout: 5000 }).then(() => true, () => false);
        const refused = [];

        for (const id of ['#sessionright', '#sessiondup', '#sessionremove',
                          '#sessionadd'])
        {
            await page.$eval('#sessionsaid', (e) => { e.textContent = ''; });
            await press(id);
            refused.push(await gen() === before && await said(/@act/) &&
                         await page.$eval('#sessionname', (e) => e.value));
        }

        await page.$eval('#sessionsaid', (e) => { e.textContent = ''; });
        await field('#sessionname', 'start');

        const reserved = await gen() === before && await said(/'start'/) &&
                         await page.$eval('#sessionname', (e) => e.value);

        await field('#sessionname', 'first');

        const renamed = /^section first /m.test(await gen());

        check(refused.join() === 'a,a,a,a' && reserved === 'a' && renamed,
              'under a cue knob, an edit that renumbers sections is ' +
              'refused and said and the keyboard stays, a reserved name ' +
              'too, and a rename goes in: ' +
              JSON.stringify({ refused, reserved, renamed }));

        const findings = await axeFindings(page, ['#evolve']);

        check(findings.length === 0,
              'the page has no accessibility findings with the session ' +
              `grid on it: ${findings}`);

        await page.click('#rewind');
        await load(was);
        await page.selectOption('#keychan', keysWere);
        await pickMode(page, modeWas);
        await settled();
    }

    /* ---- a camera ---- */

    const cameraHolds = (note) => page.waitForFunction(
        (n) => window.solo.sounding().some((h) => h.note === n && h.camera === 1),
        note, { timeout: 10000 }).then(() => true, () => false);
    const quiet = () => page.waitForFunction(
        () => window.solo.sounding().length === 0,
        null, { timeout: 10000 }).then(() => true, () => false);

    await page.click('#camera');
    await page.waitForFunction(
        () => document.getElementById('camerastatus').textContent !== 'asking...');
    check(await page.textContent('#camerastatus') === 'strike the zones' &&
          !(await page.isHidden('#camerazones')),
          'the camera opens and shows its zones: ' +
          await page.textContent('#camerastatus'));

    /* The camera's bottom right is the player's bottom left: zone 7, the
       air harp's C4. */
    await page.waitForTimeout(500);
    await page.evaluate(() => window.fakeCamera.show([5 / 6, 5 / 6], true));

    const struck = await cameraHolds(60);

    /* In one go, so the zone has no frame in which to strike it again. */
    const blurred = await page.evaluate(() =>
    {
        window.dispatchEvent(new Event('blur'));

        return window.solo.sounding();
    });

    check(struck && blurred.some((h) => h.note === 60 && h.camera === 1),
          'a hand struck into the player\'s bottom left plays C4, and a ' +
          'blur leaves it down: ' + JSON.stringify(blurred));

    await page.evaluate(() => window.fakeCamera.show([5 / 6, 5 / 6]));
    check(await quiet(), 'held still, it lets the note go');

    await page.evaluate(() => window.fakeCamera.show(null));
    await page.waitForTimeout(500);
    await page.evaluate(() =>
    {
        window.camReplies = [];
        window.fakeCamera.show([5 / 6, 5 / 6], true);
    });

    const strikeWaiting = await page.waitForFunction(
        () => window.camReplies.some((e) => e.data.notes?.some(([n, v]) => n === 60 && v > 0)),
        null, { timeout: 10000 }).then(() => true, () => false);

    /* In one go: the mode change lets the camera's notes go, and then the
       strike it had not read yet arrives. */
    const changed = await page.evaluate(() =>
    {
        window.fakeCamera.show(null);
        document.getElementById('mode').dispatchEvent(new Event('change'));
        window.camReplay();

        return window.solo.sounding();
    });

    check(strikeWaiting && !changed.some((h) => h.camera > 0),
          'a strike the page reads after a mode change plays nothing: ' +
          `${strikeWaiting ? '' : 'never struck, '}${JSON.stringify(changed)}`);
    await page.evaluate(() => window.solo.settled());
    check(await quiet(), 'and nothing is left down');

    await page.evaluate(() => window.fakeCamera.show(null));
    await page.waitForTimeout(500);
    await page.evaluate(() => window.fakeCamera.show([5 / 6, 5 / 6], true));

    /* Frozen the moment the note is seen held, so that only the watchdog
       can let it go. */
    const frozeHolding = await page.evaluate(async () =>
    {
        for (const until = performance.now() + 10000; performance.now() < until;)
        {
            if (window.solo.sounding().some((h) => h.note === 60 && h.camera === 1))
            {
                window.fakeCamera.freeze();
                return true;
            }
            await new Promise((r) => setTimeout(r, 5));
        }
        return false;
    });
    const letGo = await quiet();

    check(frozeHolding && letGo,
          'a feed that stops lets go of what the camera held: ' +
          `${frozeHolding ? 'held' : 'never held'}, ` +
          `${letGo ? 'let go' : 'still down'}`);

    await page.click('#camera');
    check(await page.textContent('#camera') === 'Camera' &&
          await page.isHidden('#camerazones'),
          'and the camera closes');

    await page.evaluate(() => { window.camWorkerRefused = true; });
    await page.click('#camera');
    await page.waitForFunction(
        () => document.getElementById('camerastatus').textContent !== 'asking...');

    const refused = await page.evaluate(() =>
    {
        window.camWorkerRefused = false;
        window.fakeCamera.freeze();

        return window.fakeCamera.stream.getTracks().map((t) => t.readyState);
    });

    check(!refused.includes('live') && await page.textContent('#camera') === 'Camera',
          'a worker that will not start lets the camera go: ' +
          `${JSON.stringify(refused)}, ${await page.textContent('#camerastatus')}`);

    /* ---- the composer view ---- */

    /* A piece with a picture that is a control: colony's Life board.
       Choosing it loads it; the mirror is sent the same load and says
       what it has, which is where the buttons below come from. */
    await page.selectOption('#piece', COMPOSER_PIECE);
    await page.waitForSelector('#composerpaint:not([hidden])',
                               { timeout: 60000 });

    /* The first frame that reaches the page: the canvas is sized to the
       drawing and the drawing is on it. A blank canvas of the right size
       would mean the list arrived and replayed into nothing. */
    await page.waitForFunction(() =>
    {
        const c = document.getElementById('composer');

        return c.width > 0 && c.height > 0;
    }, null, { timeout: 60000 });

    const ink = () => page.evaluate(() =>
    {
        const c = document.getElementById('composer');
        const d = c.getContext('2d').getImageData(0, 0, c.width, c.height)
                   .data;
        let sum = 0;

        /* Away from the ground, which the corner is: darker on a light
           one, lighter on a dark. */
        for (let i = 0; i < d.length; i += 4)
            sum += Math.abs(d[i] - d[0]) + Math.abs(d[i + 1] - d[1]) +
                   Math.abs(d[i + 2] - d[2]);

        return sum;
    });

    const size = await page.$eval('#composer',
                                  (c) => ({ w: c.width, h: c.height }));

    check(await ink() > 0,
          `the piece's picture drew, ${size.w} by ${size.h} device pixels`);

    /* And it is drawn to the width of the view, not squeezed into its
       height. A composer canvas is one row per chain, so fitting both
       dimensions lets a tall piece decide the zoom -- ten chains in a box
       half a screen tall came out at a quarter scale, which is what this
       is here to stop (CanvasContent::zoomToWidth). */
    const fitted = await page.evaluate(() =>
    {
        const c = document.getElementById('composer');
        const s = document.getElementById('composerscroll');

        return { wide: s.scrollWidth > s.clientWidth + 1,
                 width: parseFloat(c.style.width),
                 box: s.clientWidth };
    });

    check(!fitted.wide && fitted.width > fitted.box * 0.5,
          `and to the width of the view: ${fitted.width} in ${fitted.box}, ` +
          `${fitted.wide ? 'scrolling sideways' : 'no sideways scroll'}`);

    const stages = await page.$$eval('#composerpaint option:not([value=""])',
                                     (os) => os.map((o) => o.textContent));

    check(stages.length > 0,
          `${COMPOSER_PIECE} offers its controls: ${stages.join(', ')}`);

    /* The Life board's: the euclid ring before it is a control too. With
       the view in sight, which is where a menu under it is chosen from:
       out of sight it draws nothing, and says nothing either. */
    await page.locator('#composerscroll').scrollIntoViewIfNeeded();
    await page.selectOption('#composerpaint', { label: 'life in colony' });
    await page.waitForFunction(
        () => /^Painting /.test(
            document.getElementById('composerstatus').textContent),
        null, { timeout: 60000 });
    check(true, 'life in colony enlarged, from the Paint menu');

    /* A drag across the enlarged board. Nothing is playing, so the board
       changes only if the drag reached the composer -- which it can only
       do by leaving the canvas as a gesture, being stamped as a command,
       and being applied in the mirror at its time. */
    const before = await ink();

    /* The scroller's box and not the canvas's: the element is as big as
       the whole drawing and the scroller clips it, so a point outside
       what is on screen is a point some other element receives. The
       enlarged picture fills the visible part by construction -- it
       follows the viewport, which is the reason the content is told what
       the viewport is at all -- so the middle of this is the middle of
       the board. */
    await page.locator('#composerscroll').scrollIntoViewIfNeeded();

    const box = await page.$eval('#composerscroll', (d) =>
    {
        const r = d.getBoundingClientRect();

        return { x: r.x, y: r.y, w: d.clientWidth, h: d.clientHeight };
    });

    await page.mouse.move(box.x + box.w * 0.3, box.y + box.h * 0.5);
    await page.mouse.down();

    for (let i = 1; i <= 10; i++)
    {
        await page.mouse.move(box.x + box.w * (0.3 + 0.04 * i),
                              box.y + box.h * 0.5);
        await new Promise((r) => setTimeout(r, 40));
    }

    await page.mouse.up();
    await new Promise((r) => setTimeout(r, 1000));

    const after = await ink();

    check(before !== after,
          'a drag on the enlarged board went out as commands and came ' +
          'back as a board that has changed');

    await page.keyboard.press('Escape');
    await page.waitForFunction(
        () => !/^Painting /.test(
            document.getElementById('composerstatus').textContent),
        null, { timeout: 60000 });
    check(true, 'and Escape puts it back');

    /* And the menu does both for a finger, which has no Escape: the
       picture chosen enlarges it, and the menu's first entry, the piece,
       puts it back. */
    await page.selectOption('#composerpaint', { label: 'life in colony' });
    await page.waitForFunction(
        () => /^Painting /.test(
            document.getElementById('composerstatus').textContent),
        null, { timeout: 15000 });
    await page.selectOption('#composerpaint', '');
    await page.waitForFunction(
        () => !/^Painting /.test(
            document.getElementById('composerstatus').textContent),
        null, { timeout: 15000 });
    check(await page.$eval('#composerpaint', (m) => m.value) === '',
          'the Paint menu enlarges a picture and puts it back');

    /* A stage's params handle -- the three little sliders in its title
       bar -- asks for a popover beside the box, and what goes in it comes
       from the piece the mirror is holding: the values as it is playing
       them, the units the plugin declared, and the piece knob a param is
       read through where there is one. The canvas is asked where the
       handle is, since the layout is its own. */
    const handle = await page.evaluate(() => window.solo.handleOf(0, 0));

    if (handle.x < 0)
        check(false, 'the first stage has no params handle');
    else
    {
        await page.mouse.click(box.x + handle.x, box.y + handle.y);
        await page.waitForFunction(
            () => !document.getElementById('composerparams').hidden,
            null, { timeout: 15000 });

        const title = await page.textContent('#composerparams .menutitle');
        const rows = await page.evaluate(() => window.solo.params());

        check(rows.length > 0,
              `the params handle opens ${title}: ${rows.join(', ')}`);

        /* And the rows can be typed into, which is the thing this panel
         * could not do at all.
         *
         * A number box, found by asking the DOM rather than by knowing
         * which stage the piece opens with: what the rows are is the
         * module's and is checked where the module is
         * (wasm/web/panelcheck.mjs). What is checked here is the round
         * trip -- an element takes a number, the edit leaves as a command,
         * every instance applies it, and the description that comes back
         * carries it.
         */
        const box2 = await page.$(
            '#composerparams .panelrow input[type="number"]:not([disabled])');

        if (box2 === null)
            check(false, 'the popover has a number to type into');
        else
        {
            const row = await box2.evaluate(
                (e) => e.closest('.panelrow').dataset.row);
            const was = await box2.inputValue();
            const want = String(Number(was) + 1);
            const genWas = await page.$eval('#gen', (e) => e.value);

            await box2.fill(want);
            await box2.press('Enter');

            /* The panel follows the piece rather than the box: what is
               waited for is the description coming back with the new
               number in it, which is the module having taken the edit. */
            await page.waitForFunction(
                ([id, value]) => document.querySelector(
                    `#composerparams .panelrow[data-row="${id}"] ` +
                    'input[type="number"]')?.value === value,
                [row, want], { timeout: 15000 });

            check(true, `a stage's ${row} took ${want} and came back with ` +
                        'it');

            /* And the box has it, which is what a Load, a mode switch and
               a Save read: an edit that stayed in the worklet's copy of the
               piece was gone at the next of those. */
            const genNow = await page.waitForFunction(
                (was) => document.getElementById('gen').value !== was,
                genWas, { timeout: 15000 })
                .then(() => page.$eval('#gen', (e) => e.value),
                      () => genWas);
            const wasLines = genWas.split('\n');
            const changed = genNow.split('\n')
                .filter((l, i) => l !== wasLines[i]);

            check(changed.length === 1 && changed[0].includes(row) &&
                  changed[0].includes(want),
                  `and the piece's text carries it: ` +
                  `${JSON.stringify(changed)}`);
        }

        /* A value typed and then clicked away from, rather than entered.
         *
           Which is how most numbers get committed: a box reports on
           `change', and `change' fires when the focus leaves. The press
           that takes the focus away is also the press that closes the
           popover, and the popover closing used to throw away what the
           panel was about -- so the edit went to a TypeError instead of to
           the piece, and the number somebody had just typed vanished with
           the popover. Read back by opening it again, since by then there
           is nothing on screen to read. */
        const box3 = await page.$(
            '#composerparams .panelrow input[type="number"]:not([disabled])');

        if (box3 !== null)
        {
            const row = await box3.evaluate(
                (e) => e.closest('.panelrow').dataset.row);
            const want = String(Number(await box3.inputValue()) + 1);

            await box3.fill(want);

            /* Somewhere that is not the popover: this both blurs the box
               and closes it. */
            await page.mouse.click(box.x + box.w / 2, box.y + box.h - 4);

            await page.waitForFunction(
                () => document.getElementById('composerparams').hidden,
                null, { timeout: 15000 });

            await page.mouse.click(box.x + handle.x, box.y + handle.y);
            await page.waitForFunction(
                () => !document.getElementById('composerparams').hidden,
                null, { timeout: 15000 });

            const kept = await page.waitForFunction(
                ([id, value]) => document.querySelector(
                    `#composerparams .panelrow[data-row="${id}"] ` +
                    'input[type="number"]')?.value === value,
                [row, want], { timeout: 15000 }).then(() => true, () => false);

            check(kept,
                  `a stage's ${row} typed and clicked away from still ` +
                  `reached the piece: ${want}`);
        }

        /* And it goes away with the next press somewhere else. */
        await page.mouse.click(box.x + box.w / 2, box.y + box.h - 4);
        check(await page.$eval('#composerparams', (e) => e.hidden),
              'and the next press closes it');
    }

    /* A chain's M and S. A press leaves the canvas as a `mute' or `solo'
       command and the flag changes when it comes back, so the mirror's
       own state is what is read -- polled from here, because
       waitForFunction does not wait on a promise. */
    const mixUntil = async (want, what) =>
    {
        let chains = [];

        for (let i = 0; i < 100; i++)
        {
            chains = await page.evaluate(() => window.solo.mix());

            if (want(chains))
                break;

            await new Promise((r) => setTimeout(r, 100));
        }

        check(want(chains), `${what}: ${JSON.stringify(chains)}`);
    };

    /* The scroller brought into view and measured each time: pressing
       Load scrolls the page to the button, and the canvas moves with
       whatever else a load rewrites. */
    const scroller = async () =>
    {
        await page.locator('#composerscroll').scrollIntoViewIfNeeded();

        return page.$eval('#composerscroll', (d) =>
        {
            const r = d.getBoundingClientRect();

            return { x: r.x, y: r.y };
        });
    };

    const press = async (chain, which) =>
    {
        const at = await page.evaluate(
            ([c, w]) => window.solo.chipOf(c, w), [chain, which]);
        const where = await scroller();

        if (at.x < 0)
            check(false, `chain ${chain} has no ${which ? 'S' : 'M'}`);
        else
            await page.mouse.click(where.x + at.x, where.y + at.y);
    };

    await press(0, 0);
    await mixUntil((c) => c.length > 1 && c[0].muted && !c[0].audible &&
                          c[1].audible,
                   "a chain's M mutes that chain and no other");

    await press(0, 0);
    await mixUntil((c) => c.length > 1 && !c[0].muted && c[0].audible,
                   '...and a second press unmutes it');

    await press(1, 1);
    await mixUntil((c) => c.length > 1 && c[1].soloed && c[1].audible &&
                          c.every((x, i) => i === 1 || !x.audible),
                   "a chain's S silences every other chain");

    await press(1, 1);
    await mixUntil((c) => c.length > 1 && c.every((x) => x.audible),
                   '...and a second press brings them back');

    /* Two presses faster than a command comes back are two toggles, not
       two of the same set: the button answers with what it has asked
       for, and a double-click reaches the canvas as two presses. */
    {
        const at = await page.evaluate(() => window.solo.chipOf(0, 0));
        const where = await scroller();

        await page.mouse.dblclick(where.x + at.x, where.y + at.y);
        await new Promise((r) => setTimeout(r, 1000));
        await mixUntil((c) => c.length > 1 && !c[0].muted,
                       'a double-click on M is two toggles, and leaves the ' +
                       'chain as it was');
    }

    /* Loading the same piece again keeps what was muted: a load clears
       the scheduler's flags, and the page puts them back by name. */
    await press(1, 0);
    await mixUntil((c) => c.length > 1 && c[1].muted, 'muted before a load');
    const loadsBefore = await page.evaluate(() => window.solo.pieces());

    await page.click('#loadpiece');
    await page.waitForFunction(
        (n) => window.solo.pieces() > n, loadsBefore, { timeout: 30000 });
    await mixUntil((c) => c.length > 1 && c[1].muted && !c[0].muted,
                   'a load of the same piece keeps the chain muted');
    await press(1, 0);
    await mixUntil((c) => c.length > 1 && !c[1].muted, 'and unmuted again');

    /* Polled, like the mix: `what' is asked until `want' says yes. */
    const until = async (what, want) =>
    {
        let got;

        for (let i = 0; i < 100; i++)
        {
            got = await what();

            if (want(got))
                return got;

            await new Promise((r) => setTimeout(r, 100));
        }

        return got;
    };

    /* A chain's triangle collapses it, and Expand chains opens every
       one again. */
    {
        const layout = () =>
            page.evaluate(() => window.solo.canvasLayout());
        const before = await layout();
        const where = await scroller();

        await page.mouse.click(where.x + before.chains[1].x,
                               where.y + before.chains[1].y);

        const after = await until(layout, (l) => l.chains[1].collapsed);

        check(after.chains[1].collapsed && !after.chains[0].collapsed &&
              after.chains[2].y < before.chains[2].y,
              'a chain\'s triangle collapses it and the rows below move up');

        await page.click('#expandall');

        const open = await until(layout,
                                 (l) => l.chains.every((c) => !c.collapsed));

        check(open.chains.every((c) => !c.collapsed),
              'Expand chains opens every chain again');

        /* Wide enough for more than one, the chains go in columns, and
           back to one when the view narrows again. */
        await page.addStyleTag({ content:
            '#composerscroll { width: 1500px !important; ' +
            'max-width: none !important; }' });

        const wide = await until(layout, (l) => l.columns > 1);
        const room = await page.$eval('#composerscroll',
                                      (d) => d.clientWidth);

        /* Colony's chains are about the same height, so the columns hold
           about as many each, and the drawing fits the view. */
        const tops = new Set(wide.chains.map((c) => c.x));
        const perColumn = [...tops].map(
            (x) => wide.chains.filter((c) => c.x === x).length);

        check(wide.columns > 1 && wide.width <= room &&
              Math.max(...perColumn) - Math.min(...perColumn) <= 1,
              `a view wide enough lays the chains out in ${wide.columns} ` +
              `columns of ${perColumn.join('/')}, ${wide.width} wide in ` +
              `${room}`);

        await page.evaluate(() => document.querySelectorAll('style')
            .forEach((s) => s.textContent.includes('1500px') && s.remove()));

        const narrow = await until(layout, (l) => l.columns === 1);

        check(narrow.columns === 1, '...and one again when it narrows');
    }

    /* A drag on the canvas, a frame at a time: the view sends one motion
       per animation frame, and the drag is what the motions say. */
    const drag = async (x0, y0, x1, y1) =>
    {
        const where = await scroller();

        await page.mouse.move(where.x + x0, where.y + y0);
        await page.mouse.down();

        for (let i = 1; i <= 8; i++)
        {
            await page.mouse.move(where.x + x0 + (x1 - x0) * i / 8,
                                  where.y + y0 + (y1 - y0) * i / 8);
            await new Promise((r) => setTimeout(r, 40));
        }

        await page.mouse.up();
    };

    /* A knob node's track, dragged to its end: a knob command, which the
       worklet's knob then reads back as the top of its range. */
    const knob = await page.evaluate(() => window.solo.knobAt('density'));

    if (knob[0] < 0)
        check(false, 'colony has no density knob on the canvas');
    else
    {
        await drag(knob[0] + 2, knob[2], knob[1] + 20, knob[2]);

        const values = await until(
            () => page.evaluate(() => window.solo.knobValues()),
            (v) => v.length > 0 && v[0].value === 5);

        check(values[0]?.value === 5,
              'a knob dragged on the canvas moves the piece\'s knob: ' +
              JSON.stringify(values));

        const shown = await page.$eval(
            '#knobs .panelrow input[type="number"]', (e) => e.value);

        check(Number(shown) === 5,
              `...and the knob strip shows where it went: ${shown}`);

        /* And let go of, it is in the piece: Save and Load keep it. */
        const knobText = await until(
            () => page.evaluate(() => window.solo.genText()),
            (t) => /@density\s*=\s*5\s*;/.test(t));

        check(/@density\s*=\s*5\s*;/.test(knobText),
              '...and the piece\'s text says it');
    }

    /* A press on a stage makes its chain's channel current, the keys and
       Patch params both; pressed again after the keys moved elsewhere,
       it does again. The answer comes back from the mirror. */
    {
        const at = await page.evaluate(() => window.solo.stageAt(1, 0));
        const want = String(await page.evaluate(() => window.solo.picksOf(1)));
        const chans = () => page.evaluate(() =>
            [document.getElementById('keychan').value,
             document.getElementById('paramchan').value]);
        const aim = async (v) =>
        {
            await page.selectOption('#keychan', { value: v });
            await page.evaluate(() => window.solo.settled());
        };
        const press = async (from) =>
        {
            const where = await scroller();

            await page.mouse.click(where.x + at[0] + at[2] / 2,
                                   where.y + at[1] + 4);
            await page.waitForFunction(
                (v) => document.getElementById('keychan').value !== v,
                from, { timeout: 10000 }).catch(() => {});
            await page.evaluate(() => window.solo.settled());
            return chans();
        };

        await aim('12');

        const first = await press('12');

        await aim('13');

        const again = await press('13');

        check(at[0] >= 0 && want !== '-1' &&
              first[0] === want && first[1] === want &&
              again[0] === want && again[1] === want,
              'a press on a stage makes its chain\'s channel current, and ' +
              `again on a second press: ${want} ${JSON.stringify([first, again])}`);
    }

    /* A wire from the knob's port onto the first stage of the second
       chain asks which param; the answer is a binding written into the
       text. */
    const bindings = (t) => (t.match(/@density\b/g) ?? []).length;
    const textBefore = await page.evaluate(() => window.solo.genText());
    const target = await page.evaluate(() => window.solo.stageAt(1, 0));

    if (knob[0] < 0 || target[0] < 0)
        check(false, 'nothing to pull a wire between');
    else
    {
        await drag(knob[3], knob[4], target[0] + target[2] / 2,
                   target[1] + target[3] / 2);
        await page.waitForSelector('#composerparams:not([hidden]) button',
                                   { timeout: 15000 });

        const row = await page.getAttribute(
            '#composerparams button', 'data-row');

        await page.click('#composerparams button');

        const text = await until(
            () => page.evaluate(() => window.solo.genText()),
            (t) => bindings(t) > bindings(textBefore));

        check(bindings(text) === bindings(textBefore) + 1 &&
              new RegExp(`${row}\\s*=\\s*@density`).test(text),
              `a wire from a knob, dropped on a stage, binds its ${row}`);
    }

    /* A stage box carried one slot right swaps it with its neighbor in
       the text, and the piece is loaded again. */
    const floorOrder = (t) =>
    {
        const from = t.indexOf('chain floor');
        const next = t.indexOf('\nchain ', from + 1);
        const chain = t.slice(from, next < 0 ? undefined : next);
        const eno = chain.indexOf('gen::eno_line');
        const harm = chain.indexOf('xform::harmonize');

        return from < 0 || eno < 0 || harm < 0 ? 'missing'
            : eno < harm ? 'eno,harm' : 'harm,eno';
    };

    const first = await page.evaluate(() => window.solo.stageAt(1, 0));

    if (first[0] < 0)
        check(false, 'the second chain has no first stage to carry');
    else
    {
        const orderBefore = floorOrder(
            await page.evaluate(() => window.solo.genText()));

        await drag(first[0] + first[2] / 2, first[1] + 10,
                   first[0] + first[2] * 1.5 + 22, first[1] + 10);

        const text = await until(
            () => page.evaluate(() => window.solo.genText()),
            (t) => floorOrder(t) !== orderBefore);

        await page.evaluate(() => window.solo.settled());

        check(orderBefore === 'eno,harm' && floorOrder(text) === 'harm,eno',
              'a stage box carried one slot right moves its stage in the ' +
              'text');
    }

    /* What the lights are drawn from: played, some chain's first stage
       has emitted, and been heard, within the last second or so of the
       mirror's transport. */
    await play(page);

    const lit = await until(
        () => page.evaluate(() => window.solo.activity()),
        (a) => a.running && a.now > 2 &&
               a.chains.some((c) => c.out > a.now - 1.5 &&
                                    c.heard > a.now - 1.5));

    check(lit.running && lit.chains.some((c) => c.out > lit.now - 1.5),
          `a playing chain's stage lights follow what it emits: ` +
          JSON.stringify(lit));

    await stop(page);
    await new Promise((r) => setTimeout(r, 500));

    /* And the roll by chain, which stripes each chain's name on the
       canvas in the hue its notes take. Stopped, so nothing else moves
       the picture. */
    const plain = await ink();

    await page.check('#rollbychain');

    const striped = await until(ink, (v) => v > plain);

    check(striped > plain,
          'coloring the roll by chain stripes the chains on the canvas');

    await page.uncheck('#rollbychain');

    /* The arrangement lane, on a piece that has one. Then colony again, for
       what follows. */
    {
        const pieceLoads = await page.evaluate(() => window.solo.pieces());

        await page.selectOption('#piece', 'mirrorball.gen');
        await page.waitForFunction((n) => window.solo.pieces() > n,
                                   pieceLoads, { timeout: 60000 });
        await page.evaluate(() => window.solo.settled());

        /* A channel the piece filled has the piece's tuning, as it has the
           piece's instrument: no Tuning to choose there. */
        {
            const theirs =
                await page.evaluate(() => window.solo.piecesChannels());
            const was = await page.inputValue('#paramchan');
            const aim = (c) => page.evaluate((v) =>
            {
                const sel = document.getElementById('paramchan');

                sel.value = v;
                sel.dispatchEvent(new Event('change'));
            }, c);

            if (theirs.length > 0)
            {
                await aim(String(theirs[0]));
                await page.evaluate(() => window.solo.settled());
            }

            check(theirs.length > 0 &&
                  await page.textContent('#tuningnow') ===
                      'Tuning: set by the piece' &&
                  await page.$eval('#tuningscl', (b) => b.disabled),
                  'a channel the piece filled has no Tuning to choose: ' +
                  JSON.stringify(theirs));

            await aim(was);
            await page.evaluate(() => window.solo.settled());
        }

        const lane = () => page.evaluate(() => window.solo.lane());
        const before = await lane();

        /* How long after the cell takes the keyboard a click there would
           land on it. */
        await page.evaluate(() =>
        {
            document.getElementById('sessiongrid').addEventListener('focusin',
                ({ target }) =>
                {
                    const from = performance.now();
                    const look = () =>
                    {
                        const r = target.getBoundingClientRect();
                        const hit = document.elementFromPoint(
                            r.x + r.width / 2, r.y + r.height / 2);

                        if (target.contains(hit))
                            window.clickableMs = performance.now() - from;
                        else
                            setTimeout(look, 20);
                    };

                    look();
                }, { once: true });
        });

        const textBefore = await page.evaluate(() => window.solo.genText());

        {
            const at = before.cells[1][2];
            const where = await scroller();

            await page.mouse.click(where.x + at.x, where.y + at.y);
        }

        const there = await until(
            () => page.evaluate(() =>
            {
                const { r, c } = document.activeElement.dataset;

                return { r, c, shown: document.getElementById('sessiongrid')
                    .contains(document.activeElement) };
            }), (t) => t.shown);

        await page.evaluate(() => window.solo.settled());

        const levels = (await lane()).levels;

        check(there.shown && there.r === '3' && there.c === '2' &&
              await page.isVisible('#sessiongrid') &&
              JSON.stringify(levels) === JSON.stringify(before.levels) &&
              await page.evaluate(() => window.solo.genText()) === textBefore,
              'a level pressed on the canvas opens Session at that cell, ' +
              `and changes nothing: ${JSON.stringify(there)}`);

        const clickableMs = await until(
            () => page.evaluate(() => window.clickableMs),
            (ms) => ms !== undefined);

        check(clickableMs > 400,
              'the second click of a double-click there does not reach ' +
              `Session, and a later one does: ${clickableMs} ms`);

        await page.evaluate(() => window.solo.pane('present', 'composerview'));

        /* F on a chain that has been playing: the hats, which the intro
           keeps. What they played comes back as a new chain with a grid,
           the text says so, and the hats themselves come back muted. */
        await play(page);
        await new Promise((r) => setTimeout(r, 5000));

        const freezeLoads = await page.evaluate(() => window.solo.pieces());
        const f = await page.evaluate(() => window.solo.chipOf(2, 2));

        /* Below what the scroller shows at this page's height: scrolled
           to, and pressed where it now is. */
        const top = await page.$eval('#composerscroll', (d, y) =>
        {
            d.scrollTop = Math.max(0, y - d.clientHeight / 2);

            return d.scrollTop;
        }, f.y);
        const at = await scroller();

        await page.mouse.click(at.x + f.x, at.y + f.y - top);
        await page.waitForFunction((n) => window.solo.pieces() > n,
                                   freezeLoads, { timeout: 30000 })
            .catch(async () => check(false, 'F reloaded nothing: ' +
                await page.textContent('#status')));
        await page.$eval('#composerscroll', (d) => { d.scrollTop = 0; });

        const frozenText = await page.evaluate(() => window.solo.genText());
        const mixAfter = await until(
            () => page.evaluate(() => window.solo.mix()),
            (c) => c.length > 2 && c[2].muted);

        /* And it plays where the hats play, as loud: the break has them
           at 0.6. */
        const brk = frozenText.slice(frozenText.indexOf('section break'));
        const breakStmt = brk.slice(0, brk.indexOf('};'));

        check(/chain hats_frozen \{[^}]*gen::grid/.test(frozenText) &&
              /hats_frozen = 0\.6;/.test(breakStmt) &&
              mixAfter[2].muted && mixAfter.length === before.levels[0]
                  .length + 1,
              'F freezes what the hats played into hats_frozen, a grid at ' +
              'the hats\' levels in the arrangement, and mutes the hats');

        await stop(page);

        /* The piece's effect, chosen from the menu: written into the text
           in place of the one it had, and loaded. */
        {
            const shown = await page.$eval('#pieceeffect', (m) => m.value);
            const loads = await page.evaluate(() => window.solo.pieces());

            await page.$eval('#pieceeffect', (m) =>
            {
                m.value = 'fx/space.dsp';
                m.dispatchEvent(new Event('change'));
            });
            await page.waitForFunction((n) => window.solo.pieces() > n,
                                       loads, { timeout: 30000 })
                .catch(() => {});

            const text = await page.evaluate(() => window.solo.genText());
            const now = await page.$eval('#pieceeffect', (m) => m.value);

            check(shown === 'fx/glue.dsp' && now === 'fx/space.dsp' &&
                  /^effect "fx\/space\.dsp";/m.test(text) &&
                  !/fx\/glue\.dsp/.test(text),
                  'the piece\'s effect menu shows fx/glue.dsp and puts ' +
                  `fx/space.dsp in its place: ${shown} -> ${now}`);
        }

        /* Undo and redo: the effect taken back and put back, stopped, as
           loads; then taken back while it plays, as an edit, which does
           not start the piece again from the top. */
        {
            /* What the menu shows is what the piece playing says. */
            const has = (fx) => page.waitForFunction(
                (f) => document.getElementById('pieceeffect').value === f &&
                       window.solo.genText().includes(`"${f}"`), fx,
                { timeout: 30000 }).then(() => true, () => false);
            const clock = () => page.$eval('#clock', (c) =>
            {
                const [m, s] = c.textContent.split(' ')[0].split(':');

                return Number(m) * 60 + Number(s);
            });

            await page.click('#undo');
            const undone = await has('fx/glue.dsp');

            await page.click('#redo');
            const redone = await has('fx/space.dsp');

            await play(page);
            await page.waitForTimeout(3000);

            const before = await clock();

            await page.click('#undo');
            const live = await has('fx/glue.dsp');

            /* Long enough for a load's rewind to have shown on the clock. */
            await page.waitForTimeout(1000);
            const after = await clock();

            await stop(page);
            await page.evaluate(() => window.solo.settled());

            check(undone && redone && live && after >= before && before > 1,
                  'Undo takes the effect back and Redo puts it back; Undo ' +
                  `while playing goes on from where it was: ${before} s, ` +
                  `then ${after} s`);
        }

        /* Save downloads the box's text; Open loads a file as the piece,
           named in the menu until another is chosen. */
        {
            const [download] = await Promise.all([
                page.waitForEvent('download'), page.click('#savepiece')]);
            const saved = await new Promise((resolve) =>
            {
                const parts = [];

                download.createReadStream().then((s) =>
                {
                    s.on('data', (d) => parts.push(d));
                    s.on('end', () => resolve(Buffer.concat(parts)
                                                    .toString()));
                });
            });
            const text = await page.evaluate(() => window.solo.genText());
            const was = await page.$eval('#piece', (m) => m.value);
            const mine = 'name "Mine";\nchain one {\n    stage src ' +
                         'gen::euclid { steps = 4; fills = 2; notes = "C4"; ' +
                         'period = 0.25 s; hold = 0.1 s; };\n    sink { ' +
                         'channel = 1; };\n};\n';

            await page.setInputFiles('#openfile', {
                name: 'mine.gen', mimeType: 'text/plain',
                buffer: Buffer.from(mine) });
            await page.evaluate(() => window.solo.settled());

            const opened = await page.evaluate(() => window.solo.genText());
            const shown = await page.$eval('#piece', (m) =>
                m.selectedOptions[0]?.textContent);
            const fresh = await page.$eval('#undo', (b) => b.disabled);

            check(saved === text && opened === mine && shown === 'mine.gen' &&
                  fresh,
                  'Save downloads the piece\'s text and Open loads a file ' +
                  `as the piece, with nothing to undo: menu says ${shown}`);

            await page.selectOption('#piece', was);
            await page.evaluate(() => window.solo.settled());
        }

        /* The euclid ring, enlarged and right-clicked in its middle: a hit
           fewer, which the end of the gesture writes into the piece. */
        await page.locator('#composerscroll').scrollIntoViewIfNeeded();
        await page.selectOption('#composerpaint',
                                { label: 'euclid in kick' });
        await page.waitForFunction(
            () => /^Painting /.test(
                document.getElementById('composerstatus').textContent),
            null, { timeout: 15000 });

        const ringAt = await scroller();
        const ringBox = await page.$eval('#composerscroll', (d) =>
            ({ w: d.clientWidth, h: d.clientHeight }));

        await page.mouse.click(ringAt.x + ringBox.w / 2,
                               ringAt.y + ringBox.h / 2, { button: 'right' });

        const kickOf = (t) =>
        {
            const a = t.indexOf('chain kick {');

            return a < 0 ? '' : t.slice(a, t.indexOf('\n};', a));
        };
        const ringText = await until(
            () => page.evaluate(() => window.solo.genText()),
            (t) => /fills\s*=\s*3\s*;/.test(kickOf(t)));

        check(/fills\s*=\s*3\s*;/.test(kickOf(ringText)),
              'a right-click in the euclid ring\'s middle takes a hit ' +
              'away, and the piece\'s text says so');

        /* A press on the ring let go of without a turn changes nothing,
           and writes nothing. */
        {
            const before = await page.evaluate(() => window.solo.genText());
            const r = Math.min(ringBox.w, ringBox.h) / 2 - 8;

            await page.mouse.click(ringAt.x + ringBox.w / 2,
                                   ringAt.y + ringBox.h / 2 - r);
            await new Promise((res) => setTimeout(res, 1000));

            check(await page.evaluate(() => window.solo.genText()) === before,
                  'a press on the ring with no turn leaves the text alone');
        }

        await page.keyboard.press('Escape');

        /* tamb's accent is "..x.": clearing its one mark leaves no
           pattern, and the text says so rather than keeping the old one. */
        await page.locator('#composerscroll').scrollIntoViewIfNeeded();
        await page.selectOption('#composerpaint',
                                { label: 'accent in tamb' });
        await page.waitForFunction(
            () => /^Painting /.test(
                document.getElementById('composerstatus').textContent),
            null, { timeout: 15000 });

        {
            const at = await scroller();
            const box = await page.$eval('#composerscroll', (d) =>
                ({ w: d.clientWidth, h: d.clientHeight }));

            /* The third of four steps, halfway down. */
            await page.mouse.click(at.x + box.w * 0.625, at.y + box.h * 0.45);

            const tambOf = (t) =>
            {
                const a = t.indexOf('chain tamb {');

                return a < 0 ? '' : t.slice(a, t.indexOf('\n};', a));
            };
            const cleared = await until(
                () => page.evaluate(() => window.solo.genText()),
                (t) => /pattern\s*=\s*"";/.test(tambOf(t)));

            check(/pattern\s*=\s*"";/.test(tambOf(cleared)),
                  'clearing an accent\'s last mark writes an empty pattern');
        }

        await page.keyboard.press('Escape');

        /* The `full' block, pressed while playing: the transport is there
           -- intro, groove and break later -- and plays on from it. */
        await play(page);
        await new Promise((r) => setTimeout(r, 1000));

        const heads = (await lane()).heads;
        const headAt = await scroller();

        await page.mouse.click(headAt.x + heads[3].x, headAt.y + heads[3].y);

        /* The worklet's transport, which is the one heard, and the
           mirror's, which draws: both there. */
        const heard = () => page.evaluate(() => window.solo.transport());
        const jumped = await until(heard, (t) => t !== null && t.now > 50);
        const drawn = await until(lane, (l) => l.now > 50);

        await new Promise((r) => setTimeout(r, 1000));

        const later = await heard();

        check(jumped.now > 50 && drawn.now > 50 && later.now > jumped.now,
              `a section's block moves the transport to it and plays on: ` +
              `${jumped.now.toFixed(1)} s, then ${later.now.toFixed(1)} s`);

        await stop(page);

        const colonyLoads = await page.evaluate(() => window.solo.pieces());

        await page.selectOption('#piece', COMPOSER_PIECE);
        await page.waitForFunction((n) => window.solo.pieces() > n,
                                   colonyLoads, { timeout: 60000 });
        await page.evaluate(() => window.solo.settled());
    }

    /* A probe: the arrow out of colony's first stage, pressed after it
       has played, hangs a small roll of what that stage let out under it --
       drawn by the mirror, which is where the notes are -- and Escape
       takes it away. */
    {
        /* Played, and stopped: what the stage let out is kept, and with
           the transport still nothing else moves the picture, so what the
           press changes is the probe. */
        await play(page);
        await new Promise((r) => setTimeout(r, 3000));
        await stop(page);
        await new Promise((r) => setTimeout(r, 800));

        const arrow = { chain: 0, stage: 0 };
        const at = (await page.evaluate(
            (a) => window.solo.canvasLayout(a), arrow)).arrow;
        const where = await scroller();
        const plain = await ink();

        await page.mouse.click(where.x + at.x, where.y + at.y);

        const probed = await until(
            () => page.evaluate(() => window.solo.canvasLayout()),
            (l) => l.probe.chain === 0 && l.probe.stage === 0);
        const drawn = await until(ink, (v) => v !== plain);

        check(probed.probe.chain === 0 && probed.probe.stage === 0 &&
              drawn !== plain,
              'pressing an arrow puts a probe on it, drawn under it');

        await page.focus('#composer');
        await page.keyboard.press('Escape');

        const gone = await until(
            () => page.evaluate(() => window.solo.canvasLayout()),
            (l) => l.probe.chain === -1);

        check(gone.probe.chain === -1, '...and Escape takes it away');
    }

    /* ---- the piano roll ----
     *
     * The other canvas the mirror draws, and the one this page did not
     * have until it was drawn there: the desktop's RollCanvas over the
     * mirror's scheduler, in place of thirty seconds of tape drawn by
     * hand. What is checked here is what no headless gate can be --
     * that the pane is wired end to end, that a pointer on it reaches
     * the canvas in the worker, and that what comes back changes the
     * view.
     */
    await page.waitForFunction(() =>
    {
        const c = document.getElementById('rollcanvas');

        return c.width > 0 && c.height > 0;
    }, null, { timeout: 60000 });

    const rollInk = () => page.evaluate(() =>
    {
        const c = document.getElementById('rollcanvas');
        const d = c.getContext('2d').getImageData(0, 0, c.width, c.height)
                   .data;
        let sum = 0;

        for (let i = 0; i < d.length; i += 4)
            sum += d[i] + d[i + 1] + d[i + 2];

        return sum;
    });

    const rollSize = await page.$eval('#rollcanvas',
                                      (c) => ({ w: c.width, h: c.height }));

    check(await rollInk() > 0,
          `the piano roll drew, ${rollSize.w} by ${rollSize.h} device pixels`);

    /* The drawing is exactly the view: no scrollbar, and the element as
       wide as the box around it. A roll with a scroller would be a second,
       silent answer to where "now" is (src/RollCanvas.h). */
    const rollFit = await page.evaluate(() =>
    {
        const d = document.getElementById('roll');

        return { over: d.scrollWidth > d.clientWidth + 1 ||
                       d.scrollHeight > d.clientHeight + 1,
                 w: parseFloat(
                     document.getElementById('rollcanvas').style.width),
                 box: d.clientWidth };
    });

    check(!rollFit.over && Math.abs(rollFit.w - rollFit.box) <= 1,
          `and fills its box exactly: ${rollFit.w} in ${rollFit.box}, ` +
          `${rollFit.over ? 'and scrolls' : 'nothing to scroll'}`);

    /* A few seconds of the piece, so there is history to scrub through
       and a future to have been drawn ahead of the now-line. */
    await play(page);
    await new Promise((r) => setTimeout(r, 2500));

    const live = await page.evaluate(() => window.solo.roll());

    check(live !== null && live.following && live.now > 0.5,
          `and follows the transport: the now-line is at ${live?.now
              ?.toFixed(2)}s`);

    /* A drag to the right pulls the past back under the now-line, which
       is what drops it out of follow mode. The pointer goes to the
       mirror, the canvas there decides what it meant, and what comes
       back is where the view ended up -- so this is the whole round
       trip, not a number the page kept for itself. */
    const rollBox = await page.$eval('#roll', (d) =>
    {
        const r = d.getBoundingClientRect();

        return { x: r.x, y: r.y, w: d.clientWidth, h: d.clientHeight };
    });

    await page.mouse.move(rollBox.x + rollBox.w * 0.4,
                          rollBox.y + rollBox.h * 0.5);
    await page.mouse.down();

    for (let i = 1; i <= 6; i++)
    {
        await page.mouse.move(rollBox.x + rollBox.w * (0.4 + 0.01 * i),
                              rollBox.y + rollBox.h * 0.5);
        await new Promise((r) => setTimeout(r, 40));
    }

    await page.mouse.up();
    await new Promise((r) => setTimeout(r, 400));

    const scrubbed = await page.evaluate(() => window.solo.roll());

    check(!scrubbed.following && scrubbed.now < live.now,
          `a drag scrubs back and drops out of follow: ${live.now.toFixed(2)}` +
          `s -> ${scrubbed.now.toFixed(2)}s`);

    /* And a double-click puts it back on the live edge, which is the way
       out of a scrub that does not need the edge found by hand. */
    await page.mouse.dblclick(rollBox.x + rollBox.w * 0.5,
                              rollBox.y + rollBox.h * 0.5);
    await page.waitForFunction(() => window.solo.roll()?.following === true,
                               null, { timeout: 15000 });
    check(true, 'and a double-click goes back to live');

    /* The wheel is time here, not scale: the roll has nothing to scroll,
       so a bare wheel means the span (canvasview.js, `wheelZooms'). */
    const spanBefore = (await page.evaluate(() => window.solo.roll())).spanPast;

    await page.mouse.move(rollBox.x + rollBox.w * 0.5,
                          rollBox.y + rollBox.h * 0.5);
    await page.mouse.wheel(0, -120);
    await page.waitForFunction(
        (was) => window.solo.roll()?.spanPast !== was,
        spanBefore, { timeout: 15000 });

    const spanAfter = (await page.evaluate(() => window.solo.roll())).spanPast;

    check(spanAfter < spanBefore,
          `and the wheel is time: ${spanBefore.toFixed(1)}s of history -> ` +
          `${spanAfter.toFixed(1)}s`);

    await stop(page);

    /* ---- a channel the piece left for the page to aim ---- */

    /* A piece that names channels and declares no instrument of its own is
     * the case patch.js exists for: what sounds there is the page's default,
     * and a person may choose something else. Both halves go through the
     * module now -- it reads the .patch and puts it on the channel -- so what
     * is checked here is that a choice arrives, which is the one part of that
     * path no headless gate walks.
     */
    await pickMode(page, 'piece');
    await page.selectOption('#piece', AIMED_PIECE);
    await page.waitForSelector('#channels select', { timeout: 60000 });
    await page.evaluate(() => window.solo.settled());

    const rows = await page.$$eval('#channels .channel', (all) => all.length);

    check(rows > 0, `${AIMED_PIECE} left ${rows} channels for the page to aim`);

    /* A channel this piece actually aimed, with the parameters pane moved
     * onto it so that the patch chosen below and the controls moved after
     * it are the same channel.
     *
     * Not simply the pane's own channel: the keys' channel is in the list
     * whether or not the piece named it, and a channel with nothing on it
     * has no graph, no patches over that graph, and nothing for the rest
     * of this to be about. */
    const chan = await page.evaluate(() =>
    {
        const row = [...document.querySelectorAll('#channels .channel')]
            .find((r) => r.querySelector('select')?.value !== '');

        return Number(row?.querySelector('.edited')?.dataset.channel ?? -1);
    });

    check(chan >= 0, `${AIMED_PIECE} left an instrument on a channel`);

    await page.selectOption('#paramchan', { value: String(chan) });
    await page.waitForFunction(
        (c) => document.getElementById('paramwhat').textContent
                       .endsWith(`channel ${c + 1}`),
        chan, { timeout: 60000 });

    /* One current channel: the keys and Patch params follow each other,
       whichever is moved, and offer the same channels. */
    {
        const both = () => page.evaluate(() =>
            [document.getElementById('keychan').value,
             document.getElementById('paramchan').value,
             [...document.getElementById('keychan').options].map((o) => o.value).join(),
             [...document.getElementById('paramchan').options].map((o) => o.value).join()]);
        const viaParams = await both();

        await page.selectOption('#keychan', { value: '11' });
        await page.evaluate(() => window.solo.settled());

        const viaKeys = await both();

        await page.selectOption('#paramchan', { value: String(chan) });
        await page.evaluate(() => window.solo.settled());

        /* Away and straight back, before the first redraw lands: the
           panel ends on the channel the keys are on. */
        await page.evaluate(async (c) =>
        {
            const keys = document.getElementById('keychan');

            keys.value = '11';
            keys.dispatchEvent(new Event('change'));

            /* Its redraw under way, asking the module, and not yet back. */
            await Promise.resolve();
            await Promise.resolve();

            keys.value = String(c);
            keys.dispatchEvent(new Event('change'));
        }, chan);
        await page.evaluate(() => window.solo.settled());

        const back = await page.textContent('#paramwhat');

        check(back.endsWith(`channel ${chan + 1}`),
              `a channel picked and unpicked at once leaves the panel on it: ${back}`);
        check(viaParams[0] === String(chan) && viaParams[1] === String(chan) &&
              viaKeys[0] === '11' && viaKeys[1] === '11' &&
              viaKeys[2] === viaKeys[3],
              'the keys and Patch params are one channel, moved from either, ' +
              `over the same list: ${JSON.stringify([viaParams, viaKeys])}`);
    }

    /* The channel's tuning, from the Tuning menu: a scale and a keyboard
       map read from files the person picks, kept in the patch, and taken
       off again. */
    {
        const settle = () => page.evaluate(() => window.solo.settled());
        const cents = Array.from({ length: 18 },
                                 (_, i) => (1200 * (i + 1) / 19).toFixed(12));
        const scl = `19-EDO test\n19\n${cents.join('\n')}\n2/1\n`;
        const kbm = '2\n0\n127\n60\n60\n261.6255653005986\n1\n0\nx\n';
        const shown = () => page.textContent('#tuningnow');

        await page.$eval('#tuningrow', (d) => { d.open = true; });

        /* Until the row says something new: the answer comes from the
           module, after the file has been read. */
        const after = (was) => page.waitForFunction(
            (w) => document.getElementById('tuningnow').textContent !== w,
            was, { timeout: 15000 }).catch(() => {});
        const of = async () =>
        {
            const t = await page.evaluate((c) => window.solo.tuningOf(c), chan);
            const at = (key) => page.evaluate(
                ([c, k]) => window.solo.pitchOf(c, k), [chan, key]);

            return { ...t, k61: await at(61), k62: await at(62) };
        };
        const step = 12 / 19;
        const near = (a, b) => Math.abs(a - b) < 1e-9;
        const saved = () => page.evaluate((c) => window.solo.patchText(c), chan);
        const pick = async (button, name, text) =>
        {
            const chooser = page.waitForEvent('filechooser');
            const was = await shown();
            const disabled = (id) => page.$eval(id, (b) => b.disabled);
            const states = async () => [await disabled('#tuningkbm'),
                                        await disabled('#tuningnokbm')];
            const before = await states();

            await page.click(button);
            await (await chooser).setFiles({ name, mimeType: 'text/plain',
                                             buffer: Buffer.from(text) });

            if (button === '#tuningscl')
                await after(was);
            else
                await page.waitForFunction(
                    (b) => [document.getElementById('tuningkbm').disabled,
                            document.getElementById('tuningnokbm').disabled]
                        .join() !== b.join(),
                    before, { timeout: 15000 }).catch(() => {});

            await settle();
        };

        await pick('#tuningscl', 'edo19.scl', scl);

        const scaled = { shown: await shown(), now: await of(),
                         file: await saved() };

        await pick('#tuningkbm', 'gaps.kbm', kbm);

        const mapped = await of();

        await page.click('#tuningnokbm');
        await page.waitForFunction(
            () => document.getElementById('tuningnokbm').disabled,
            null, { timeout: 15000 }).catch(() => {});
        await settle();

        const unmapped = await of();
        const named = await shown();

        await page.click('#tuning12');
        await after(named);
        await settle();

        const plain = { shown: await shown(), now: await of(),
                        file: await saved() };

        /* A scale chosen while the piece is loading again is refused:
           the engine has the new piece before the page does. */
        {
            const chooser = page.waitForEvent('filechooser');

            await page.click('#tuningscl');

            const open = await chooser;

            await page.evaluate(() => window.solo.holdAim());
            await page.evaluate(() =>
            {
                const gen = document.getElementById('gen');

                gen.value += '\n# again\n';
                gen.dispatchEvent(new Event('input'));
                document.getElementById('loadpiece').click();
            });
            await page.waitForFunction(() => window.solo.aimHeld(), null,
                                       { timeout: 30000 }).catch(() => {});

            const held = await page.evaluate(() => window.solo.aimHeld());

            await open.setFiles({ name: 'edo19.scl', mimeType: 'text/plain',
                                  buffer: Buffer.from(scl) });
            await new Promise((r) => setTimeout(r, 500));
            await page.evaluate(() => window.solo.releaseAim());
            await settle();

            const during = await of();

            check(held && during.scale === '' && during.k61 === 61,
                  'a scale chosen while the piece loads again is not taken: ' +
                  JSON.stringify([held, during.scale, during.k61]));
        }

        check(scaled.shown === 'Tuning: 19-EDO test' &&
              scaled.now.scale !== '' && near(scaled.now.k61, 60 + step) &&
              scaled.file.includes('tuning scale ') &&
              mapped.keymap === '2 0 127 60 60 261.6255653005986 1 0 x' &&
              mapped.k61 === 61 && near(mapped.k62, 60 + step) &&
              unmapped.keymap === '' && near(unmapped.k61, 60 + step) &&
              unmapped.scale === scaled.now.scale &&
              plain.shown === 'Tuning: 12-TET' && plain.now.scale === '' &&
              plain.now.k61 === 61 &&
              !plain.file.includes('tuning'),
              'the Tuning menu reads a scale and a keyboard map, keeps them ' +
              `in the patch, and takes them off: ${JSON.stringify(
                  [scaled.shown, mapped.keymap !== '', plain.shown])}`);
    }

    /* The first .patch the panel offers over this channel's graph, chosen.
     *
     * The panel and not the channels row: a patch is a .dsp and a column
     * of values over its knobs, so the menus ask the two questions at the
     * two altitudes -- which graph, in the row that aims the channel, and
     * which of the patches somebody saved over it, here among the
     * controls those values set.
     *
     * The status line says what went on by the title the file gives
     * itself, which only something that has read the file knows and
     * nothing on the page reads one. */
    const chosen = await page.evaluate(() =>
        [...document.getElementById('parampatch').options]
            .find((o) => o.value.endsWith('.patch'))?.value ?? '');

    check(chosen !== '', `channel ${chan + 1} offers a .patch to choose`);

    if (chosen !== '')
    {
        await page.selectOption('#parampatch', chosen);
        await page.waitForFunction(
            () => /on channel \d+\. Play\.$/.test(
                document.getElementById('status').textContent),
            null, { timeout: 60000 });
        await page.evaluate(() => window.solo.settled());

        check(true, `choosing ${chosen} loads it: ` +
                    `${await page.textContent('#status')}`);

        /* And the row says whether what is on the channel is still what the
         * file says. A patch just read is not edited; moving one of its
         * controls makes it so. The desktop has lit a Save button off this
         * since 2004, and the page could not say it at all until the slots
         * were shared (src/PatchSet.h).
         */
        const edited = () => page.$eval(
            `#channels .edited[data-channel="${chan}"]`, (m) => !m.hidden);

        check(await edited() === false,
              'and the row does not say it has been edited');

        /* Through the panel, which is how a person would do it: the page
           has no other door to a chanarg. An arrow key on the slider, for
           the reason the nudge above uses one -- it is one edit, and it is
           the one a person makes. */
        await page.evaluate(() => window.solo.pollChanParams());
        await page.focus('#params input[type="range"]');
        await page.keyboard.press('ArrowRight');

        await page.waitForFunction(
            (c) => !document.querySelector(
                `#channels .edited[data-channel="${c}"]`).hidden,
            chan, { timeout: 60000 });

        check(true, 'and moving one of its controls says it has');

        /* And Save hands the file over. A page has nowhere to write to, so
         * what a Save is here is a download -- which is what the desktop's
         * is too, from where a person is standing. The bytes are the
         * application's (thPatchCapture, thPatchCompose), so what comes
         * down opens there.
         */
        const [download] = await Promise.all([
            page.waitForEvent('download', { timeout: 60000 }),
            page.click(`#channels .save[data-channel="${chan}"]`),
        ]);

        const saved = fs.readFileSync(await download.path(), 'utf8');

        check(saved.startsWith('# Thinksynth Patch File\n') &&
              /^dsp \S+$/m.test(saved),
              `Save downloads ${download.suggestedFilename()}, ` +
              `${saved.split('\n').length} lines of .patch`);

        /* And what came down is what is on the channel, edit and all: the
           value moved above is in the file, not the one it was loaded
           with. */
        const wrote = await page.evaluate(
            (c) => window.solo.chanParams()?.rows
                .find((r) => r.editable && r.kind === 0)?.id, chan);

        check(wrote === undefined ||
              new RegExp(`^${wrote} `, 'm').test(saved),
              `and it carries ${wrote}, the control that was moved`);

        /* Saved is not edited. Neither shell watches the file afterwards,
           so this is as far as either of them can tell. */
        await page.waitForFunction(
            (c) => document.querySelector(
                `#channels .edited[data-channel="${c}"]`).hidden,
            chan, { timeout: 60000 });

        check(true, 'and the row stops saying it has been edited');

        /* And a patch chosen by hand takes the row with it. The mark says
           what is on the channel now, and what is on it after a choice is a
           file just read -- so the mark goes out whatever the patch before
           it had become. */
        const another = await page.evaluate(({ c, was }) =>
        {
            const row = [...document.querySelectorAll('#channels .channel')]
                .find((r) => r.querySelector(`.edited[data-channel="${c}"]`));
            const all = [...(row?.querySelectorAll('select option') ?? [])]
                .map((o) => o.value)
                .filter((v) => v !== '' && v !== was);

            return all.find((v) => v.endsWith('.patch')) ?? all[0] ?? '';
        }, { c: chan, was: chosen });

        if (another !== '')
        {
            await page.evaluate(() => window.solo.pollChanParams());
            await page.focus('#params input[type="range"]');
            await page.keyboard.press('ArrowRight');
            await page.waitForFunction(
                (c) => !document.querySelector(
                    `#channels .edited[data-channel="${c}"]`).hidden,
                chan, { timeout: 60000 });

            await page.selectOption(
                `#channels .channel:has(.edited[data-channel="${chan}"]) ` +
                'select', another);
            await page.waitForFunction(
                () => /on channel \d+\. Play\.$/.test(
                    document.getElementById('status').textContent),
                null, { timeout: 60000 });
            await page.evaluate(() => window.solo.settled());

            check(await edited() === false,
                  `and choosing ${another} over an edited patch leaves a ` +
                  'row that does not say edited');
        }
    }

    /* What is on a channel is the engine's answer and not the page's
       record, and keys go where the piece listens. Hands listens on
       channels 1 to 3: a load moves keys nobody chose off another channel
       to its first, keys aimed by hand elsewhere are said to be silent,
       once, and a load leaves them where they were put. A sequence leaves
       its instruments where they are, so under Airports, which uses
       channel 1 alone and takes no keys, one of them is named as it was,
       and a key says Airports takes none. */
    {
        const settled = () => page.evaluate(() => window.solo.settled());

        /* A switch asks first only when the text was changed, so the
           answer is offered for the load and taken back after it. */
        const load = async (name) =>
        {
            const yes = (d) => d.accept().catch(() => {});

            page.on('dialog', yes);
            await page.selectOption('#piece', name);
            await settled();
            await page.waitForFunction(
                () => !document.getElementById('loadpiece').disabled,
                null, { timeout: 30000 });
            await page.click('#loadpiece');
            await settled();
            page.off('dialog', yes);
        };
        const keys = async () => Number(await page.inputValue('#keychan'));
        const aim = async (c) =>
        {
            await page.selectOption('#keychan', { value: String(c) });
            await settled();
        };
        const status = () => page.$eval('#status', (e) => e.textContent);
        await page.evaluate(() => window.solo.forgetKeyChoices());
        await pickMode(page, 'seq');
        await settled();
        await pickMode(page, 'piece');
        await settled();
        await load('hands.gen');
        await page.evaluate(() =>
        {
            document.getElementById('keychan').value = '9';
        });
        await load('hands.gen');

        check(await keys() === 0,
              'keys nobody chose, on channel 10, which Hands does not listen ' +
              `on, go to its first at its load: ${(await keys()) + 1}`);

        /* A key held: the route it took, and anything said. */
        const hold = async () =>
        {
            await page.evaluate(() =>
            {
                document.activeElement?.blur();
                document.getElementById('status').textContent = '';
            });
            await page.keyboard.down('z');
            await settled();

            const held = await page.evaluate(() => window.solo.sounding());
            const said = await status();

            await page.keyboard.up('z');
            await settled();
            return { held, said };
        };

        await aim(9);

        const off = await hold();

        await aim(0);

        const on = await hold();

        check(off.held.length === 1 && off.held[0].piece === false &&
              off.held[0].channel === 9 && off.said === '' &&
              on.held.length === 1 && on.held[0].piece === true &&
              on.held[0].channel === 0,
              'keys on a channel the piece does not listen on play its ' +
              'instrument, and on one it does go into the piece: ' +
              JSON.stringify([off, on]));

        await aim(9);

        await load('hands.gen');

        check(await keys() === 9,
              'and a key channel chosen by hand stays where it was put ' +
              'through a load');

        await load('airports.gen');

        const engine = await page.evaluate(() => window.solo.loaded());
        const left = engine.findIndex((n, c) => c > 0 && n !== '');

        await aim(left);

        const row = await page.$eval(
            `#channels select[aria-label="Channel ${left + 1}"]`,
            (sel) => sel.selectedOptions[0].textContent);
        const none = await hold();

        check(left > 0 && row === `${engine[left]}, as it was`,
              `channel ${left + 1}, which the sequence left ${engine[left]} ` +
              `on, is named for it under Airports: ${row}`);
        check(none.held.length === 1 && none.held[0].piece === false &&
              none.held[0].channel === left && none.said === '',
              'and a key under Airports, which takes none, plays what is ' +
              `on the channel: ${JSON.stringify(none)}`);

        await aim(0);

        /* And while a piece plays: a swap puts bell on voice's channel,
           and the row follows it there without a load. */
        const own = () => page.$eval('#channels .channel .own',
                                     (e) => e.textContent);
        const yes = (d) => d.accept().catch(() => {});

        page.on('dialog', yes);
        await page.evaluate(() =>
        {
            document.getElementById('gen').value = [
                'name "Swaps";',
                'instrument voice { dsp "amb01.dsp"; };',
                'instrument bell { dsp "organ0.dsp"; };',
                'chain swapping {',
                '    stage m gen::swap { instruments = "voice,bell"; ' +
                    'every = 1 s; order = 0; };',
                '    sink { instrument = voice; };',
                '};', ''].join('\n');
        });
        await page.click('#loadpiece');
        await settled();
        page.off('dialog', yes);

        const before = await own();
        const keysWere = await page.inputValue('#keychan');

        /* The keys on voice's channel, so the graph follows what is on it. */
        await page.selectOption('#paramchan', { value: String(
            (await page.evaluate(() => window.solo.instruments()))
                .find((i) => i.name === 'voice').channel) });
        await settled();

        const graphBefore = await page.inputValue('#nodefile');
        const voiceOn = await page.evaluate(() => window.solo.node()?.channel);

        await play(page);

        const swapped = await page.waitForFunction(
            () => document.querySelector('#channels .channel .own')
                ?.textContent.startsWith('bell'), null, { timeout: 10000 })
            .then(() => true, () => false);

        const graphAfter = await page.inputValue('#nodefile');
        const graphOn = await page.evaluate(() => window.solo.node()?.channel);

        await stop(page);
        await settled();

        check(before === 'voice' && swapped,
              'a swap while the piece plays is named on its channel\'s row: ' +
              `${before}, then ${await own()}`);
        check(graphBefore === 'amb01.dsp' && graphAfter === 'organ0.dsp' &&
              graphOn === voiceOn,
              'and Patch graph follows it to the instrument now there, live ' +
              'on the channel holding it: ' +
              `${graphBefore} on ${voiceOn}, then ${graphAfter} on ${graphOn}`);

        await page.selectOption('#paramchan', { value: keysWere });
        await settled();
    }

    /* ---- the instrument as a graph ---- */

    /* The node editor on the solo page, which has no shared document: the
       files are whatever the page is playing, and an edit rewrites the
       .dsp in the text box and reloads it -- the canvas and the box being
       two views of one text, as they are in the desktop's editor. */
    await pickMode(page, 'patch');
    await page.evaluate(() =>
    {
        document.getElementById('nodeview').open = true;
    });

    await page.waitForFunction(() => window.solo.node()?.boxes > 0,
                               null, { timeout: 60000 });

    /* Patch mode's channel tuned from the Tuning row, and kept through a
       reload of the text box's graph, which is the same instrument again;
       12-TET puts it back. */
    {
        const settle = () => page.evaluate(() => window.solo.settled());
        const cents = Array.from({ length: 18 },
                                 (_, i) => (1200 * (i + 1) / 19).toFixed(12));
        const scl = `19-EDO patch\n19\n${cents.join('\n')}\n2/1\n`;
        const at61 = () => page.evaluate(() => window.solo.pitchOf(0, 61));
        const near = (a, b) => Math.abs(a - b) < 1e-9;
        const chooser = page.waitForEvent('filechooser');

        await page.evaluate(() =>
        {
            document.getElementById('paramview').open = true;
        });
        await settle();

        const shownAtFirst = !(await page.$eval('#tuningrow', (r) => r.hidden));

        await page.$eval('#tuningrow', (d) => { d.open = true; });
        await page.click('#tuningscl');
        await (await chooser).setFiles({ name: 'edo19.scl', mimeType: 'text/plain',
                                         buffer: Buffer.from(scl) });
        await page.waitForFunction(
            () => document.getElementById('tuningnow').textContent ===
                  'Tuning: 19-EDO patch', null, { timeout: 15000 })
            .catch(() => {});
        await settle();

        const tuned = await at61();

        await page.evaluate(() =>
        {
            const box = document.getElementById('dsp');

            box.value += '\n';
            box.dispatchEvent(new Event('input'));
        });
        await page.click('#load');
        await settle();

        const reloaded = { pitch: await at61(),
                           shown: await page.textContent('#tuningnow') };

        /* A DOM click, which a greyed button ignores, so a tuning the
           Load lost fails the check below rather than a wait here. */
        await page.$eval('#tuning12', (b) => b.click());
        await page.waitForFunction(
            () => document.getElementById('tuningnow').textContent ===
                  'Tuning: 12-TET', null, { timeout: 15000 }).catch(() => {});
        await settle();

        /* Read now: choosing another patch below starts in 12-TET too. */
        const reset = await at61();

        /* Another patch from the menu is another instrument: 12-TET. */
        const again = page.waitForEvent('filechooser');

        await page.click('#tuningscl');

        await (await again).setFiles({ name: 'edo19.scl', mimeType: 'text/plain',
                                       buffer: Buffer.from(scl) });
        await settle();

        const was = await page.$eval('#patch', (p) => p.value);
        const other = await page.$eval('#patch', (p) =>
            [...p.options].map((o) => o.value)
                .find((v) => v !== '' && v !== p.value));

        await page.selectOption('#patch', other);
        await page.waitForFunction(
            () => document.getElementById('tuningnow').textContent ===
                  'Tuning: 12-TET', null, { timeout: 15000 }).catch(() => {});
        await settle();

        const chosen = await at61();

        await page.selectOption('#patch', was);
        await settle();

        check(chosen === 61,
              `another patch chosen from the menu starts in 12-TET: ${chosen}`);
        check(shownAtFirst && near(tuned, 60 + 12 / 19) &&
              near(reloaded.pitch, 60 + 12 / 19) &&
              reloaded.shown === 'Tuning: 19-EDO patch' && reset === 61,
              'patch mode\'s channel keeps its tuning through a Load of its ' +
              `graph, and 12-TET puts it back: ${JSON.stringify(
                  [shownAtFirst, tuned, reloaded])}`);
    }

    /* A patch opens fitted when that shrinks it little and at 1:1 when
       it would not: bd10 fits at about 0.87 here, amb01 at about half.
       Each against what Fit gives it after. */
    {
        const was = await page.$eval('#patch', (s) => s.value);
        const opened = async (name) =>
        {
            await page.selectOption('#patch', name);
            await page.evaluate(() => window.solo.settled());
            await page.waitForFunction((n) =>
                document.getElementById('nodefile').value === n &&
                window.solo.node()?.boxes > 0, name, { timeout: 10000 });
            await new Promise((r) => setTimeout(r, 300));

            const at = await page.evaluate(() => window.solo.node().zoom);

            await page.click('#nodefit');

            return [at, await page.evaluate(() => window.solo.node().zoom)];
        };
        const [small, smallFit] = await opened('bd10.dsp');
        const [big, bigFit] = await opened('amb01.dsp');

        check(smallFit >= 0.85 && smallFit < 1 &&
              Math.abs(small - smallFit) < 0.02 && bigFit < 0.85 && big === 1,
              'a patch opens fitted when that shrinks it little, and at 1:1 ' +
              'when it would shrink it more: ' +
              JSON.stringify({ small, smallFit, big, bigFit }));

        await page.selectOption('#patch', was);
        await page.evaluate(() => window.solo.settled());
        await page.click('#nodezoom1');
    }

    /* A patch with a use of a library's template draws it, the library
       given to the page's own copy of the model too. */
    {
        const was = await page.$eval('#patch', (s) => s.value);

        await page.selectOption('#patch', 'trumpet.dsp');
        await page.evaluate(() => window.solo.settled());

        const player = await page.evaluate(() =>
        {
            const g = window.solo.node();

            for (let i = 0; i < g.boxes; i++)
                if (g.box(i).name === 'player')
                    return g.box(i).name;

            return null;
        });

        check(player === 'player', 'trumpet.dsp draws its use of brass as one box');

        /* A library it uses, changed while it is open: drawn again, its
           use's ports the template's as it now is. */
        const ports = () => page.evaluate(() =>
        {
            const g = window.solo.node();

            for (let i = 0; i < g.boxes; i++)
                if (g.box(i).name === 'player')
                    return g.box(i).ports.map((p) => p.name);

            return [];
        });
        const brass = await page.evaluate(() =>
            fetch('dsp/templates/brass.dspt').then((r) => r.text()));
        const swap = (text) => page.evaluate((t) =>
            import('./nodeview.js').then((m) => m.library('templates/brass.dspt', t)),
            text);

        await swap(brass.replace('template brass {', 'template brass {\n    @extra = 1;'));
        await page.evaluate(() => window.solo.settled());

        const grown = await ports();

        await swap(brass);
        await page.evaluate(() => window.solo.settled());
        check(grown.includes('extra') && !(await ports()).includes('extra'),
              `a library changed while its patch is open redraws its use: ${grown}`);
        await page.selectOption('#patch', was);
        await page.evaluate(() => window.solo.settled());
    }

    /* A use of a template opened, as on the desktop: a double-click or
       Enter shows its template's nodes, read-only, under a bar of buttons
       back to each level, and Escape goes up one. Nothing done inside
       writes the patch, and its panel offers nothing. */
    {
        const was = await page.$eval('#patch', (s) => s.value);
        const dsp = () => page.$eval('#dsp', (e) => e.value);
        const bar = () => page.$eval('#nodepath', (p) =>
            (p.hidden ? '' : p.textContent));
        const barIs = (text) => page.waitForFunction((t) =>
            (document.getElementById('nodepath').hidden
                ? '' : document.getElementById('nodepath').textContent) === t,
            text, { timeout: 10000, polling: 100 }).catch(() => {});
        const boxNamed = (name) => page.evaluate((n) =>
        {
            const g = window.solo.node();

            for (let i = 0; i < g.boxes; i++)
                if (g.box(i).name === n)
                    return g.box(i);

            return null;
        }, name);
        const canvasAt = () => page.$eval('#nodecanvas', (c) =>
        {
            const r = c.getBoundingClientRect();

            return { x: r.x, y: r.y };
        });
        const press = async (name, clicks) =>
        {
            const b = await boxNamed(name);
            const at = await canvasAt();

            if (b !== null)
                await page.mouse.click(at.x + b.x + 8, at.y + b.y + 8,
                                       { clickCount: clicks });

            return b !== null;
        };

        await page.selectOption('#patch', 'trumpet.dsp');
        await page.evaluate(() => window.solo.settled());
        await page.waitForFunction(() =>
            document.getElementById('nodefile').value === 'trumpet.dsp' &&
            window.solo.node()?.boxes > 0, null, { timeout: 10000 });
        await page.click('#nodezoom1');
        await page.locator('#nodescroll').scrollIntoViewIfNeeded();
        await page.$eval('#nodescroll', (s) => s.scrollTo(0, 0));

        const patch = await page.evaluate(() => window.solo.node().boxes);
        const before = await dsp();

        await press('player', 2);
        await barIs('Patch>player (brass)');

        const opened = await bar();
        const names = await page.$$eval('#nodepath button',
                                        (bs) => bs.map((b) => b.ariaLabel));
        const lips = await boxNamed('player.lips');

        /* Every way in to an edit, tried inside: a drag, Delete, Undo, the
           toolbar, a box's panel. */
        if (lips !== null)
        {
            const at = await canvasAt();

            await press('player.lips', 1);
            await page.mouse.move(at.x + lips.x + 8, at.y + lips.y + 8);
            await page.mouse.down();
            await page.mouse.move(at.x + lips.x + 48, at.y + lips.y + 48,
                                  { steps: 4 });
            await page.mouse.up();
        }

        await page.keyboard.press('Delete');
        await page.keyboard.press('Control+z');
        await page.evaluate(() => window.solo.settled());

        const offers = await page.evaluate(() => ({
            rows: document.querySelectorAll('#nodeparams .panelrow').length,
            inputs: document.querySelectorAll(
                '#nodeparams input, #nodeparams select, #nodeparams textarea')
                .length,
            off: ['nodeadd', 'nodeaddcontrol', 'nodearrange', 'nodedelete',
                  'nodeundo'].filter((id) =>
                !document.getElementById(id).disabled),
        }));

        check(opened === 'Patch>player (brass)' &&
              JSON.stringify(names) === '["Back to the patch"]' &&
              lips !== null,
              `a double-click on a use opens it, under a bar: ${opened} ` +
              JSON.stringify(names));
        check(await dsp() === before && offers.rows > 0 &&
              offers.inputs === 0 && offers.off.length === 0,
              'inside it a drag, Delete and Undo write nothing, its panel ' +
              'shows and offers nothing, and the edits are off: ' +
              JSON.stringify(offers));

        /* Escape lets go of the selection, then goes up. */
        await page.focus('#nodecanvas');
        await page.keyboard.press('Escape');
        await page.keyboard.press('Escape');
        await barIs('');

        const back = await page.evaluate(() => window.solo.node().boxes);

        check(await bar() === '' && back === patch,
              `Escape goes back to the patch: ${back} boxes of ${patch}`);

        /* Enter with it selected, then a use inside it, and the bar's
           button back up a level. */
        await press('player', 1);
        await page.keyboard.press('Enter');
        await barIs('Patch>player (brass)');

        const entered = await bar();

        await press('player.wind', 2);
        await barIs('Patch>player>wind (breath)');

        const deeper = await bar();

        await page.getByRole('button', { name: 'Back to player' }).click();
        await barIs('Patch>player (brass)');

        const up = await bar();

        await page.getByRole('button', { name: 'Back to the patch' }).click();
        await barIs('');

        check(entered === 'Patch>player (brass)' &&
              deeper === 'Patch>player>wind (breath)' &&
              up === 'Patch>player (brass)' && await bar() === '' &&
              await dsp() === before,
              `Enter opens a use, a use inside it opens, and the bar goes ` +
              `back a level and to the patch: ${entered} | ${deeper} | ${up}`);

        /* A piece with no graph of its own, chosen from inside a use of
           the last: no bar is left over the empty pane to go back into a
           patch that is gone. */
        await pickMode(page, 'piece');
        await page.selectOption('#piece', 'pearl.gen');
        await page.evaluate(() => window.solo.settled());
        await page.waitForFunction(() =>
            [...document.getElementById('nodefile').options]
                .some((o) => o.value === 'dx5.dsp'), null,
            { timeout: 10000, polling: 100 }).catch(() => {});
        await page.selectOption('#nodefile', 'dx5.dsp');
        await page.evaluate(() => window.solo.settled());
        await page.waitForFunction(() =>
        {
            const g = window.solo.node();

            for (let i = 0; i < (g?.boxes ?? 0); i++)
                if (g.box(i).name === 'op6')
                    return true;

            return false;
        }, null, { timeout: 10000, polling: 100 }).catch(() => {});
        await page.locator('#nodescroll').scrollIntoViewIfNeeded();

        const op6 = await boxNamed('op6');

        await page.$eval('#nodescroll', (s, b) =>
            s.scrollTo(b.x - 16, b.y - 16), op6 ?? { x: 0, y: 0 });
        await press('op6', 2);
        await barIs('Patch>op6 (fmoperator)');

        const inUse = await bar();

        await page.selectOption('#piece', 'glider.gen');
        await page.waitForFunction(() =>
            !document.getElementById('nodeempty').hidden, null,
            { timeout: 10000, polling: 100 }).catch(() => {});

        const emptied = await page.$eval('#nodeempty', (p) => !p.hidden);

        check(inUse === 'Patch>op6 (fmoperator)' && emptied &&
              await bar() === '',
              'a piece with no graph, chosen from inside a use, takes its ' +
              `bar: ${inUse} | ${emptied} | ${await bar()}`);

        await pickMode(page, 'patch');
        await page.selectOption('#patch', was);
        await page.evaluate(() => window.solo.settled());
    }

    const graph = await page.evaluate(() => window.solo.node());
    const offered = await page.$$eval('#nodefile option',
                                      (os) => os.map((o) => o.value));

    check(graph.boxes > 0 && offered.length > 0,
          `${offered.join(', ')} drew ${graph.boxes} boxes`);

    /* A number beside a slider has no stepper buttons, the slider and the
       arrow keys step it; a number with no slider keeps them. */
    {
        const looks = await page.evaluate(() =>
            [...document.querySelectorAll('.panelrow input.value')].map((i) =>
                [i.closest('.panelcontrol') !== null,
                 getComputedStyle(i).appearance]));

        check(looks.some(([beside]) => beside) &&
              looks.every(([beside, look]) =>
                  (look === 'textfield') === beside),
              'a parameter\'s number box beside its slider has no stepper ' +
              `buttons: ${JSON.stringify(looks)}`);
    }

    /* And it opens at 1:1 rather than fitted. A patch is wide -- ts1 is
       1888 pixels of graph -- so fitting it into a page-width box halves
       every label, and half-size labels are a picture of a patch rather
       than a patch to work on. Fit is the button for the other question,
       and after it the whole graph is in the box. */
    const opened = await page.evaluate(() =>
    {
        const s = document.getElementById('nodescroll');

        return { wide: s.scrollWidth > s.clientWidth + 1,
                 box: s.clientHeight };
    });

    await page.click('#nodefit');
    await new Promise((r) => setTimeout(r, 500));

    const whole = await page.evaluate(() =>
    {
        const s = document.getElementById('nodescroll');

        return s.scrollWidth <= s.clientWidth + 1;
    });

    check(opened.wide && opened.box > 200 && whole,
          `it opens at 1:1 in a ${opened.box}-pixel box and scrolls, and ` +
          'Fit brings the whole graph in');

    /* A node with a plain number on it, clicked, and the number typed
       into. The canvas is asked where the box is: the layout is its
       own. */
    const node = await page.evaluate(() =>
    {
        const n = window.solo.node();

        for (let i = 0; i < n.boxes; i++)
        {
            const b = n.box(i);

            if (b.kind === 0 && b.settable)
                return b;
        }

        return null;
    });

    if (node === null)
        check(false, 'nothing in the patch has a value to set');
    else
    {
        await page.locator('#nodescroll').scrollIntoViewIfNeeded();

        const at = await page.$eval('#nodecanvas', (c) =>
        {
            const r = c.getBoundingClientRect();

            return { x: r.x, y: r.y };
        });

        await page.mouse.click(at.x + node.x + 8, at.y + node.y + 8);
        await page.waitForFunction(() => window.solo.node().selected >= 0,
                                   null, { timeout: 15000 });

        const was = await page.$eval('#dsp', (e) => e.value);
        const field = await page.$('#nodeparams input[type="number"]');

        if (field === null)
            check(false, `${node.name} has nothing to type into`);
        else
        {
            /* The row carries its own identity; the control inside it
               is just a control. panel.js puts the row's id on the row,
               which for a node's panel is the arg's name. */
            const arg = await field.evaluate(
                (i) => i.closest('.panelrow').dataset.row);

            await field.fill('0.234');
            await field.press('Enter');
            await page.waitForFunction(
                (before) =>
                    document.getElementById('dsp').value !== before,
                was, { timeout: 15000 }).catch(() => {});

            const now = await page.$eval('#dsp', (e) => e.value);
            const line = now.split('\n').find(
                (l, i) => l !== was.split('\n')[i]);

            check(now !== was && /0\.234/.test(line ?? ''),
                  `setting ${node.name}.${arg} rewrote the .dsp: ` +
                  `${(line ?? '').trim()}`);
        }

        /* The rows that rewrite the text: the selected box's Name, and with
           nothing selected the patch's header. Each is put back after. */
        const dsp = () => page.$eval('#dsp', (e) => e.value);
        const changed = (before) => page.waitForFunction(
            (b) => document.getElementById('dsp').value !== b, before,
            { timeout: 15000 }).catch(() => {});
        const enter = async (row, text) =>
        {
            const before = await dsp();
            const input = page.locator(
                `#nodeparams .panelrow[data-row="${row}"] input`);

            await input.fill(text);
            await input.press('Enter');
            await changed(before);

            return dsp();
        };
        const before = await dsp();
        const to = `${node.name}r`;
        const renamed = await enter('#name', to);
        const kept = await page.evaluate(() =>
        {
            const n = window.solo.node();

            return n.selected >= 0 ? n.box(n.selected).name : null;
        });

        check(renamed.includes(`node ${to} `) &&
              !renamed.includes(`node ${node.name} `) && kept === to,
              `${node.name}'s Name renamed it, and it is still the one ` +
              `selected: ${kept}`);
        check(await enter('#name', node.name) === before,
              'and named back, the .dsp is as it was');

        await page.focus('#nodecanvas');
        await page.keyboard.press('Escape');
        await page.waitForFunction(() => window.solo.node().selected < 0,
                                   null, { timeout: 15000 }).catch(() => {});

        const author = page.locator(
            '#nodeparams .panelrow[data-row="author"] input');
        const folded = !(await author.isVisible());

        await page.click('#nodeabout summary');
        check(folded && await author.isVisible(),
              'who wrote a patch is folded away until it is asked for');

        const by = await author.count() === 1 ? await author.inputValue()
                                              : null;

        check(by !== null &&
              (await enter('author', 'Somebody Else')).includes(
                  'author "Somebody Else";'),
              'with nothing selected the panel is the patch\'s header, and ' +
              'its author typed over is in the .dsp');
        check(by !== null && await enter('author', by) === before,
              'and put back, the .dsp is as it was');
    }

    /* The graph as a list (nodeview.js, outline), driven from the keys: a
       node chosen as a click chooses it, an input's wire cut and made again
       from the form, and a node deleted -- each in the .dsp, as the
       canvas's gestures are. The patch is put back after. */
    {
        const dsp = () => page.$eval('#dsp', (e) => e.value);
        const original = await dsp();
        const changed = (before) => page.waitForFunction(
            (b) => document.getElementById('dsp').value !== b, before,
            { timeout: 15000 }).catch(() => {});

        /* The list is drawn on the details' toggle, which comes a task
           after it is opened. */
        await page.evaluate(() =>
        {
            document.getElementById('nodeoutline').open = true;
        });
        await page.waitForFunction(
            () => document.querySelector('#nodelist button') !== null,
            null, { timeout: 10000 }).catch(() => {});

        const listed = await page.$$eval('#nodelist button', (b) => b.length);
        const buttons = page.locator('#nodelist button');
        let chosen = -1;

        /* The first box with a wire into it, chosen from the keys. */
        for (let i = 0; i < listed && chosen < 0; i++)
        {
            await buttons.nth(i).focus();
            await page.keyboard.press('Enter');

            if (await page.locator('#nodewiring button',
                                   { hasText: 'Disconnect' }).count() > 0 &&
                await page.locator('#nodewiring button',
                                   { hasText: /^Delete / }).count() > 0)
                chosen = i;
        }

        const picked = await page.evaluate(() => ({
            deletable: !document.getElementById('nodedelete').disabled,
            selected: window.solo.node().selected,
            current: document.querySelector(
                '#nodelist button[aria-current="true"]')?.textContent,
            focus: document.activeElement?.textContent,
            on: `${document.activeElement?.tagName}#${document.activeElement?.id}` }));

        check(listed > 0 && chosen >= 0 && picked.selected >= 0 &&
              picked.current === picked.focus,
              'the graph as a list: a node chosen from the keys is the ' +
              `canvas's selection, and keeps the focus: ${picked.current}` +
              (picked.current === picked.focus ? '' :
               ` (row ${chosen} of ${listed}, selected ${picked.selected}, ` +
               `the focus on ${picked.on}: ${(picked.focus ?? '').slice(0, 60)})`));
        check(picked.deletable,
              'and the toolbar\'s Delete is offered for the node chosen');


        /* The rest needs that node, and a list without one has said so
           above. */
        if (chosen >= 0)
        {
            /* Its first wired input, cut, and made again from the form. */
            const wire = await page.$eval('#nodewiring li:has(button)',
                                          (li) => li.firstChild.textContent);
            const [, input, source] = /^(\S+) from (\S+)/.exec(wire) ?? [];
            const before = await dsp();

            await page.locator('#nodewiring button',
                               { hasText: 'Disconnect' }).first().click();
            await changed(before);

            const cut = await dsp();
            const cutWire = await page.$eval('#nodewiring',
                (w, i) => [...w.querySelectorAll('li')].find((li) =>
                    li.firstChild.textContent.startsWith(`${i}:`))
                    ?.firstChild.textContent, input);

            await page.selectOption('#nodewiring select[aria-label="Input"]',
                                    { label: input });
            await page.selectOption('#nodewiring select[aria-label="From"]',
                                    { label: source });
            await page.locator('#nodewiring button',
                               { hasText: /^Connect$/ }).click();
            await changed(cut);

            const made = await page.$eval('#nodewiring',
                (w, i) => [...w.querySelectorAll('li')].find((li) =>
                    li.firstChild.textContent.startsWith(`${i} from`))
                    ?.firstChild.textContent, input);

            check(cut !== before && cutWire === `${input}: not wired` &&
                  made === `${input} from ${source}`,
                  `and its wire ${input} from ${source} cut and made again from ` +
                  `the list, in the .dsp: ${cutWire} | ${made}`);

            /* And the node itself, deleted. */
            const name = (await page.$eval('#nodewiring h3',
                                           (h) => h.textContent))
                .replace(/'s wires$/, '');
            const kept = await dsp();

            await page.locator('#nodewiring button',
                               { hasText: `Delete ${name}` }).click();
            await changed(kept);

            check(!new RegExp(`^\\s*node\\s+${name}\\b`, 'm')
                      .test(await dsp()),
                  `and ${name} deleted from the list is gone from the .dsp`);
        }

        await page.evaluate((t) =>
        {
            document.getElementById('dsp').value = t;
        }, original);
        await page.click('#load');
        await page.evaluate(() => window.solo.settled());

        /* The list under a heading each, and a wired row of a node's panel
           a way to the box it names. */
        {
            await page.evaluate(() =>
            {
                document.getElementById('nodeoutline').open = true;
            });
            await page.waitForFunction(
                () => document.querySelector('#nodelist h4') !== null,
                null, { timeout: 10000 }).catch(() => {});

            const heads = await page.$$eval('#nodelist h4',
                                            (h) => h.map((e) => e.textContent));
            const controls = await page.$$eval(
                '#nodelist ul[aria-labelledby="nodelist1"] button',
                (b) => b.map((e) => e.textContent));
            const nodes = page.locator(
                '#nodelist ul[aria-labelledby="nodelist0"] button');
            let link = null;

            for (let i = 0; i < await nodes.count() && link === null; i++)
            {
                await nodes.nth(i).click();
                link = await page.$eval('#nodeparams', (p) =>
                    p.querySelector('button.linkish')?.textContent ?? null);
            }

            if (link !== null)
                await page.click('#nodeparams button.linkish');

            const went = await page.evaluate(() =>
            {
                const n = window.solo.node();

                return n.selected >= 0 ? n.box(n.selected).name : null;
            });

            check(JSON.stringify(heads) ===
                      JSON.stringify(['Nodes', 'Controls', 'Expressions']) &&
                  controls.length > 0 &&
                  controls.every((c) => c.startsWith('@')) &&
                  link !== null &&
                  /^(?:([\w.]+)->|(@\w+))/.exec(link)?.slice(1)
                      .find((x) => x !== undefined) === went,
                  'the list is under Nodes, Controls and Expressions, and a ' +
                  'wired row of a node\'s panel selects the box it names: ' +
                  JSON.stringify({ heads, link, went }));
        }
    }

    /* The canvas from the keys (CanvasContent::Key): an arrow moves the
       selection, a run of Shift+arrows is written once when it stops,
       Ctrl+Z undoes the graph and not the piece, and Delete takes the
       selected node out of the .dsp -- the right one, after the rebuilds
       the nudges made, since a rebuild keeps the selection by name. The
       patch is put back after. */
    {
        const dsp = () => page.$eval('#dsp', (e) => e.value);
        const original = await dsp();
        const sel = () => page.evaluate(() => window.solo.node().selected);

        /* The leftmost node, so there is something to its right. */
        const start = await page.evaluate(() =>
        {
            const n = window.solo.node();
            let best = null;

            for (let i = 0; i < n.boxes; i++)
            {
                const b = n.box(i);

                if (b.kind === 0 && (best === null || b.x < best.x))
                    best = { ...b, i };
            }

            return best;
        });

        await page.locator('#nodescroll').scrollIntoViewIfNeeded();
        await page.$eval('#nodescroll', (s) => { s.scrollLeft = 0; });

        const at = await page.$eval('#nodecanvas', (c) =>
        {
            const r = c.getBoundingClientRect();

            return { x: r.x, y: r.y };
        });

        await page.mouse.click(at.x + start.x + 8, at.y + start.y + 8);
        await page.waitForFunction(() => window.solo.node().selected >= 0,
                                   null, { timeout: 15000 });

        const clicked = await sel();

        await page.keyboard.press('ArrowRight');

        const arrowed = await sel();
        const focus = await page.evaluate(() => document.activeElement.id);

        check(clicked === start.i && arrowed >= 0 && arrowed !== clicked &&
              focus === 'nodecanvas',
              'an arrow on the canvas moves the selection, and the canvas ' +
              'keeps the keys');

        const name = await page.evaluate((i) => window.solo.node().box(i).name,
                                         arrowed);
        const said = () => page.$eval('#nodesay', (e) => e.textContent);
        const heard = () => page.$eval('#nodeheard', (e) => e.textContent);

        check((await heard()).startsWith(`${name}, `),
              `the graph says where the arrow went, to a screen reader: ` +
              `${await heard()}`);
        /* One first, so the file has a layout block to read numbers from:
           this patch has none until something moves. */
        const plain = await dsp();

        await page.keyboard.press('Shift+ArrowRight');
        await page.waitForFunction(
            (t) => document.getElementById('dsp').value !== t, plain,
            { timeout: 10000 }).catch(() => {});
        await page.evaluate(() => window.solo.settled());

        const before = await dsp();

        /* Held: the key repeats, and comes up once. */
        await page.keyboard.down('Shift');

        for (let i = 0; i < 3; i++)
            await page.keyboard.down('ArrowRight');

        const during = await dsp();

        await page.keyboard.up('ArrowRight');
        await page.keyboard.up('Shift');
        await page.waitForFunction(
            (t) => document.getElementById('dsp').value !== t, before,
            { timeout: 10000 }).catch(() => {});
        await page.evaluate(() => window.solo.settled());

        /* By the file's own numbers: the page's are scrolled and zoomed. */
        const xOf = (t) => Number(t.split('\n')
            .find((l) => l.startsWith(`# @layout ${name} `))
            ?.split(' ')[3]);
        const from = xOf(before), to = xOf(await dsp());

        check(during === before && from >= 0 && to === from + 30,
              `Shift+Right held for three is written when it comes up, ` +
              `${name} ${from} to ${to}`);

        /* An edit to the text while a nudge waits -- typed into the box
           here, a peer's in a room -- is not written over with the graph
           from before it. */
        {
            const typed = (await dsp()).replace(/\n$/, '') + '\n# typed\n';

            await page.keyboard.down('Shift');
            await page.keyboard.down('ArrowRight');
            await page.evaluate((t) =>
            {
                const box = document.getElementById('dsp');

                box.value = t;
                box.dispatchEvent(new Event('input'));
            }, typed);
            await page.evaluate(() => window.solo.settled());
            await page.keyboard.up('ArrowRight');
            await page.keyboard.up('Shift');
            await page.evaluate(() => window.solo.settled());

            check((await dsp()) === typed,
                  'a nudge waiting when the text is edited is dropped, not ' +
                  'written over the edit');
        }

        const nudged = await dsp();

        /* Undo: three gestures, each one step back under its name, by
           the keys on the canvas and in the list, then Redo putting them
           back. Undone again after, and the node chosen again, so what
           follows starts where it did. */
        {
            const key = async (k) =>
            {
                await page.keyboard.press(k);
                await page.evaluate(() => window.solo.settled());
                return [await dsp(), await said()];
            };
            const selName = () => page.evaluate(
                () => window.solo.node().box(window.solo.node().selected).name);
            const moved = await selName();

            const [t1] = await key('Shift+ArrowRight');

            await page.click('#nodeadd');
            await page.click('#nodepicklist [data-plugin="osc::simple"]');
            await page.evaluate(() => window.solo.settled());

            const added = await selName();
            const t2 = await dsp();

            await page.click('#nodearrange');
            await page.evaluate(() => window.solo.settled());

            const t3 = await dsp();
            const tip = await page.$eval('#nodeundo', (b) => b.title);

            await page.focus('#nodecanvas');

            const back = [await key('Control+z')];
            const kept = await selName();

            back.push(await key('Control+z'), await key('Control+z'));
            const redoTip = await page.$eval('#noderedo', (b) => b.title);
            const forth = [await key('Control+Shift+z'),
                           await key('Control+y')];

            check(new Set([nudged, t1, t2, t3]).size === 4 &&
                  tip === 'Undo auto-arrange' &&
                  JSON.stringify(back) === JSON.stringify([
                      [t2, 'Undid auto-arrange.'], [t1, `Undid add ${added}.`],
                      [nudged, `Undid move ${moved}.`]]) &&
                  kept === added && redoTip === `Redo move ${moved}` &&
                  JSON.stringify(forth) === JSON.stringify([
                      [t1, `Redid move ${moved}.`],
                      [t2, `Redid add ${added}.`]]),
                  'Ctrl+Z on the canvas undoes a nudge, Add node and Arrange ' +
                  'one at a time and names each, the selection staying on the ' +
                  'node of its name; Ctrl+Shift+Z and Ctrl+Y redo them: ' +
                  JSON.stringify({ tip, back: back.map((b) => b[1]), kept,
                                   redoTip, forth: forth.map((f) => f[1]) }));

            await page.evaluate(() =>
            {
                document.getElementById('nodeoutline').open = true;
            });
            await page.focus('#nodelist button');

            const fromList = [await key('Control+z'), await key('Control+z')];

            check(JSON.stringify(fromList) === JSON.stringify([
                      [t1, `Undid add ${added}.`],
                      [nudged, `Undid move ${moved}.`]]),
                  'Ctrl+Z in the graph as a list undoes the graph, and again ' +
                  'after the row it was on went with the node: ' +
                  JSON.stringify(fromList.map((f) => f[1])));

            await page.click('#noderedo');
            await page.evaluate(() => window.solo.settled());

            const redone = await dsp();

            await page.click('#nodeundo');
            await page.evaluate(() => window.solo.settled());

            check(redone === t1 && (await dsp()) === nudged,
                  'and the buttons redo and undo it');

            await page.locator('#nodelist button').filter(
                { hasText: new RegExp(`^${moved}\\b`) }).first().focus();
            await page.keyboard.press('Enter');
            await page.evaluate(() =>
            {
                document.getElementById('nodeoutline').open = false;
            });
            await page.focus('#nodecanvas');
        }

        const shown = await page.evaluate(
            () => window.solo.node().box(window.solo.node().selected).name);

        await page.keyboard.press('Delete');
        await page.waitForFunction(
            (t) => document.getElementById('dsp').value !== t, nudged,
            { timeout: 10000 }).catch(() => {});
        await page.evaluate(() => window.solo.settled());

        const after = await dsp();

        check(shown === name && !after.includes(`node ${name} `) &&
              nudged.includes(`node ${name} `),
              `Delete takes ${name}, still the one selected after the ` +
              'rebuilds, out of the .dsp');
        check((await said()).startsWith(`Deleted ${name}.`),
              `...and the graph's line still says so after the reload: ` +
              `${await said()}`);

        await page.keyboard.press('Control+a');

        check(/^\d+ nodes selected\.$/.test(await heard()),
              `...and that Ctrl+A took a group, not one box: ` +
              `${await heard()}`);

        await page.keyboard.press('Escape');

        /* The right-click menu's Delete, on a node nobody selected: that
           node goes, and not the one selected. */
        {
            const picked = await page.evaluate(() =>
            {
                const n = window.solo.node();
                const nodes = [];

                for (let i = 0; i < n.boxes; i++)
                    /* An expression is named for its arg: `osc.freq'. */
                    if (n.box(i).kind === 0 && !n.box(i).name.includes('.'))
                        nodes.push({ ...n.box(i), i });

                return nodes.length >= 2 ? nodes.slice(0, 2) : null;
            });

            if (picked === null)
                check(false, 'the patch has two nodes to choose between');
            else
            {
                const [kept, gone] = picked;

                const box = await page.$eval('#nodecanvas', (c) =>
                {
                    const r = c.getBoundingClientRect();

                    return { x: r.x, y: r.y };
                });

                await page.mouse.click(box.x + kept.x + 8, box.y + kept.y + 8);
                await page.mouse.click(box.x + gone.x + 8, box.y + gone.y + 8,
                                       { button: 'right' });

                const was = await dsp();
                const item = page.locator('#nodemenu button',
                                          { hasText: `Delete ${gone.name}` });

                if (await item.count() === 0)
                    check(false, `the menu on ${gone.name} offers no Delete: ` +
                          (await page.locator('#nodemenu button')
                              .allTextContents()).join(' | '));
                else
                {
                    await item.first().click();
                    await page.waitForFunction(
                        (t) => document.getElementById('dsp').value !== t,
                        was, { timeout: 10000 }).catch(() => {});
                    await page.evaluate(() => window.solo.settled());

                    const now = await dsp();

                    check(!now.includes(`node ${gone.name} `) &&
                          now.includes(`node ${kept.name} `),
                          `the menu's Delete on ${gone.name} takes it, and ` +
                          `not ${kept.name}, which was selected`);
                }
            }
        }

        await page.evaluate((t) =>
        {
            document.getElementById('dsp').value = t;
        }, original);
        await page.click('#load');
        await page.evaluate(() => window.solo.settled());
    }

    /* A control's form (nodeview.js, controlForm): Add control asks for one
       and adds it, a name another has keeps the form open saying why, and
       the right-click form renames and retypes it in one write. The patch
       is put back after. */
    {
        const dsp = () => page.$eval('#dsp', (e) => e.value);
        const original = await dsp();
        const changed = (before) => page.waitForFunction(
            (b) => document.getElementById('dsp').value !== b, before,
            { timeout: 15000 }).catch(() => {});
        const form = page.locator('#nodecontrol');
        const set = (name, value) =>
            form.locator(`input[name="${name}"]`).fill(String(value));
        const selected = () => page.evaluate(() =>
        {
            const n = window.solo.node();

            return n.selected >= 0 ? n.box(n.selected).name : null;
        });

        await page.click('#nodeaddcontrol');

        const offered = await form.locator('input[name="name"]').inputValue()
            .catch(() => null);

        await set('max', 2);
        await set('label', 'Brightness');
        await form.locator('button[type="submit"]').click();
        await changed(original);

        const added = await dsp();

        check(offered !== null && added.includes(`@${offered} = 0.5;`) &&
              added.includes(`@${offered}.label = "Brightness";`) &&
              await form.count() === 0 &&
              await selected() === `@${offered}`,
              `Add control added @${offered}, labelled, and selected it`);

        await page.click('#nodeaddcontrol');
        await set('name', offered);
        await form.locator('button[type="submit"]').click();

        const said = await form.locator('[role="alert"]').textContent()
            .catch(() => '');

        check(await dsp() === added && await form.isVisible() &&
              /already/.test(said),
              `a name another control has keeps the form open: ${said}`);

        await page.keyboard.press('Escape');
        await page.locator('#nodescroll').scrollIntoViewIfNeeded();

        const where = (name) => page.evaluate((name) =>
        {
            const n = window.solo.node();
            const r = document.getElementById('nodecanvas')
                .getBoundingClientRect();

            for (let i = 0; i < n.boxes; i++)
                if (n.box(i).name === name)
                    return { x: r.x + n.box(i).x + 8, y: r.y + n.box(i).y + 8 };

            return null;
        }, name);
        const at = await where(`@${offered}`);

        if (at === null)
            check(false, `@${offered} is not on the canvas`);
        else
        {
            await page.mouse.click(at.x, at.y, { button: 'right' });
            await page.locator('#nodemenu button',
                               { hasText: `of @${offered}` }).first().click();

            const label = await form.locator('input[name="label"]')
                .inputValue().catch(() => null);

            await set('name', 'bright');
            await set('max', 3);
            await form.locator('button[type="submit"]').click();
            await changed(added);

            const edited = await dsp();

            check(label === 'Brightness' && edited.includes('@bright = 0.5;') &&
                  edited.includes('@bright.max = 3;') &&
                  !edited.includes(`@${offered}`) &&
                  await selected() === '@bright',
                  'its right-click form renamed and retyped it, still ' +
                  'selected');

            /* Open again, and somebody else -- here the text box, as a
               peer's edit arrives in a room -- sets the maximum under it.
               Only the label is typed, so only the label is written. */
            const now = await where('@bright');

            await page.mouse.click(now.x, now.y, { button: 'right' });
            await page.locator('#nodemenu button',
                               { hasText: 'of @bright' }).first().click();
            await page.evaluate(() =>
            {
                const box = document.getElementById('dsp');

                box.value = box.value.replace('@bright.max = 3;',
                                              '@bright.max = 5;');
                box.dispatchEvent(new Event('input'));
            });
            await set('label', 'Shine');

            const under = await dsp();

            await form.locator('button[type="submit"]').click();
            await changed(under);

            const merged = await dsp();

            check(merged.includes('@bright.max = 5;') &&
                  merged.includes('@bright.label = "Shine";'),
                  'a field changed under an open form is kept, and only ' +
                  'what was typed is written');
        }

        await page.evaluate((t) =>
        {
            document.getElementById('dsp').value = t;
        }, original);
        await page.click('#load');
        await page.evaluate(() => window.solo.settled());
    }

    /* The graph's toolbar: a node added goes where the view is and is
       selected, its place in the file; the zoom steps and comes back to
       1:1; Arrange writes the layout; Delete, offered only for a
       selection, takes it. The patch is put back after. */
    {
        const dsp = () => page.$eval('#dsp', (e) => e.value);
        const original = await dsp();
        const changed = (before) => page.waitForFunction(
            (b) => document.getElementById('dsp').value !== b, before,
            { timeout: 15000 }).catch(() => {});
        const node = () => page.evaluate(() =>
        {
            const n = window.solo.node();

            return { zoom: n.zoom,
                     selected: n.selected >= 0 ? n.box(n.selected).name
                                               : null };
        });

        await page.focus('#nodecanvas');
        await page.keyboard.press('Escape');

        const offered = await page.$eval('#nodedelete', (b) => !b.disabled);

        await page.click('#nodeadd');
        await page.fill('#nodepickfilter', 'osc::simple');
        await page.press('#nodepickfilter', 'Enter');
        await changed(original);
        await page.evaluate(() => window.solo.settled());

        const added = await node();
        const text = await dsp();

        check(!offered && added.selected !== null &&
              text.includes(`node ${added.selected} osc::simple`) &&
              text.includes(`# @layout ${added.selected} `),
              `Add node put ${added.selected} in the view, selected, its ` +
              'place in the file; Delete was not offered before');

        /* The palette: what is typed narrows it, the arrows move in what
           is left, Escape closes it and gives the focus back, and it
           opens again on the one used last. */
        {
            const shown = () => page.$$eval(
                '#nodepicklist [role="option"]:not([hidden])',
                (o) => o.map((e) => e.textContent));
            const picked = () => page.$eval(
                '#nodepicklist [aria-selected="true"]', (o) => o.textContent);

            await page.click('#nodeadd');

            const all = (await shown()).length;
            const reopened = await picked();

            await page.fill('#nodepickfilter', 'env::');

            const narrowed = await shown();
            const first = await picked();

            await page.press('#nodepickfilter', 'ArrowDown');

            const second = await picked();

            await page.press('#nodepickfilter', 'Escape');

            const state = await page.evaluate(() => ({
                open: !document.getElementById('nodepick').hidden,
                expanded: document.getElementById('nodeadd')
                    .getAttribute('aria-expanded'),
                focus: document.activeElement.id }));

            const open = () => page.$eval('#nodepick', (p) => !p.hidden);

            await page.click('#nodeadd');
            await page.fill('#nodepickfilter', 'nothing like a plugin');
            await page.press('#nodepickfilter', 'Enter');

            const kept = await open() && await page.inputValue(
                '#nodepickfilter') === 'nothing like a plugin';

            await page.click('#nodeadd');

            const toggled = !(await open());

            check(reopened === 'osc::simple' && narrowed.length > 1 &&
                  kept && toggled &&
                  narrowed.length < all &&
                  narrowed.every((n) => n.includes('env::')) &&
                  first === narrowed[0] && second === narrowed[1] &&
                  !state.open && state.expanded === 'false' &&
                  state.focus === 'nodeadd',
                  'Add node opens on the plugin used last, narrows to what ' +
                  'is typed, moves by the arrows, and closes on Escape with ' +
                  'the focus back on it; Enter with nothing to add leaves ' +
                  'it open, and the button closes it: ' + JSON.stringify(
                      { reopened, narrowed, first, second, ...state, kept,
                        toggled }));
        }

        await page.click('#nodezoomin');

        const nearer = (await node()).zoom;

        await page.click('#nodezoomout');
        await page.click('#nodezoomout');

        const further = (await node()).zoom;

        await page.click('#nodezoom1');

        check(Math.abs(nearer - added.zoom * 1.25) < 1e-9 &&
              Math.abs(further - added.zoom / 1.25) < 1e-9 &&
              (await node()).zoom === 1,
              `the zoom steps in and out by a quarter, and 1:1 is 1: ` +
              `${added.zoom} ${nearer} ${further}`);

        const before = await dsp();

        await page.click('#nodearrange');
        await changed(before);

        check((await node()).selected === added.selected,
              `Arrange laid the graph out again, ${added.selected} still ` +
              'selected');

        const kept = await dsp();

        await page.click('#nodedelete');
        await changed(kept);

        check(!(await dsp()).includes(`node ${added.selected} `) &&
              await page.$eval('#nodedelete', (b) => b.disabled),
              `the toolbar's Delete took ${added.selected}, and is not ` +
              'offered with nothing left selected');

        await page.evaluate((t) =>
        {
            document.getElementById('dsp').value = t;
        }, original);
        await page.click('#load');
        await page.evaluate(() => window.solo.settled());
    }

    /* Typing in the patch box is in the graph's history, and the box's
       Ctrl+Z walks it: on a patch nothing has edited yet, a line typed
       before the graph's first edit, a write from elsewhere, another
       line, and an Arrange, each undone in turn and redone. */
    {
        const box = () => page.$eval('#dsp', (e) => e.value);
        const settled = () => page.evaluate(() => window.solo.settled());
        const was = await page.$eval('#patch', (s) => s.value);
        const wasText = await box();

        await page.selectOption('#patch', 'pluck.dsp');
        await settled();

        const type = async (line) =>
        {
            await page.click('#dsp .cm-content');
            await page.keyboard.press('Control+End');
            await page.keyboard.type(line);
            await settled();
            return box();
        };
        const keys = async (key, n) =>
        {
            const texts = [];

            for (let i = 0; i < n; i++)
            {
                await page.keyboard.press(key);
                await settled();
                texts.push(await box());
            }

            return texts;
        };

        const t0 = await box();
        const t1 = await type('\n# one');
        const put = t1 + '\n# put';

        await page.evaluate((t) =>
        {
            document.getElementById('dsp').value = t;
        }, put);

        const t2 = await type('\n# two');

        await page.click('#nodearrange');
        await settled();

        const t3 = await box();

        await page.click('#dsp .cm-content');

        const back = await keys('Control+z', 5);
        /* `Z', as a real Shift sends it: a `z' with Shift held, which
           Playwright can send and no keyboard does, is CodeMirror's
           Mod-z. */
        const forth = await keys('Control+Shift+Z', 4);
        const all = [t0, t1, put, t2, t3];

        check(new Set(all).size === 5 &&
              JSON.stringify(back) === JSON.stringify([t2, put, t1, t0, t0]) &&
              JSON.stringify(forth) === JSON.stringify([t1, put, t2, t3]),
              'Ctrl+Z in the patch box undoes an Arrange, the typing, the ' +
              'write from elsewhere as a step of its own, and the typing ' +
              'before any graph edit, and stops there; Ctrl+Shift+Z redoes ' +
              'them: ' + JSON.stringify(
                  [...back, ...forth].map((t) => all.indexOf(t))));

        /* The browser's own Undo, from its menu, goes the same way. */
        await page.$eval('#dsp .cm-content', (c) => c.dispatchEvent(
            new InputEvent('beforeinput', { inputType: 'historyUndo',
                                            bubbles: true,
                                            cancelable: true })));
        await settled();

        check((await box()) === t2,
              'and the browser\'s Undo, from its menu, undoes the Arrange');

        await page.selectOption('#patch', was);
        await settled();

        if ((await box()) !== wasText)
        {
            await page.evaluate((t) =>
            {
                document.getElementById('dsp').value = t;
            }, wasText);
            await page.click('#load');
            await settled();
        }
    }

    /* The view dragged (canvasview.js, `pans'): the middle button and
       Space with the main one scroll the graph and move nothing in it; an
       arrow to a box out of sight brings it into view; and on a touch
       screen a finger on nothing pans, held still first it bands, and two
       fingers pinch. */
    {
        const dsp = () => page.$eval('#dsp', (e) => e.value);
        const scroll = () => page.$eval('#nodescroll',
            (s) => ({ x: s.scrollLeft, y: s.scrollTop, w: s.clientWidth }));
        const node = () => page.evaluate(() => window.solo.node());

        await page.click('#nodezoom1');
        await page.locator('#nodescroll').scrollIntoViewIfNeeded();
        await page.$eval('#nodescroll', (s) => s.scrollTo(0, 0));

        const view = await page.$eval('#nodescroll', (s) =>
        {
            const r = s.getBoundingClientRect();

            return { x: r.x, y: r.y, w: r.width, h: r.height };
        });
        const first = await page.evaluate(() => window.solo.node().box(0));
        const onBox = { x: view.x + first.x + 8, y: view.y + first.y + 8 };
        const text = await dsp();

        await page.mouse.move(onBox.x + 150, onBox.y);
        await page.mouse.down({ button: 'middle' });
        await page.mouse.move(onBox.x + 50, onBox.y, { steps: 4 });
        await page.mouse.up({ button: 'middle' });

        const middle = await scroll();

        await page.focus('#nodecanvas');
        await page.keyboard.down('Space');
        await page.mouse.move(onBox.x, onBox.y);
        await page.mouse.down();
        await page.mouse.move(onBox.x - 60, onBox.y, { steps: 4 });
        await page.mouse.up();
        await page.keyboard.up('Space');

        const spaced = await scroll();

        check(middle.x === 100 && spaced.x === 160 && await dsp() === text,
              `the middle button and Space drag the view and move nothing: ` +
              `${middle.x} then ${spaced.x}`);

        /* The first box selected, the view taken to the graph's far right,
           and an arrow to the box beside it: the view goes to that one. */
        await page.mouse.click(onBox.x - 160, onBox.y);
        await page.$eval('#nodescroll', (s) => s.scrollTo(s.scrollWidth, 0));
        await page.focus('#nodecanvas');
        await page.keyboard.press('ArrowRight');

        const found = await node();
        const shown = await scroll();
        const box = found.selected >= 0
            ? await page.evaluate((i) => window.solo.node().box(i),
                                  found.selected)
            : null;

        check(box !== null && box.x >= shown.x && box.x < shown.x + shown.w,
              `an arrow to ${box?.name} brought it into view: at ${box?.x}, ` +
              `the view at ${shown.x}`);

        /* Touches, through Chromium's own emulation, so the page sees the
           pointer events a finger makes. */
        const cdp = await page.context().newCDPSession(page);

        await cdp.send('Emulation.setTouchEmulationEnabled',
                       { enabled: true, maxTouchPoints: 5 });
        await page.$eval('#nodescroll', (s) => s.scrollTo(0, 0));

        const empty = await page.evaluate((v) =>
        {
            const n = window.solo.node();
            const c = document.getElementById('nodecanvas')
                .getBoundingClientRect();

            for (let y = 20; y < v.h - 20; y += 10)
                for (let x = 200; x < v.w - 20; x += 10)
                    if (!n.hit(x, y))
                        return { x: c.x + x, y: c.y + y, cx: x, cy: y };

            return null;
        }, view);
        const touch = (type, points) =>
            cdp.send('Input.dispatchTouchEvent', {
                type,
                touchPoints: points.map(([x, y], id) => ({ x, y, id })),
            });

        if (empty === null)
            check(false, 'the graph has somewhere empty to touch');
        else
        {
            await touch('touchStart', [[empty.x, empty.y]]);

            for (let i = 1; i <= 6; i++)
                await touch('touchMove', [[empty.x - 20 * i, empty.y]]);

            await touch('touchEnd', []);

            const panned = (await scroll()).x;
            const was = (await node()).zoom;

            await touch('touchStart', [[empty.x - 30, empty.y],
                                       [empty.x + 30, empty.y]]);

            for (let i = 1; i <= 5; i++)
                await touch('touchMove', [[empty.x - 30 - 10 * i, empty.y],
                                          [empty.x + 30 + 10 * i, empty.y]]);

            await touch('touchEnd', []);

            const pinched = (await node()).zoom;

            check(panned === 120 && pinched > was * 1.5,
                  `a finger on nothing pans the view (${panned}), two ` +
                  `pinch it (${was} to ${pinched})`);

            await page.click('#nodezoom1');
            await page.$eval('#nodescroll', (s) => s.scrollTo(0, 0));

            /* Held, then dragged across the graph's top-left corner: a
               band, as a mouse drag on nothing draws. */
            await touch('touchStart', [[empty.x, empty.y]]);
            await page.waitForTimeout(700);

            for (let i = 1; i <= 8; i++)
                await touch('touchMove',
                            [[empty.x - (empty.cx - 4) * i / 8,
                              empty.y - (empty.cy - 4) * i / 8]]);

            await touch('touchEnd', []);

            const banded = (await node()).held;

            check(banded > 0 && (await scroll()).x === 0,
                  `a finger held on nothing and dragged draws a band: ` +
                  `${banded} held, the view not moved`);
        }

        await cdp.send('Emulation.setTouchEmulationEnabled',
                       { enabled: false });
        await cdp.detach();
        await page.keyboard.press('Escape');
    }

    /* A control's strip, hovered: its whole label, its value and its range
       in the canvas's title, as the desktop's tooltip says them; nothing
       over the background. */
    {
        await page.click('#nodezoom1');
        await page.locator('#nodescroll').scrollIntoViewIfNeeded();
        await page.$eval('#nodescroll', (s) => s.scrollTo(0, 0));

        const strip = await page.evaluate(() =>
        {
            const n = window.solo.node();

            for (let i = 0; i < n.boxes; i++)
                if (n.box(i).kind === 1)
                    return n.box(i);

            return null;
        });
        const at = await page.$eval('#nodecanvas', (c) =>
        {
            const r = c.getBoundingClientRect();

            return { x: r.x, y: r.y };
        });

        if (strip === null)
            check(false, 'the patch has a control to hover');
        else
        {
            await page.mouse.move(at.x + strip.x + 4, at.y + strip.y + 4);

            const said = await page.$eval('#nodecanvas', (c) => c.title);

            /* Changed under a pointer that has not moved -- a peer's edit,
               here the text box's -- it says what the strip says now. */
            const was = await page.$eval('#dsp', (e) => e.value);
            const ctl = strip.name.slice(1);

            await page.evaluate((name) =>
            {
                const box = document.getElementById('dsp');

                box.value = box.value.replace(
                    new RegExp(`^(\\s*@${name}\\.label = ")[^"]*`, 'm'),
                    '$1Relabelled');
                box.dispatchEvent(new Event('input'));
            }, ctl);

            const relabelled = await page.$eval('#nodecanvas', (c) => c.title);

            await page.evaluate((t) =>
            {
                const box = document.getElementById('dsp');

                box.value = t;
                box.dispatchEvent(new Event('input'));
            }, was);

            await page.mouse.move(at.x + 2, at.y + 2);

            const bare = await page.$eval('#nodecanvas', (c) => c.title);

            check(said.includes(`(${strip.name}): `) && / to /.test(said) &&
                  bare === '',
                  `${strip.name}'s strip, hovered, says "${said}"; the ` +
                  'background says nothing');
            check(relabelled.startsWith('Relabelled '),
                  `and relabelled under a still pointer, "${relabelled}"`);
        }
    }

    /* Probes kept in the file (nodeview.js, syncProbes): watching writes
       the `# @probe' line, a double-click on the panel draws it large, the
       line taken out of the text takes the probe with it and put back
       brings it back, and stopping takes the line out. The patch is put
       back after. */
    {
        const dsp = () => page.$eval('#dsp', (e) => e.value);
        const original = await dsp();
        const changed = (before) => page.waitForFunction(
            (b) => document.getElementById('dsp').value !== b, before,
            { timeout: 15000 }).catch(() => {});
        const probes = () => page.evaluate(() => window.solo.node().probes);
        const setText = (t) => page.evaluate((t) =>
        {
            const box = document.getElementById('dsp');

            box.value = t;
            box.dispatchEvent(new Event('input'));
        }, t);

        await page.click('#nodezoom1');
        await page.locator('#nodescroll').scrollIntoViewIfNeeded();
        await page.$eval('#nodescroll', (s) => s.scrollTo(0, 0));

        const port = await page.evaluate(() =>
        {
            const n = window.solo.node();

            for (let i = 0; i < n.boxes; i++)
            {
                const b = n.box(i);
                const out = b.ports.find((p) => !p.isInput);

                if (b.kind === 0 && out && !b.name.includes('.'))
                    return { ...out, node: b.name };
            }

            return null;
        });
        const canvasAt = () => page.$eval('#nodecanvas', (c) =>
        {
            const r = c.getBoundingClientRect();

            return { x: r.x, y: r.y };
        });

        if (port === null)
            check(false, 'the patch has an output to watch');
        else
        {
            const line = `# @probe ${port.node} ${port.name} scope`;
            let at = await canvasAt();

            await page.mouse.click(at.x + port.x, at.y + port.y,
                                   { button: 'right' });
            await page.locator('#nodemenu button',
                               { hasText: 'Watch with a scope' })
                .first().click().catch(() => {});
            await changed(original);

            const watched = await dsp();
            /* The patch, without the layout block the probe line is
               written in -- written whole, as the desktop writes it. */
            const head = (t) => t.split('\n').filter(
                (l) => !l.startsWith('# @')).join('\n').trimEnd();

            check(watched.includes(line) && await probes() === 1 &&
                  head(watched) === head(original),
                  `watching ${port.node}.${port.name} writes "${line}" and ` +
                  'touches nothing else in the patch');

            /* And draws what the patch plays: the tap asked of the patch
               the watch reloaded, not of the one it replaced. A note, so
               there is something to draw. */
            const fedWas = (await page.evaluate(() => window.solo.node())).fed;

            await page.keyboard.press('Escape');
            await page.keyboard.down('z');
            await page.waitForFunction(
                (w) => window.solo.node().fed > w, fedWas,
                { timeout: 10000 }).catch(() => {});
            await page.keyboard.up('z');

            check((await page.evaluate(() => window.solo.node())).fed > fedWas,
                  `${port.node}.${port.name}'s display is fed from the ` +
                  'patch as loaded now');

            /* The panel sits above its node; a double-click on it. */
            const panel = await page.evaluate(() =>
            {
                const n = window.solo.node();

                for (let i = 0; i < n.boxes; i++)
                    if (n.box(i).kind === 4)
                        return n.box(i);

                return null;
            });

            at = await canvasAt();

            if (panel !== null)
                await page.mouse.dblclick(at.x + panel.x + 12,
                                          at.y + panel.y + 12);

            await page.waitForSelector('#nodeprobebig', { timeout: 5000 })
                .catch(() => {});

            /* And the graph where it was: a dialog at the page's end,
               focused, scrolled it out of sight. */
            const shifted = (await canvasAt()).y - at.y;
            const still = shifted === 0;

            const big = await page.locator('#nodeprobebig').isVisible()
                .catch(() => false);
            /* Drawn, not merely sized: something on the canvas that is
               not its background. */
            const width = await page.$eval('#nodeprobebig canvas', (c) =>
            {
                const px = c.getContext('2d')
                    .getImageData(0, 0, c.width, c.height).data;

                for (let i = 4; i < px.length; i += 4)
                    if (px[i] !== px[0] || px[i + 1] !== px[1] ||
                        px[i + 2] !== px[2] || px[i + 3] !== px[3])
                        return c.width;

                return 0;
            }).catch(() => 0);

            const grounds = [];

            for (const colorScheme of ['light', 'dark'])
            {
                await page.emulateMedia({ colorScheme });
                await page.waitForTimeout(500);
                grounds.push(await page.$eval('#nodeprobebig canvas', (c) =>
                    c.getContext('2d').getImageData(1, 1, 1, 1).data[0])
                    .catch(() => -1));
            }

            await page.emulateMedia({ colorScheme: null });
            check(grounds[0] > 200 && grounds[1] >= 0 && grounds[1] < 60,
                  'an open scope takes the page\'s theme and changes with ' +
                  `it: ${grounds}`);

            await page.keyboard.press('Escape');

            /* A dialog's close event, which takes it away, is a task of its
               own after the key. */
            const closed = await page.waitForSelector('#nodeprobebig',
                { state: 'detached', timeout: 5000 })
                .then(() => true, () => false);

            check(panel !== null && big && width > 0 && still && closed,
                  'a double-click on its panel draws it large over the ' +
                  'page, which stays where it was, and Escape closes it: ' +
                  JSON.stringify({ panel: panel !== null, big, width, shifted,
                                   closed }));

            await setText(watched.replace(`${line}\n`, ''));

            const without = await probes();

            await setText(watched);

            const again = await probes();

            check(without === 0 && again === 1,
                  'the line taken out of the text takes the probe, and put ' +
                  `back brings it back: ${without}, then ${again}`);

            const moved = await page.evaluate((want) =>
            {
                const n = window.solo.node();

                for (let i = 0; i < n.boxes; i++)
                    if (n.box(i).name === want.node && n.box(i).kind === 0)
                        return n.box(i).ports.find((p) => p.name === want.name);

                return null;
            }, port);

            if (!moved)
                check(false, `${port.node}.${port.name} is not in the graph ` +
                             'to stop watching');
            else
            {
                at = await canvasAt();
                await page.mouse.click(at.x + moved.x, at.y + moved.y,
                                       { button: 'right' });
                await page.locator('#nodemenu button',
                                   { hasText: 'Stop watching' })
                    .first().click().catch(() => {});
                await changed(watched);

                check(!(await dsp()).includes('# @probe') &&
                      await probes() === 0,
                      'and stopping takes the line out of the file');
            }
        }

        await setText(original);
        await page.click('#load');
        await page.evaluate(() => window.solo.settled());
    }

    /* MIDI out (midiout.js): a piece whose instrument names a port. Before
     * access it plays its dsp, and its row says why; with MIDI out on it
     * plays on the fake output, every message scheduled for a time in
     * performance.now()'s clock and handed over before it, notes a beat
     * apart; a stop ends what it holds; and choosing this synth puts it
     * back on its dsp. */
    {
        const MIDI_PIECE =
            'name "device";\ntempo 60;\n' +
            'instrument ext { midi "Fake"; midichannel = 3;' +
            ' dsp "organ0.dsp"; };\n' +
            'chain line { stage g gen::grid { notes = "C4"; steps = 1;' +
            ' rows = 1; cells = "x"; period = 1 beats; hold = 0.5 beats; };\n' +
            '    sink { instrument = ext; }; };\n';

        await pickMode(page, 'piece');
        await page.evaluate(() => window.solo.settled());
        await page.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, MIDI_PIECE);
        await page.click('#loadpiece');
        await page.evaluate(() => window.solo.settled());

        const rowState = () => page.evaluate(
            () => document.querySelector('.midistate')?.textContent ?? null);

        check((await rowState())?.includes('no MIDI access'),
              `a MIDI instrument's row says why it plays its dsp: ` +
              `${await rowState()}`);

        await page.click('#midiout');
        await page.waitForFunction(
            () => document.querySelector('.midistate')?.textContent
                      .startsWith('on '), null, { timeout: 10000 })
            .catch(() => {});

        check((await rowState()) === 'on Fake Synth, channel 3',
              `with MIDI out on it plays on the device: ${await rowState()}`);
        check(await page.$eval('#midioutstatus', (e) => e.textContent) ===
              'Fake Synth', 'and the status names the output');

        /* Timed with some delay, as anyone sending to a device sets it.
           The worklet stamps a message with the time its frame sounds and
           posts it as it composes; at a delay of 0 one that crosses to the
           page a few milliseconds late is past due when it lands and goes
           out stamped `now'. Headless audio has next to no output latency
           to absorb that, so on a loaded runner the times measured below
           would be the page's arrival times rather than the piece's. */
        await page.fill('#midioutdelay', '100');
        await page.dispatchEvent('#midioutdelay', 'change');
        await page.evaluate(() => { window.midiSent.length = 0; });
        await play(page);
        await page.waitForTimeout(2600);

        const sent = await page.evaluate(() => window.midiSent);
        const ons = sent.filter((m) => m.bytes[0] === 0x92 &&
                                       m.bytes[1] === 60);

        check(ons.length >= 2,
              `notes reach the output (${ons.length} note-ons, ` +
              `${sent.length} messages)`);

        /* The first note too: a port opening on its first send is a state
           change, and taking it for a new list of outputs flushed what was
           held and queued -- the note cut to a millisecond. */
        const firstOff = sent.find((m) => m.bytes[0] === 0x82 &&
                                          m.bytes[1] === 60);

        check(ons.length > 0 && firstOff !== undefined &&
              Math.abs(firstOff.at - ons[0].at - 500) < 20,
              `the first note lasts its half beat: ` +
              `${firstOff && ons[0] ? (firstOff.at - ons[0].at).toFixed(1)
                                    : '?'} ms`);

        if (ons.length >= 2)
        {
            const gap = ons[1].at - ons[0].at;

            check(Math.abs(gap - 1000) < 25,
                  `scheduled a beat apart at 60 bpm: ${gap.toFixed(1)} ms`);
        }

        await stop(page);
        await page.waitForTimeout(300);

        const after = await page.evaluate(() => window.midiSent);
        const count = (s, b) => after.filter((m) => m.bytes[0] === b &&
                                                    m.bytes[1] === 60).length;

        check(count(after, 0x92) === count(after, 0x82),
              `a stop leaves nothing held: ${count(after, 0x92)} on, ` +
              `${count(after, 0x82)} off`);

        /* With a delay, a message waits in the page until shortly before
           it is due: a stop then takes back what has not been handed over
           -- the note's off, and the next note -- and ends the note that
           was. */
        await page.fill('#midioutdelay', '200');
        await page.dispatchEvent('#midioutdelay', 'change');
        await page.evaluate(() => { window.midiSent.length = 0; });
        await play(page);
        await page.waitForFunction(
            () => window.midiSent.some((m) => m.bytes[0] === 0x92),
            null, { timeout: 5000 }).catch(() => {});
        await stop(page);
        await page.waitForTimeout(1500);

        const delayed = await page.evaluate(() => window.midiSent);
        const dOn = delayed.filter((m) => m.bytes[0] === 0x92);
        const dOff = delayed.filter((m) => m.bytes[0] === 0x82);
        const lead = dOn.length > 0 ? dOn[0].at - dOn[0].handed : NaN;

        check(dOn.length === 1 && dOff.length === 1 &&
              dOff[0].at >= dOn[0].at,
              `a stop takes back what is queued and ends what was handed ` +
              `over: ${dOn.length} on, ${dOff.length} off`);
        check(lead > 1 && lead <= 31,
              `a delayed note waits in the page until shortly before its ` +
              `time: handed over ${lead.toFixed(1)} ms ahead`);

        await page.fill('#midioutdelay', '100');
        await page.dispatchEvent('#midioutdelay', 'change');

        await page.selectOption('select.midiroute', '@synth');
        await page.waitForFunction(
            () => document.querySelector('.midistate')?.textContent ===
                      'set to play on this synth', null, { timeout: 10000 })
            .catch(() => {});

        check((await rowState()) === 'set to play on this synth',
              `choosing this synth puts it on its dsp: ${await rowState()}`);

        /* MIDI clock to the output: Start, a tick every 24th of a beat
           -- 41.7 ms at 60 bpm -- and Stop. */
        /* A click on the element rather than at a point: what is under
           test is the check, and the row it sits in can move under a
           pointer while a loaded machine catches up. */
        await page.$eval('input.midiclock', (e) => e.click());
        check(await page.$eval('input.midiclock', (e) => e.checked),
              'a check per output turns MIDI clock on for it');
        await page.evaluate(() => { window.midiSent.length = 0; });
        await page.click('#rewind');
        await play(page);
        await page.waitForTimeout(1100);
        await stop(page);
        await page.waitForTimeout(300);

        const clocked = await page.evaluate(
            () => window.midiSent.filter((m) => m.bytes[0] >= 0xf0));
        const ticks = clocked.filter((m) => m.bytes[0] === 0xf8);
        const gaps = ticks.slice(1).map((m, i) => m.at - ticks[i].at)
                          .sort((a, b) => a - b);
        const gap = gaps[gaps.length >> 1] ?? NaN;

        check(clocked[0]?.bytes[0] === 0xfa && clocked.at(-1)?.bytes[0] ===
              0xfc && ticks.length >= 20 && Math.abs(gap - 1000 / 24) < 2,
              `MIDI clock goes out: Start, ${ticks.length} ticks ` +
              `${gap.toFixed(1)} ms apart, Stop`);

        await page.fill('#midioutdelay', '0');
        await page.dispatchEvent('#midioutdelay', 'change');
        await page.$eval('input.midiclock', (e) => e.click());
        await page.evaluate(() =>
        {
            localStorage.removeItem('thinksynth:midiroutes');
            localStorage.removeItem('thinksynth:midiclock');
        });
        await page.click('#midiout');
    }

    /* Export MIDI: the piece being played, composed offline by the mirror
     * and downloaded. One whose arrangement ends is exported to its end,
     * and the file has a track for its chain, named for it. */
    {
        await pickMode(page, 'piece');
        await page.evaluate(() => window.solo.settled());
        await page.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, 'name "exported";\ntempo 120;\nsection a 2 s { };\nsection end;\n' +
           'instrument org { dsp "organ0.dsp"; };\n' +
           'chain melody { stage g gen::grid { notes = "C4"; steps = 2;\n' +
           '    rows = 1; cells = "x."; period = 0.5 s; hold = 0.25 s; };\n' +
           '    sink { instrument = org; }; };\n');
        await page.click('#loadpiece');
        await page.evaluate(() => window.solo.settled());

        const [download] = await Promise.all([
            page.waitForEvent('download', { timeout: 15000 }).catch(() => null),
            page.click('#exportmidi'),
        ]);

        let bytes = null;

        if (download !== null)
        {
            const stream = await download.createReadStream();
            const parts = [];

            for await (const part of stream)
                parts.push(part);

            bytes = Buffer.concat(parts);
        }

        const status = await page.$eval('#exportstatus', (e) => e.textContent);

        check(bytes !== null && bytes.subarray(0, 4).toString() === 'MThd' &&
              bytes[9] === 1 && bytes[11] === 2 &&
              bytes.includes(Buffer.from('melody')) &&
              /* Track 0 named for the piece: FF 03, its length, its name. */
              bytes.includes(Buffer.concat([Buffer.from([0xff, 0x03, 8]),
                                            Buffer.from('exported')])) &&
              download.suggestedFilename() === 'exported.mid',
              `Export MIDI downloads the piece as a .mid: ` +
              `${download?.suggestedFilename()} ${bytes?.length ?? 0} bytes`);
        check(status.startsWith('2 s,'),
              `an arrangement that ends is exported to its end: ${status}`);
    }

    /* Exported past MIDI's sixteen: a chain playing channels 1 and 20 is a
       track on port 0 and one on port 1: the file has three tracks, an
       FF 21 01 01, and notes on MIDI channels 1 and 4. */
    {
        await page.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, 'name "ports";\ntempo 120;\nsection a 2 s { };\nsection end;\n' +
           Array.from({ length: 20 }, (_, i) =>
               `instrument i${i + 1} { dsp "organ0.dsp"; };\n`).join('') +
           'chain both { stage g gen::grid { notes = "C4"; steps = 2;\n' +
           '    rows = 1; cells = "x."; period = 0.5 s; hold = 0.25 s; };\n' +
           '    sink { instrument = i1; }; sink { instrument = i20; }; };\n');
        await page.click('#loadpiece');
        await page.evaluate(() => window.solo.settled());

        const [download] = await Promise.all([
            page.waitForEvent('download', { timeout: 15000 }).catch(() => null),
            page.click('#exportmidi'),
        ]);
        const bytes = download === null ? null
            : fs.readFileSync(await download.path());

        check(bytes !== null && bytes[11] === 3 &&
              bytes.includes(Buffer.from([0xff, 0x21, 0x01, 0x01])) &&
              bytes.includes(Buffer.from([0x90, 60])) &&
              bytes.includes(Buffer.from([0x93, 60])),
              'Export MIDI puts channel 20 on port 1, channel 4: ' +
              `${bytes?.[11]} tracks, ${bytes?.length ?? 0} bytes`);
    }

    /* A piece that pins no seed, on a page that has loaded nothing else:
     * the worklet that plays it and the mirror that draws it compose the
     * same piece -- the tapes agree, event for event. Each used to draw a
     * seed of its own, which only a fresh page shows: once any load has
     * handed both a seed, they keep it. */
    {
        const fresh = await browser.newPage();

        fresh.on('pageerror', (e) => errors.push(e.message));
        await fresh.goto(url);
        await started(fresh);
        await fresh.waitForFunction(() => window.solo?.settled, null,
                                    { timeout: 20000 });
        await pickMode(fresh, 'piece');
        await fresh.evaluate(() => window.solo.settled());
        await fresh.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, 'name "unseeded";\ntempo 120;\n' +
           'instrument org { dsp "organ0.dsp"; };\n' +
           'chain a { stage s gen::eno_line { period = 0.1 s; ' +
           'hold = 0.05 s; }; sink { instrument = org; }; };\n');
        await fresh.click('#loadpiece');
        await fresh.evaluate(() => window.solo.settled());

        const before = await fresh.evaluate(() => window.solo.tapeDiff());

        await fresh.click('#rewind');
        await play(fresh);
        await fresh.waitForTimeout(2500);
        await stop(fresh);
        await fresh.waitForTimeout(500);

        const after = await fresh.evaluate(() => window.solo.tapeDiff());
        const compared = after.compared - before.compared;
        const differ = after.disagreements - before.disagreements;

        check(compared > 10 && differ === 0,
              `an unseeded piece composes the same in the worklet and the ` +
              `mirror: ${compared} events compared, ${differ} differ`);

        await fresh.close();
    }

    /* Sample packs, served from a route rather than the build, which has
     * none: a pack of one tiny FLAC, enough for the page to offer it when
     * the sampled kit is in play, download it into its cache, remember it
     * on the next page, and take it back out. */
    {
        /* No service worker: a request it makes is not one a route sees,
           and once it controls a page the index would come from the
           build's empty one instead of the routes below. */
        const ctx = await browser.newContext({ serviceWorkers: 'block' });
        /* Five milliseconds of a sine, as FLAC: what the site serves, and
           what the page has to decode before the synth can play it. */
        const flac = Buffer.from(
            'ZkxhQ4AAACIA3QDdAAEJAAEJCsRA8AAAAN0O71C8ehPnWH8ejTPvPlJ+//hp' +
            'CADcB04AAAEAAf8C/QP4BO4F4AbM57dmX5aUUMFAoI94u5hxcADHI4HI4G41' +
            'GYxFwrFIlER8dGpiWE5E9bsVihCj07unn9R1FdZWt1fSOSymWS+YzKaTabze' +
            'bzebzaazOYy+WyqTySQ3txaV9XTUHvtw15sGVWwauiAlKi4zODwQCMTisXDE' +
            'ZjUbDccjkcjkcjgbjUaDIYC0UiYRH52bGRYUEb5y0WqEaLRt5ef1FT1lhaXN' +
            '9IZLKZXLphMppNZtN5vN5tN5rNJlMJdKpPJZDe3VrYVlNRfe/LZmxY1C5o6f' +
            'khQWmRsdiASCcVC0YDIaDYbjgcDkcjkcjcbjQZi8WioTiMClPw==', 'base64');

        /* What the site offers, which a later deploy can change. */
        let version = '1';
        const manifest = () => ({
            id: 'drums', title: 'Drum kit', license: 'CC0-1.0',
            credit: 'a test', bytes: flac.length, version,
            files: [{ name: 'drums/k_36_1.wav', url: 'drums/k_36_1.flac',
                      bytes: flac.length }],
        });

        await ctx.route('**/packs/index.json', (r) => r.fulfill({
            json: [{ id: 'drums', title: 'Drum kit', license: 'CC0-1.0',
                     credit: 'a test', bytes: flac.length, files: 1,
                     version }] }));
        await ctx.route('**/packs/drums/pack.json',
                        (r) => r.fulfill({ json: manifest() }));
        await ctx.route('**/packs/drums/k_36_1.flac',
                        (r) => r.fulfill({ body: flac }));

        const open = async () =>
        {
            const pg = await ctx.newPage();

            pg.on('pageerror', (e) => errors.push(e.message));
            await pg.goto(url);
            await started(pg);
            /* Started, which the page says by dropping data-unstarted. */
            await pg.waitForFunction(() => window.solo?.settled &&
                                     !('unstarted' in document.body.dataset),
                                     null, { timeout: 20000, polling: 100 });
            await pickMode(pg, 'patch');
            await pg.evaluate(() => window.solo.settled());
            await pg.selectOption('#patch', 'sampled_drums.dsp');
            await pg.evaluate(() => window.solo.settled());

            return pg;
        };
        /* Polled on a timer rather than on animation frames, which a
           browser stops for a page in the background -- and with two pages
           open, one of them is. */
        const offered = (pg) => pg.waitForFunction(
            () => !document.getElementById('packneed').hidden, null,
            { timeout: 5000, polling: 100 }).then(() => true, () => false);
        const quiet = (pg) => pg.waitForFunction(
            () => document.getElementById('packneed').hidden, null,
            { timeout: 5000, polling: 100 }).then(() => true, () => false);

        const pg = await open();

        check(await offered(pg) &&
              (await pg.$eval('#packneedtext', (e) => e.textContent))
                  .startsWith('Needs Drum kit'),
              'a sampled instrument whose pack is missing offers it: ' +
              await pg.$eval('#packneedtext', (e) => e.textContent));

        await pg.click('#packget');

        check(await quiet(pg),
              'Download takes the offer away once the pack is in');
        check(await pg.$eval('#packlist button', (b) => b.textContent) ===
              'Remove', 'and the pane says it is there');

        /* What the synth is handed for it: the FLAC decoded to a 16-bit
           mono WAV at 44.1 kHz, of the length it was, at its level -- the
           fixture is ffmpeg's sine, an eighth of full scale. */
        const decoded = await pg.evaluate(async (b64) =>
        {
            const { wavBytes } = await import('./packs.js');
            const bytes = Uint8Array.from(atob(b64), (c) => c.charCodeAt(0));
            const w = await wavBytes({ url: 'x.flac' }, bytes.buffer);
            const v = new DataView(w.buffer);
            const tag = (at) => String.fromCharCode(...w.slice(at, at + 4));
            let peak = 0;

            for (let i = 44; i + 1 < w.length; i += 2)
                peak = Math.max(peak, Math.abs(v.getInt16(i, true)));

            return { riff: tag(0), wave: tag(8), data: tag(36),
                     channels: v.getUint16(22, true),
                     rate: v.getUint32(24, true),
                     bits: v.getUint16(34, true),
                     frames: v.getUint32(40, true) / 2, peak };
        }, flac.toString('base64'));

        check(decoded.riff === 'RIFF' && decoded.wave === 'WAVE' &&
              decoded.data === 'data' && decoded.channels === 1 &&
              decoded.rate === 44100 && decoded.bits === 16 &&
              decoded.frames === 221 &&
              Math.abs(decoded.peak - 32768 / 8) < 64,
              'a pack\'s FLAC is handed over as the WAV osc::sample reads: ' +
              JSON.stringify(decoded));

        const again = await open();

        check(await quiet(again),
              'a page opened later finds the pack kept and offers nothing');

        /* A deploy that rebuilt the pack: what is kept is not it. */
        version = '2';

        const rebuilt = await open();

        const reoffered = await offered(rebuilt);
        const label = await rebuilt.$eval('#packlist button',
                                          (b) => b.getAttribute('aria-label'));

        check(reoffered && label === 'Update Drum kit',
              'a pack rebuilt since it was kept is offered again, to update: ' +
              `${reoffered ? 'offered' : 'not offered'}, ${label}`);

        await rebuilt.close();
        version = '1';

        const button = (pg, text) => pg.waitForFunction(
            (t) => document.querySelector('#packlist button')
                ?.textContent === t, text, { timeout: 10000, polling: 100 })
            .then(() => true, () => false);

        await button(again, 'Remove');
        await again.$eval('#packlist button', (b) => b.click());

        check(await button(again, 'Download') && await offered(again),
              'Remove takes it out and the offer comes back');

        await ctx.close();
    }

    /* gen::grow on the page: the worklet asks, the mirror worker grows,
       and the graph that sounds is the grown one. */
    {
        const GROW_PIECE =
            'name "growing";\nseed 11;\n' +
            'instrument pad { dsp {\n' +
            'node ionode { channels = 1; out0 = vca->out; play = env->play; };\n' +
            'io ionode;\n' +
            'node freq misc::midi2freq { note = ionode->note; };\n' +
            'node osc osc::simple { freq = freq->out; amp = ionode->velocity; };\n' +
            'node env env::adsr { a = 5 ms; d = 200 ms; s = 0.5; r = 100 ms;\n' +
            '    trigger = ionode->trigger; };\n' +
            'node vca mixer::mul { in0 = osc->out; in1 = env->out; };\n' +
            '}; };\n' +
            'chain m { stage s gen::eno_line { notes = "A3 C4"; period = 0.5 s;\n' +
            '    prob = 1; }; sink { instrument = pad; }; };\n' +
            'chain g { stage s gen::grow { every = 1 s; depth = 2; shrink = 0; };\n' +
            '    sink { instrument = pad; }; };\n';

        await pickMode(page, 'piece');
        await page.evaluate(() => window.solo.settled());
        await page.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, GROW_PIECE);
        await page.click('#loadpiece');
        await page.evaluate(() => window.solo.settled());
        await play(page);

        const grown = await until(
            () => page.evaluate(() => window.solo.grownText('pad')),
            (t) => t !== '');

        await stop(page);

        check(grown.includes('ionode') && grown !== GROW_PIECE,
              'gen::grow grows the graph the worklet plays, grown by the ' +
              'mirror worker');
    }

    /* The ear on the page: a growth toward a graph one edit away, every
       edit heard by the page's ear worker, reaches it -- where the walk
       alone, worked out here in the module at the page's rate, goes
       elsewhere. */
    {
        const body =
            'node ionode { channels = 1; out0 = vca->out; play = env->play; };\n' +
            'io ionode;\n' +
            'node freq misc::midi2freq { note = ionode->note; };\n' +
            'node osc osc::simple { freq = freq->out; amp = ionode->velocity; };\n' +
            'node env env::adsr { a = 5 ms; d = 200 ms; s = 0.5; r = 100 ms;\n' +
            '    trigger = ionode->trigger; };\n' +
            'node vca mixer::mul { in0 = osc->out; in1 = env->out; };\n';
        const piece = (aim, target) =>
            'name "listening";\nseed 11;\n' +
            `instrument pad { dsp {\n${body}}; };\n` +
            `instrument aim { dsp {\n${aim}}; };\n` +
            'chain m { stage s gen::eno_line { notes = "A3 C4";\n' +
            '    period = 0.5 s; prob = 1; }; sink { instrument = pad; }; };\n' +
            'chain g { stage s gen::grow { every = 1 s; depth = 1;\n' +
            '    shrink = 0; kinds = "voice"; listen = 16; tune = 0;\n' +
            `    target = "${target}"; }; sink { instrument = pad; }; };\n`;
        const rate = (await page.evaluate(() => window.solo.transport()))
            ?.rate || 48000;
        const { default: createThinkWeb } = await import(
            pathToFileURL(path.join(build, 'thinkweb.js')).href);
        const M = await createThinkWeb({ print: () => {}, printErr: () => {} });
        let base = null;

        M._tw_create(rate, 256, 128);
        M._tw_grow_mode(2);
        M.ccall('tw_piece_load', 'number', ['string', 'number'],
                [piece(body, ''), 1]);
        M._tw_transport(0, 0, 0);       /* TW_START */

        const grow = (a) => JSON.parse(M.ccall('tw_grow', 'string',
            ['string', 'string', 'number', 'string', 'number'],
            [a.text, a.base, a.choice, a.kinds, a.want]));

        for (let done = 0; done < rate * 1.5; done += 128)
        {
            M._tw_render(128);

            for (let ask; (ask = M.UTF8ToString(M._tw_grow_next())); )
            {
                const a = JSON.parse(ask);
                const r = grow(a);

                base ??= a.base;
                M.ccall('tw_grow_answer', null,
                        ['number', 'string', 'string', 'string'],
                        [a.ticket, r.grown, r.what, r.why]);
            }
        }

        const wander = M.ccall('tw_grown_text', 'string', ['string'],
                               ['pad']);
        const aim = base === null ? undefined
            : grow({ text: base, base, choice: 0, kinds: 'voice', want: 16 })
                .grown.split('\x1e').find((o) => o !== wander);

        await page.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, piece(aim ?? body, 'aim'));
        await page.click('#loadpiece');
        await page.evaluate(() => window.solo.settled());
        await play(page);

        const reached = await until(
            () => page.evaluate(() => window.solo.grownText('pad')),
            (t) => t !== '');

        await stop(page);

        check(aim !== undefined && reached === aim,
              'gen::grow toward a target hears its edits in the page\'s ' +
              'ear worker, and reaches the one aimed at' +
              (reached === aim ? '' : reached === wander ? ': it wandered'
                                                         : ': it did not'));
    }

    /* A grow stage's popover: the edits grown, a row to go back to the
       declared graph, and Keep, which writes the graph playing into the
       piece. */
    {
        const body =
            'node ionode { channels = 1; out0 = vca->out; play = env->play; };\n' +
            'io ionode;\n' +
            'node freq misc::midi2freq { note = ionode->note; };\n' +
            'node osc osc::simple { freq = freq->out; amp = ionode->velocity; };\n' +
            'node env env::adsr { a = 5 ms; d = 200 ms; s = 0.5; r = 100 ms;\n' +
            '    trigger = ionode->trigger; };\n' +
            'node vca mixer::mul { in0 = osc->out; in1 = env->out; };\n';
        const PIECE =
            'name "kept";\nseed 11;\n' +
            `instrument pad { dsp {\n${body}}; };\n` +
            'chain m { stage s gen::eno_line { notes = "A3 C4";\n' +
            '    period = 0.5 s; prob = 1; }; sink { instrument = pad; }; };\n' +
            'chain g { stage s gen::grow { every = 1 s; depth = 2;\n' +
            '    shrink = 0; }; sink { instrument = pad; }; };\n';
        const grownText = () =>
            page.evaluate(() => window.solo.grownText('pad'));
        const grow = async () =>
        {
            await play(page);

            const grown = await until(grownText, (t) => t !== '');

            await stop(page);

            return grown;
        };
        const popover = async () =>
        {
            const handle = await page.evaluate(
                () => window.solo.handleOf(1, 0));
            const at = await scroller();

            await page.mouse.click(at.x + handle.x, at.y + handle.y);
            await page.waitForFunction(
                () => !document.getElementById('composerparams').hidden &&
                      document.querySelector('#composerparams .growthrow'),
                null, { timeout: 15000 }).catch(() => {});
        };

        await page.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, PIECE);
        await page.click('#loadpiece');
        await page.evaluate(() => window.solo.settled());
        await grow();
        await popover();

        const rows = await page.$$eval('#composerparams .growthrow',
                                       (r) => r.map((e) => e.textContent));

        check(rows.length >= 2 && rows[0] === 'the declared graph' &&
              rows[rows.length - 1].endsWith('(playing)'),
              `a grow stage's popover lists what grew: ${rows.join(' | ')}`);

        await page.click('#composerparams button.growthrow');

        check(await until(grownText, (t) => t === '') === '',
              '...and its first row puts the declared graph back');

        await page.keyboard.press('Escape');

        const grown = await grow();
        const added = [...grown.matchAll(/node (\w+) /g)]
            .map((n) => n[1]).filter((n) => !body.includes(`node ${n} `));

        await popover();
        await page.click('#composerparams button:has-text("Keep")');

        const kept = await until(
            () => page.evaluate(() => window.solo.genText()),
            (t) => added.length > 0 && t.includes(`node ${added[0]} `));

        check(added.length > 0 && kept.includes(`node ${added[0]} `) &&
              await grownText() === '',
              '...and Keep writes the grown graph into the piece, which ' +
              'then plays it as declared');
    }

    /* Evolve toward on the page: one instrument tuned toward another's
       sound in the page's evolve workers, the result heard on its
       channel, and kept into the piece. The two differ only in their
       sustain, which a tune finds. */
    {
        const graphWith = (s) =>
            'node ionode { channels = 1; out0 = vca->out; play = env->play; };\n' +
            'io ionode;\n' +
            'node freq misc::midi2freq { note = ionode->note; };\n' +
            'node osc osc::simple { freq = freq->out; amp = ionode->velocity; };\n' +
            `node env env::adsr { a = 5 ms; d = 200 ms; s = ${s}; r = 100 ms;\n` +
            '    trigger = ionode->trigger; };\n' +
            'node vca mixer::mul { in0 = osc->out; in1 = env->out; };\n';
        const PIECE =
            'name "evolving";\n' +
            `instrument pad { dsp {\n${graphWith('0.05')}}; };\n` +
            `instrument ref { dsp {\n${graphWith('0.7')}}; };\n` +
            'chain m { stage s gen::eno_line { notes = "A3"; period = 1 s;\n' +
            '    prob = 1; }; sink { instrument = pad; }; };\n';

        await page.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, PIECE);
        await page.click('#loadpiece');
        await page.evaluate(() => window.solo.settled());
        await page.selectOption('#evolvewhat', 'pad');
        await page.selectOption('#evolvetoward', 'ref');

        const fetched = [];
        const asked = (r) => fetched.push(r.url());

        page.on('request', asked);
        await page.click('#evolvego');

        const ended = await page.waitForFunction(
            () => !document.getElementById('evolvekeep').disabled ||
                  /found nothing|failed|could not/.test(
                      document.getElementById('evolvestate').textContent),
            null, { timeout: 300000 }).then(() => true, () => false);
        const state = await page.textContent('#evolvestate');
        const playing = await page.evaluate(
            () => window.solo.grownText('pad'));

        page.off('request', asked);
        check(ended && playing.includes('node env') &&
              !playing.includes('s = 0.05; r'),
              `Evolve toward tunes an instrument in the page's workers and ` +
              `puts the result on its channel: ${state}`);
        check(fetched.some((u) => u.endsWith('/thinkevolve.wasm')),
              '...as one search its workers score, Chromium having JSPI');

        await page.click('#evolvekeep');

        const kept = await until(
            () => page.evaluate(() => window.solo.genText()),
            (t) => !t.includes('s = 0.05; r'));

        check(!kept.includes('s = 0.05; r') && kept.includes('instrument ref'),
              '...and Keep writes it into the piece');
    }

    /* The page's workers have the libraries a graph uses, as the worklet
       does: an instrument written with `use' is bred by gen::graft in the
       ear worker and heard as a target by Evolve's. */
    {
        const PIECE =
            'name "uses";\n' +
            'instrument fm { dsp {\nuse "fm";\n' +
            'node ionode { channels = 1; out0 = vca->out; play = op->play; };\n' +
            'io ionode;\n' +
            'node freq misc::midi2freq { note = ionode->note; };\n' +
            'node vca mixer::mul { in0 = op->out; in1 = 0.5; };\n' +
            'node op fmoperator knobs "o" { note = ionode->note;\n' +
            '    trigger = ionode->trigger; velocity = ionode->velocity;\n' +
            '    freq = freq->out; ratescale = 0; mod = 0; index = 0;\n' +
            '    feedback = 0; };\n}; };\n' +
            'instrument pad { dsp {\n' +
            'node ionode { channels = 1; out0 = osc->out; };\n' +
            'io ionode;\n' +
            'node freq misc::midi2freq { note = ionode->note; };\n' +
            'node osc osc::simple { freq = freq->out; amp = ionode->velocity; };\n' +
            '}; };\n' +
            'chain m { stage s gen::eno_line { notes = "A3 C4"; period = 0.5 s;\n' +
            '    prob = 1; }; sink { instrument = fm; }; };\n' +
            'chain g { stage s gen::graft { every = 1 s; population = 3;\n' +
            '    depth = 2; kinds = "splice"; }; sink { instrument = fm; }; };\n';

        await page.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, PIECE);
        await page.click('#loadpiece');
        await page.evaluate(() => window.solo.settled());
        await play(page);

        let bred = '';

        for (const end = Date.now() + 60000; bred === '' && Date.now() < end; )
        {
            bred = await page.evaluate(() => window.solo.grownText('fm'));
            await new Promise((r) => setTimeout(r, 200));
        }

        await stop(page);
        check(bred.includes('ionode'),
              'gen::graft breeds an instrument written with a library, ' +
              'the ear worker given the library');

        await page.selectOption('#evolvewhat', 'pad');
        await page.selectOption('#evolvetoward', 'fm');
        await page.click('#evolvego');
        await page.waitForFunction(
            () => /dB|found nothing|failed|could not|does not/.test(
                document.getElementById('evolvestate').textContent),
            null, { timeout: 120000 }).catch(() => {});

        const state = await page.textContent('#evolvestate');

        await page.click('#evolvestop').catch(() => {});
        check(/dB/.test(state) && !/does not|could not|failed/.test(state),
              `Evolve toward an instrument written with a library hears it: ${state}`);
    }

    /* A patch, growing: Grow adds an edit as a row and plays it, the first
       row puts the patch back, a search toward another patch adds what it
       found, the target can be heard in its place and back, and Keep
       downloads the row chosen. */
    {
        const rows = () => page.$$eval('#growlist button',
                                       (b) => b.map((e) => e.textContent));
        const box = () => page.evaluate(
            () => document.getElementById('dsp').value);

        await pickMode(page, 'grow');
        await page.selectOption('#patch', 'ladder.dsp');
        await page.evaluate(() => window.solo.settled());
        await until(rows, (r) => r.length === 1 && r[0] === 'ladder.dsp');

        const picked = await box();

        await page.click('#growstep');

        const grown = await until(rows, (r) => r.length === 2);
        const edited = await box();

        check(grown.length === 2 && grown[0] === 'ladder.dsp' &&
              edited !== picked && /Loaded/.test(
                  await page.textContent('#status')),
              `Grow adds an edit as a row and plays it: ${grown.join(' | ')}`);

        await page.click('#growlist li:first-child button');
        check(await until(box, (t) => t === picked) === picked,
              '...and the first row puts the patch back');

        /* And the row pressed is the row with the focus still, now marked
           as the one chosen: the list redraws which is chosen in place. */
        const kept = await page.evaluate(() =>
        {
            const first = document.querySelector(
                '#growlist li:first-child button');

            return document.activeElement === first &&
                   first.getAttribute('aria-current') === 'true';
        });

        check(kept, '...and the row pressed keeps the focus, marked chosen');

        await page.selectOption('#growtoward', 'pluck.dsp');
        await page.click('#growgo');

        /* Stopped once it has come nearer than where it began, which is
           the first `nearest' it says. */
        const nearest = () => page.evaluate(() => Number(/nearest (\S+)/.exec(
            document.getElementById('growstate').textContent)?.[1]));
        await page.waitForFunction(() => /nearest/.test(
            document.getElementById('growstate').textContent), null,
            { timeout: 60000 }).catch(() => {});

        const began = await nearest();

        await page.waitForFunction((b) => Number(/nearest (\S+)/.exec(
            document.getElementById('growstate').textContent)?.[1]) < b ||
            document.getElementById('growstop').disabled,
            began, { timeout: 120000 }).catch(() => {});
        await page.evaluate(() => document.getElementById('growstop').click());

        const found = await until(rows, (r) => r.length === 2 &&
                                  r[1].startsWith('toward pluck.dsp'));

        check(found[1]?.startsWith('toward pluck.dsp') &&
              await box() !== picked,
              `...a search toward another patch adds what it found: ` +
              `${found[1]}`);

        const chosen = await box();

        await page.click('#growtarget');

        const pressed = await page.getAttribute('#growtarget',
                                                'aria-pressed');

        await page.click('#growtarget');
        check(pressed === 'true' &&
              await page.getAttribute('#growtarget', 'aria-pressed') ===
                  'false' && await box() === chosen &&
              (await rows()).length === 2,
              '...the target is heard in its place and then the row again');

        const [download] = await Promise.all([
            page.waitForEvent('download', { timeout: 10000 }),
            page.click('#growkeep')]);

        check(download.suggestedFilename() === 'ladder-grown.dsp',
              `...and Keep downloads it: ${download.suggestedFilename()}`);
    }

    /* The band: pulse.gen as players; the kick's pad dragged to busy
       fills its ring, and Vary on it, with nothing random in it, puts a
       take behind it. */
    {
        const kickOf = () => page.evaluate(() =>
        {
            const t = window.solo.genText();
            const at = t.indexOf('chain kick');

            return t.slice(at, t.indexOf('chain', at + 5));
        });
        const card = page.locator('.player[data-chain="kick"]');

        await pickMode(page, 'band');
        await page.selectOption('#piece', 'pulse.gen');
        await page.evaluate(() => window.solo.settled());

        const roles = await page.$$eval('.player', (p) =>
            p.map((e) => `${e.dataset.chain}:${e.className.split(' ')[1]}`));

        check(roles.length === 4 && roles.includes('kick:drums'),
              `the band shows pulse.gen's players: ${roles.join(' ')}`);

        const tapesBefore = await page.evaluate(() => window.solo.tapeDiff());

        await play(page);

        /* The page test's window is short: the pad has to be on it. */
        await card.locator('.bandpad').scrollIntoViewIfNeeded();
        const pad = await card.locator('.bandpad').boundingBox();

        await page.mouse.move(pad.x + pad.width / 2, pad.y + pad.height / 2);
        await page.mouse.down();
        await page.mouse.move(pad.x + pad.width - 1, pad.y + pad.height / 2,
                              { steps: 5 });
        await page.mouse.up();

        const busy = await until(kickOf, (t) => /fills = 4;/.test(t));

        check(/fills = 4;/.test(busy),
              '...the kick\'s pad at busy fills its ring: ' +
              `${/fills = \d+/.exec(busy)}`);

        /* A ring with nothing random in it: its first Vary puts a take
           behind it, and gives the chain a seed of its own. */
        await card.locator('button', { hasText: 'Vary' }).click();

        const varied = await until(kickOf, (t) =>
            /stage take xform::vary/.test(t) && /seed \d+;/.test(t));

        /* The mirror took the drag and the edit where the worklet did. */
        await page.waitForTimeout(1500);
        const tapes = await page.evaluate(() => window.solo.tapeDiff());

        await stop(page);
        await page.evaluate(() => window.solo.settled());

        check(/stage take xform::vary/.test(varied) && /seed \d+;/.test(varied),
              '...and Vary on it puts a take behind it, with a seed');
        const compared = tapes.compared - tapesBefore.compared;
        const differ = tapes.disagreements - tapesBefore.disagreements;

        check(compared > 0 && differ === 0,
              '...and the mirror\'s tape is the worklet\'s through both: ' +
              `${differ} of ${compared} differ` +
              (differ > 0 ? `: ${tapes.recent.join(', ')}` : ''));

        /* The bell an octave up and up again: a transpose behind it, the
           second ▲ its param, and the card saying where it is. The second
           press comes while the first's stage is still on its way. */
        const bell = page.locator('.player[data-chain="bell"]');
        const octaves = (n) => new RegExp('stage octave xform::transpose ' +
                                          `\\{[^}]*semitones = ${n};`);

        await bell.locator('button', { hasText: '▲' }).click();
        await bell.locator('button', { hasText: '▲' }).click();

        const up = await until(
            () => page.evaluate(() => window.solo.genText()),
            (t) => octaves(24).test(t));
        const at = await bell.locator('.octave .at').textContent();

        check(octaves(24).test(up) && at === '+2 oct',
              `...and the bell's ▲ twice moves it two octaves up: ${at}`);
    }

    /* Vary on a player with chance in it: ebb's tape loops get a seed of
       their own while the piece plays, and the first take takes it out. */
    {
        await page.selectOption('#piece', 'ebb.gen');
        await page.evaluate(() => window.solo.settled());

        const card = page.locator('.player[data-chain="cloud_low"]');
        const chainOf = () => page.evaluate(() =>
        {
            const t = window.solo.genText();
            const at = t.indexOf('chain cloud_low');

            return t.slice(at, t.indexOf('chain', at + 5));
        });

        await play(page);
        await card.locator('button', { hasText: 'Vary' }).click();

        const varied = await until(chainOf, (t) => /seed \d+;/.test(t));
        const seeds = await page.evaluate(() =>
            (window.solo.genText().match(/^[ \t]+seed \d+;/gm) ?? []).length);

        await card.locator('.takes button', { hasText: '1' }).click();

        const back = await until(chainOf, (t) => !/seed \d+;/.test(t));

        await stop(page);
        await page.evaluate(() => window.solo.settled());

        check(/seed \d+;/.test(varied) && seeds === 1 && !/seed/.test(back),
              '...Vary gives a player a take of its own while it plays, ' +
              'and its first take puts the piece\'s back: ' +
              JSON.stringify({ varied: /seed \d+/.exec(varied)?.[0] ?? null,
                               seeds, back: /seed \d+/.exec(back)?.[0] ??
                                            null }));
    }

    /* Record, from stopped: it starts the piece, and pressed again keeps
       a take whose WAV is the seconds recorded, not silent, and whose
       MIDI has the notes the players played. On pulse.gen, which plays
       from its first beat, as ebb fades in for longer than this. */
    {
        await page.selectOption('#piece', 'pulse.gen');
        await page.evaluate(() => window.solo.settled());
        await page.click('#bandrecord');
        await page.waitForTimeout(4000);
        await page.click('#bandrecord');

        const row = page.locator('#bandtakes .take').first();

        await row.waitFor({ timeout: 10000 });

        const [wav] = await Promise.all([
            page.waitForEvent('download'),
            row.locator('button', { hasText: 'Save audio' }).click()]);
        const [mid] = await Promise.all([
            page.waitForEvent('download'),
            row.locator('button', { hasText: 'Save MIDI' }).click()]);

        await stop(page);
        await page.evaluate(() => window.solo.settled());

        const w = fs.readFileSync(await wav.path());
        const m = fs.readFileSync(await mid.path());
        const seconds = (w.length - 44) / 4 / w.readUInt32LE(24);
        let peak = 0;

        for (let i = 44; i < w.length; i += 2)
            peak = Math.max(peak, Math.abs(w.readInt16LE(i)));

        let ons = 0;

        for (let i = 14; i < m.length - 2; i++)
            if ((m[i] & 0xf0) === 0x90 && m[i + 2] > 0)
                ons++;

        check(w.toString('ascii', 0, 4) === 'RIFF' && seconds > 3 &&
              seconds < 6 && peak > 100 &&
              m.toString('ascii', 0, 4) === 'MThd' && ons > 0,
              'Record keeps a take: its WAV is what was played and its ' +
              'MIDI the notes: ' + JSON.stringify({
                  seconds: +seconds.toFixed(2), peak, ons }));
    }

    /* A take's MIDI past sixteen channels: engine channel e on MIDI
       channel e % 16 of port e / 16, each track past port 0 headed by a
       MIDI Port event. Each track's first event and first note-on. */
    {
        const tracks = await page.evaluate(async () =>
        {
            const { midiOf } = await import('./takes.js');
            const m = midiOf([2, 17, 33].map((channel) =>
                ({ at: 0, duration: 0.5, channel, note: 60, velocity: 100 })));
            const out = [];

            for (let at = 14; at < m.length; )
            {
                const len = (m[at + 4] << 24 | m[at + 5] << 16 |
                             m[at + 6] << 8 | m[at + 7]) >>> 0;
                const body = [...m.slice(at + 8, at + 8 + len)];

                out.push(body.slice(1, 5).join(' ') + ' / ' +
                         body[body.findIndex((b) => (b & 0xf0) === 0x90)]);
                at += 8 + len;
            }

            return out.slice(1);
        });

        check(tracks.join(', ') === '255 3 9 99 / 146, ' +
                                    '255 33 1 1 / 145, 255 33 1 2 / 145',
              'a take\'s MIDI puts channels 17 and up on ports of their ' +
              'own: ' + JSON.stringify(tracks));
    }

    /* Energy: let go of at 0, the knob is written and every player
       follows it; with two scenes, it is the chosen scene's own, which
       the section sets. Then the scenes played live: the one lit held,
       and another clicked while the piece plays cued for the next bar
       rather than jumped to, marked until it comes in. */
    {
        const energy = async (v) =>
        {
            await page.$eval('#bandenergy', (e, v) =>
            {
                e.value = String(v);
                e.dispatchEvent(new Event('input'));
                e.dispatchEvent(new Event('change'));
            }, v);
            await page.evaluate(() => window.solo.settled());
        };
        const text = () => page.evaluate(() => window.solo.genText());
        const lit = () => page.$$eval('#bandscenes .scene:not(.add)',
            (b) => b.map((e) => (e.classList.contains('on') ? '*' : '') +
                                (e.classList.contains('cued') ? '>' : '') +
                                e.firstChild.textContent).join(' '));

        await energy(0);

        const calm = await until(text, (t) => /@energy = 0;/.test(t));
        const following = (calm.match(/stage energy xform::chance/g) ??
                           []).length;

        await page.click('#bandscenes .scene.add');
        await until(text, (t) => /^section /m.test(t));
        await page.click('#bandscenes .scene.add');
        await until(text, (t) => /^section scene2 /m.test(t));
        await energy(0.8);

        const scened = await until(text, (t) =>
            /^section scene2 .*\{ @energy = 0\.8; \};/m.test(t));

        check(following === 4 &&
              /^section scene2 .*\{ @energy = 0\.8; \};/m.test(scened) &&
              !/chain energy/.test(scened),
              'Energy is a knob every player follows, and with scenes each ' +
              'scene\'s own: ' + JSON.stringify({ following,
                  sections: scened.match(/^section .*$/gm) }));

        await page.click('#bandscenes button:has-text("Hold")');

        const held = await until(text,
            (t) => /^section scene2 \S+ \S+ hold /m.test(t));

        await page.click('#bandscenes .scene >> nth=0');
        await page.click('#rewind');
        await play(page);
        await until(lit, (l) => l.startsWith('*scene'));

        /* Just past the second bar line, so the piece is surely playing,
           which a click needs to cue rather than seek, and the cue waits
           most of a bar: pulse.gen is 96 to the minute, four to the bar. */
        await page.waitForFunction(() =>
        {
            const now = window.solo.transport()?.now ?? 0;

            return now > 2.5 && now % 2.5 < 0.4;
        }, null, { polling: 20, timeout: 15000 });
        await page.click('#bandscenes .scene >> nth=1');

        const marked = await lit();
        const engineCued = await page.waitForFunction(
            () => window.solo.transport()?.sectionCued === 1, null,
            { polling: 20, timeout: 5000 }).then(() => true, () => false);
        const came = await until(lit, (l) => l.includes('*scene2'), 15000);
        const cleared = await page.waitForFunction(
            () => window.solo.transport()?.sectionCued === -1, null,
            { polling: 20, timeout: 5000 }).then(() => true, () => false);

        await stop(page);
        await page.click('#rewind');
        await page.evaluate(() => window.solo.settled());

        check(/^section scene2 \S+ \S+ hold /m.test(held) &&
              /^\*scene >scene2/.test(marked) && /\*scene2/.test(came) &&
              engineCued && cleared,
              '...a scene held, and one clicked while it plays cued and ' +
              `marked until it comes in, the engine saying so: ${marked}, ` +
              `then ${came}; cued ${engineCued}, cleared ${cleared}`);
    }

    /* Start from a phrase: what the keys play goes into the piece, and
       Use it keeps the last bars as a player, with a band in its key. */
    {
        const text = () => page.evaluate(() => window.solo.genText());
        /* Yes to putting away the piece the checks above changed. */
        const away = (d) => d.accept();

        page.on('dialog', away);
        await page.click('#bandphrase');
        await page.waitForSelector('#bandphrasebox:not([hidden])');
        page.off('dialog', away);
        await page.evaluate(() => window.solo.settled());
        await page.keyboard.press('Escape');

        /* E, G, A and B an eighth apart, round and round for two bars at
           the piece's 100. */
        for (let i = 0; i < 16; i++)
        {
            const k = ['KeyC', 'KeyB', 'KeyN', 'KeyM'][i % 4];

            await page.keyboard.down(k);
            await page.waitForTimeout(280);
            await page.keyboard.up(k);
            await page.waitForTimeout(20);
        }

        await page.click('#bandphraseuse');

        const band = await until(text, (t) => /chain chords/.test(t));

        /* Use it plays on once the band is in, after the text has it; and
           a load does not rewind, so the next piece would go on from
           here. */
        await page.waitForSelector('#bandphrasebox', { state: 'hidden' });
        await stop(page);
        await page.click('#rewind');
        await page.evaluate(() => window.solo.settled());

        check(/chain phrase \{\s*stage frozen gen::grid/.test(band) &&
              /notes = "E3 G3 A3 B3"/.test(band) &&
              /scale key "E3 /.test(band) && !/chain count/.test(band) &&
              /chain kick/.test(band) &&
              /chain bass \{\s*stage src gen::grid/.test(band) &&
              /chain chords \{\s*stage src gen::grid/.test(band),
              'Start from a phrase keeps what was played as a player and ' +
              'adds a band in its key, its chords and bass fitted to the ' +
              'phrase: ' + JSON.stringify({
                  chains: band.match(/^chain \w+/gm),
                  key: /scale key "[^"]*"/.exec(band)?.[0] }));

        /* Vary on the chords takes whole chords: its take is before the
           chord is stacked, and nothing goes in behind it. */
        await page.locator('.player[data-chain="chords"] .moves button',
                           { hasText: 'Vary' }).click();

        const varied = await until(text, (t) =>
            /stage take xform::vary \{[^}]*rest = 0\.1/.test(t));
        const chords = /chain chords \{[\s\S]*?\n\};/.exec(varied)?.[0] ?? '';
        const stages = [...chords.matchAll(/stage (\w+) (\w+::\w+)/g)]
            .map((m) => m[2]);

        check(stages.at(-1) === 'xform::harmonize' &&
              stages.indexOf('xform::vary') <
                  stages.indexOf('xform::harmonize'),
              'Vary on chords fitted to a phrase varies whole chords: ' +
              stages.join(' '));
    }

    /* The pictures: a drawn Life board is offered Restart rather than
       Vary, and a grid player's picture is a sequencer track -- a click on
       it draws a note into the piece. */
    {
        await page.selectOption('#piece', 'glider.gen');
        await page.evaluate(() => window.solo.settled());

        const walk = page.locator('.player[data-chain="walk"]');
        const moves = await walk.locator('.moves button')
            .allTextContents();
        const board = await walk.locator('canvas.bandpic.control').count();

        check(moves.includes('Restart') && !moves.includes('Vary') &&
              board === 1,
              '...a drawn Life board is offered Restart, not Vary, and ' +
              `shows its board to paint: ${moves.join(' ')}`);

        await page.selectOption('#piece', 'scratch.gen');
        await page.evaluate(() => window.solo.settled());

        const cellsOf = () => page.evaluate(() =>
        {
            const t = window.solo.genText();

            return /cells *= *"[^"]*"/.exec(t.slice(
                t.indexOf('chain drums_snare')))?.[0];
        });
        const was = await cellsOf();
        const pic = page.locator('.player[data-chain="drums_snare"] ' +
                                 'canvas.bandpic');

        await pic.scrollIntoViewIfNeeded();
        await page.waitForTimeout(500);
        const at = await pic.boundingBox();

        await page.mouse.click(at.x + at.width * 0.53, at.y + at.height / 2);

        const now = await until(cellsOf, (c) => c !== was);

        check(now !== was,
              '...and a click on a grid player\'s picture draws into its ' +
              `cells: ${was} -> ${now}`);
    }

    /* A drawn player's pad plays the drawing: its first touch puts a
       chance, a ratchet and a vary behind the grid, and the pad moves
       those, leaving the cells as drawn. */
    {
        await page.selectOption('#piece', 'scratch.gen');
        await page.evaluate(() => window.solo.settled());

        const chainOf = () => page.evaluate(() =>
        {
            const t = window.solo.genText();
            const at = t.indexOf('chain keys');

            return t.slice(at, t.indexOf('};\n};', at));
        });
        const cells = /cells *= *"[^"]*"/.exec(await chainOf())?.[0];
        const pad = page.locator('.player[data-chain="keys"] .bandpad');

        await play(page);
        await pad.scrollIntoViewIfNeeded();
        const at = await pad.boundingBox();

        await page.mouse.move(at.x + at.width / 2, at.y + at.height / 2);
        await page.mouse.down();
        await page.mouse.move(at.x + at.width - 2, at.y + 2, { steps: 6 });
        await page.mouse.up();

        const keys = await until(chainOf, (t) =>
            /xform::ratchet[^}]*prob = 0\.[1-9]/.test(t) &&
            /xform::vary[^}]*leap = 0\.[1-9]/.test(t));

        await stop(page);
        await page.evaluate(() => window.solo.settled());

        check(/stage thin xform::chance/.test(keys) &&
              /xform::ratchet[^}]*prob = 0\.[1-9]/.test(keys) &&
              /xform::vary[^}]*leap = 0\.[1-9]/.test(keys) &&
              keys.includes(cells),
              '...a drawn player\'s pad puts a chance, a ratchet and a ' +
              'vary behind its grid and moves them, the cells as drawn');

        await pad.focus();
        await page.keyboard.press('Home');
        const home = await until(chainOf, (t) =>
            /xform::ratchet[^}]*prob = 0;/.test(t) &&
            /xform::vary[^}]*leap = 0;/.test(t));

        check(/xform::chance[^}]*prob = 1;/.test(home) &&
              /xform::ratchet[^}]*prob = 0;/.test(home) &&
              /xform::vary[^}]*leap = 0;/.test(home),
              '...and Home puts what it moved back as written');

        /* A drum is loosened in time and touch, not pitch. */
        const kick = page.locator('.player[data-chain="drums_kick"] .bandpad');

        await kick.scrollIntoViewIfNeeded();
        await kick.focus();
        await page.keyboard.press('ArrowUp');
        await page.keyboard.press('ArrowUp');

        const drums = await until(() => page.evaluate(() =>
        {
            const t = window.solo.genText();
            const at = t.indexOf('chain drums_kick');

            return t.slice(at, t.indexOf('chain', at + 5));
        }), (t) => /xform::humanize[^}]*time = 0\.0[0-9]*[1-9]/.test(t));
        const focused = await page.evaluate(() =>
            document.activeElement?.closest('.player')?.dataset.chain);

        check(/stage loose xform::humanize/.test(drums) &&
              !/xform::vary/.test(drums) && focused === 'drums_kick',
              '...a drum\'s pad, from the keys, puts a humanize behind it ' +
              'rather than a vary, and keeps the keys');
    }

    /* A pad moved only across leaves what is up the pad as written: an
       lsystem at depth 0 -- a sequencer -- stays one. */
    {
        await page.selectOption('#piece', 'acetate.gen');
        await page.evaluate(() => window.solo.settled());

        const pad = page.locator('.player[data-chain="kickline"] .bandpad');

        await pad.scrollIntoViewIfNeeded();
        const at = await pad.boundingBox();

        await page.mouse.move(at.x + at.width / 2, at.y + at.height / 2);
        await page.mouse.down();
        await page.mouse.move(at.x + at.width * 0.9, at.y + at.height / 2,
                              { steps: 4 });
        await page.mouse.up();
        await page.waitForTimeout(1000);
        await page.evaluate(() => window.solo.settled());

        const text = await page.evaluate(() => window.solo.genText());
        const kick = text.slice(text.indexOf('chain kickline'),
                                text.indexOf('chain snareline'));

        check(/depth = 0;/.test(kick) && !/depth = 1;/.test(kick),
              '...and a pad moved across leaves a depth-0 lsystem at 0');
    }

    /* A band from nothing: New writes a beat, a bass and keys; the
       gallery adds a player on an instrument of its own; a card's menu
       puts it on another graph and its × takes it out, instrument and
       all; and the piece is kept for the next session as it changes. */
    {
        const text = () => page.evaluate(() => window.solo.genText());
        const cards = () => page.$$eval('.player', (p) =>
            p.map((e) => `${e.dataset.chain}:${e.className.split(' ')[1]}`)
                .join(' '));

        await pickMode(page, 'band');

        /* The piece before it was changed, so New asks first. */
        let asked = false;

        page.once('dialog', (d) =>
        {
            asked = true;
            d.accept();
        });
        await page.click('#bandnew');
        const band = await until(cards, (c) => c.startsWith('kick:drums'));

        check(asked && band === 'kick:drums snare:drums hats:drums ' +
                         'bass:bass keys:melody',
              'New band asks before putting a changed piece away, and is ' +
              `a beat, a bass and keys: ${band}`);

        /* The band's key: read back from its `key' scale, and a new one
           moves every player but the drums there, step for step. */
        const keyShown = await page.evaluate(() =>
            `${document.getElementById('bandroot').selectedOptions[0].text} ` +
            document.getElementById('bandmood').value);

        await page.selectOption('#bandroot', { label: 'C' });
        await until(text, (t) => /scale key "C3/.test(t));
        /* The text is in before the piece has loaded from it, and a mood
           chosen meanwhile is refused. */
        await page.evaluate(() => window.solo.settled());
        await page.selectOption('#bandmood', 'bright');
        const inC = await until(text,
            (t) => /scale key "C3 D3 E3 F3 G3 A3 B3"/.test(t));

        check(keyShown === 'A dark' &&
              inC.includes('notes = "C4 E4 F4 G4 B4 C5 E5"') &&
              inC.includes('notes = "C2 C2 G2"') &&
              inC.includes('notes = "C2";') && inC.includes('notes = "D2";'),
              `...its key reads ${keyShown}, and C bright moves the keys ` +
              'and the bass there and leaves the drums');

        await page.click('#bandadd');
        await page.click('#bandgallery button[data-idea="Slow changes"]');
        const chords = await until(text, (t) => /chain chords/.test(t));

        check(/chain chords \{[^]*scale = key;/.test(chords),
              '...and a chord player added names the key');

        await page.click('#bandadd');
        await page.click('#bandgallery button[data-idea="Game of Life"]');
        const added = await until(cards, (c) => c.includes('air:texture'));
        const withAir = await text();

        check(added.includes('air:texture') &&
              /instrument air \{ dsp "bowl\.dsp"/.test(withAir) &&
              /chain air \{[^]*gen::life/.test(withAir),
              '...the gallery adds a player on an instrument of its own');

        await page.selectOption('.player[data-chain="bass"] select.sound',
                                'fmbass.dsp');
        const resounded = await until(text,
            (t) => /instrument bass \{ dsp "fmbass\.dsp"/.test(t));

        check(/instrument bass \{ dsp "fmbass\.dsp"/.test(resounded),
              '...a card\'s menu puts its player on another graph');

        await page.click('.player[data-chain="air"] .out');
        const gone = await until(text, (t) => !/chain air/.test(t));

        check(!/chain air|instrument air/.test(gone),
              '...and its × takes the player out, instrument and all');

        await page.click('#undo');
        const back = await until(text, (t) => /chain air/.test(t));
        /* Written a second after the last change. */
        const kept = await until(() => page.evaluate(() =>
            JSON.parse(localStorage.getItem('thinksynth:piece'))?.text),
            (t) => t === back);

        check(/chain air/.test(back) && kept === back,
              '...which Undo puts back, and the session keeps the piece ' +
              'as it is now');
    }

    /* Scenes: a piece's sections as buttons, the one playing lit and one
       chosen played from; a rest in a scene written into it; + Scene
       copying the scene, and a scene renamed, resized and taken out. */
    {
        const text = () => page.evaluate(() => window.solo.genText());
        const scenes = () => page.$$eval('#bandscenes .scene:not(.add)',
            (b) => b.map((e) => (e.classList.contains('on') ? '*' : '') +
                                e.firstChild.textContent).join(' '));
        const block = (t, name) =>
        {
            const at = t.indexOf(`section ${name} `);

            return at < 0 ? '' : t.slice(at, t.indexOf('};', at));
        };

        /* Another piece chosen after this one stopped partway is played
           from its top, not from where this one stopped. */
        await pickMode(page, 'band');
        await play(page);
        await page.waitForTimeout(1500);
        await stop(page);
        await page.selectOption('#piece', 'mirrorball.gen');
        await page.evaluate(() => window.solo.settled());

        const top = await until(() => page.textContent('#clock'),
                                (c) => c.startsWith('0:00.0'));

        check(top.startsWith('0:00.0'),
              `a piece chosen after another stopped starts at the top: ${top}`);
        await play(page);
        const lit = await until(scenes, (s) => s.startsWith('*intro'));
        const sounding = await (await page.waitForFunction(() =>
            document.querySelector('.player.sounding')?.dataset.chain,
            null, { polling: 'raf', timeout: 10000 })).jsonValue();

        check(['hats', 'guitar', 'swoop'].includes(sounding),
              'a card lights as its player sounds, and not one resting in ' +
              `the scene: ${sounding}`);

        /* Full, which is long enough that a slow machine still rests the
           guitar inside it. */
        await page.click('#bandscenes .scene:has-text("full")');
        const jumped = await until(scenes, (s) => s.includes('*full'));

        await page.click('.player[data-chain="guitar"] .moves ' +
                         'button:has-text("Rest")');
        const rested = await until(text,
            (t) => /guitar\s*=\s*0;/.test(block(t, 'full')));

        await stop(page);
        await page.evaluate(() => window.solo.settled());

        check(lit.startsWith('*intro') && jumped.includes('*full') &&
              /guitar\s*=\s*0;/.test(block(rested, 'full')) &&
              !/guitar\s*=\s*0;/.test(block(rested, 'groove')),
              `scenes are the piece's sections, the one playing lit: ${lit}; ` +
              'a scene chosen is played from, and a rest is written into it');

        page.once('dialog', (d) => d.accept());
        await page.click('#bandnew');
        await until(text, (t) => t.startsWith('name "A new band"'));
        await page.evaluate(() => window.solo.settled());
        await page.click('#bandscenes .scene.add');
        await until(text, (t) => /section scene 8 bars/.test(t));
        const focus = () => page.evaluate(() =>
            document.activeElement.dataset.f);

        await page.focus('.player[data-chain="kick"] .rest');
        await page.keyboard.press('Enter');
        await until(text, (t) => /kick = 0;/.test(block(t, 'scene')));
        const kept = await focus();
        await page.click('#bandscenes .scene.add');
        const copied = await until(text, (t) => /section scene2/.test(t));

        page.once('dialog', (d) => d.accept('chorus'));
        await page.click('#bandscenes button:has-text("Rename")');
        await until(text, (t) => /section chorus/.test(t));
        await page.selectOption('#bandscenes select', '4');
        const sized = await until(text,
            (t) => /section chorus 4 bars/.test(t));

        await page.click('#bandscenes button[aria-label^="Take chorus"]');
        const out = await until(text, (t) => !/section chorus/.test(t));

        check(/kick = 0;/.test(block(copied, 'scene2')) &&
              /section chorus 4 bars/.test(sized) &&
              !/section chorus/.test(out) && /section scene /.test(out),
              '...+ Scene copies the scene, which can be renamed, resized ' +
              'and taken out');

        await page.focus('.player[data-chain="kick"] .out');
        await page.keyboard.press('Enter');
        const gone = await until(text, (t) => !/kick/.test(t));
        /* The text is in before the cards are drawn from it. */
        const next = await until(focus, (f) => f !== 'kick:out');

        check(!/kick/.test(gone) && /section scene /.test(gone),
              '...and a player resting in a scene can be taken out of ' +
              'the band');
        check(kept === 'kick:rest' && next === 'snare:pad',
              '...the keys staying on Rest as the cards are drawn again, ' +
              `and going to the next card's pad: ${kept}, ${next}`);
    }

    /* A section fifty minutes in, its block pressed in the lane while it
       plays: the seek there is the piece played silently up to it, which
       in one process() call held the audio for as long as that took. It
       is spread over the worklet's windows, a slice each, and heard from
       where it was going -- on the worklet and on the mirror alike, and
       alike again for one back to the top, which gets there in the
       window it begins in. (The band's scenes cue rather than seek.) */
    {
        const SEEK_PIECE = [
            'tempo 120;',
            'section long 3000 s { };',
            'section late 30 s { };',
            'instrument org { dsp "organ0.dsp"; };',
            ...Array.from({ length: 40 }, (_, i) =>
                `chain c${i} { stage src gen::euclid { steps = 8; ` +
                `fills = ${1 + i % 7}; rotate = ${i % 8}; ` +
                'notes = "C4 E4 G4"; period = 0.125 s; hold = 0.1 s; }; ' +
                'sink { instrument = org; }; };'),
        ].join('\n');
        const latest = () => page.evaluate(() =>
            Math.max(0, ...window.solo.notes().map((n) => n.at)));
        const last = () => page.evaluate(() =>
            window.solo.notes().at(-1)?.at ?? 0);

        await pickMode(page, 'piece');
        await page.evaluate(() => window.solo.settled());
        await page.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, SEEK_PIECE);
        await page.click('#loadpiece');
        await page.evaluate(() => window.solo.settled());
        await play(page);
        await until(latest, (t) => t > 0.5);
        await page.evaluate(() => window.solo.pane('present', 'composerview'));
        await page.locator('#composerscroll').scrollIntoViewIfNeeded();

        const lane = () => page.evaluate(() => window.solo.lane());
        const heads = (await lane()).heads;
        const headAt = await scroller();
        const tapesBefore = await page.evaluate(() => window.solo.tapeDiff());

        await page.mouse.click(headAt.x + heads[1].x, headAt.y + heads[1].y);
        const landed = await until(latest, (t) => t >= 3000);
        const load = await page.evaluate(() => window.solo.quanta());

        await page.waitForTimeout(1000);
        await page.mouse.click(headAt.x + heads[0].x, headAt.y + heads[0].y);
        const back = await until(last, (t) => t < 10);

        await page.waitForTimeout(1500);
        const tapes = await page.evaluate(() => window.solo.tapeDiff());

        await stop(page);
        await page.evaluate(() => window.solo.settled());

        check(landed >= 3000 && landed < 3010,
              `a section 50 minutes in is played from: ${landed}`);
        check(load.recent.slowestMs < 50,
              '...without a process() call that stalls for the seek: the ' +
              `slowest was ${load.recent.slowestMs} ms`);
        check(back < 10, `...and one back to the top: ${back}`);
        check(tapes.compared > tapesBefore.compared &&
              tapes.disagreements === tapesBefore.disagreements,
              '...and the mirror lands where the worklet did, both times: ' +
              `${tapes.disagreements - tapesBefore.disagreements} of ` +
              `${tapes.compared - tapesBefore.compared} differ` +
              (tapes.disagreements > tapesBefore.disagreements
                  ? `: ${tapes.recent.join(', ')}` : ''));
    }

    /* A knob fifty minutes into a piece of forty chains that read it:
       each plays again from its start, which in one process() call held
       the audio for as long as that took. It is advanced a slice of CPU a
       window, each chain playing what it had queued, and heard from where
       it caught up -- on the worklet and on the mirror alike. */
    {
        const KNOB_PIECE = [
            'tempo 120;',
            '@fills = 3;',
            '@fills.min = 1;',
            '@fills.max = 7;',
            '@fills.step = 1;',
            'section long 3000 s { };',
            'section late 300 s { };',
            'instrument org { dsp "organ0.dsp"; };',
            ...Array.from({ length: 40 }, (_, i) =>
                `chain c${i} { stage src gen::euclid { steps = 8; ` +
                `fills = @fills; rotate = ${i % 8}; ` +
                'notes = "C4 E4 G4"; period = 0.125 s; hold = 0.1 s; }; ' +
                'sink { instrument = org; }; };'),
        ].join('\n');
        const lane = () => page.evaluate(() => window.solo.lane());
        const heard = () => page.evaluate(() => window.solo.transport());
        const knob = '#knobs .panelrow input[type="range"]';

        await pickMode(page, 'piece');
        await page.evaluate(() => window.solo.settled());
        await page.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, KNOB_PIECE);
        await page.click('#loadpiece');
        await page.evaluate(() => window.solo.settled());
        await play(page);
        await until(heard, (t) => t !== null && t.now > 0.5);

        await page.locator('#composerscroll').scrollIntoViewIfNeeded();

        const heads = (await lane()).heads;
        const headAt = await scroller();

        await page.mouse.click(headAt.x + heads[1].x, headAt.y + heads[1].y);

        const there = await until(heard, (t) => t !== null && t.now > 3000);

        await page.waitForTimeout(500);

        const tapesBefore = await page.evaluate(() => window.solo.tapeDiff());
        const was = await page.inputValue(knob);
        const loadBefore = await page.evaluate(() => window.solo.quanta());

        await page.focus(knob);
        await page.keyboard.press('ArrowRight');
        await page.waitForTimeout(1000);

        const load = await page.evaluate(() => window.solo.quanta());
        const now = await page.inputValue(knob);

        await page.waitForTimeout(1500);

        const tapes = await page.evaluate(() => window.solo.tapeDiff());

        await stop(page);
        await page.evaluate(() => window.solo.settled());

        check(there.now > 3000 && Number(now) === Number(was) + 1,
              `a knob forty chains read, moved fifty minutes in: ${was} -> ` +
              `${now} at ${there.now.toFixed(1)} s`);
        /* Since the press only, and none in the histogram's last bin, 7 ms
           or more: a slice of the replay is a 2 ms budget, and landing it
           took 9 ms more before a past note was dropped as it was heard. */
        const slowBin = load.took.length - 1;
        const stalls = (load.took[slowBin] ?? 0) -
                       (loadBefore.took[slowBin] ?? 0);

        check(stalls === 0,
              '...without a process() call that stalls for the chains it ' +
              `plays again: ${stalls} took ${slowBin} ms or more`);
        check(tapes.compared > tapesBefore.compared &&
              tapes.disagreements === tapesBefore.disagreements,
              '...and the mirror hears them again where the worklet did: ' +
              `${tapes.disagreements - tapesBefore.disagreements} of ` +
              `${tapes.compared - tapesBefore.compared} differ` +
              (tapes.disagreements > tapesBefore.disagreements
                  ? `: ${tapes.recent.join(', ')}` : ''));
    }

    /* Twenty instruments: the keys' channels are MIDI's sixteen and every
       channel past them the piece has something on, up to its twentieth. */
    {
        const TWENTY = [
            'tempo 120;',
            ...Array.from({ length: 20 }, (_, i) =>
                `instrument i${i + 1} { dsp "organ0.dsp"; };`),
            'chain c { stage src gen::euclid { steps = 4; fills = 1; ' +
            'notes = "C4"; period = 0.5 s; hold = 0.1 s; }; ' +
            'sink { instrument = i20; }; };',
        ].join('\n');

        await stop(page);
        await page.evaluate((text) =>
        {
            document.getElementById('gen').value = text;
        }, TWENTY);
        await page.click('#loadpiece');
        await page.evaluate(() => window.solo.settled());

        const offered = await page.$$eval('#keychan option',
                                          (o) => o.map((e) => e.textContent));

        check(offered.join(' ') === Array.from({ length: 20 },
                                               (_, i) => i + 1).join(' '),
              `the keys reach all twenty of a piece's channels: ${offered}`);

        await page.selectOption('#keychan', { value: '19' });
        await pickMode(page, 'seq');
        await page.evaluate(() => window.solo.settled());
        await pickMode(page, 'piece');
        await page.evaluate(() => window.solo.settled());

        const kept = await page.inputValue('#keychan');

        check(kept === '19',
              `...and channel 20 is still the keys' after the sequence: ${kept}`);
    }

    /* ---- the picture ---- */

    /* Tiled, which is where a pane is put in front, in a window of its
       own so its animation frames are not a background tab's. */
    {
        const wide = await browser.newContext({ viewport: { width: 1600, height: 900 } });
        const v = await wide.newPage();

        v.on('pageerror', (e) => errors.push(`video: ${e.message}`));
        await v.addInitScript(() =>
        {
            /* The worklet's video messages, the worker, a fullscreen asked
               for, and whether the tab is hidden: the harness's to say. */
            window.videoAsked = [];
            const post = MessagePort.prototype.postMessage;

            MessagePort.prototype.postMessage = function (m, ...rest)
            {
                if (m?.type === 'video')
                {
                    window.videoAsked.push(m.on);
                    window.videoDelay = m.delayMs;
                }
                return post.call(this, m, ...rest);
            };
            window.Worker = class extends window.Worker
            {
                constructor (url, options)
                {
                    super(url, options);
                    if (!String(url).includes('videoworker'))
                        return;
                    window.videoWorker = this;

                    /* A slow machine's compile, which the worklet's
                       batches queue up behind. */
                    const post = this.postMessage.bind(this);

                    this.postMessage = (m, ...rest) =>
                    {
                        if (m?.type === 'start')
                            setTimeout(() => post(m, ...rest), 300);
                        else
                            post(m, ...rest);
                    };
                }
            };
            Element.prototype.requestFullscreen = async function ()
            {
                window.fullscreened = this.id;
            };
            window.tabHidden = false;
            Object.defineProperty(document, 'visibilityState',
                                  { get: () => window.tabHidden ? 'hidden' : 'visible' });
            Object.defineProperty(document, 'hidden', { get: () => window.tabHidden });

            /* An output this many seconds behind the generated audio, as a
               Bluetooth one is. */
            window.fakeLatency = 0;
            const stamp = AudioContext.prototype.getOutputTimestamp;

            AudioContext.prototype.getOutputTimestamp = function ()
            {
                const t = stamp.call(this);

                return { contextTime: t.contextTime - window.fakeLatency,
                         performanceTime: t.performanceTime };
            };
            Object.defineProperty(AudioContext.prototype, 'outputLatency',
                                  { get: () => window.fakeLatency });

            /* Everything the pane's line has said. */
            window.videoSaid = [];
            addEventListener('DOMContentLoaded', () =>
                new MutationObserver(() => window.videoSaid.push(
                    document.getElementById('videostatus').textContent))
                    .observe(document.getElementById('videostatus'),
                             { childList: true, characterData: true, subtree: true }));
        });
        /* One worker, kept to: what a machine at the most workers it may
           use does, which is when a picture behind is drawn smaller. The
           workers a picture adds are below. */
        const loadIt = await holdSynth(v);

        await v.goto(url.replace('?panes=0', '?helpers=0'));
        await v.waitForFunction(() => document.body.classList.contains('tiled'));

        /* The pane up, and a synth that fails on an instrument that will
           not load, then one that works: the picture is the second's. */
        await v.evaluate(() => window.solo.pane('present', 'videoview'));

        let refused = false;

        await v.route('**/dsp/*.dsp', (r) =>
        {
            if (refused)
                return r.continue();
            refused = true;
            return r.fulfill({ status: 404, body: '' });
        });
        loadIt();
        await v.waitForFunction(() => document.getElementById('status').textContent
                                          .startsWith('Could not start'),
                                null, { timeout: 60000 });
        await v.unrouteAll();

        /* A failure shows what went wrong in front; the picture back
           in front has no synth to draw. */
        await v.evaluate(() => window.solo.pane('present', 'videoview'));
        await v.waitForTimeout(500);
        check(!await v.evaluate(() => window.solo.video().running),
              'a synth that fails to load leaves no picture running');
        await v.click('#retry');
        await started(v);
        await v.evaluate(() => window.solo.settled());
        await v.evaluate(() => { window.videoSaid = []; });
        await v.waitForFunction(() => window.solo.video().running &&
                                      document.getElementById('videoknobs').children.length > 0,
                                null, { timeout: 30000 });

        const offered = await v.evaluate(() => ['videopatch', 'videofx'].map((id) =>
            [...document.getElementById(id).options].map((o) => o.textContent).join()));

        check(offered[0] === 'aurora,constellation,moire,pond,rings,wells' && offered[1] === 'none,feedback,palette,soften' &&
              await v.textContent('#videoknobs') === 'Fineness Response ',
              `the video pane offers the patches, the effects and the knobs: ${offered}`);

        /* How bright the picture is, 0-765. */
        const light = () => v.evaluate(() =>
        {
            const d = document.getElementById('videocanvas').getContext('2d')
                .getImageData(0, 0, 160, 120).data;
            let sum = 0;

            for (let i = 0; i < d.length; i += 4)
                sum += d[i] + d[i + 1] + d[i + 2];
            return sum / (160 * 120);
        });
        const until = async (test, tries = 50) =>
        {
            for (let k = 0; k < tries; k++)
            {
                if (test(await light()))
                    return true;
                await v.waitForTimeout(100);
            }
            return false;
        };

        await v.keyboard.press('Escape');

        const dark = await light();

        await v.keyboard.down('z');

        const lit = await until((l) => l > 20);

        await v.keyboard.up('z');

        const out = await until((l) => l < 1);

        const said = await v.evaluate(() => [window.solo.video().running,
                                             window.videoSaid.join('|')]);

        check(dark < 1 && lit && out && said[0],
              'a key held lights the picture, and it goes dark after -- on the ' +
              `synth loaded after one that failed: ${dark} ${lit} ${out}`);
        check(!said[1].includes('dropping'),
              `catching up as it opens is not dropping frames: ${said[1]}`);

        /* Moire, blue, with a key held; changed to rings, copper, with the
           key still down: it draws in the new patch too. Then rings'
           Response at nothing and at most: dark, then lit. */
        /* How much redder than blue, on average. */
        const red = () => v.evaluate(() =>
        {
            const d = document.getElementById('videocanvas').getContext('2d')
                .getImageData(0, 0, 160, 120).data;
            let r = 0, b = 0;

            for (let i = 0; i < d.length; i += 4)
            {
                r += d[i];
                b += d[i + 2];
            }
            return (r - b) / (160 * 120);
        });
        const response = (value) => v.evaluate((value) =>
        {
            const input = document.querySelector('#videoknobs [data-knob="response"]');

            input.value = String(value);
            input.dispatchEvent(new Event('input'));
        }, value);

        await v.keyboard.down('z');
        await until((l) => l > 20);

        const blue = await red() <= 0;

        await v.selectOption('#videopatch', 'rings.dsp');
        await v.waitForFunction(() => document.getElementById('videoknobs').textContent
                                          .includes('Speed'));

        let copper = false;

        for (let k = 0; k < 50 && !copper; k++, await v.waitForTimeout(100))
            copper = await red() > 0 && await light() > 20;

        await v.keyboard.up('z');
        await response(0);
        await v.waitForTimeout(500);
        await v.keyboard.down('z');

        const quiet = !await until((l) => l > 1, 5);

        await response(16);

        const loud = await until((l) => l > 20);

        await v.keyboard.up('z');
        check(blue && copper, 'a key held across a change of patch draws in the new one');
        check(quiet && loud, "a patch's knob reaches it");

        await v.click('#videofull');
        check(await v.evaluate(() => window.fullscreened) === 'videoframe',
              'fullscreen asks for the picture alone');

        /* Hidden, with a key down: off, and the worklet told so; shown: on
           again, drawing the key. */
        const tab = (hidden) => v.evaluate((hidden) =>
        {
            window.tabHidden = hidden;
            document.dispatchEvent(new Event('visibilitychange'));
        }, hidden);

        await v.keyboard.down('z');
        await tab(true);

        const hidden = await v.evaluate(() => [window.solo.video().running,
                                               window.videoAsked.at(-1)]);

        await tab(false);
        await v.waitForFunction(() => window.solo.video().running, null, { timeout: 30000 });

        const back = await until((l) => l > 20);

        await v.keyboard.up('z');
        check(hidden[0] === false && hidden[1] === false && back &&
              await v.evaluate(() => window.videoAsked.at(-1)) === true,
              'a hidden tab turns the picture off, and shown again on, with the key ' +
              `held: ${hidden} ${back}`);

        /* A new MIDI delay reaches the worklet's feed. */
        await v.evaluate(() =>
        {
            const delay = document.getElementById('midioutdelay');

            delay.value = '120';
            delay.dispatchEvent(new Event('change'));
        });
        check(await v.evaluate(() => window.videoDelay) === 120,
              'a change of MIDI delay reaches the picture');

        /* A slow machine is behind second after second with a worker busy
           all the while. Kept from drawing once, or in second after second
           with time to spare, a hiccup: still 160x120. Behind and busy:
           the picture goes on at a quarter of the pixels, and another
           patch has the full size again. How busy the worker says it is,
           at 160x120 and at 80x60, is set here. */
        const drawer = v.workers().filter((w) => w.url().includes('videoworker')).at(-1);
        const stall = async () =>
        {
            await drawer.evaluate(() =>
            {
                for (const t = performance.now(); performance.now() - t < 300;)
                    ;
            });
            await v.waitForTimeout(200);
        };
        const behind = async () =>
        {
            for (let i = 0; i < 5; i++)
            {
                await stall();
                await v.waitForTimeout(100);
            }
        };
        const busy = (full, small) => drawer.evaluate(([full, small]) =>
        {
            const post = globalThis.unfaked ?? globalThis.postMessage;
            let width = 160;

            globalThis.unfaked = post;
            removeEventListener('message', globalThis.opened ?? (() => {}));
            globalThis.opened = (e) => { width = e.data?.type === 'open' ? e.data.width : width; };
            addEventListener('message', globalThis.opened);
            globalThis.postMessage = (m, transfer) =>
                post.call(globalThis, m.type === 'busy' ?
                          { ...m, fraction: width === 160 ? full : small } : m, transfer);
        }, [full, small]);
        const width = () => v.evaluate(() => document.getElementById('videocanvas').width);

        await busy(0.9, 0.9);
        await stall();
        await v.waitForTimeout(2500);

        const hiccup = await width();

        await busy(0.3, 0.3);
        await behind();
        await v.waitForTimeout(1200);

        const roomy = await width();

        await busy(0.9, 0.9);
        await response(3);
        await behind();

        const small = await v.evaluate(() => window.solo.video().painted);

        await v.waitForTimeout(1000);

        const shrunk = await v.evaluate(() =>
            [document.getElementById('videocanvas').width,
             document.getElementById('videocanvas').height,
             window.solo.video(),
             document.querySelector('#videoknobs [data-knob="response"]').value]);

        const told = await v.evaluate(() =>
            window.videoSaid.some((t) => t.startsWith('drawn at 80x60')));

        await v.selectOption('#videopatch', 'moire.dsp');
        await v.waitForTimeout(500);
        check(hiccup === 160 && roomy === 160 && shrunk[0] === 80 && shrunk[1] === 60 &&
              shrunk[2].painted - small > 30 && told && shrunk[3] === '3' &&
              await width() === 160,
              'a hiccup draws on at 160x120, and behind with time to spare, a machine ' +
              'too slow at 80x60 with its knobs as set, and a new ' +
              `patch at 160x120: ${hiccup}, ${roomy}, ${shrunk[0]}x${shrunk[1]}, ` +
              `${shrunk[2].painted - small} painted, told ${told}, response ${shrunk[3]}`);

        /* Slow for a moment only: the full size again once the small one
           has had room to spare a while, and after failing there again, a
           longer wait before the next try. */
        await busy(0.9, 0.05);
        await response(5);
        await behind();

        const down = await width();

        /* Kept from drawing now and then at 80x60, as a machine is, though
           the drawing itself takes little time. The wait for the full size
           counts from the last stall's start: the page counts from the
           skip it sees partway through it. */
        let t0;

        for (let i = 0; i < 4; i++)
        {
            await v.waitForTimeout(1500);
            t0 = Date.now();
            await stall();
        }

        const held = await width();

        while (await width() !== 160 && Date.now() - t0 < 10000)
            await v.waitForTimeout(100);

        const upS = (Date.now() - t0) / 1000;
        const kept = await v.evaluate(() =>
            document.querySelector('#videoknobs [data-knob="response"]').value);

        /* A stall before the reopened worker has its first batch is not a skip. */
        await v.waitForTimeout(500);
        await behind();

        const again = await width();

        await v.waitForTimeout(6000);

        const still = await width();

        check(down === 80 && held === 80 && upS >= 3 && upS < 10 && kept === '5' &&
              again === 80 && still === 80,
              'a machine slow for a moment is back at 160x120 with its knobs as set, ' +
              'not while it still drops frames, and waits longer after failing ' +
              `again: ${down}, ${held}, up after ${upS} s, ` +
              `response ${kept}, ${again}, then ${still}`);

        /* Made small by a load that has passed, though four times the small
           picture's busy fraction is more than the worker has: the full
           size is tried anyway, after four times the wait without a
           dropped frame. */
        await v.selectOption('#videopatch', 'rings.dsp');
        await v.waitForTimeout(500);
        await busy(0.9, 0.3);
        await behind();

        const shrank = await width();
        const t1 = Date.now();

        await v.waitForTimeout(10000);

        const waited = await width();

        while (await width() !== 160 && Date.now() - t1 < 30000)
            await v.waitForTimeout(250);

        const retryS = (Date.now() - t1) / 1000;

        await drawer.evaluate(() =>
        {
            globalThis.postMessage = globalThis.unfaked;
            removeEventListener('message', globalThis.opened);
        });
        check(shrank === 80 && waited === 80 && retryS >= 12 && retryS < 25,
              'a picture made small by a passing load, its small size too busy to ' +
              'say the full one fits, tries 160x120 after a longer wait: ' +
              `${shrank}, ${waited} after 10 s, up after ${retryS} s`);

        /* An output a quarter of a second behind: every frame waits that
           long on the page, and there are buffers enough for all of them.
           Opened again for the pool to be sized, and the clock given time
           to take the new line. */
        await v.evaluate(() => { window.fakeLatency = 0.25; });
        await v.selectOption('#videopatch', 'rings.dsp');
        await v.waitForTimeout(5000);

        const paintedBefore = await v.evaluate(() => window.solo.video().painted);

        await v.waitForTimeout(2000);

        const paints = await v.evaluate(() => window.solo.video().painted) - paintedBefore;

        await v.evaluate(() => { window.fakeLatency = 0; });
        check(paints > 60, 'an output far behind still gets most frames, not a few and then ' +
              `a freeze: ${paints} in 2 s`);

        /* A worker that dies: it says so, the worklet stops feeding it, and
           the sound goes on. */
        await v.evaluate(() => window.videoWorker.dispatchEvent(
            new ErrorEvent('error', { message: 'gone' })));

        const before = await v.evaluate(() => window.solo.quanta().calls);

        await v.waitForTimeout(500);

        const after = await v.evaluate(() => window.solo.quanta().calls);
        const died = await v.evaluate(() => [window.solo.video(), window.videoAsked.at(-1)]);

        check(!died[0].running && died[0].status.includes('gone') && died[1] === false &&
              after > before,
              `a worker that dies says so and the sound goes on: ${died[0].status}, ` +
              `${after - before} quanta`);
        await wide.close();
    }

    /* ---- the picture across workers ---- */

    /* belfry, nine instruments, with the video worker told to lead two
       helpers (videopart.js), three workers with itself, in both browsers,
       since the helpers are workers a worker starts: the line says so and
       the picture lights. One helper closed mid-piece: two workers draw
       on. And told to lead none, it never does. All again under feedback,
       which runs once on the summed picture. */
    const fox = await firefox.launch({ firefoxUserPrefs: {
        'media.autoplay.default': 0, 'media.autoplay.blocking_policy': 0 } });

    try
    {
        for (const [name, engine] of [['chromium', browser], ['firefox', fox]])
        {
            /* How bright each draws it: two helpers' parts summed are one
               worker's picture, not some of it. */
            const bright = {};

            for (const [fx, helpers] of [['', 2], ['', 0],
                                         ['fx/feedback.dsp', 2], ['fx/feedback.dsp', 0]])
            {
                const under = `${name}${fx && ' under feedback'}`;
                const wide = await engine.newContext({ viewport: { width: 1600, height: 900 } });
                const v = await wide.newPage();
                const said = [];

                v.on('pageerror', (e) => errors.push(`${name} split video: ${e.message}`));
                await v.goto(url.replace('?panes=0', `?helpers=${helpers}`));

                /* The leader draws with a core fewer than there are. */
                const cores = await v.evaluate(() => navigator.hardwareConcurrency);

                if (cores < 4)
                {
                    process.stdout.write(`skip  ${name}: three workers want 4 cores, ` +
                                         `this machine has ${cores}\n`);
                    await wide.close();
                    break;
                }
                await v.waitForFunction(() => document.body.classList.contains('tiled'));
                await pickMode(v, 'piece');
                await v.selectOption('#piece', 'belfry.gen');
                await started(v);
                await v.click('#loadpiece');
                await v.evaluate(() => window.solo.settled());
                await v.evaluate(() => window.solo.pane('present', 'videoview'));
                await v.selectOption('#videofx', fx);
                await play(v);

                const light = () => v.evaluate(() =>
                {
                    const c = document.getElementById('videocanvas');
                    const d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data;
                    let sum = 0;

                    for (let i = 0; i < d.length; i += 4)
                        sum += d[i] + d[i + 1] + d[i + 2];
                    return sum / (d.length / 4);
                });
                /* The brightest moment, and the brightest in the last second:
                   a picture that froze dark keeps the first, not the second. */
                const watch = async (ms) =>
                {
                    const seen = [];

                    for (let t = 0; t < ms; t += 250)
                    {
                        await v.waitForTimeout(250);
                        said.push(await v.textContent('#videostatus'));
                        seen.push(await light());
                    }
                    return [Math.max(...seen), Math.max(...seen.slice(-4))];
                };
                const parts = () => v.workers().filter((w) => w.url().endsWith('videopart.js'));
                const [lit, late] = await watch(4000);
                const drawn = said.some((t) => t.includes('drawn by 3 workers'));

                bright[fx + helpers] = lit;

                if (helpers === 0)
                {
                    check(lit > 20 && late > 20 && !drawn && parts().length === 0 &&
                          Math.abs(bright[fx + 2] - lit) < 0.15 * lit,
                          `${under}: told to lead no helpers, the video worker draws belfry ` +
                          `alone, as bright as two helpers drew it: light ${lit} against ` +
                          `${bright[fx + 2]}, ${late} at the end, ${parts().length} helpers`);
                    await wide.close();
                    continue;
                }
                check(lit > 20 && late > 20 && drawn && parts().length === 2,
                      `${under}: belfry drawn by three workers, and the line says so: ` +
                      `light ${lit}, ${late} at the end, ${parts().length} helpers, ` +
                      `said ${[...new Set(said)].join(' | ')}`);

                /* Firefox says so as the worker goes, which is the point. */
                await parts()[0]?.evaluate(() => close()).catch(() => {});
                said.length = 0;

                const [, after] = await watch(3000);

                /* At whatever size this machine draws it with two. */
                check(after > 20 && parts().length === 1 &&
                      said.at(-1).includes('drawn by 2 workers'),
                      `${under}: a helper closed mid-piece, the picture goes on drawn by two: ` +
                      `light ${after}, ${parts().length} helpers, ` +
                      `said ${[...new Set(said)].join(' | ')}`);
                await wide.close();
            }
        }
    }
    finally
    {
        await fox.close();
    }

    /* Left to choose, the worker draws belfry alone on a machine with room;
       held up again and again, as a machine too slow is, it adds workers,
       and keeps the full size while it still can. */
    growing:
    {
        const wide = await browser.newContext({ viewport: { width: 1600, height: 900 } });
        const v = await wide.newPage();
        const said = [];

        v.on('pageerror', (e) => errors.push(`growing video: ${e.message}`));
        await v.goto(url.replace('?panes=0', ''));

        const cores = await v.evaluate(() => navigator.hardwareConcurrency);

        if (cores < 3)
        {
            process.stdout.write(`skip  growing workers want 3 cores, this machine has ${cores}\n`);
            await wide.close();
            break growing;
        }
        await v.waitForFunction(() => document.body.classList.contains('tiled'));
        await pickMode(v, 'piece');
        await v.selectOption('#piece', 'belfry.gen');
        await started(v);
        await v.click('#loadpiece');
        await v.evaluate(() => window.solo.settled());
        await v.evaluate(() => window.solo.pane('present', 'videoview'));
        await play(v);
        await v.waitForTimeout(2000);

        const leader = v.workers().filter((w) => w.url().includes('videoworker')).at(-1);
        let narrowest = 160;
        /* At the most workers it may use, belfry's nine channels or a core
           fewer than there are, held up is a machine too slow, which
           shrinks. */
        const most = `drawn by ${Math.min(cores - 1, 9)} workers`;

        for (let k = 0; k < 8 && !said.at(-1)?.includes(most); k++)
        {
            await leader.evaluate(() =>
            {
                for (const t = performance.now(); performance.now() - t < 150;)
                    ;
            });
            await v.waitForTimeout(350);
            said.push(await v.textContent('#videostatus'));
            narrowest = Math.min(narrowest,
                                 await v.evaluate(() => document.getElementById('videocanvas').width));
        }

        const grew = said.some((t) => /drawn by [2-9] workers/.test(t));

        check(grew && narrowest === 160 &&
              v.workers().some((w) => w.url().endsWith('videopart.js')),
              'held up again and again, the picture adds workers and keeps its full size: ' +
              `${[...new Set(said)].join(' | ')}, narrowest ${narrowest}`);
        await wide.close();
    }

    /* This browser's own MIDI routes: a route added in the MIDI routes
       table outranks a piece's `midiin' for its MIDI channel, and is
       there again after a reload. */
    {
        const pr = await page.context().newPage();

        await pr.addInitScript(() =>
        {
            const input = { id: 'r', name: 'Route Keys', type: 'input',
                            state: 'connected', onmidimessage: null,
                            close: async () => {} };

            window.sendMidi = (b) =>
                input.onmidimessage?.({ data: new Uint8Array(b) });
            navigator.requestMIDIAccess = async () =>
                ({ inputs: new Map([['r', input]]), outputs: new Map(),
                   onstatechange: null });
        });

        const open = async () =>
        {
            await pr.goto(url);
            await started(pr);
            await pr.click('#midi');
            await pr.waitForFunction(() =>
                document.getElementById('midistatus').textContent ===
                'Route Keys');
        };
        /* A piece that takes MIDI channel 2 for its instrument; the route
           kept here sends the channel to 9 instead. */
        const routedOn = async () =>
        {
            await pickMode(pr, 'piece');
            await pr.evaluate(() => window.solo.settled());
            await pr.evaluate(() =>
            {
                document.getElementById('gen').value =
                    'tempo 120;\n' +
                    'instrument pad { dsp "organ0.dsp"; midiin = 2; };\n' +
                    'chain c { stage g gen::euclid { steps = 4; fills = 1;' +
                    ' notes = "C4"; period = 0.5 s; hold = 0.1 s; };' +
                    ' sink { instrument = pad; }; };\n';
            });
            await pr.click('#loadpiece');
            await pr.evaluate(() => window.solo.settled());
            await pr.evaluate(() => window.sendMidi([0x91, 60, 100]));

            const got = await pr.evaluate(() =>
                window.solo.routed().join(','));

            await pr.evaluate(() => window.sendMidi([0x81, 60, 0]));
            return got;
        };

        await open();
        await pr.click('#midiroutes summary');
        await pr.click('#midirouteadd');
        await pr.selectOption('[aria-label="MIDI channel of route 1"]',
                              { value: '1' });
        await pr.selectOption('[aria-label="Channel it plays of route 1"]',
                              { value: '8' });

        const first = await routedOn();

        await open();

        const kept = await pr.evaluate(() =>
            [...document.querySelectorAll('#midirouterows select')]
                .map((s) => s.value).join(' '));
        const again = await routedOn();

        await pr.click('#midiroutes summary');
        await pr.click('[aria-label="Remove route 1"]');

        const left = await pr.evaluate(() =>
            localStorage.getItem('thinksynth.midiroutes'));
        const lastGone = await pr.evaluate(() => document.activeElement?.id);

        check(first === '8 60' && kept === '1 8' && again === '8 60' &&
              left === '[]',
              'a MIDI route kept in this browser outranks the piece\'s, ' +
              'and comes back after a reload: ' +
              JSON.stringify({ first, kept, again, left }));

        /* With storage refusing to keep anything, a route still plays; and
           Remove leaves the keyboard on the route after it, or on Add
           route when none is left. */
        await pr.evaluate(() =>
        {
            Storage.prototype.setItem = () =>
            {
                throw new DOMException('full', 'QuotaExceededError');
            };
        });
        await pr.click('#midirouteadd');
        await pr.click('#midirouteadd');
        await pr.selectOption('[aria-label="MIDI channel of route 2"]',
                              { value: '2' });
        await pr.selectOption('[aria-label="Channel it plays of route 2"]',
                              { value: '9' });
        await pr.evaluate(() => window.sendMidi([0x92, 60, 100]));

        const unkept = await pr.evaluate(() =>
            window.solo.routed().join(','));

        await pr.evaluate(() => window.sendMidi([0x82, 60, 0]));
        await pr.click('[aria-label="Remove route 1"]');

        const next = await pr.evaluate(() =>
            document.activeElement?.getAttribute('aria-label'));

        await pr.close();
        check(unkept === '9 60' && lastGone === 'midirouteadd' &&
              next === 'MIDI channel of route 1',
              'a route plays where storage keeps nothing, and Remove leaves ' +
              'the keyboard in the table: ' +
              JSON.stringify({ unkept, lastGone, next }));
    }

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
                await choose(pg, '#paramchan', { value: String(channel) });

                if (value !== undefined)
                {
                    const box = pg.locator('#params .value').nth(1);

                    await box.fill(value);
                    await box.dispatchEvent('change');
                    await settle(pg);
                }

                await pg.evaluate(() => window.solo.pollChanParams());
                return pg.locator('#params .value').nth(1).inputValue();
            };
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

            check(knobSet === '0.62' && knobAfter === '0.62' &&
                  on(picked, 'ebass.dsp'),
                  'two picks in a row end on the second, and leave another ' +
                  `track's knob: ${said(picked)}, ${knobAfter}`);

            /* What else an instrument says is heard. */
            await setText(pg, picked.text.replace('dsp "rhodes.dsp";',
                                                  'dsp "rhodes.dsp"; ' +
                                                  'bar = 0.81;'));

            const written = await knob(4);

            check(written === '0.81',
                  `a value in a track's instrument is played: ${written}`);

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

    /* ---- mute and solo, from the tracks, the Channels list and Band ----
     *
     * Scratch with its bass aimed at the keys' instrument, for two chains
     * on one channel. */
    {
        const pg = await (await browser.newContext()).newPage();

        pg.on('pageerror', (e) => errors.push(e.message));
        await pg.goto(url);
        await started(pg);
        await pickMode(pg, 'piece');
        await pg.selectOption('#piece', 'scratch.gen');
        await pg.evaluate(() => window.solo.settled());

        const loaded = async (act) =>
        {
            const was = await pg.evaluate(() => window.solo.pieces());

            await act();
            await pg.waitForFunction((n) => window.solo.pieces() > n, was,
                                     { timeout: 30000 });
            await pg.evaluate(() => window.solo.settled());
        };

        await loaded(async () =>
        {
            await pg.$eval('#gen', (box) =>
            {
                box.value = box.value.replace('instrument = bass; };',
                                              'instrument = keys; };');
            });
            await pg.click('#loadpiece');
        });

        /* Everything the page shows of the mix, beside what the mirror
           says. A chain's letters: M muted, S soloed, - silent. */
        const shown = () => pg.evaluate(async () =>
        {
            const pressed = (in_) =>
                [...in_.querySelectorAll('.mix button[aria-pressed="true"]')]
                    .map((b) => b.textContent).join('');
            const chains = await window.solo.mix();

            return {
                chains: chains.map((c) => (c.muted ? 'M' : '') +
                                          (c.soloed ? 'S' : '') +
                                          (c.audible ? '' : '-')).join(),
                tracks: [...document.querySelectorAll('#tracks .track')]
                    .map((t) => pressed(t) +
                                (t.classList.contains('silent') ? '-' : ''))
                    .join(),
                rows: [...document.querySelectorAll('#channels .channel')]
                    .map(pressed).join(),
            };
        });
        const agree = async (chains, tracks, rows, what) =>
        {
            const want = JSON.stringify({ chains, tracks, rows });
            let got;

            for (let i = 0; i < 50; i++)
            {
                got = JSON.stringify(await shown());

                if (got === want)
                    break;

                await new Promise((r) => setTimeout(r, 100));
            }

            check(got === want, `${what}: ${got}`);
        };
        const press = (name) =>
            pg.click(`.mix button[aria-label="${name}"]`);
        const chip = async (chain, which) =>
        {
            await pg.locator('#composerscroll').scrollIntoViewIfNeeded();

            const at = await pg.evaluate(
                ([c, w]) => window.solo.chipOf(c, w), [chain, which]);
            const box = await pg.locator('#composerscroll').boundingBox();

            await pg.mouse.click(box.x + at.x, box.y + at.y);
        };

        /* Five channels, and none left to play on the fourth, the bass's. */
        await agree(',,,,', ',,,,', ',,,,', 'nothing muted to begin with');
        check(await pg.$$eval('#channels .channel', (rows) =>
                  rows.map((r) => r.querySelectorAll('.mix').length).join()) ===
                  '1,1,1,0,1',
              'a channel no chain plays on has no M or S');

        await press('Mute drums kick');
        await agree('M-,,,,', 'M-,,,,', 'M,,,,',
                    "a track's M silences its chain, and its Channels row " +
                    'says so');

        await chip(0, 0);
        await agree(',,,,', ',,,,', ',,,,', "the canvas's M takes it back");
        await chip(0, 0);
        await agree('M-,,,,', 'M-,,,,', 'M,,,,',
                    "and the canvas's M shows on the track and the row");

        await press('Mute channel 1');
        await agree(',,,,', ',,,,', ',,,,',
                    "the row's M takes back what the others made");
        check(await pg.evaluate(() =>
                  document.activeElement.getAttribute('aria-label')) ===
                  'Mute channel 1',
              "and the row's button keeps the focus");

        await press('Solo drums snare');
        await agree('-,S,-,-,-', '-,S,-,-,-', ',S,,,',
                    "a track's S makes the others inaudible and dims them");
        await press('Solo drums snare');
        await agree(',,,,', ',,,,', ',,,,', '...until pressed again');

        /* Channel 5 is the keys', with the bass's chain on it too. */
        await press('Mute bassline');
        await agree(',,,M-,', ',,,M-,', ',,,,',
                    'one of two chains on a channel muted: the row is not ' +
                    'pressed');
        await press('Mute channel 5');
        await agree(',,,M-,M-', ',,,M-,M-', ',,,,M',
                    "the row's M mutes both chains on its channel");

        /* An edit from a track's keys, which writes the piece. */
        const text = await pg.evaluate(() => window.solo.genText());

        await pg.locator('#tracks canvas.trackgrid').first().focus();
        await pg.waitForFunction(() => document.querySelector(
            '#tracks canvas.trackgrid').height !== 150);
        await pg.keyboard.press('Enter');
        await pg.waitForFunction((was) => window.solo.genText() !== was, text,
                                 { timeout: 15000 });
        await agree(',,,M-,M-', ',,,M-,M-', ',,,,M',
                    'a mute survives an edit to the grid');
        await loaded(() => pg.click('#loadpiece'));
        await agree(',,,M-,M-', ',,,M-,M-', ',,,,M',
                    'and a load of the edited piece');

        /* Acetate has a chain of the same name as one muted here. */
        await loaded(() => pg.selectOption('#piece', 'acetate.gen'));
        /* A mute of the new piece's own lands after any the load put
           back. */
        await pg.click('#channels .mix button >> nth=0');

        let after = [];

        for (let i = 0; i < 50 && !after[0]?.includes('M'); i++)
        {
            await new Promise((r) => setTimeout(r, 100));
            after = (await shown()).chains.split(',');
        }

        check(after.length === 8 && after[0].includes('M') &&
              !after[6].includes('M'),
              `choosing another piece clears it: ${after.join()}`);

        await pickMode(pg, 'band');
        await pg.selectOption('#piece', 'pulse.gen');
        await pg.evaluate(() => window.solo.settled());

        const kick = () => pg.evaluate(() =>
        {
            const card = document.querySelector('.player[data-chain="kick"]');
            const row = document.querySelector(
                '#channels .mix button[aria-label="Mute channel 1"]');

            return `${card?.querySelector('.rest').ariaPressed} ` +
                   `${card?.classList.contains('resting')} ` +
                   `${row?.ariaPressed}`;
        });
        const kickIs = async (want, what) =>
        {
            let got;

            for (let i = 0; i < 50; i++)
            {
                got = await kick();

                if (got === want)
                    break;

                await new Promise((r) => setTimeout(r, 100));
            }

            check(got === want, `${what}: ${got}`);
        };

        await kickIs('false false false', 'the kick plays');
        await press('Mute channel 1');
        await kickIs('true true true',
                     "the band's Rest shows a mute made elsewhere");
        await pg.click('.player[data-chain="kick"] .rest');
        await kickIs('false false false', 'and takes it back');
        await pg.click('.player[data-chain="kick"] .rest');
        await kickIs('true true true', "a Rest shows on the channel's M");

        await pg.context().close();
    }

    for (const e of errors)
        check(false, `page error: ${e}`);
}
catch (e)
{
    check(false, `threw: ${e.message.split('\n')[0]}`);
}

await browser.close();
site.closeAllConnections();
site.close();

process.stdout.write(`\n${failures === 0
                          ? 'the solo page\'s keys, knobs, parameters, ' +
                            'composer view, piano roll and instrument ' +
                            'graph still work\n'
                          : `${failures} failed\n`}`);
process.exitCode = failures;
