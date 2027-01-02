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
 * panecheck.mjs -- the pages laid out, in a browser.
 *
 *   cd wasm/web && npm ci && npx playwright install chromium
 *   node panecheck.mjs [BUILD_DIR]
 *
 * THESE TWO PAGES tiled, and nothing about tiling in general.
 * mullion's own suite is the other half: what a divider's arithmetic is,
 * what a chord does, what a drawer is for and that a split fills the box
 * it is in are claims about the tiler, made over its fixture page. When
 * one of those fails the tiler broke; when one of these fails, this
 * application did.
 *
 * So what is left here is what only these documents can say.
 *
 * That the layout moves things and changes nothing: every pane is an
 * element already in the page, every id survives, and putting the layout
 * away leaves the document it started from. The fixture makes that claim
 * too, but it is a claim about a document and these are the documents
 * that matter -- pagetest.mjs and jamtest.mjs are written against them
 * untiled, and it is this that keeps them honest.
 *
 * That a pane nobody is looking at does no work, said about the two
 * canvases that cost the most: canvasview.js stops asking for frames
 * when it is not visible and composerview.js gates on its box being
 * open, each a wasm instance drawing a picture a frame.
 *
 * And the rest of what this page does with a layout: the chrome that
 * became one strip, the popovers beside a node graph, the box the status
 * line means by "see below", the room page's own catalog, and the folded
 * frame a phone and a narrow window get, at every size.
 *
 * What it does not do is open a synth for longer than it has to.
 * pagetest.mjs is the harness for what the page plays; this one is about
 * where the page puts it.
 *
 * Exit status is the number of failures.
 */

/* Under scripts/headless.sh unless THINK_TEST_HEADLESS=0: see headless.mjs. */
import './headless.mjs';

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { chromium } from 'playwright';

import { holdSynth, pickMode, play, stop, started } from './controls.mjs';
import { serve } from './serve.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const top = path.join(here, '..', '..');
const build = path.resolve(process.argv[2] ?? path.join(top, 'build-web'));

/* Wide enough for the tiler's own threshold, and narrow enough to be
   under it. panes.js asks for 60em and a pointer that is not a finger. */
const WIDE = { width: 1600, height: 900 };
const PHONE = { width: 390, height: 844 };
const SIDEWAYS = { width: 844, height: 390 };
const NARROW = { width: 560, height: 900 };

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
    process.stdout.write(`panecheck: no site in ${build}; build it first ` +
                         '-- see wasm/web/CMakeLists.txt.\n');
    process.exit(1);
}

const site = await serve(build, 0, '127.0.0.1', null);
const base = `http://127.0.0.1:${site.address().port}/index.html`;
const errors = [];

const browser = await chromium.launch(
    { args: ['--autoplay-policy=no-user-gesture-required'] });

/* What the document is, pane by pane: where each one sits among its
   siblings, what is in it, and how it is folded. Taken with the tiler off
   and taken again after it has been on, because "it puts the document
   back" is a claim about exactly this. */
const photograph = () => page.evaluate(() =>
    window.solo.panes().map((id) =>
    {
        const el = document.getElementById(id);
        const kids = [...el.parentElement.children];

        return [id, kids.indexOf(el), el.parentElement.tagName,
                [...el.querySelectorAll('[id]')].map((n) => n.id).join(' '),
                el.tagName === 'DETAILS' ? el.open : null];
    }));

/* Onto the stage as a person gets there: a view of the mode by its tab,
   anything else from the View menu. */
const view = async (on, id) =>
{
    const tab = on.locator(`.frameviews label:has([value="${id}"])`);

    if (await tab.isVisible())
        return tab.click();

    await openMenu(on);
    await on.click(`#panereopen-${id}`);
};

/* The View menu, or folded the header's. */
const openMenu = async (on) => on.click(
    await on.isVisible('#menubutton') ? '#menubutton'
        : '#panesmenu summary');

/* An area shown or hidden: folded by its button, else by its check in the
   View menu. */
const area = async (on, id) =>
{
    if (await on.isVisible('.framefolds'))
        return on.click(`#framefold-${id}`);

    await on.click('#panesmenu summary');
    await on.click(`#frameshow-${id}`);
    await on.keyboard.press('Escape');
};

let page = null;

try
{
    page = await browser.newPage({ viewport: NARROW });

    page.on('pageerror', (e) => errors.push(e.message));
    page.on('console', (m) =>
    {
        if (m.type() === 'error')
            errors.push(m.text());
    });

    /* Refused by hand, in a window that would otherwise be framed: the page
       is the document, which is what `?panes=0' is for and what every other
       harness here runs against. A narrow one too. */
    for (const viewport of [WIDE, NARROW])
    {
        await page.setViewportSize(viewport);
        await page.goto(`${base}?panes=0`);
        await page.waitForFunction(
            () => document.getElementById('range').textContent !== '');

        check(await page.evaluate(
                  () => !document.body.classList.contains('tiled') &&
                        document.getElementById('panes').children.length
                            === 0),
              `a window ${viewport.width} wide with ?panes=0 is the document`);
    }

    /* Patch mode, for what follows: a mode with a graph in it. */
    await pickMode(page, 'patch');

    /* And the verbs a frame has, asked of a page that is the document: asking
       anyway is quiet rather than an error -- whatever calls them does not
       know which it is on. */
    check(await page.evaluate(() =>
          {
              try
              {
                  window.solo.pane('present', 'detail');
                  window.solo.pane('dismiss', 'devices');

                  return window.solo.layout() === null &&
                         document.getElementById('detail').isConnected &&
                         document.getElementById('panes').children.length
                             === 0;
              }
              catch
              {
                  return false;
              }
          }),
          'and raising or dismissing a pane there is quiet, not an error');

    const before = await photograph();

    check(before.length > 0, `${before.length} panes in the catalog`);

    /* ---- framed, and across the fold ---- */

    await page.setViewportSize(WIDE);
    await page.goto(base);
    await page.waitForFunction(
        () => document.body.classList.contains('tiled'));
    await pickMode(page, 'patch');

    const adopted = () => page.evaluate(() =>
        window.solo.panes().map((id) =>
        {
            const el = document.getElementById(id);

            return [id, el.closest('#panes .pane')?.id ?? null,
                    [...el.querySelectorAll('[id]')].map((n) => n.id)
                        .join(' '),
                    el.tagName === 'DETAILS'
                        ? [el.open,
                           el.querySelector(':scope > summary').hidden]
                        : null];
        }));
    const wide = await adopted();

    check(wide.every(([id, host]) => host === `pane-${id}`),
          'every pane is in the frame, in a pane of its own');
    /* Every id survives, which is the promise that lets every other
       harness here -- and every module the page hands an element to -- go
       on asking for them by name. */
    check(wide.every(([, , ids], i) => ids === before[i][3]),
          'and every id inside them is where it was');

    const folds = wide.filter(([, , , d]) => d !== null);

    check(folds.length > 0 && folds.every(([, , , d]) => d[0] && d[1]),
          `the ${folds.length} boxes that fold are open with their ` +
          'summary hidden -- the frame says what is in view');

    /* The one thing the frame must not do to the document. */
    check(await page.evaluate(
              () => document.querySelectorAll('#keys .white').length) > 0,
          'the keys are drawn in their pane');

    await page.setViewportSize(NARROW);
    await page.waitForFunction(
        () => document.body.classList.contains('folded'));

    check(JSON.stringify(await adopted()) === JSON.stringify(wide),
          'a window made narrow folds, with every pane and id where it was');

    await page.setViewportSize(WIDE);
    await page.waitForFunction(
        () => !document.body.classList.contains('folded'));

    /* ---- the mode is availability, not the layout ---- */

    /* Back over the threshold, and from here on this harness is about
       this page rather than about the tiler: what a divider's arithmetic
       is, what a chord does and what a drawer is for are mullion's own
       suite's, and none of them needed a synth to say. */
    await page.setViewportSize(WIDE);
    await page.waitForFunction(
        () => document.body.classList.contains('tiled'));

    /* What a mode has: on the screen, a tab or a fold away, or in the View
       menu. */
    const inMode = () => page.evaluate(() =>
        window.solo.panes().filter(
            (id) => document.getElementById(`pane-${id}`)
                            .checkVisibility() ||
                    document.getElementById(`panereopen-${id}`) !== null ||
                    document.querySelector(
                        `.frameviews [value="${id}"]`) !== null ||
                    document.getElementById(`framestrip-${id}`)
                            ?.checkVisibility() === true));

    const patching = await inMode();

    await pickMode(page, 'piece');
    await page.waitForFunction(
        () => document.getElementById('pane-composerview').checkVisibility());

    const piecing = await inMode();

    check(!patching.includes('roll') && piecing.includes('roll') &&
          patching.includes('patchsource') &&
          !piecing.includes('patchsource'),
          'a mode switch takes its panes away and puts the other mode\'s ' +
          `in: ${patching.length} panes to ${piecing.length}`);

    await pickMode(page, 'patch');
    await page.waitForFunction(
        () => !document.getElementById('pane-composerview').checkVisibility());

    check(JSON.stringify(await inMode()) === JSON.stringify(patching),
          'and switching back puts the first mode\'s panes where they were');

    /* ---- a pane nobody is looking at ---- */

    /* The frame loop, which is what hiding is for on a page with canvases
       in it: in patch mode neither the piece's picture nor its tracks
       should be asking the mirror for anything. */
    await started(page);

    /* ---- and the chrome, which is one strip ---- */

    /* Every line across the top is a line the layout does not get, so
       what is up there has to be earning it. A synth is started once and
       the button that did it cannot do anything else; a piece's
       description belongs to the mode that has pieces in it. */
    /* What stands above the layout and costs it height. By the box and
       not by `hidden', since the overlay the popovers live in is a body
       child of no size and is not a line of anything. */
    const strip = () => page.evaluate(() =>
        [...document.querySelectorAll('body > *')]
            .filter((el) => el.id !== 'panes' && el.checkVisibility() &&
                            el.getBoundingClientRect().height > 0)
            .map((el) => el.id || el.tagName.toLowerCase()));

    check(await page.evaluate(
              () => !document.getElementById('retry').checkVisibility()),
          'nothing offers to try again once the synth has loaded');

    check(JSON.stringify(await strip()) === JSON.stringify(['chrome']),
          `and patch mode's chrome is the one strip: ${
              (await strip()).join(', ')}`);

    const quiet = await page.evaluate(() => window.solo.drawing());

    check(!quiet.composer && !quiet.seq,
          'the piece\'s picture and its tracks ask for no frames in ' +
          'patch mode');

    await pickMode(page, 'piece');
    await page.selectOption('#piece', 'scratch.gen');
    await page.evaluate(() => window.solo.settled());

    /* A piece with a grid opens on its rings, with the canvas and the
       sequencer other views of the stage: one picture is drawn, not two. */
    await page.waitForFunction(
        () => document.getElementById('pane-ringsview').checkVisibility());

    const withGrid = await page.evaluate(() => window.solo.drawing());

    check(!withGrid.composer && !withGrid.seq,
          'a piece with a grid opens on its rings, and nothing behind them ' +
          'is drawn');

    await view(page, 'composerview');
    await page.waitForFunction(() => window.solo.drawing().composer,
                               null, { timeout: 60000 });

    check(!await page.evaluate(() => window.solo.drawing().seq),
          'the piece\'s picture asks for frames when its pane is in front, ' +
          'and the tracks behind it do not');

    await view(page, 'seqview');
    await page.waitForFunction(() => window.solo.drawing().seq,
                               null, { timeout: 60000 });

    check(!await page.evaluate(() => window.solo.drawing().composer),
          'and raising the tracks turns the picture off');

    await view(page, 'composerview');
    await page.waitForFunction(() => window.solo.drawing().composer,
                               null, { timeout: 60000 });

    /* ---- two canvases, one stage ---- */

    /* Which is the whole of the performance argument for one stage. Both of
       these are a wasm instance drawing a frame a frame: stacked, one of
       them stops, and the page pays for one picture rather than two. */
    await view(page, 'nodeview');
    await page.waitForFunction(() => window.solo.drawing().nodes,
                               null, { timeout: 60000 });

    const stacked = await page.evaluate(() => window.solo.drawing());

    check(!stacked.composer && stacked.nodes,
          'the graph raised over the piece\'s picture leaves one of them ' +
          'drawing, not two');

    check(await page.evaluate(() =>
              document.getElementById('pane-composerview').parentElement ===
              document.getElementById('pane-nodeview').parentElement),
          'and they are two views of one stage');

    await page.click('.frameback');
    await page.waitForFunction(() => window.solo.drawing().composer,
                               null, { timeout: 60000 });

    const swapped = await page.evaluate(() => window.solo.drawing());

    check(swapped.composer && !swapped.nodes,
          'and Back turns the graph off and the picture on');

    /* ---- and the tracks in the mode they are for ---- */

    /* A sequence is a pane of its own in a layout of its own, so the
     * pane is up the moment the mode switches and onShow says so.
     *
     * Which is where it went wrong. Every other caller asks the page
     * whether it is composing -- a sequence and a piece are the same
     * scheduler, and the tracks are for both -- and this one asked
     * whether the mode was `piece'. It is not, in the mode the tracks
     * exist for, so showing the pane turned them off and the grids
     * stopped redrawing under the pointer. Piece mode above cannot see
     * it: there the two answers agree.
     */
    await pickMode(page, 'seq');
    await page.waitForFunction(() => window.solo.tracks().length > 0,
                               null, { timeout: 60000 });

    check(await page.evaluate(() => window.solo.drawing().seq),
          'and the tracks draw in the mode they are for, not only in ' +
          'piece mode');

    /* Put away and raised again, which is the call the mode switch does
       not make: pickMode turns the tracks on itself after the layout has
       settled, so it papered over the callback being wrong. Putting
       another view up and this one back is onShow and nothing else. */
    await page.evaluate(() => window.solo.pane('present', 'piecesource'));
    await page.waitForFunction(() => !window.solo.drawing().seq,
                               null, { timeout: 30000 });

    await page.evaluate(() => window.solo.pane('present', 'seqview'));

    check(await page.evaluate(async () =>
          {
              await new Promise((go) => requestAnimationFrame(go));

              return window.solo.drawing().seq;
          }),
          'and a sequence pane put away and raised again goes back to ' +
          'drawing');

    await pickMode(page, 'piece');
    await page.waitForFunction(() => window.solo.drawing().composer,
                               null, { timeout: 60000 });

    /* ---- the popovers ---- */

    /* Beside the box that asked for it and inside the window, which is
       the part that is new: a popover is placed in page coordinates
       beside a canvas, and a pane can be narrower than the popover's own
       maximum width. Off the right edge of a 60em document was rare; off
       the right edge of a 400-pixel pane is every time.
     *
     * And out of the pane it belongs beside, into the frame's overlay:
     * a pane is a box that scrolls, and a popover inside one is clipped
     * by it. */
    await page.selectOption('#piece', 'colony.gen');
    await page.waitForSelector('#composerpaint:not([hidden])',
                               { timeout: 60000 });
    await page.evaluate(() => window.solo.pane('present', 'composerview'));
    await page.waitForFunction(() => window.solo.drawing().composer,
                               null, { timeout: 30000 });

    check(await page.evaluate(() =>
              document.getElementById('composerparams').parentElement
                      .className === 'paneoverlay'),
          'a popover lives over the layout, not in the pane it points at');

    /* Once the piece is in and the handle stays put: a canvas just opened is
       fitted to its pane with its first frame. */
    await page.evaluate(() => window.solo.settled());

    const places = async () => ({
        canvas: await page.$eval('#composer', (c) =>
        {
            const r = c.getBoundingClientRect();

            return { x: r.x, y: r.y };
        }),
        handle: await page.evaluate(() => window.solo.handleOf(0, 0)),
    });
    let now = await places(), was;

    do
    {
        was = now;
        await page.waitForTimeout(300);
        now = await places();
    }
    while (JSON.stringify(now) !== JSON.stringify(was));

    const { canvas, handle } = now;

    if (handle.x < 0)
        check(false, 'the first stage has no params handle');
    else
    {
        await page.mouse.click(canvas.x + handle.x, canvas.y + handle.y);
        await page.waitForFunction(
            () => !document.getElementById('composerparams').hidden,
            null, { timeout: 15000 });

        const where = await page.evaluate(() =>
        {
            const r = document.getElementById('composerparams')
                              .getBoundingClientRect();

            return { left: r.left, right: r.right, top: r.top,
                     bottom: r.bottom, w: innerWidth, h: innerHeight };
        });

        check(where.left >= 0 && where.top >= 0 &&
              where.right <= where.w && where.bottom <= where.h,
              'and is inside the window, edge to edge: ' +
              `${Math.round(where.left)}-${Math.round(where.right)} ` +
              `of ${where.w}`);

        await page.mouse.click(canvas.x + 4, canvas.y + 4);
    }

    /* And the clamp with something to clamp: the node canvas is wider
       than any pane and scrolls, so a port can be put against the right
       edge of the window and right-clicked there. Beside the pointer
       would put the menu off the window; it does not go off the window. */
    await pickMode(page, 'patch');
    await page.waitForFunction(() => window.solo.node()?.boxes > 0,
                               null, { timeout: 60000 });
    /* The stage out to the window's edge. */
    await area(page, 'side');
    await page.waitForTimeout(300);

    const port = await page.evaluate(() =>
    {
        const scroller = document.getElementById('nodescroll');
        const canvas = document.getElementById('nodecanvas');
        const node = window.solo.node();

        for (let i = 0; i < node.boxes; i++)
        {
            const box = node.box(i);
            const out = box.ports.find((p) => !p.isInput);

            if (out === undefined)
                continue;

            /* Scrolled so that this port sits a few pixels in from the
               right of the view, which here is the right of the window. */
            const want = out.x - (scroller.clientWidth - 10);

            if (want <= 0 ||
                want > scroller.scrollWidth - scroller.clientWidth)
                continue;

            scroller.scrollLeft = want;

            const r = canvas.getBoundingClientRect();

            return { name: box.name, port: out.name,
                     x: r.x + out.x, y: r.y + out.y, w: innerWidth };
        }

        return null;
    });

    if (port === null)
        check(false, 'no port in the patch can be put against the edge');
    else
    {
        await page.mouse.click(port.x, port.y, { button: 'right' });
        await page.waitForFunction(
            () => !document.getElementById('nodemenu').hidden,
            null, { timeout: 15000 }).catch(() => {});

        const menu = await page.evaluate(() =>
        {
            const m = document.getElementById('nodemenu');
            const r = m.getBoundingClientRect();

            return { up: !m.hidden, left: r.left, right: r.right,
                     w: innerWidth, into: m.contains(document.activeElement) };
        });

        check(menu.up && menu.right <= menu.w && menu.left < port.x,
              `a menu asked for at ${Math.round(port.x)} of ${port.w} -- ` +
              `${port.name}.${port.port}, against the right of the window ` +
              `-- is held inside it: ` +
              `${Math.round(menu.left)}-${Math.round(menu.right)}`);

        await page.keyboard.press('Escape');

        const back = await page.evaluate(() => ({
            shut: document.getElementById('nodemenu').hidden,
            on: document.activeElement?.id }));

        check(menu.into && back.shut && back.on === 'nodecanvas',
              'and it takes the focus, and Escape shuts it and gives the ' +
              `focus back to the canvas: ${menu.into} ${JSON.stringify(back)}`);

        await page.mouse.click(port.x - 200, port.y);
    }

    await area(page, 'side');

    /* ---- and hiding what is beside it ---- */

    await area(page, 'foot');

    const hid = await page.evaluate(() =>
        ['nodeview', 'paramview', 'keyboard'].map(
            (id) => document.getElementById(id).checkVisibility()).join());

    await area(page, 'foot');

    check(hid === 'true,true,false' && await page.isVisible('#keyboard'),
          `hiding the keys leaves the view and the instrument up: ${hid}`);

    /* ---- and the box a message points at ---- */

    /* "See below" is a document's sentence: the box is under the message
     * and opening its fold is the whole of it. Tiled, the fold is open
     * already and held that way, and what is between the message and the
     * box is that the stage is showing something else. A page that says
     * see below and shows nothing is worse than one that says nothing.
     *
     * And it does not take the focus doing it: the .dsp that did not
     * parse is read by whoever was editing it, and the box is put beside
     * their text rather than over it.
     */
    await page.evaluate(() => document.activeElement.blur());
    await view(page, 'patchsource');
    await page.waitForTimeout(150);

    await page.click('#dsp');
    await page.evaluate(() =>
    {
        /* Pressed rather than clicked, so that what the focus does next
           is the layout's doing and not the pointer's. */
        document.getElementById('dsp').value = 'this is not a patch {';
        document.getElementById('load').click();
    });
    await page.evaluate(() => window.solo.settled());
    await page.waitForTimeout(250);

    check(await page.evaluate(() =>
              document.getElementById('pane-detail').checkVisibility() &&
              document.getElementById('pane-patchsource')
                      .checkVisibility()),
          'a .dsp that did not parse raises the box the status line ' +
          'points at, and not over the source it came from');

    const complaint = await page.textContent('#status');

    check(/^That \.dsp did not parse: line 1, col \d+: /.test(complaint),
          `and the status line says where: ${complaint}`);

    check(await page.evaluate(
              () => document.activeElement.closest('#dsp') !== null),
          'and leaves the caret where the reader left it');

    /* ---- the keys, on a laptop ---- */

    for (const viewport of [{ width: 1366, height: 768 },
                            { width: 1280, height: 720 }])
    {
        const lap = await (await browser.newContext({ viewport })).newPage();

        lap.on('pageerror', (e) => errors.push(`laptop: ${e.message}`));
        await lap.goto(base);
        await lap.waitForFunction(() => window.solo?.settled !== undefined);
        await started(lap);
        await lap.waitForFunction(
            () => !('unstarted' in document.body.dataset), null,
            { timeout: 60000 });

        /* The part of the keys' height that can be seen and pressed. */
        const seen = () => lap.evaluate(() =>
        {
            const keys = document.getElementById('keys');
            const r = keys.getBoundingClientRect();
            let n = 0;

            for (let y = Math.ceil(r.top) + 1; y < r.bottom - 1; y++)
                if (keys.contains(document.elementFromPoint(
                    r.left + r.width / 2 + 3, y)))
                    n++;

            return { tall: Math.round(r.height), all: n >= r.height - 4 };
        });
        const cut = [];

        for (const mode of ['seq', 'band', 'piece', 'patch', 'grow'])
        {
            await pickMode(lap, mode);
            await lap.evaluate(() => window.solo.settled());

            for (const devices of [false, true])
            {
                if (devices)
                    await lap.click('#showdevices');

                await lap.waitForTimeout(100);

                const at = await seen();
                const midi = await lap.isVisible('#midi');

                if (!at.all || at.tall < 90 || midi !== devices)
                    cut.push(`${mode} ${JSON.stringify({ devices, midi,
                                                          ...at })}`);

                /* Shut again: Grow is the patch's own view, and a view
                   leaves the drawer up. */
                if (devices)
                    await lap.click('#showdevices');
            }
        }

        check(cut.length === 0,
              `at ${viewport.width}x${viewport.height} every mode shows the ` +
              `keys whole, and Devices opens clear of them: ${cut.join(', ')}`);
        await lap.context().close();
    }

    /* ---- the View menu's names ---- */

    /* The header's lines put the button somewhere else in each mode, and
       in a piece near the window's edge. */
    for (const mode of ['seq', 'band', 'piece', 'patch'])
    {
        const many = await browser.newPage({ viewport: { width: 1366,
                                                         height: 768 } });

        await many.goto(base);
        await many.waitForFunction(
            () => document.body.classList.contains('tiled'));
        await pickMode(many, mode);
        await started(many);
        await many.evaluate(() => window.solo.settled());

        if (mode === 'piece')
        {
            /* A short description, which leaves View far to the right. */
            await many.selectOption('#piece', 'scratch.gen');
            await many.evaluate(() => window.solo.settled());
            /* Playing, the clock is short too. */
            await play(many);
            await many.waitForTimeout(500);
        }

        await many.click('#panesmenu summary');
        /* The box is moved on `toggle', which comes a task later. */
        await many.waitForTimeout(200);

        const names = await many.$$eval('#closedpanes .paneclosed', (all) =>
            all.map((b) =>
            {
                const r = b.getBoundingClientRect();

                return [b.textContent, b.scrollWidth <= b.clientWidth + 1 &&
                        r.left >= 0 && r.right <= innerWidth &&
                        r.bottom <= innerHeight];
            }));

        check(names.length > 0 && names.every(([name, whole]) =>
              name !== '' && whole),
              `in ${mode} mode what the View menu offers is named whole, ` +
              `inside the window: ${JSON.stringify(names)}`);
        await many.close();
    }

    /* ---- the borders, and what is kept of them ---- */

    {
        const kept = await browser.newPage({ viewport: WIDE });

        kept.on('pageerror', (e) => errors.push(`kept: ${e.message}`));
        await kept.goto(base);
        await kept.evaluate(() =>
        {
            localStorage.setItem('thinksynth:panes:solo:seq', '{}');
            localStorage.setItem('panes:solo:piece', '{}');
            localStorage.setItem('thinksynth:panes:touch:patch', '{}');
            localStorage.setItem('thinksynth:panes:touch-sideways:seq', '{}');
            localStorage.setItem('thinksynth:panes:jam:room', '{}');
        });
        await kept.reload();
        await kept.waitForFunction(
            () => document.body.classList.contains('tiled'));
        await pickMode(kept, 'piece');

        const layouts = await kept.evaluate(() =>
            Object.keys(localStorage).filter((k) => k.includes('panes:')));

        check(layouts.join() === 'thinksynth:panes:jam:room',
              'the tiled solo layouts, desktop and phone, are dropped, and ' +
              'the room\'s left: ' +
              layouts.join(' '));

        const sizes = () => kept.evaluate(() =>
            ['rail', 'side', 'foot'].map((id) =>
            {
                const r = document.getElementById(`frame-${id}`)
                                  .getBoundingClientRect();

                return Math.round(id === 'foot' ? r.height : r.width);
            }).join());
        const borders = await kept.$$eval('#panes [role="separator"]',
            (all) => all.filter((e) => e.checkVisibility() && e.tabIndex === 0)
                        .map((e) => e.getAttribute('aria-label')).join(', '));
        const first = await sizes();

        await kept.focus('#framesep-rail');
        await kept.keyboard.press('ArrowRight');
        await kept.focus('#framesep-foot');
        await kept.keyboard.press('ArrowUp');
        await area(kept, 'side');

        const moved = await sizes();

        await kept.reload();
        await kept.waitForFunction(
            () => document.body.classList.contains('tiled'));
        await pickMode(kept, 'piece');

        const again = await sizes();

        check(borders === 'Channels width, Instrument width, Keys height' &&
              first === '260,340,170' && moved === '276,0,186' &&
              again === moved,
              'the borders are named and move by the keyboard, and a ' +
              `reload keeps them: ${borders}; ${first}, ${moved}, ${again}`);

        await kept.click('#panesmenu summary');
        await kept.click('#panesreset');
        check(await sizes() === first,
              `Reset layout puts them back: ${await sizes()}`);

        await kept.close();
    }

    /* ---- nothing done to the frame touches the music ---- */

    /* Over what the frame's own table offers each mode, so that a view or
       a strip added there is held to this too. Every act has to change what
       is on the screen, and none may send the engine anything that loads,
       stops or silences, or lose what is in a box or the grown list. */
    for (const [shape, opened] of [
        ['wide', { viewport: WIDE }],
        ['folded', { viewport: PHONE, hasTouch: true, isMobile: true }]])
    {
        const folded = shape === 'folded';
        const context = await browser.newContext(opened);
        const still = await context.newPage();

        still.on('pageerror', (e) => errors.push(`still: ${e.message}`));
        await still.addInitScript(() =>
        {
            const post = MessagePort.prototype.postMessage;

            window.sent = [];
            MessagePort.prototype.postMessage = function (m, ...rest)
            {
                if (/^(load|piece|piecefile|instrument|patch|patchforget|chanarg|transport|begin|batch|at|off|alloff|midioff|mute|solo)$/
                    .test(m?.type))
                    window.sent.push(m.type);

                return post.call(this, m, ...rest);
            };
        });
        await still.goto(base);
        await still.waitForFunction(
            () => document.body.classList.contains('tiled'));
        await started(still);

        const settled = () =>
            still.evaluate(() => window.solo.settled());
        const offers = () =>
            still.evaluate(() => window.solo.pane('offers'));
        const screen = () => still.evaluate(() => JSON.stringify([
            window.solo.panes().filter(
                (id) => document.getElementById(id).checkVisibility()),
            [...document.querySelectorAll(
                '.framestage, .framearea, .framedrawer')].map(
                (e) => `${e.offsetWidth}x${e.offsetHeight}`)]));
        const state = () => still.evaluate(() => JSON.stringify({
            sent: window.sent,
            pieces: window.solo.pieces(),
            gen: document.getElementById('gen').value,
            dsp: document.getElementById('dsp').value,
            play: document.getElementById('play').textContent,
            grown: [...document.querySelectorAll('#growlist li')].map(
                (li) => `${li.className} ${li.textContent}`) }));
        const tab = (id) =>
            still.click(`.frameviews label:has([value="${id}"])`);
        const changed = [];
        let count = 0;

        const passes = (await offers()).modes;
        const size = folded ? PHONE : WIDE;

        passes.push('patch, with a grown list',
                    'patch, come back to with a grown list');

        for (const pass of passes)
        {
            const mode = pass.split(',')[0];
            const grown = pass === 'patch, with a grown list';

            /* Left on its graph and come back to: a list, and no growing
               going on. */
            if (pass === 'patch, come back to with a grown list')
            {
                await tab('nodeview');
                await pickMode(still, 'seq');
                await settled();
            }

            await pickMode(still, mode);
            await settled();

            if (mode === 'piece')
            {
                /* One with a grid, so that Steps is offered. */
                /* Folded it is in the shut menu. */
                await still.selectOption('#piece', 'scratch.gen',
                                         { force: true });
                await settled();
            }

            if (grown)
            {
                await tab('growview');
                await still.click('#growstep');
                /* The row it adds is loaded before the button is back. */
                await still.waitForFunction(() =>
                    !document.getElementById('growstep').disabled);
                await settled();
            }

            if (mode !== 'patch')
                await play(still);

            /* An edit nobody has loaded. */
            await still.evaluate((box) =>
            {
                document.getElementById(box).value += '\n# kept';
            }, mode === 'patch' ? 'dsp' : 'gen');
            await settled();

            const offer = await offers();
            const acts = [];

            if (offer.views.length > 1)
            {
                const at = offer.views.indexOf(await still.$eval(
                    '.frameviews input:checked', (r) => r.value));

                for (let i = 1; i <= offer.views.length; i++)
                {
                    const id = offer.views[(at + i) % offer.views.length];

                    acts.push([`the ${id} view`, () => tab(id)]);
                }
            }

            for (const id of offer.guests)
                acts.push([`${id} as a guest`, () => view(still, id)],
                          [`back from ${id}`,
                           () => still.click('.frameback')]);

            acts.push([`${offer.guests[0]} again`,
                       () => view(still, offer.guests[0])],
                      ['Escape', () => still.keyboard.press('Escape')]);

            for (const id of offer.strips)
                acts.push(
                    [`${id} opened`, async () =>
                     {
                         if (folded)
                         {
                             await openMenu(still);
                             await still.click(`#frameshow-${id}`);
                         }
                         else
                             await still.click(`#framestrip-${id}`);
                     }],
                    [`${id} folded`,
                     () => still.click(`#framestrip-${id}`)]);

            if (folded)
            {
                /* Each button of the row, and the sheet's handle while it
                   is up. */
                for (const id of offer.areas)
                {
                    acts.push([`${id} opened`, () => area(still, id)]);

                    if (id !== 'foot')
                        acts.push([`${id} sized`, async () =>
                        {
                            await still.focus('#framesep-sheet');
                            await still.keyboard.press('ArrowDown');
                        }]);

                    acts.push([`${id} closed`, () => area(still, id)]);
                }

                acts.push(['devices opened', async () =>
                          {
                              await openMenu(still);
                              await still.click('#panereopen-devices');
                          }],
                          ['devices closed',
                           () => still.click('#frame-devices ' +
                                             '.framedrawerclose')]);

                /* Something for Reset to put back. */
                acts.push(offer.areas.includes('side')
                    ? ['the sheet up', () => area(still, 'side')]
                    : ['the text up', () => tab('patchsource')]);
            }
            else
            {
                for (const what of ['opened', 'closed'])
                    acts.push([`devices ${what}`,
                               () => still.click('#showdevices')]);

                for (const id of offer.areas)
                    acts.push([`${id} hidden`, () => area(still, id)],
                              [`${id} shown`, () => area(still, id)],
                              [`${id} sized`, async () =>
                              {
                                  await still.focus(`#framesep-${id}`);
                                  await still.keyboard.press(
                                      id === 'foot' ? 'ArrowUp'
                                                    : 'ArrowLeft');
                              }]);
            }

            acts.push(['Reset layout', async () =>
                      {
                          await openMenu(still);
                          await still.click(folded ? '#menureset'
                                                   : '#panesreset');
                      }],
                      ['the window across the fold',
                       () => still.setViewportSize(folded ? WIDE : NARROW)],
                      ['and back', () => still.setViewportSize(size)],
                      ['a phone turned',
                       () => still.setViewportSize(folded ? SIDEWAYS
                                                          : PHONE)],
                      ['and upright again',
                       () => still.setViewportSize(size)]);

            await still.evaluate(() => { window.sent = []; });

            let was = await state();

            for (const [what, act] of acts)
            {
                const before = await screen();

                await act();

                /* A change of width is heard a task later. */
                if (/window|back|phone|upright/.test(what))
                    await still.waitForTimeout(200);

                await settled();
                count++;

                if (await screen() === before)
                    changed.push(`${pass}: ${what} changed nothing`);

                const now = await state();

                const a = JSON.parse(was);
                const b = JSON.parse(now);
                /* The first visit to Grow begins a list, losing none. */
                const lost = Object.keys(a).filter(
                    (k) => (k !== 'grown' || a.grown.length > 0) &&
                           JSON.stringify(a[k]) !== JSON.stringify(b[k]))
                    .map((k) => k === 'sent' ? `sent ${b.sent}` : k);

                if (lost.length > 0)
                    changed.push(`${pass}: ${what}: ${lost}`);

                was = now;
            }

            /* Whatever is on the stage is still there across the fold, or
               beside it where the wide window has it there. */
            const stage = (id) => still.evaluate((id) =>
            {
                const up = window.solo.pane('layout').stage;

                return !up.includes(id) && document.getElementById(id)
                    .closest('.framearea')?.checkVisibility()
                    ? `${id} beside` : up.join();
            }, id);

            for (const id of [...(offer.views.length > 1 ? offer.views : []),
                              ...offer.guests])
            {
                await view(still, id);

                const at = [await stage(id)];

                for (const to of [folded ? WIDE : NARROW, size])
                {
                    await still.setViewportSize(to);
                    await still.waitForTimeout(200);
                    await settled();
                    at.push(await stage(id));
                }

                if (!at[0].split(',').includes(id) || at[2] !== at[0] ||
                    ![at[0], `${id} beside`].includes(at[1]))
                    changed.push(`${pass}: ${id} across the fold: ${
                        at.join(' then ')}`);
            }

            if (await still.isVisible('.frameback'))
                await still.click('.frameback');

            if (mode !== 'patch')
                await stop(still);
        }

        check(changed.length === 0,
              `${shape}: ${count} views, guests, folds, borders and widths, ` +
              'in every mode: each changes the screen, and none loads, ' +
              'stops or silences anything or loses a thing, and the fold ' +
              'leaves the stage as it was: ' +
              changed.join('; '));
        await context.close();
    }

    /* ---- the mode tabs, while the synth loads ---- */

    /* Anybody may press one meanwhile, and a press on a tab that moves
       from under it is lost. */
    for (const width of [1366, 1700])
    {
        const early = await browser.newPage({ viewport: { width,
                                                          height: 900 } });
        const letGo = await holdSynth(early);

        early.on('pageerror', (e) => errors.push(`early: ${e.message}`));
        await early.goto(base);
        await early.waitForFunction(
            () => document.body.classList.contains('tiled'));

        const tabs = () => early.$eval('#modes', (m) =>
        {
            const { x, y, width: w } = m.getBoundingClientRect();

            return [x, y, w].map(Math.round).join();
        });
        const loading = await tabs();

        letGo();
        await started(early);
        await early.evaluate(() => window.solo.settled());

        const loaded = await tabs();

        check(loading === loaded,
              `at ${width} wide the mode tabs stay put as the synth loads: ` +
              `${loading} then ${loaded}`);
        await early.close();
    }

    /* ---- the tracks, loaded behind another view ---- */

    /* The pane is built from the `piece' message a load sends once. Made
       only when its pane was first in front, the view missed it if the
       load came first, and raising it showed an empty pane. */
    const behind = await browser.newPage({ viewport: WIDE });

    behind.on('pageerror', (e) => errors.push(`behind: ${e.message}`));

    await behind.goto(base);
    await behind.waitForFunction(
        () => document.body.classList.contains('tiled'));
    await pickMode(behind, 'piece');
    await behind.selectOption('#piece', 'scratch.gen');
    await started(behind);
    await behind.evaluate(() => window.solo.settled());
    await view(behind, 'seqview');

    check(await behind.evaluate(() => window.solo.tracks().length) > 0,
          'a piece loaded with the tracks out of sight has its tracks ' +
          'when they are raised');

    /* ---- the lane, to the Session view ---- */

    /* The page focuses the cell as soon as it has asked for the view, so
       the view has to be up by then. */
    await behind.bringToFront();
    await view(behind, 'composerview');
    await behind.selectOption('#piece', 'mirrorball.gen');
    await behind.evaluate(() => window.solo.settled());
    /* Asked of the mirror, so there is nothing until the canvas is drawn. */
    let cells;

    for (let i = 0; i < 300 && !(cells?.length > 1); i++)
    {
        await behind.waitForTimeout(100);
        cells = await behind.evaluate(
            async () => (await window.solo.lane())?.cells);
    }

    const cell = cells[1][2];
    const at = await behind.$eval('#composerscroll', (d) =>
    {
        const r = d.getBoundingClientRect();

        return { x: r.x, y: r.y };
    });

    await behind.mouse.click(at.x + cell.x, at.y + cell.y);
    await behind.waitForTimeout(200);

    const landed = await behind.evaluate(() =>
        [document.getElementById('sessiongrid')
             .contains(document.activeElement),
         document.querySelector('.frameviews input:checked').value,
         document.activeElement.dataset.r, document.activeElement.dataset.c]);

    check(JSON.stringify(landed) === '[true,"sessionview","3","2"]',
          'a level pressed on the lane brings up Session with the focus on ' +
          `its cell: ${JSON.stringify(landed)}`);

    /* ---- the guests, in the header ---- */

    await behind.click('#panesmenu summary');

    const listed = await behind.$$eval('#closedpanes .paneclosed',
        (all) => all.map((b) => b.textContent));

    await behind.click('#panereopen-detail');

    check(listed.includes('Debug') && listed.includes('Sample packs') &&
          !listed.some((n) => ['The piece', 'Sequencer', 'Session', 'Video',
                               'Piece source (.gen)'].includes(n)) &&
          await behind.$eval('#panesmenu', (m) => !m.open) &&
          await behind.textContent('.frameback') === 'Back to Piece',
          'the View menu offers what is no view of the mode, shuts on a ' +
          `pick, and the guest has a way back: ${listed.join(', ')}`);

    await behind.close();

    /* ---- and the sequence's drums, loaded ---- */

    /* A drum's grid is one row in the sequence's text. The heights were
       fitted before the load's aiming landed, when no drum was placed yet
       and each read as pitched, so the kit went to six rows and back. */
    const kit = await browser.newPage({ viewport: WIDE });

    kit.on('pageerror', (e) => errors.push(`kit: ${e.message}`));

    await kit.addInitScript(() =>
    {
        window.tallest = new Map();

        const watch = () =>
        {
            for (const t of window.solo?.tracks?.() ?? [])
                window.tallest.set(t.channel, Math.max(
                    t.rows, window.tallest.get(t.channel) ?? 0));

            requestAnimationFrame(watch);
        };

        requestAnimationFrame(watch);
    });
    await kit.goto(base);
    await kit.waitForFunction(
        () => document.body.classList.contains('tiled'));
    await pickMode(kit, 'seq');
    await started(kit);
    await kit.evaluate(() => window.solo.settled());

    /* Past two measurements, which is when the grid came back to one. */
    await kit.waitForTimeout(1200);

    const tallest = await kit.evaluate(
        () => [0, 1, 2].map((c) => window.tallest.get(c)));

    check(tallest.every((rows) => rows === 1),
          `the sequence's drums stay one row through the load: ${
              tallest.join(' ')}`);

    await kit.close();

    /* ---- and the room page, which is the same catalog again ---- */

    /* The two pages share most of their panes and all of their tiler.
       What is particular here is that the room's panes live inside a
       section that is hidden until somebody has joined, so the layout is
       built over a document nobody can see yet and has to be right when
       it appears. Joining wants a relay; being in the room is jamtest's
       business, and this is about the layout. */
    const room = await browser.newPage({ viewport: WIDE });

    room.on('pageerror', (e) => errors.push(`jam: ${e.message}`));

    await room.goto(`http://127.0.0.1:${site.address().port}/jam.html`);
    await room.waitForFunction(
        () => document.body.classList.contains('tiled'));
    await room.evaluate(() =>
    {
        document.getElementById('joinrow').hidden = true;
        document.getElementById('roompanel').hidden = false;
    });

    /* What is over the layout is a header and a row of controls, not a
       page of them: on a window of 1080 the panes get all but a tenth. */
    await room.setViewportSize({ width: 1920, height: 1080 });

    const layoutTopPx = await room.evaluate(() => Math.min(
        ...[...document.querySelectorAll('#panes .paneleaf')].map(
            (leaf) => leaf.getBoundingClientRect().top)));

    check(layoutTopPx < 108,
          `the room's panes start ${layoutTopPx.toFixed(0)} px down a ` +
          `1080 px window`);
    await room.setViewportSize(WIDE);

    const inRoom = await room.evaluate(() =>
        window.jam.panes().map((id) =>
        {
            const el = document.getElementById(id);

            return [id, el.closest('#panes .pane')?.id ?? null,
                    el.closest('.paneleaf') !== null &&
                        el.checkVisibility()];
        }));

    check(inRoom.length > 0 &&
          inRoom.every(([id, host]) => host === `pane-${id}`),
          `the room page adopts its ${inRoom.length} panes the same way`);

    check(inRoom.filter(([, , up]) => up).length >= 5,
          `and its layout shows ` +
          `${inRoom.filter(([, , up]) => up).length} of them at once`);

    /* The tracks share the composers' leaf, a tab apart, as on the solo
       page: one picture of the piece in front at a time. */
    await room.click('#panetab-seqview');

    check(await room.evaluate(() =>
              document.getElementById('seqview').checkVisibility() &&
              !document.getElementById('composerview').checkVisibility()),
          'the room\'s Sequencer comes in front of the composers by its tab');

    /* The chat sits behind the knobs, where its tab can count what came
       while nobody was reading it. */
    check(await room.evaluate(() =>
              document.getElementById('pane-chat').closest('.paneleaf') ===
              document.getElementById('pane-knobs').closest('.paneleaf')),
          'the chat is a tab beside the knobs');

    await room.setViewportSize(NARROW);
    await room.waitForFunction(
        () => !document.body.classList.contains('tiled'));

    check(await room.evaluate(() =>
              document.getElementById('chatinput').checkVisibility()),
          'and the chat box is on the narrow page, to type into');

    check(await room.evaluate(() =>
              window.jam.panes().every(
                  (id) => document.getElementById(id).closest('#roompanel')
                          !== null) &&
              document.getElementById('panes').children.length === 0),
          'and a narrow window puts every one of them back in the room');

    /* A layout left under the store's name before the site's was put in
       front of it: the one that opens, and moved rather than left. */
    await room.setViewportSize(WIDE);
    await room.evaluate((panes) =>
    {
        localStorage.clear();
        localStorage.setItem('panes:jam:room',
                             JSON.stringify({ version: 2,
                                              layout: { tabs: panes } }));
    }, await room.evaluate(() => window.jam.panes()));
    await room.reload();
    await room.waitForFunction(
        () => document.body.classList.contains('tiled'));

    const moved = await room.evaluate(() =>
        ({ split: document.querySelector('#panes .panesplit') !== null,
           keys: Object.keys(localStorage)
                     .filter((k) => k.includes('panes')) }));

    check(!moved.split,
          'a layout saved under the old store name is the one that opens');

    check(moved.keys.length === 1 &&
          moved.keys[0] === 'thinksynth:panes:jam:room',
          `and it moves to the new name: ${moved.keys.join(' ')}`);

    /* And one kept before the chat, which has no version: not read back,
       so the chat is where the default puts it and not in the drawer. */
    await room.evaluate(() => localStorage.setItem(
        'thinksynth:panes:jam:room', JSON.stringify(
            { tabs: ['roll', 'knobs', 'composerview', 'keyboard',
                     'documentbox', 'nodeview', 'detail'] })));
    await room.reload();
    await room.waitForFunction(
        () => document.body.classList.contains('tiled'));

    check(await room.evaluate(() =>
              document.getElementById('pane-chat').closest('.paneleaf') ===
              document.getElementById('pane-knobs').closest('.paneleaf')),
          'a layout kept before the chat gives way to the one with it');

    /* ---- folded, at every size ---- */

    /* The narrowest a white key may be at each size, for a finger to hit. */
    const SIZES = [
        { viewport: { width: 360, height: 640 }, touch: true, key: 39.5 },
        { viewport: PHONE, touch: true, key: 23 },
        { viewport: SIDEWAYS, touch: true, key: 27.5 },
        { viewport: { width: 768, height: 1024 }, touch: false, key: 25.4 },
        { viewport: { width: 900, height: 700 }, touch: false, key: 30 },
    ];

    const BUTTONS = {
        seq: 'side foot', band: 'rail side foot', piece: 'rail side foot',
        patch: 'foot', grow: 'foot',
    };

    for (const { viewport, touch, key } of SIZES)
    {
        const context = await browser.newContext(
            { viewport, hasTouch: touch, isMobile: touch });
        const on = await context.newPage();
        const size = `${viewport.width}x${viewport.height}`;
        const share = viewport.height <= 480 ? 0.4 : 0.25;
        const wrong = [];
        let shapes = 0;

        on.on('pageerror', (e) => errors.push(`${size}: ${e.message}`));
        await on.goto(base);
        await on.waitForFunction(
            () => document.body.classList.contains('folded'));
        await started(on);

        /* Pressed by the element's own click: one off the screen is for
           faults() to report, not for the pointer to wait on. */
        const press = (at) => on.$eval(at, (e) => e.click());

        /* What a person would meet in the shape that is up. */
        const faults = () => on.evaluate(([share]) =>
        {
            const found = [];
            const shown = (e) => e.checkVisibility(
                { visibilityProperty: true });
            const name = (e) => e.id || `${e.tagName.toLowerCase()} ` +
                e.textContent.trim().slice(0, 20);

            /* The part of a box that no scroller around it cuts off. */
            const seen = (e) =>
            {
                const r = e.getBoundingClientRect();
                let [left, top, right, bottom] =
                    [r.left, r.top, r.right, r.bottom];

                for (let p = e.parentElement; p; p = p.parentElement)
                {
                    if (getComputedStyle(p).overflow === 'visible')
                        continue;

                    const c = p.getBoundingClientRect();

                    left = Math.max(left, c.left);
                    top = Math.max(top, c.top);
                    right = Math.min(right, c.right);
                    bottom = Math.min(bottom, c.bottom);
                }

                return right - left > 1 && bottom - top > 1
                    ? { left, top, right, bottom } : null;
            };

            if (document.documentElement.scrollWidth > innerWidth)
                found.push('the page scrolls sideways');

            for (const e of document.querySelectorAll(
                '#chrome, #chrome *, .frame .pane, .framefolds > *, ' +
                '.framehead > *'))
                if (shown(e) && !e.matches('.say, .word, .say *, legend, ' +
                                           '#status') &&
                    e.getBoundingClientRect().right > innerWidth + 0.5)
                    found.push(`${name(e)} is off the screen`);

            for (const e of document.querySelectorAll('.frame .panebody'))
                if (shown(e) && e.scrollWidth > e.clientWidth + 1)
                    found.push(`${name(e.parentElement)} is cut off, ${
                        e.scrollWidth - e.clientWidth} wide of it`);

            const stage = document.querySelector('.framestage')
                                  .getBoundingClientRect().height;

            if (stage < share * innerHeight - 1)
                found.push(`the stage is ${Math.round(stage)} high`);

            const controls = [...document.querySelectorAll(
                '#chrome :is(button, select, input), .frame :is(button, ' +
                'select, input, summary, [role="separator"]), ' +
                '.frameviews label, #keys')]
                .filter((e) => shown(e) && !e.matches('.frameviews input'))
                .map((e) => [e, seen(e)]).filter(([, r]) => r !== null);

            for (let i = 0; i < controls.length; i++)
                for (let j = i + 1; j < controls.length; j++)
                {
                    const [a, p] = controls[i];
                    const [b, q] = controls[j];

                    /* A bar is all slider, its own number included. */
                    const bar = a.closest('turn-knob[data-shape=bar]');

                    if (bar !== null && bar.contains(b))
                        continue;

                    if (!a.contains(b) && !b.contains(a) &&
                        Math.min(p.right, q.right) -
                            Math.max(p.left, q.left) > 1 &&
                        Math.min(p.bottom, q.bottom) -
                            Math.max(p.top, q.top) > 1)
                        found.push(`${name(a)} is over ${name(b)}`);
                }

            /* A thumb's size, by the box itself: a scroller may have part
               of it out of sight. */
            for (const e of document.querySelectorAll(
                '#chrome :is(button, select), .framefolds > button, ' +
                '.frameviews label, .frame .mix button'))
                if (shown(e) && e.getBoundingClientRect().height < 43.5)
                    found.push(`${name(e)} is under 44 high`);

            return found;
        }, [share]);

        for (const mode of ['seq', 'band', 'piece', 'patch', 'grow'])
        {
            await pickMode(on, mode);
            await on.evaluate(() => window.solo.settled());

            const areas = await on.$$eval('.framefold',
                (all) => all.filter((b) => !b.hidden)
                    .map((b) => b.id.replace('framefold-', '')));

            /* A sheet the mode has no use for is one that opens on next
               to nothing. */
            if (areas.join(' ') !== BUTTONS[mode])
                wrong.push(`${mode} has buttons for ${areas.join(' ')}`);
            const sheets = [null, ...areas.filter((a) => a !== 'foot')];
            const rolls = await on.evaluate(
                () => window.solo.pane('offers').strips.length) > 0
                ? [false, true] : [false];

            for (const roll of rolls)
                for (const sheet of sheets)
                    for (const keys of [false, true])
                    {
                        /* From everything shut. */
                        for (const id of areas)
                            if (await on.getAttribute(`#framefold-${id}`,
                                    'aria-expanded') === 'true')
                                await press(`#framefold-${id}`);

                        if (rolls.length > 1 && await on.evaluate(
                                () => window.solo.layout().open.length > 0)
                            !== roll)
                        {
                            if (roll)
                            {
                                await openMenu(on);
                                await on.click('#frameshow-roll');
                            }
                            else
                                await press('#framestrip-roll');
                        }

                        if (keys)
                            await press('#framefold-foot');

                        if (sheet !== null)
                            await press(`#framefold-${sheet}`);

                        await on.waitForTimeout(50);
                        shapes++;

                        const found = await faults();
                        const up = await on.evaluate(
                            () => window.solo.layout());

                        if (up.keys)
                        {
                            const wide = await on.$eval('#keys .white',
                                (k) => k.getBoundingClientRect().width);

                            if (wide < key)
                                found.push(`keys ${wide.toFixed(1)} wide`);
                        }

                        if (found.length > 0)
                            wrong.push(`${mode} ${JSON.stringify(
                                { sheet, keys, roll })}: ${
                                found.slice(0, 3).join(', ')}`);
                    }
        }

        check(wrong.length === 0 && shapes >= 30,
              `${size}: ${shapes} shapes, in none of which anything is off ` +
              'the screen or over another, the stage is squeezed, a key is ' +
              `narrower or a control small: ${wrong.slice(0, 4).join('; ')}`);
        await context.close();
    }

    /* ---- folded, on a phone ---- */

    const context = await browser.newContext(
        { viewport: PHONE, hasTouch: true, isMobile: true });
    const phone = await context.newPage();

    phone.on('pageerror', (e) => errors.push(`phone: ${e.message}`));
    await phone.goto(`${base}?phone=1`);
    await phone.waitForFunction(() => window.solo?.settled !== undefined);
    await started(phone);
    await phone.evaluate(() => window.solo.settled());

    const buttons = () => phone.$$eval('.framefold', (all) =>
        all.filter((b) => b.checkVisibility()).map(
            (b) => `${b.textContent}:${b.getAttribute('aria-expanded')}`));
    const first = await buttons();

    check(await phone.isVisible('#seqview') && first.length === 2 &&
          first.every((b) => b.endsWith(':false')) &&
          first[1].startsWith('Keys'),
          'a phone opens a sequence on its tracks, over the shut buttons ' +
          `of its instrument and keys: ${first.join(' ')}`);

    await phone.tap('#menubutton');

    const offered = await phone.isVisible('#menu #panereopen-channelbox');

    if (offered)
        await phone.tap('#panereopen-channelbox');

    check(offered && await phone.isVisible('#channelbox') &&
          await phone.textContent('.frameback') === 'Back to Sequence',
          'the channels of a sequence are a guest in its menu, as wide');

    if (offered)
        await phone.tap('.frameback');

    /* The instrument's button, named and colored as what it opens. */
    const named = () => phone.$eval('#framefold-side',
        (b) => [b.textContent, b.dataset.color]);
    const track = await named();

    check(track[0] === 'Rhodes' && track[1] === '5',
          `the instrument's button says what is on the channel: ${track}`);

    /* A patch opens on what a finger can use, its name over it. */
    await pickMode(phone, 'patch');
    await phone.evaluate(() => window.solo.settled());

    const patchView = () => phone.evaluate(() => ({
        stage: window.solo.layout().stage.join(' '),
        knobs: [...document.querySelectorAll('#params turn-knob')]
            .filter((k) => k.checkVisibility()).length,
        picks: document.querySelector('#chrome #patch')?.checkVisibility()
            ? document.getElementById('patch').selectedOptions[0].textContent
            : null }));
    const opened = await patchView();

    await phone.selectOption('#patch', 'rhodes.dsp');
    await phone.evaluate(() => window.solo.settled());

    const other = await patchView();

    check(opened.stage === 'paramview' && opened.picks === 'Ladder' &&
          opened.knobs > 0 && other.picks === 'Rhodes' && other.knobs > 0 &&
          other.knobs !== opened.knobs &&
          (await buttons()).map((b) => b.split(':')[0]).join() === 'Keys',
          'a patch opens on its knobs, under the menu of patches: ' +
          JSON.stringify([opened, other]));

    await view(phone, 'nodeview');
    await phone.reload();
    await started(phone);
    await pickMode(phone, 'patch');

    const leftOn = (await patchView()).stage;

    await view(phone, 'paramview');
    check(leftOn === 'nodeview' && (await patchView()).stage === 'paramview',
          `and on the view it was left on after that: ${leftOn}`);

    await pickMode(phone, 'seq');
    await phone.evaluate(() => window.solo.settled());
    await phone.tap('#framefold-side');

    const sheet = () => phone.$eval('#frame-side',
        (e) => Math.round(e.getBoundingClientRect().height));
    const tall = await sheet();

    await phone.focus('#framesep-sheet');
    await phone.keyboard.press('ArrowDown');

    const shorter = await sheet();

    await phone.reload();
    await started(phone);
    await pickMode(phone, 'seq');

    const shut = await phone.isHidden('#frame-side');

    await phone.tap('#framefold-side');
    check(shut && shorter < tall && await sheet() === shorter,
          'the handle sizes the sheet by the keyboard, and a reload keeps ' +
          `the height, shut: ${tall}, ${shorter}, ${await sheet()}`);

    await phone.focus('#framesep-sheet');
    await phone.keyboard.press('Escape');
    check(await phone.isHidden('#frame-side') && await phone.evaluate(
              () => document.activeElement.id) === 'framefold-side',
          'Escape shuts the sheet and gives its button the focus');

    /* One row of header, playing or not. */
    const header = [];

    for (const width of [360, 412])
    {
        await phone.setViewportSize({ width, height: 915 });

        for (const mode of ['seq', 'piece', 'patch'])
        {
            await pickMode(phone, mode);
            await phone.evaluate(() => window.solo.settled());

            if (mode !== 'patch')
                await play(phone);

            header.push(await phone.evaluate((at) =>
            {
                const shown = [...document.querySelectorAll(
                    '#chrome :is(button, select)')]
                    .filter((c) => c.checkVisibility())
                    .map((c) => [c.id, c.getBoundingClientRect()]);
                const one = Math.max(...shown.map(([, r]) => r.top)) <
                            Math.min(...shown.map(([, r]) => r.bottom));
                const out = shown.filter(([, r]) => r.right > innerWidth)
                    .map(([id]) => id);

                return one && out.length === 0 ? ''
                    : `${at}: ${shown.map(([id]) => id)} ${out}`;
            }, `${mode} ${width}`));

            if (mode !== 'patch')
                await stop(phone);
        }
    }

    check(header.length === 6 && header.every((h) => h === ''),
          `a phone's header is one row, all of it on the screen: ${
              header.join('')}`);

    /* However long a section's name is, the bar stays on the screen. */
    await phone.setViewportSize({ width: 320, height: 640 });
    await pickMode(phone, 'piece');
    await phone.evaluate(() => window.solo.settled());

    const played = await phone.inputValue('#piece');

    await phone.selectOption('#piece', 'mirrorball.gen', { force: true });
    await phone.evaluate(() => window.solo.settled());

    const wrote = await phone.evaluate(() =>
    {
        document.getElementById('gen').value = window.solo.genText().replace(
            /\bintro\b/g, 'a_very_long_name_for_an_opening_section');
        document.getElementById('loadpiece').click();

        return window.solo.genText();
    });

    await phone.evaluate(() => window.solo.settled());
    await play(phone);
    await phone.waitForFunction(() => /^a_very\S+ \d+\.\d+$/.test(
        document.getElementById('position').textContent), null,
        { timeout: 10000 }).catch(() => {});

    const long = await phone.evaluate(() =>
    {
        const [name, bar] = document.getElementById('position').children;
        const r = bar.getBoundingClientRect();

        return { says: document.getElementById('position').textContent,
                 cut: name.scrollWidth > name.clientWidth,
                 bar: r.width > 0 && r.right <= innerWidth &&
                      bar.scrollWidth <= Math.ceil(r.width),
                 sideways: document.documentElement.scrollWidth > innerWidth ||
                           document.body.scrollWidth >
                           document.body.clientWidth };
    });

    check(wrote.includes('a_very_long_name') && /^a_very/.test(long.says) &&
          long.cut && long.bar && !long.sideways,
          'a long section name is cut short, and the bar after it is not: ' +
          JSON.stringify(long));
    await stop(phone);
    await phone.selectOption('#piece', played, { force: true });
    await phone.evaluate(() => window.solo.settled());
    await phone.setViewportSize(PHONE);

    /* What the header has no row for is in the menu. */
    await pickMode(phone, 'piece');
    await phone.evaluate(() => window.solo.settled());
    await phone.tap('#menubutton');

    const menu = await phone.evaluate(() => ({
        has: ['openpiece', 'savepiece', 'share', 'source', 'piece',
              'browsepieces', 'rewind', 'tempo', 'speed', 'redo',
              'frameshow-roll', 'menureset', 'master'].filter((id) =>
                  !document.querySelector(`#menu #${id}`)?.checkVisibility()),
        listed: [...document.querySelectorAll('#menupanes .paneclosed')]
            .map((b) => b.id.replace(/^panereopen-/, '')).join(' '),
        small: [...document.querySelectorAll(
            '#menu :is(button, select, .framechecks label, turn-knob)')]
            /* A bar's number is pressed through the bar. */
            .filter((e) => e.parentElement.closest('turn-knob') === null &&
                           e.checkVisibility() &&
                           e.getBoundingClientRect().height < 43.5)
            .map((e) => e.id || e.textContent),
    }));

    check(menu.has.length === 0 && menu.small.length === 0 &&
          menu.listed === 'nodeview detail packs devices',
          'the menu has the files, the pickers, the rest of the transport, ' +
          'the site and what else there is to show, each a thumb\'s size: ' +
          JSON.stringify(menu));

    const [saved] = await Promise.all([
        phone.waitForEvent('download', { timeout: 10000 }),
        phone.tap('#menu #savepiece')]);

    check(/\.gen$/.test(saved.suggestedFilename()) &&
          await phone.evaluate(() => !document.getElementById('menu').open),
          `and Save there saves and shuts it: ${saved.suggestedFilename()}`);

    await phone.tap('#menubutton');
    await phone.tap('#panereopen-detail');

    check(await phone.evaluate(() => !document.getElementById('menu').open) &&
          await phone.isVisible('#detail') &&
          await phone.textContent('.frameback') === 'Back to Piece',
          'a guest tapped there is up, with the menu shut and a way back');
    await phone.tap('.frameback');

    await phone.tap('#menubutton');
    await phone.tap('#panereopen-devices');

    const drawer = () => phone.evaluate(
        () => document.getElementById('devices').checkVisibility());
    const fromMenu = await drawer();

    await phone.tap('#frame-devices .framedrawerclose');
    await phone.tap('#framefold-foot');
    await phone.tap('#showdevices');

    const clear = await phone.evaluate(() =>
        document.getElementById('frame-devices')
                .getBoundingClientRect().bottom <=
        document.getElementById('keyboard')
                .getBoundingClientRect().top);

    check(fromMenu && await drawer() && clear,
          'Devices opens over the stage, from the menu and from the keys, ' +
          'leaving the keys in reach');
    await phone.tap('#showdevices');

    /* The views past the row's end, scrolled to the one chosen. */
    await phone.setViewportSize({ width: 320, height: 700 });
    await phone.selectOption('#menu #piece', 'scratch.gen', { force: true });
    await phone.evaluate(() => window.solo.settled());
    await view(phone, 'seqview');

    const row = await phone.$eval('.frameviews', (f) =>
    {
        const r = f.getBoundingClientRect();
        const on = f.querySelector(':checked').parentElement
                    .getBoundingClientRect();

        return { scrolls: f.scrollWidth > f.clientWidth,
                 seen: on.left >= r.left - 1 && on.right <= r.right + 1 };
    });

    check(row.scrolls && row.seen,
          'the views scroll sideways, the chosen one kept in sight: ' +
          JSON.stringify(row));

    await phone.setViewportSize(PHONE);
    await pickMode(phone, 'patch');
    await phone.tap('#menubutton');
    check(await phone.isHidden('#menufiles'),
          'and a patch, which has no file, has no File in its menu');

    await context.close();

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
    ? 'the page moves and changes nothing\n'
    : `${failures} failed\n`}`);
process.exitCode = failures;
