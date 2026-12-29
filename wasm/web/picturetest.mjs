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
 * picturetest.mjs -- the solo page's picture, in Chromium and in Firefox.
 *
 *   node picturetest.mjs [BUILD_DIR]
 *
 * The video worker behind the page: a patch and its knobs, a hidden tab, a
 * machine too slow for the full size, an output far behind, and the picture
 * drawn by several workers. Many checks time how the page answers a slow
 * machine, so nothing else heavy should run beside it.
 */

import { browser, check, errors, suite, url } from './pagesuite.mjs';

import { firefox } from 'playwright';

import { holdSynth, pickMode, play, started } from './controls.mjs';

await suite(async () =>
{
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
        /* Which in a sequence also leaves the video, a guest there. */
        await v.evaluate(() => window.solo.pane('present', 'videoview'));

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
                await v.evaluate(() => window.solo.pane('present', 'piecesource'));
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
        await v.evaluate(() => window.solo.pane('present', 'piecesource'));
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
}, 'the picture still draws');
