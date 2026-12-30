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
 * framecheck.mjs -- frame.js alone, over a page of its own.
 *
 *   node framecheck.mjs [BUILD_DIR]
 *
 * What the frame does with any table; panecheck.mjs is what thinksynth's
 * page does with its own.  Exit status is the number of failures.
 */

import './headless.mjs';

import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { chromium } from 'playwright';

import { serve } from './serve.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const build = path.resolve(process.argv[2] ??
                           path.join(here, '..', '..', 'build-web'));
const WIDE = { width: 1200, height: 700 };
const NARROW = { width: 700, height: 700 };
const SHORT = { width: 700, height: 475 };

/* `a', `b' and `c' are views of one mode, `c' only while the page has it;
   another has `a' alone, with `b' under it. `l' and `r' sit beside the
   stage, `k' under it, `t' in a strip, `d' in a drawer and `g' is in none
   of them. */
const FIXTURE = `<!doctype html>
<meta charset="utf-8">
<style>
:root { --line: #999; --ctl-edge: #999; --bg: #fff; --accent: #00f; }
[hidden] { display: none !important; }
</style>
<link rel="stylesheet" href="frame.css">
<button id="opener">Drawer</button>
<div id="menu"></div>
<button id="burger">Menu</button>
<div id="foldmenu"></div>
<div id="root"></div>
<div id="doc">
  <section id="a" data-pane-title="A">
    <input id="kept"><button id="ask">more</button>
  </section>
  <details id="b"><summary>B</summary>b</details>
  <section id="c" data-pane-title="C">c</section>
  <section id="t" data-pane-title="T">t</section>
  <section id="l" data-pane-title="L">l</section>
  <section id="r" data-pane-title="R">r</section>
  <section id="k" data-pane-title="K">k</section>
  <section id="d" data-pane-title="D"><button id="ind">in</button></section>
  <section id="g" data-pane-title="G">
    <input id="typed"><button id="eats">takes Escape</button>
  </section>
</div>
<script type="module">
import { createFrame } from './frame.js';

window.told = [];
window.shapes = [];
window.fronts = [];
window.has = true;
document.addEventListener('keydown', (e) =>
{
    if (e.key === 'Escape' && e.target.id === 'eats')
        e.preventDefault();
}, true);
window.frame = createFrame({
    root: document.getElementById('root'),
    catalog: ['a', 'b', 'c', 't', 'l', 'r', 'k', 'd', 'g'],
    areas: [
        { id: 'lft', name: 'Left', side: 'left', holds: ['l'], size: 200,
          min: 100 },
        { id: 'rgt', name: 'Right', side: 'right', holds: ['r'], size: 250,
          min: 100 },
        { id: 'bot', name: 'Bottom', side: 'bottom', holds: ['k'], size: 150,
          min: 80 },
    ],
    drawers: [{ id: 'dr', name: 'Drawer', holds: ['d'],
                opener: document.getElementById('opener') }],
    strips: [{ id: 'str', name: 'Strip', holds: ['t'] }],
    modes: {
        one: { name: 'One', views: [{ id: 'a', name: 'A' },
                                    { id: 'b', name: 'B' },
                                    { id: 'c', name: 'C',
                                      when: () => window.has }] },
        two: { name: 'Two', views: [{ id: 'a', name: 'A', with: ['b'] }],
               without: ['lft'] },
        three: { name: 'Three', views: [{ id: 'a', name: 'A' },
                                        { id: 'b', name: 'B' }],
                 folded: { views: [{ id: 'l', name: 'L' },
                                   { id: 'a', name: 'A' }],
                           without: ['lft'] } },
    },
    mode: 'one', store: 'check:frame', on: true,
    menu: document.getElementById('menu'),
    fold: '(max-width: 800px)',
    folded: location.search.includes('phone=1'),
    foldMenu: document.getElementById('foldmenu'),
    foldOpener: document.getElementById('burger'),
    onShape: () => window.shapes.push(window.frame.folded()),
    onShow: (id, on) => window.told.push([id, on]),
    onView: (mode, view) => window.fronts.push(mode + ' ' + view),
});
document.getElementById('ask').onclick = () => window.frame.present('g');
document.getElementById('opener').onclick = () =>
    window.frame.dismiss('dr') || window.frame.present('d', { focus: false });
</script>`;

let failures = 0;

function check (cond, what)
{
    if (!cond)
        failures++;

    process.stdout.write(`${cond ? 'ok   ' : 'FAIL '} ${what}\n`);
}

const site = await serve(build, 0, '127.0.0.1', null);
const base = `http://127.0.0.1:${site.address().port}/framefixture.html`;
const browser = await chromium.launch();
const errors = [];

const open = async (context, query = '', viewport = WIDE) =>
{
    const page = await context.newPage();

    page.on('pageerror', (e) => errors.push(e.message));
    await page.setViewportSize(viewport);
    await page.route('**/framefixture.html*', (r) =>
        r.fulfill({ contentType: 'text/html', body: FIXTURE }));
    await page.goto(base + query);
    await page.waitForFunction(() => window.frame !== undefined);
    return page;
};

/* Which elements are on the screen, by the browser's own answer. */
const IN_VIEW = `['a', 'b', 'c', 't', 'l', 'r', 'k', 'd', 'g'].filter(
    (id) => document.getElementById(id).checkVisibility()).join(' ')`;
const seen = (page) => page.evaluate(IN_VIEW);

/* What is over the stage: the views to choose from, or the way back. */
const over = (page) => page.evaluate(() =>
{
    const shown = (e) => e.checkVisibility();
    const views = [...document.querySelectorAll('.frameviews input')]
        .filter((r) => shown(r.parentElement))
        .map((r) => r.checked ? `[${r.value}]` : r.value).join(' ');
    const back = document.querySelector('.frameback');

    return [views, shown(back) ? back.textContent : ''].join('|');
});

/* The frame's own answer, and onShow's last word, against the browser's:
   one rule, held after every act. */
const agrees = async (page, after) =>
{
    const got = await page.evaluate(() =>
    {
        const last = new Map();
        let twice = null;

        for (const [id, on] of window.told)
        {
            if (last.get(id) === on)
                twice ??= id;

            last.set(id, on);
        }

        const wrong = [...last].filter(([id, on]) =>
            on !== window.frame.visible(id) ||
            on !== document.getElementById(id).checkVisibility());

        return { twice, wrong: wrong.map(([id]) => id), told: last.size };
    });

    if (got.twice !== null || got.wrong.length > 0 || got.told !== 9)
        check(false, `after ${after}, onShow and visible() say what is ` +
                     `in view, once each change: ${JSON.stringify(got)}`);
};

const size = (page, id) => page.$eval(`#frame-${id}`, (e) =>
{
    const r = e.getBoundingClientRect();

    return [Math.round(r.width), Math.round(r.height)];
});

try
{
    for (const viewport of [WIDE, NARROW])
    {
        const context = await browser.newContext();
        const page = await open(context, '?panes=0', viewport);
        const got = await page.evaluate(() =>
        {
            window.frame.present('g');
            window.frame.mode('two');
            window.frame.mode('one');

            return [window.frame.layout(),
                    document.getElementById('root').childElementCount,
                    document.getElementById('g').parentElement.id,
                    window.frame.visible('g'),
                    document.body.classList.contains('tiled')];
        });

        check(JSON.stringify(got) === '[null,0,"doc",true,false]',
              `?panes=0 is the document at ${viewport.width} wide, and the ` +
              `verbs are quiet there: ${JSON.stringify(got)}`);
        await context.close();
    }

    const context = await browser.newContext();
    const page = await open(context);

    check(await seen(page) === 'a l r k',
          `the areas and the mode's first view are up: ${await seen(page)}`);
    check(await over(page) === '[a] b c|',
          `under a choice of the mode's views: ${await over(page)}`);
    await page.fill('#kept', 'typed');
    await agrees(page, 'loading');

    /* Each act, then what is in view and what is over the stage. */
    const acts = [
        ['present(b)', () => window.frame.present('b'), 'b l r k', 'a [b] c|'],
        ['a guest', () => window.frame.present('g'), 'l r k g',
         '|Back to One'],
        ['mode two', () => window.frame.mode('two'), 'a b r k', '|'],
        ['mode one again', () => window.frame.mode('one'), 'b l r k',
         'a [b] c|'],
        ['the view under another mode, as a guest',
         () => { window.frame.mode('two'); window.frame.present('c'); },
         'c r k', '|Back to Two'],
        ['mode one once more', () => window.frame.mode('one'), 'b l r k',
         'a [b] c|'],
        ['present(c)', () => window.frame.present('c'), 'c l r k', 'a b [c]|'],
        ['c not to be had',
         () => { window.has = false; window.frame.refresh(); }, 'a l r k',
         '[a] b|'],
        ['and had again',
         () => { window.has = true; window.frame.refresh(); }, 'c l r k',
         'a b [c]|'],
        ['choose(a)', () => window.frame.choose('a'), 'a l r k', '[a] b c|'],
        ['raising g', () => window.frame.present('g', { focus: false }),
         'a l r k g', '[a] b c|Back to One'],
        ['present(a) again', () => window.frame.present('a'), 'a l r k',
         '[a] b c|'],
        ['a gone', () => window.frame.available('a', false), 'b l r k',
         '[b] c|'],
        ['a back', () => window.frame.available('a', true), 'a l r k',
         '[a] b c|'],
        ['l gone', () => window.frame.available('l', false), 'a r k',
         '[a] b c|'],
        ['l back', () => window.frame.available('l', true), 'a l r k',
         '[a] b c|'],
        ['the strip', () => window.frame.present('t'), 'a t l r k',
         '[a] b c|'],
        ['the drawer', () => window.frame.present('d'), 'a t l r k d',
         '[a] b c|'],
        ['dismissing it', () => window.frame.dismiss('dr'), 'a t l r k',
         '[a] b c|'],
    ];

    for (const [name, act, want, above] of acts)
    {
        /* Read in the same task: what is presented is there at once. */
        const got = await page.evaluate(`(${act})(); ${IN_VIEW}`);
        const head = await over(page);

        check(got === want && head === above,
              `${name} shows ${want}, ${above}: ${got}, ${head}`);
        await agrees(page, name);
    }

    check(await page.inputValue('#kept') === 'typed',
          'and what was typed into a view is still there');
    check(await page.evaluate(() => window.fronts.slice(0, 3).join()) ===
          'one a,one b,one g',
          'the page is told what comes to the front');

    /* ---- the strip ---- */

    const strip = () => page.getAttribute('#framestrip-str', 'aria-expanded');

    await page.click('#framestrip-str');
    check(await strip() === 'false' && await seen(page) === 'a l r k',
          `the strip's button folds it: ${await seen(page)}`);
    await page.click('#framestrip-str');
    check(await strip() === 'true' && await seen(page) === 'a t l r k',
          `and opens it: ${await seen(page)}`);
    await page.click('#frameshow-str');
    check(await strip() === 'false' &&
          !await page.isChecked('#frameshow-str'),
          'as the menu\'s check does');

    /* ---- the views, by hand ---- */

    await page.click('.frameviews label:has([value="b"])');
    check(await seen(page) === 'b l r k', `a tab picks its view: ${
          await seen(page)}`);
    await page.keyboard.press('ArrowRight');
    check(await seen(page) === 'c l r k' && await page.evaluate(
          () => document.activeElement.value) === 'c',
          `the arrows move through them, keeping the focus: ${
              await seen(page)}`);
    await page.evaluate(() => window.frame.choose('a'));

    /* ---- guests ---- */

    for (const [name, leave] of [
        ['Back', () => page.click('.frameback')],
        ['Escape', () => page.keyboard.press('Escape')]])
    {
        await page.click('#ask');
        check(await seen(page) === 'l r k g',
              `a guest takes the stage: ${await seen(page)}`);
        await leave();
        check(await seen(page) === 'a l r k' &&
              await page.evaluate(() => document.activeElement.id) === 'ask',
              `${name} leaves it, the focus back where it was asked from: ` +
              await seen(page));
    }

    await page.click('#ask');

    for (const id of ['typed', 'eats'])
    {
        await page.focus(`#${id}`);
        await page.keyboard.press('Escape');
        check(await seen(page) === 'l r k g',
              `an Escape that #${id} used leaves the guest up`);
    }

    check(await page.evaluate(() => JSON.stringify(window.frame.offers())) ===
          JSON.stringify({ modes: ['one', 'two', 'three'],
                           views: ['a', 'b', 'c'],
                           guests: ['g'], areas: ['lft', 'rgt', 'bot'],
                           drawers: ['dr'], strips: ['str'] }),
          'the frame says what there is to look at');
    await page.reload();
    await page.waitForFunction(() => window.frame !== undefined);
    check(await seen(page) === 'a l r k',
          `a guest is not up after a reload: ${await seen(page)}`);

    /* Under, not over, and the focus left alone. */
    await page.focus('#kept');
    await page.evaluate(() => window.frame.present('g', { focus: false }));

    const under = await page.evaluate(() =>
        [document.activeElement.id,
         document.getElementById('g').getBoundingClientRect().top >
         document.getElementById('a').getBoundingClientRect().top]);

    check(JSON.stringify(under) === '["kept",true]',
          `an element raised at somebody goes under their view: ` +
          JSON.stringify(under));
    await page.click('.frameback');
    check(await seen(page) === 'a l r k', 'and Back takes it away again');

    await page.click('#opener');
    check(await page.getAttribute('#opener', 'aria-expanded') === 'true',
          'the drawer\'s opener says it is open');
    await page.click('#opener');

    /* From wherever the focus is, and before the guest behind it. */
    await page.evaluate(() => window.frame.present('g'));

    for (const [at, ends] of [['ind', 'opener'], ['opener', 'opener'],
                              ['framesep-lft', 'framesep-lft']])
    {
        await page.click('#opener');

        const up = await page.isVisible('#frame-dr');

        await page.focus(`#${at}`);
        await page.keyboard.press('Escape');
        check(up && await page.evaluate(
                  () => document.activeElement.id) === ends &&
              await page.getAttribute('#opener', 'aria-expanded') === 'false' &&
              await seen(page) === 'l r k g',
              `Escape on #${at} shuts the drawer and leaves the guest, with ` +
              `the focus on #${ends}: ${await seen(page)}`);
    }

    await page.click('.frameback');

    /* ---- sizes ---- */

    const widths = async () => [(await size(page, 'lft'))[0],
                                (await size(page, 'rgt'))[0],
                                (await size(page, 'bot'))[1]].join();

    check(await widths() === '200,250,150',
          `the areas start at their sizes: ${await widths()}`);
    await page.focus('#framesep-lft');
    await page.keyboard.press('ArrowRight');
    await page.focus('#framesep-rgt');
    await page.keyboard.press('ArrowLeft');
    await page.focus('#framesep-bot');
    await page.keyboard.press('ArrowUp');
    check(await widths() === '216,266,166' &&
          await page.getAttribute('#framesep-bot', 'aria-valuenow') === '166',
          `an arrow key moves a border: ${await widths()}`);

    const sep = await page.$eval('#framesep-lft', (e) =>
    {
        const r = e.getBoundingClientRect();

        return [r.x + r.width / 2, r.y + r.height / 2];
    });

    await page.mouse.move(...sep);
    await page.mouse.down();
    await page.mouse.move(sep[0] + 84, sep[1]);
    await page.mouse.up();
    check(await widths() === '300,266,166', `and a drag: ${await widths()}`);

    await page.dblclick('#framesep-rgt');
    check(await widths() === '300,250,166',
          `a double click puts one back: ${await widths()}`);

    /* A drag as far as it goes leaves the stage its room. */
    await page.focus('#framesep-lft');
    for (let i = 0; i < 80; i++)
        await page.keyboard.press('ArrowRight');

    const stage = await page.$eval('.framestage', (e) => e.clientWidth);

    check(stage >= 320, `the stage is never squeezed under: ${stage}`);
    await page.dblclick('#framesep-lft');

    await page.click('#frameshow-rgt');
    check(await seen(page) === 'a l k' &&
          await page.isHidden('#framesep-rgt'),
          `an area hidden from the menu takes its border with it: ${
              await seen(page)}`);
    await agrees(page, 'hiding an area');
    await page.evaluate(() => window.frame.present('b'));
    await page.click('#framestrip-str');

    /* ---- kept ---- */

    await page.reload();
    await page.waitForFunction(() => window.frame !== undefined);
    check(await seen(page) === 'b t l k' && await widths() === '200,0,166',
          `a reload keeps the sizes, what was hidden or open and the view: ${
              await seen(page)} ${await widths()}`);

    await page.evaluate(() => window.frame.reset());
    check(await seen(page) === 'a l r k' && await widths() === '200,250,150',
          `reset puts the lot back: ${await seen(page)} ${await widths()}`);

    const bad = [
        'not json', 'null', '[]',
        '{"sizes":"x","hidden":"rgt","open":"str","views":7}',
        '{"sizes":{"lft":-5,"rgt":"300","bot":1e9},"hidden":["nope"],' +
            '"open":["nope"],"views":{"one":"g"}}',
    ];

    for (const value of bad)
    {
        await page.evaluate((v) => localStorage.setItem('check:frame', v),
                            value);
        await page.reload();
        await page.waitForFunction(() => window.frame !== undefined);

        const got = `${await seen(page)} ${await widths()}`;

        check(got === 'a l r k 200,250,150',
              `a kept ${value} means the defaults: ${got}`);
    }

    /* ---- folded ---- */

    const shape = () => page.evaluate(() =>
        [...document.querySelectorAll('.frame [id]')].map((e) => e.id)
            .filter((id) => /^(kept|ask|ind|typed|eats)$/.test(id)).sort()
            .join(' '));
    const folds = () => page.$$eval('.framefold', (all) =>
        all.filter((b) => b.checkVisibility()).map((b) =>
            `${b.textContent}:${b.getAttribute('aria-expanded')}`).join(' '));
    const tall = (id) => page.$eval(`#frame-${id}`,
        (e) => Math.round(e.getBoundingClientRect().height));

    await page.evaluate(() => { window.shapes.length = 0; });
    await page.fill('#kept', 'typed');

    const ids = await shape();

    await page.setViewportSize(NARROW);
    await page.waitForFunction(() => window.frame.folded());
    check(await seen(page) === 'a' &&
          await folds() === 'Left:false Right:false Bottom:false' &&
          await shape() === ids && await page.inputValue('#kept') === 'typed',
          'a window made narrow folds: the stage over three shut buttons, ' +
          `with nothing moved out or lost: ${await seen(page)}; ${
              await folds()}`);
    await agrees(page, 'folding');

    await page.click('#framefold-lft');
    await page.click('#framefold-bot');
    check(await seen(page) === 'a l k', `a sheet and the bottom strip are ` +
          `up together: ${await seen(page)}`);
    await page.click('#framefold-rgt');
    check(await seen(page) === 'a r k' &&
          await folds() === 'Left:false Right:true Bottom:true',
          `one sheet at a time: ${await seen(page)}; ${await folds()}`);
    await agrees(page, 'opening sheets');

    await page.click('#framefold-bot');

    const was = await tall('rgt');

    await page.focus('#framesep-sheet');
    await page.keyboard.press('ArrowUp');

    const up = await tall('rgt');

    await page.reload();
    await page.waitForFunction(() => window.frame !== undefined);

    const shut = await seen(page);

    await page.click('#framefold-rgt');
    check(up > was && shut === 'a' && await tall('rgt') === up,
          'the handle sizes the sheet by the keyboard, and a reload keeps ' +
          `the height, shut: ${was}, ${up}, ${await tall('rgt')}`);

    await page.focus('#framesep-sheet');
    await page.keyboard.press('Escape');
    check(await seen(page) === 'a' && await page.evaluate(
              () => document.activeElement.id) === 'framefold-rgt',
          `Escape shuts the sheet and gives its button the focus: ${
              await seen(page)}`);

    check(await page.$$eval('#foldmenu .paneclosed',
              (all) => all.map((b) => b.textContent).join()) === 'G,D' &&
          await page.$('#menu .framechecks, #menu .panedrawer') === null &&
          await page.$('#frameshow-lft') === null &&
          await page.$('#frameshow-str') !== null,
          'the other menu lists, with the drawer and no check for an area');
    await page.click('#panereopen-d');
    check(await page.isVisible('#frame-dr #d'),
          'and the drawer opens from there, over the stage');
    await page.click('#framefold-rgt');
    await page.focus('#framefold-rgt');
    await page.keyboard.press('Escape');

    const drawerFirst = await seen(page);

    await page.keyboard.press('Escape');
    check(drawerFirst === 'a r' && await seen(page) === 'a',
          `Escape shuts the drawer, then the sheet: ${drawerFirst}; ${
              await seen(page)}`);

    await page.evaluate(() => window.frame.mode('two'));
    check(await folds() === 'Right:false Bottom:false' &&
          await page.$('#foldmenu #panereopen-l') !== null,
          `a mode that goes without an area does folded too, with what it ` +
          `held listed: ${await folds()}`);

    /* A mode with views of its own for this shape. */
    await page.evaluate(() => window.frame.mode('three'));

    const own = [await seen(page), await folds()];

    await page.evaluate(() => window.frame.choose('a'));
    await page.setViewportSize(WIDE);
    await page.waitForFunction(() => !window.frame.folded());
    await page.evaluate(() => window.frame.choose('b'));

    const spread = await seen(page);

    await page.setViewportSize(NARROW);
    await page.waitForFunction(() => window.frame.folded());

    const again = await seen(page);

    check(own.join('; ') === 'l; Right:false Bottom:false' &&
          spread === 'b l r k' && again === 'a',
          'a mode with views of its own there opens on them, and is left on ' +
          `one of each: ${own.join('; ')}; ${spread}; ${again}`);
    await page.evaluate(() => { window.frame.mode('one');
                                window.shapes.length = 0; });

    await page.setViewportSize(SHORT);
    await page.click('#framefold-lft');
    await page.click('#framefold-bot');

    const first = await seen(page);

    await page.click('#framefold-lft');
    check(first === 'a k' && await seen(page) === 'a l',
          'in a short window the sheet and the strip shut each other: ' +
          `${first}; ${await seen(page)}`);

    const room = await page.$eval('.framestage',
        (e) => e.getBoundingClientRect().height);

    check(room >= 0.4 * SHORT.height - 1,
          `and the stage keeps its share: ${room}`);
    await agrees(page, 'a short window');

    await page.setViewportSize(WIDE);
    await page.waitForFunction(() => !window.frame.folded());
    check(await seen(page) === 'a l r k' && await shape() === ids &&
          await page.$('#foldmenu .panedrawer') === null &&
          JSON.stringify(await page.evaluate(() => window.shapes))
              === '[false]',
          `and wide again is the frame, told of it: ${await seen(page)}`);

    const phone = await open(context, '?phone=1');

    check(await phone.evaluate(() => window.frame.folded()),
          'a page asked to fold does, however wide');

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
    ? 'the frame puts things in their places\n'
    : `${failures} failed\n`}`);
process.exitCode = failures;
