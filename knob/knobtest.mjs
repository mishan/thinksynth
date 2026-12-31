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
 * knobtest.mjs -- <turn-knob> in real browsers, driven by mouse, pen,
 * finger, wheel and keys.
 *
 *   node knob/knobtest.mjs                  chromium and firefox, and
 *                                           webkit where it is installed
 *   BROWSERS=firefox node knob/knobtest.mjs
 *
 * Needs playwright. Pen and finger go through Chromium's protocol, so those
 * checks run there alone. The engines run at once.
 */

import assert from 'node:assert/strict';
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import * as playwright from 'playwright';

const here = path.dirname(fileURLToPath(import.meta.url));
const TYPES = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript',
                '.css': 'text/css' };

const FIXTURE = `<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>knob</title>
<meta name="viewport" content="width=device-width, initial-scale=1">
<link rel="stylesheet" href="knob.css">
<style>
:root { color-scheme: light dark; font-family: sans-serif; }
body { margin: 0; padding: 60px 8px 8px; background: light-dark(#fff, #1f1a21);
       color: light-dark(#000, #fff); }
#panel { height: 320px; overflow: auto; }
#knobs { display: flex; flex-wrap: wrap; align-items: end; }
#filler { height: 900px; }
</style></head><body>
<div id="panel"><div id="knobs">
<turn-knob id="level" label="Level" max="100" default="25" value="50" unit="%" unitlong="percent"></turn-knob>
<turn-knob id="tone" label="Tone" travel="ratio" min="20" max="20000" default="1000" value="600" decimals="1" unit="Hz" unitlong="hertz"></turn-knob>
<turn-knob id="wait" label="Wait" travel="cubed" max="5000" value="100" decimals="1" unit="ms" unitlong="milliseconds"></turn-knob>
<turn-knob id="count" label="Count" min="1" max="8" step="1" value="4" decimals="0"></turn-knob>
<turn-knob id="large" label="Large" size="l"></turn-knob>
<turn-knob id="small" label="Small" size="s"></turn-knob>
<turn-knob id="locked" label="Locked" max="10" default="2" value="7" locked></turn-knob>
<span id="outer">Outside name</span>
<turn-knob id="labelled" aria-labelledby="outer" max="10"></turn-knob>
</div><div id="filler"></div></div>
<button id="elsewhere">elsewhere</button>
<script type="module">
import './knob.js';

window.log = [];
for (const type of ['input', 'change'])
    document.addEventListener(type, (e) =>
        log.push([type, e.target.id || e.target.tagName, e.target.value]));
window.keys = [];
window.addEventListener('keydown', (e) =>
    keys.push([e.key, e.defaultPrevented]));
</script></body></html>`;

const server = http.createServer((req, res) =>
{
    const name = path.basename(new URL(req.url, 'http://x').pathname);
    const body = name === 'fixture.html' ? FIXTURE
        : fs.existsSync(path.join(here, name))
            ? fs.readFileSync(path.join(here, name)) : null;

    res.writeHead(body === null ? 404 : 200,
                  { 'Content-Type': TYPES[path.extname(name)] ?? 'text/plain' });
    res.end(body ?? '');
});

await new Promise((ok) => server.listen(0, '127.0.0.1', ok));

const site = `http://127.0.0.1:${server.address().port}`;
let failures = 0;

async function run (browser, engine, what, body,
                    { touch = false, chromium = touch,
                      page: name = 'fixture.html', ...options } = {})
{
    if (chromium && engine !== 'chromium')
        return;

    const context = await browser.newContext(touch
        ? { viewport: { width: 390, height: 700 }, hasTouch: true,
            isMobile: true, ...options }
        : { viewport: { width: 900, height: 700 }, ...options });
    const page = await context.newPage();
    const errors = [];

    page.setDefaultTimeout(3000);
    page.on('pageerror', (e) => errors.push(e.message));
    page.on('console', (m) =>
        m.type() === 'error' && errors.push(m.text()));
    try
    {
        await page.goto(`${site}/${name}`);
        await page.waitForSelector('turn-knob input');
        await body(page, context);
        assert.deepEqual(errors, []);
        process.stdout.write(`ok    ${engine}: ${what}\n`);
    }
    catch (e)
    {
        failures++;
        process.stdout.write(`FAIL  ${engine}: ${what}\n      ` +
            `${[...errors, e.message].join('\n').split('\n').slice(0, 6).join('\n      ')}\n`);
    }
    await context.close();
}

const value = (page, id) => page.$eval(`#${id}`, (k) => k.value);
const set = (page, id, v) => page.$eval(`#${id}`, (k, x) => k.value = x, v);
const log = (page) => page.evaluate(() => window.log.splice(0));
const kinds = async (page) => (await log(page)).map((e) => e[0]);
const slider = (page, id) => page.locator(`#${id} input[type=range]`);
const number = (page, id) => page.locator(`#${id} .knob-number`);
const box = (page, id) => page.locator(`#${id} .knob-box`);
const scrolled = (page) => page.$eval('#panel', (p) => p.scrollTop);
const focused = (page) => page.evaluate(() =>
    document.activeElement.closest('turn-knob')?.id ?? '');
const wait = (page, ms = 120) => page.waitForTimeout(ms);
const SETTLED_MS = 600;

async function middle (page, id)
{
    const r = await page.locator(`#${id} .knob-face`).boundingBox();

    return { x: r.x + r.width / 2, y: r.y + r.height / 2 };
}

/* Presses on the knob and moves through each offset from there. */
async function hold (page, id, ...path)
{
    const c = await middle(page, id);

    await page.mouse.move(c.x, c.y);
    await page.mouse.down();
    for (const [dx, dy] of path)
        await page.mouse.move(c.x + dx, c.y + dy, { steps: 4 });
    return c;
}

async function drag (page, id, ...path)
{
    await hold(page, id, ...path);
    await page.mouse.up();
}

/* A finger, by Chromium's protocol, so that the browser's own scrolling and
   pointer events come of it. */
async function finger (page, context)
{
    const cdp = await context.newCDPSession(page);
    const send = (type, points) => cdp.send('Input.dispatchTouchEvent',
                                            { type, touchPoints: points });
    let at;

    return {
        async down (x, y) { at = { x, y }; await send('touchStart', [at]); },
        async to (x, y)
        {
            const from = at;

            for (let i = 1; i <= 10; i++)
            {
                at = { x: from.x + (x - from.x) * i / 10,
                       y: from.y + (y - from.y) * i / 10 };
                await send('touchMove', [at]);
                await wait(page, 16);
            }
        },
        async up () { await send('touchEnd', []); await wait(page, 60); },
        async tap (x, y) { await this.down(x, y); await this.up(); },
    };
}

async function fingerOn (page, context, id)
{
    const f = await finger(page, context);
    const c = await middle(page, id);

    await f.down(c.x, c.y);
    return { f, c };
}

const contrast = (a, b) =>
{
    const light = (rgb) =>
    {
        const [r, g, bl] = rgb.match(/[\d.]+/g).slice(0, 3).map((n) =>
        {
            const x = n / 255;

            return x <= 0.04045 ? x / 12.92 : ((x + 0.055) / 1.055) ** 2.4;
        });

        return 0.2126 * r + 0.7152 * g + 0.0722 * bl;
    };
    const [hi, lo] = [light(a), light(b)].sort((x, y) => y - x);

    return (hi + 0.05) / (lo + 0.05);
};

async function checks (browser, engine)
{
    const check = (...args) => run(browser, engine, ...args);

    await check('mouse: up and right raise, down and left lower, 250 px for the range', async (page) =>
    {
        for (const [dx, dy, to] of [[27, 0, 60], [0, -27, 60], [-27, 0, 40],
                                    [0, 27, 40], [30, 30, 50], [52, -75, 100],
                                    [-20, 107, 0]])
        {
            await set(page, 'level', 50);
            await drag(page, 'level', [dx, dy]);
            assert.equal(await value(page, 'level'), to, `${dx},${dy}`);
        }
    });

    await check('mouse: a press and 2 px change nothing, and a drag never jumps to the pointer', async (page) =>
    {
        const r = await page.locator('#level .knob-face').boundingBox();

        await page.mouse.move(r.x + 2, r.y + 2);
        await page.mouse.down();
        assert.equal(await focused(page), 'level');
        await page.mouse.move(r.x + 4, r.y + 2);
        await page.mouse.up();
        assert.equal(await value(page, 'level'), 50);
        assert.deepEqual(await log(page), []);
        await page.mouse.move(r.x + 2, r.y + 2);
        await page.mouse.down();
        await page.mouse.move(r.x + 7, r.y + 2);
        await page.mouse.up();
        assert.equal(await value(page, 'level'), 51);
    });

    await check('a pen turns as a mouse does', async (page, context) =>
    {
        const cdp = await context.newCDPSession(page);
        const c = await middle(page, 'level');
        const pen = (type, x, y, buttons) => cdp.send('Input.dispatchMouseEvent',
            { type, x, y, buttons, button: 'left', clickCount: 1,
              pointerType: 'pen' });

        await page.$eval('#level', (k) => k.addEventListener('pointerdown',
            (e) => window.pointer = e.pointerType, true));
        await pen('mousePressed', c.x, c.y, 1);
        await pen('mouseMoved', c.x + 10, c.y - 17, 1);
        await pen('mouseReleased', c.x + 10, c.y - 17, 0);
        assert.equal(await page.evaluate(() => window.pointer), 'pen');
        assert.equal(await value(page, 'level'), 60);
    }, { chromium: true });

    await check('Shift, Ctrl and Cmd turn at a tenth', async (page) =>
    {
        for (const key of ['Shift', 'Control', 'Meta'])
        {
            await set(page, 'level', 50);
            await page.keyboard.down(key);
            await drag(page, 'level', [127, 0]);
            await page.keyboard.up(key);
            assert.equal(await value(page, 'level'), 55, key);
        }
    });

    await check('switching fine on and off during a drag does not jump', async (page) =>
    {
        const c = await hold(page, 'level', [27, 0]);
        const at = async (dx) =>
        {
            await page.mouse.move(c.x + dx, c.y);
            return value(page, 'level');
        };

        assert.equal(await value(page, 'level'), 60);
        await page.keyboard.down('Shift');
        assert.equal(await at(28), 60);
        await page.keyboard.up('Shift');
        assert.equal(await at(31), 61);
        await page.mouse.up();
    });

    await check('Escape during a drag puts the value back, and the rest of the drag does nothing', async (page) =>
    {
        const c = await hold(page, 'level', [52, 0]);

        assert.equal(await value(page, 'level'), 70);
        await log(page);
        await page.keyboard.press('Escape');
        assert.equal(await value(page, 'level'), 50);
        await page.mouse.move(c.x + 100, c.y, { steps: 4 });
        await page.mouse.up();
        assert.equal(await value(page, 'level'), 50);
        assert.deepEqual(await kinds(page), ['input']);
        await drag(page, 'level', [27, 0]);
        assert.equal(await value(page, 'level'), 60);
    });

    await check('a canceled pointer ends the drag and keeps the value', async (page) =>
    {
        await page.$eval('#level', (k) => k.addEventListener('pointerdown',
            (e) => window.id = e.pointerId, true));

        const c = await hold(page, 'level', [27, 0]);

        await log(page);
        await page.$eval('#level .knob-face', (f) => f.dispatchEvent(
            new PointerEvent('pointercancel', { pointerId: window.id })));
        assert.deepEqual(await kinds(page), ['change']);
        await page.mouse.move(c.x + 100, c.y);
        await page.mouse.up();
        assert.equal(await value(page, 'level'), 60);
    });

    await check('events: input for each value, one change at the end, none if it ends where it began', async (page) =>
    {
        await drag(page, 'level', [27, 0], [52, 0]);

        let events = await log(page);

        assert.ok(events.length > 2, `${events.length} events`);
        assert.deepEqual(events.map((e) => e[0]).filter((t) => t === 'change'),
                         ['change']);
        assert.deepEqual(events.at(-1), ['change', 'level', 70]);
        assert.ok(events.every((e) => e[1] === 'level'));
        await set(page, 'level', 50);
        await drag(page, 'level', [27, 0], [2, 0]);
        events = await kinds(page);
        assert.ok(events.includes('input'));
        assert.ok(!events.includes('change'), events.join());
    });

    await check('a value set from code fires nothing, and is taken while the knob only has focus', async (page) =>
    {
        await slider(page, 'level').focus();
        await set(page, 'level', 80);
        assert.equal(await value(page, 'level'), 80);
        assert.equal(await number(page, 'level').textContent(), '80 %');
        await set(page, 'level', 1000);
        assert.equal(await value(page, 'level'), 100);
        assert.deepEqual(await log(page), []);
    });

    await check('a value set from code is not taken during a drag, which wins', async (page) =>
    {
        const c = await hold(page, 'level');

        await set(page, 'level', 90);
        assert.equal(await value(page, 'level'), 50);
        await page.mouse.move(c.x + 27, c.y);
        await set(page, 'level', 90);
        assert.equal(await value(page, 'level'), 60);
        await page.mouse.up();
        await set(page, 'level', 90);
        assert.equal(await value(page, 'level'), 90);
    });

    await check('keys: arrows, Shift, Page Up and Down, Home and End', async (page) =>
    {
        await slider(page, 'level').focus();
        for (const [key, to] of [['ArrowUp', 51], ['ArrowRight', 52],
                                 ['ArrowDown', 51], ['ArrowLeft', 50],
                                 ['Shift+ArrowUp', 50.1], ['PageUp', 60],
                                 ['PageDown', 50], ['End', 100], ['Home', 0]])
        {
            await page.keyboard.press(key);
            assert.equal(await value(page, 'level'), to, key);
            assert.deepEqual(await kinds(page), ['input', 'change'], key);
        }
        await slider(page, 'count').focus();
        await page.keyboard.press('ArrowUp');
        assert.equal(await value(page, 'count'), 5);
        await page.keyboard.press('PageDown');
        assert.equal(await value(page, 'count'), 4);
    });

    await check('keys: Delete and Backspace go back to the default', async (page) =>
    {
        await slider(page, 'level').focus();
        for (const key of ['Delete', 'Backspace'])
        {
            await set(page, 'level', 80);
            await page.keyboard.press(key);
            assert.equal(await value(page, 'level'), 25, key);
            assert.deepEqual(await kinds(page), ['input', 'change'], key);
        }
    });

    await check('keys that are not the knob\'s are left alone', async (page) =>
    {
        await slider(page, 'level').focus();

        const others = ['a', '5', 'Escape', 'Control+ArrowUp', 'Control+Home',
                        'Alt+ArrowDown', 'Meta+ArrowUp', 'Tab'];

        for (const key of others)
        {
            await slider(page, 'level').focus();
            await page.evaluate(() => window.keys.length = 0);
            await page.keyboard.press(key);

            const last = await page.evaluate(() => window.keys.at(-1));

            assert.equal(last?.[1], false, `${key} was taken`);
            assert.equal(await value(page, 'level'), 50, key);
        }
        assert.deepEqual(await log(page), []);
    });

    await check('one tab stop for each knob', async (page) =>
    {
        await slider(page, 'level').focus();

        const stops = ['level'];

        for (let i = 0; i < 8; i++)
        {
            await page.keyboard.press('Tab');
            stops.push(await focused(page));
        }
        assert.deepEqual(stops, ['level', 'tone', 'wait', 'count', 'large',
                                 'small', 'locked', 'labelled', '']);
    });

    await check('the wheel over a knob without focus scrolls the panel', async (page) =>
    {
        const c = await middle(page, 'level');

        await page.mouse.move(c.x, c.y);
        await page.mouse.wheel(0, 100);
        await wait(page, 300);
        assert.ok(await scrolled(page) > 0, 'the panel did not scroll');
        assert.equal(await value(page, 'level'), 50);
        assert.deepEqual(await log(page), []);
    });

    await check('the wheel turns a focused knob, one notch a step, and says change once it settles', async (page) =>
    {
        const c = await middle(page, 'level');

        await slider(page, 'level').focus();
        await page.mouse.move(c.x, c.y);
        for (let i = 0; i < 3; i++)
            await page.mouse.wheel(0, -100);
        await wait(page, 30);
        assert.equal(await value(page, 'level'), 53);
        assert.ok(!(await kinds(page)).includes('change'));
        await wait(page, SETTLED_MS);
        assert.deepEqual(await kinds(page), ['change']);
        await page.mouse.wheel(0, 100);
        await wait(page);
        assert.equal(await value(page, 'level'), 52);
        assert.equal(await scrolled(page), 0);
        await page.keyboard.down('Shift');
        await page.mouse.wheel(0, -100);
        await wait(page);
        await page.keyboard.up('Shift');
        assert.equal(await value(page, 'level'), 52.1);
    });

    await check('a touchpad\'s small moves add up', async (page) =>
    {
        const c = await middle(page, 'level');

        await slider(page, 'level').focus();
        await page.mouse.move(c.x, c.y);
        await page.mouse.wheel(0, -15);
        await wait(page, 30);
        assert.equal(await value(page, 'level'), 50);
        await page.mouse.wheel(0, -15);
        await page.mouse.wheel(0, -15);
        await wait(page);
        assert.equal(await value(page, 'level'), 51);
    });

    await check('typing: click the number or press Enter, and Enter keeps it', async (page) =>
    {
        await number(page, 'tone').click();
        assert.equal(await box(page, 'tone').inputValue(), '600');
        assert.equal(await page.locator('.knob-step').count(), 0);
        await page.keyboard.type('1.5k');
        await page.keyboard.press('Enter');
        assert.equal(await value(page, 'tone'), 1500);
        assert.equal(await box(page, 'tone').count(), 0);
        assert.equal(await focused(page), 'tone');
        assert.deepEqual(await log(page),
            [['input', 'tone', 1500], ['change', 'tone', 1500]]);
        await slider(page, 'wait').focus();
        await page.keyboard.press('Enter');
        await page.keyboard.type('2 s');
        await page.keyboard.press('Enter');
        assert.equal(await value(page, 'wait'), 2000);
    });

    await check('typing: Escape does not keep, leaving the box does, and text that is no number changes nothing', async (page) =>
    {
        const type = async (text) =>
        {
            await number(page, 'level').click();
            await box(page, 'level').fill(text);
        };

        await type('70');
        await page.keyboard.press('Escape');
        assert.equal(await box(page, 'level').count(), 0);
        assert.equal(await value(page, 'level'), 50);
        await type('loud');
        await page.locator('#elsewhere').click();
        assert.equal(await box(page, 'level').count(), 0);
        assert.equal(await value(page, 'level'), 50);
        assert.deepEqual(await log(page), []);
        await type('70');
        await page.locator('#elsewhere').click();
        assert.equal(await box(page, 'level').count(), 0);
        assert.equal(await value(page, 'level'), 70);
        assert.deepEqual(await kinds(page), ['input', 'change']);
        await set(page, 'level', 12.3456);
        await number(page, 'level').click();
        await page.locator('#elsewhere').click();
        assert.equal(await value(page, 'level'), 12.3456, 'untouched text');
    });

    await check('a value set from code is not taken while typing', async (page) =>
    {
        await number(page, 'level').click();
        await set(page, 'level', 90);
        assert.equal(await value(page, 'level'), 50);
        assert.equal(await box(page, 'level').inputValue(), '50');
    });

    await check('Enter on text that is no number keeps the box, marked and selected', async (page) =>
    {
        await number(page, 'level').click();
        await box(page, 'level').fill('loud');
        await page.keyboard.press('Enter');
        assert.equal(await box(page, 'level').getAttribute('aria-invalid'),
                     'true');
        assert.deepEqual(await box(page, 'level').evaluate((e) =>
            [e.selectionStart, e.selectionEnd, e === document.activeElement]),
            [0, 4, true]);
        /* Over the browser's own focus ring, or nobody sees it. */
        assert.equal(await box(page, 'level').evaluate((e) =>
            getComputedStyle(e).outlineStyle), 'dashed');
        await page.keyboard.type('6');
        assert.equal(await box(page, 'level').getAttribute('aria-invalid'), null);
        await box(page, 'level').fill('loud');
        await page.keyboard.press('Enter');
        await page.keyboard.press('Escape');
        assert.equal(await box(page, 'level').count(), 0);
        assert.equal(await value(page, 'level'), 50);
        assert.deepEqual(await log(page), []);
    });

    await check('a wheel notch and then a poll of the old value still end in change', async (page) =>
    {
        const c = await middle(page, 'level');

        await slider(page, 'level').focus();
        await page.mouse.move(c.x, c.y);
        await page.mouse.wheel(0, -100);
        await wait(page, 30);
        await set(page, 'level', 50);
        assert.equal(await value(page, 'level'), 51);
        await wait(page, SETTLED_MS);
        assert.deepEqual(await kinds(page), ['input', 'change']);
    });

    await check('small notches add up however far apart', async (page) =>
    {
        const c = await middle(page, 'level');

        await slider(page, 'level').focus();
        await page.mouse.move(c.x, c.y);
        for (let i = 0; i < 3; i++)
        {
            await page.mouse.wheel(0, -15);
            await wait(page, SETTLED_MS);
        }
        assert.equal(await value(page, 'level'), 51);
    });

    await check('a change handler may set the value, after a drag, typing or a key', async (page) =>
    {
        await page.$eval('#level', (k) => k.addEventListener('change',
            () => k.value = Math.round(k.value / 10) * 10));
        await drag(page, 'level', [40, 0]);
        assert.equal(await value(page, 'level'), 70, 'drag');
        await number(page, 'level').click();
        await page.keyboard.type('47');
        await page.keyboard.press('Enter');
        assert.equal(await value(page, 'level'), 50, 'typed');
        await page.keyboard.press('PageUp');
        await page.keyboard.press('ArrowUp');
        assert.equal(await value(page, 'level'), 60, 'key');
    });

    await check('locking mid drag ends it, and mid typing drops the text', async (page) =>
    {
        const lock = (on) => page.$eval('#level', (k, x) => k.locked = x, on);
        const c = await hold(page, 'level', [27, 0]);

        await log(page);
        await lock(true);
        assert.deepEqual(await kinds(page), ['change']);
        await page.mouse.move(c.x + 80, c.y);
        await page.mouse.up();
        assert.equal(await value(page, 'level'), 60);
        await lock(false);
        await number(page, 'level').click();
        await page.keyboard.type('77');
        await lock(true);
        assert.equal(await box(page, 'level').count(), 0);
        assert.equal(await focused(page), 'level');
        await page.keyboard.press('Enter');
        assert.equal(await value(page, 'level'), 60);
        assert.deepEqual(await log(page), []);
    });

    await check('one that widens takes values past its range, and its travel widens to them', async (page) =>
    {
        await page.$eval('#level', (k) => k.setAttribute('widens', ''));
        await set(page, 'level', 150);
        assert.equal(await value(page, 'level'), 150);
        await set(page, 'level', 50);
        await slider(page, 'level').focus();
        await page.keyboard.press('End');
        assert.equal(await value(page, 'level'), 150, 'stays widened');
        await number(page, 'level').click();
        await page.keyboard.type('-40');
        await page.keyboard.press('Enter');
        assert.equal(await value(page, 'level'), -40);
        await page.keyboard.press('Home');
        assert.equal(await value(page, 'level'), -40);
        await page.$eval('#level', (k) => k.widens = false);
        assert.equal(await value(page, 'level'), 0);
    });

    await check('a knob removed or moved while someone types keeps nothing and says nothing', async (page) =>
    {
        for (const how of ['itself', 'parent', 'moved'])
        {
            await page.reload();
            await page.waitForSelector('#level input');
            await number(page, 'level').click();
            await page.keyboard.type('7');

            const [after, heard] = await page.$eval('#level', async (k, how) =>
            {
                const heard = [];

                for (const type of ['input', 'change'])
                    k.addEventListener(type, () => heard.push(type));
                if (how === 'itself')
                    k.remove();
                else if (how === 'parent')
                    k.parentElement.replaceChildren();
                else
                    document.body.append(k);
                await new Promise((ok) => setTimeout(ok, 20));
                return [k.value, heard];
            }, how);

            assert.deepEqual([after, heard], [50, []], how);
        }
    });

    await check('a size set as a property sizes it', async (page) =>
    {
        const widths = await page.$eval('#level', (k) => ['l', 's', 'm'].map((s) =>
        {
            k.size = s;
            return k.querySelector('svg').getBoundingClientRect().width;
        }));

        assert.deepEqual(widths, [76, 30, 50]);
    });

    await check('a drag whose release was lost ends at the next move', async (page) =>
    {
        await page.$eval('#level', (k) => k.addEventListener('pointerdown',
            (e) => window.id = e.pointerId, true));

        const c = await hold(page, 'level', [27, 0]);

        await log(page);
        await page.$eval('#level .knob-face', (f, x) => f.dispatchEvent(
            new PointerEvent('pointermove', { pointerId: window.id,
                pointerType: 'mouse', clientX: x, buttons: 0 })), c.x + 90);
        assert.equal(await value(page, 'level'), 60);
        assert.deepEqual(await kinds(page), ['change']);
        await page.mouse.up();
    });

    await check('no context menu during a drag', async (page) =>
    {
        const allowed = () => page.$eval('#level .knob-face', (f) =>
            f.dispatchEvent(new MouseEvent('contextmenu',
                                           { bubbles: true, cancelable: true })));

        assert.equal(await allowed(), true);
        await hold(page, 'level', [27, 0]);
        assert.equal(await allowed(), false);
        await page.mouse.up();
    });

    await check('without popovers it shows no bubble, turns and says change', async (page) =>
    {
        await page.addInitScript(() =>
        {
            const matches = Element.prototype.matches;

            delete HTMLElement.prototype.showPopover;
            Element.prototype.matches = function (s)
            {
                if (s.includes('popover-open'))
                    throw new SyntaxError('unknown pseudo-class');
                return matches.call(this, s);
            };
        });
        await page.reload();
        await page.waitForSelector('#level input');
        assert.equal(await page.locator('#level .knob-bubble')
            .getAttribute('hidden'), '');
        await drag(page, 'level', [27, 0]);
        assert.equal(await value(page, 'level'), 60);
        assert.equal((await kinds(page)).at(-1), 'change');
    });

    for (const [colorScheme, cap, ink] of
         [['light', 'rgb(255, 255, 255)', 'rgb(35, 28, 38)'],
          ['dark', 'rgb(58, 51, 62)', 'rgb(237, 231, 239)']])
        await check(`without light-dark() the colors are right in ${colorScheme}`, async (page) =>
        {
            await page.route('**/knob.css', async (route) =>
            {
                const css = await (await route.fetch()).text();

                await route.fulfill({ contentType: 'text/css',
                    body: css.replaceAll('light-dark(', 'no-such(') });
            });
            await page.reload();
            await page.waitForSelector('#level input');
            assert.deepEqual(await page.$eval('#level', (k) =>
                [getComputedStyle(k.querySelector('circle[data-part=cap]:last-of-type')).fill,
                 getComputedStyle(k).color]), [cap, ink]);
        }, { colorScheme });

    await check('a page that sets color-scheme itself gets those colors', async (page) =>
    {
        await page.addStyleTag({ content: ':root { color-scheme: dark }' });
        assert.equal(await page.$eval('#level',
            (k) => getComputedStyle(k).color), 'rgb(237, 231, 239)');
    }, { colorScheme: 'light' });

    await check('an input handler may move or remove the knob mid drag', async (page) =>
    {
        for (const how of ['move', 'remove'])
        {
            await page.reload();
            await page.waitForSelector('#level input');
            await page.$eval('#level', (k, how) => k.addEventListener('input',
                () => how === 'move' ? document.body.append(k) : k.remove(),
                { once: true }), how);
            await drag(page, 'level', [27, 0], [52, 0]);
        }
    });

    await check('a knob its change handler removes as the next act begins can be set again', async (page) =>
    {
        for (const how of ['press', 'type'])
        {
            await page.reload();
            await page.waitForSelector('#level input');
            await page.$eval('#level', (k) =>
            {
                window.knob = k;
                k.addEventListener('change', () => k.remove(), { once: true });
            });

            const at = await page.locator('#level .knob-face').boundingBox();

            await slider(page, 'level').focus();
            await page.mouse.move(at.x + at.width / 2, at.y + at.height / 2);
            await page.mouse.wheel(0, -100);
            await page.waitForFunction(() => window.knob.value !== 50);
            if (how === 'press')
                await page.mouse.down();
            else
                await page.keyboard.press('Enter');
            assert.deepEqual(await page.evaluate(() =>
            {
                window.knob.value = 12;
                return [window.knob.isConnected, window.knob.value];
            }), [false, 12], how);
            await page.mouse.up();
        }
    });

    await check('an input handler may move the knob under a finger, leaving no bubble', async (page, context) =>
    {
        await page.$eval('#level', (k) => k.addEventListener('input',
            () => document.querySelector('#knobs').append(k), { once: true }));

        const { f, c } = await fingerOn(page, context, 'level');

        await f.to(c.x + 31, c.y);
        await f.up();
        assert.equal(await page.locator('#level .knob-bubble').evaluate(
            (e) => e.matches(':popover-open')), false);
    }, { touch: true });

    await check('Enter held down opens the box once and leaves it open', async (page) =>
    {
        await slider(page, 'level').focus();

        const open = [];

        for (let i = 0; i < 4; i++)
        {
            await page.keyboard.down('Enter');
            open.push(await box(page, 'level').count());
        }
        await page.keyboard.up('Enter');
        assert.deepEqual(open, [1, 1, 1, 1]);
    });

    await check('removing an attribute brings back its default', async (page) =>
    {
        const got = await page.$eval('#level', (k) =>
        {
            for (const a of ['value', 'default', 'max', 'label', 'unit'])
                k.removeAttribute(a);
            return [k.value, k.default, k.max, k.label, k.unit];
        });

        assert.deepEqual(got, [0, 0, 1, '', '']);
    });

    await check('a clicked knob has a thin ring, and the first key the full one', async (page) =>
    {
        const ring = () => page.$eval('#level', (k) =>
        {
            const s = getComputedStyle(k);

            return [s.outlineStyle, s.outlineWidth, s.outlineColor];
        });
        const c = await middle(page, 'level');

        await page.mouse.click(c.x, c.y);
        assert.deepEqual(await ring(), ['solid', '1px', 'rgb(130, 120, 138)']);
        await page.keyboard.press('Shift');
        assert.equal((await ring())[1], '1px', 'a modifier alone');
        await page.keyboard.press('ArrowUp');
        assert.deepEqual(await ring(), ['solid', '2px', 'rgb(35, 28, 38)']);
    }, { colorScheme: 'light' });

    await check('in forced colors a locked knob\'s name and number are gray', async (page) =>
    {
        const colors = await page.evaluate(() =>
        {
            const probe = document.body.appendChild(
                document.createElement('span'));

            probe.style.color = 'GrayText';

            const of = (s) =>
                getComputedStyle(document.querySelector(s)).color;

            return [getComputedStyle(probe).color, of('#locked .knob-name'),
                    of('#locked .knob-number'), of('#level .knob-name')];
        });

        assert.equal(colors[1], colors[0]);
        assert.equal(colors[2], colors[0]);
        assert.notEqual(colors[3], colors[0]);
    }, { forcedColors: 'active' });

    await check('the name row grows with the name, and takes no room without one', async (page) =>
    {
        const got = await page.evaluate(() =>
        {
            const k = document.querySelector('#level');
            const name = k.querySelector('.knob-name');

            k.label = 'The time it takes for the whole thing to come up';

            const r = name.getBoundingClientRect();
            const outer = document.querySelector('#labelled');

            return { inside: r.top - k.getBoundingClientRect().top,
                     under: k.querySelector('.knob-face')
                         .getBoundingClientRect().top - r.bottom,
                     outside: outer.querySelector('.knob-face')
                         .getBoundingClientRect().top -
                         outer.getBoundingClientRect().top };
        });

        assert.ok(got.inside >= -0.5 && got.under >= -0.5,
                  JSON.stringify(got));
        assert.equal(got.outside, 0);
    });

    await check('at 200% text and 320 px, minus, box and plus fit', async (page, context) =>
    {
        await page.addStyleTag({ content: ':root { font-size: 200% }' });

        const f = await finger(page, context);
        const r = await number(page, 'level').boundingBox();

        await f.tap(r.x + r.width / 2, r.y + 10);

        const parts = await page.$$eval('#level .knob-edit > *', (all) =>
            all.map((e) =>
            {
                const b = e.getBoundingClientRect();

                return [b.left, b.right, b.width];
            }));

        assert.equal(parts.length, 3);
        assert.ok(parts[0][0] >= 0 && parts[2][1] <= 320,
                  JSON.stringify(parts));
        assert.ok(parts[0][2] >= 44 && parts[2][2] >= 44);
    }, { touch: true, viewport: { width: 320, height: 700 } });

    await check('a pinch on a knob still zooms', async (page) =>
    {
        assert.equal(await page.$eval('#level .knob-face',
            (e) => getComputedStyle(e).touchAction), 'pan-y pinch-zoom');
    });

    await check('the same value writes nothing, and a new one keeps the cap\'s nodes', async (page) =>
    {
        const got = await page.$eval('#level', (k) =>
        {
            const heard = new MutationObserver(() => {});
            const nodes = () => [...k.querySelectorAll('[data-part=cap]')];
            const cap = nodes();

            heard.observe(k, { subtree: true, childList: true,
                               attributes: true, characterData: true });
            k.value = 50;
            k.max = 100;

            const same = heard.takeRecords().length;

            k.value = 70;
            return { same, changed: heard.takeRecords().length, caps: cap.length,
                     kept: nodes().every((n, i) => n === cap[i]) };
        });

        assert.equal(got.same, 0);
        assert.ok(got.changed > 0 && got.caps > 0 && got.kept,
                  JSON.stringify(got));
    });

    await check('double-click goes back to the default', async (page) =>
    {
        const c = await middle(page, 'level');

        await page.mouse.dblclick(c.x, c.y);
        assert.equal(await value(page, 'level'), 25);
        assert.deepEqual(await kinds(page), ['input', 'change']);
    });

    await check('a finger turns sideways, after 6 px', async (page, context) =>
    {
        let { f, c } = await fingerOn(page, context, 'level');

        await f.to(c.x + 6, c.y);
        assert.equal(await value(page, 'level'), 50);
        await f.to(c.x + 31, c.y);
        assert.equal(await value(page, 'level'), 60);
        await f.to(c.x - 19, c.y);
        assert.equal(await value(page, 'level'), 40);
        await f.up();
        assert.equal((await kinds(page)).at(-1), 'change');
    }, { touch: true });

    await check('a finger moving up or down on a knob scrolls the panel and turns nothing', async (page, context) =>
    {
        const { f, c } = await fingerOn(page, context, 'level');

        await f.to(c.x + 4, c.y - 150);
        await f.up();
        await wait(page, 300);
        assert.ok(await scrolled(page) > 50, 'the panel did not scroll');
        assert.equal(await value(page, 'level'), 50);
        assert.deepEqual(await log(page), []);
    }, { touch: true });

    await check('a slanted swipe on a knob scrolls the panel and turns nothing', async (page, context) =>
    {
        const { f, c } = await fingerOn(page, context, 'level');

        await f.to(c.x + 90, c.y - 140);
        await f.up();
        await wait(page, 300);
        assert.ok(await scrolled(page) > 50, 'the panel did not scroll');
        assert.equal(await value(page, 'level'), 50);
        assert.deepEqual(await log(page), []);
    }, { touch: true });

    await check('a finger the browser takes back leaves the value it found', async (page, context) =>
    {
        await page.$eval('#level', (k) => k.addEventListener('pointerdown',
            (e) => window.id = e.pointerId, true));

        const { f, c } = await fingerOn(page, context, 'level');

        await f.to(c.x + 31, c.y);
        assert.equal(await value(page, 'level'), 60);
        await log(page);
        await page.$eval('#level .knob-face', (k) => k.dispatchEvent(
            new PointerEvent('pointercancel', { pointerId: window.id })));
        assert.equal(await value(page, 'level'), 50);
        assert.deepEqual(await kinds(page), ['input']);
        await f.up();
    }, { touch: true });

    await check('a finger that slides away turns slower, and the panel stays put', async (page, context) =>
    {
        await page.$eval('#panel', (p) => p.scrollTop = 40);

        const { f, c } = await fingerOn(page, context, 'level');

        await f.to(c.x + 31, c.y);
        await f.to(c.x + 31, c.y + 170);
        assert.equal(await value(page, 'level'), 60);
        await f.to(c.x + 156, c.y + 170);
        assert.equal(await value(page, 'level'), 65);
        await f.to(c.x + 156, c.y);
        await f.to(c.x + 181, c.y);
        assert.equal(await value(page, 'level'), 75);
        await f.up();
        assert.equal(await scrolled(page), 40);
    }, { touch: true });

    await check('under a finger the value shows above the knob, outside the panel if need be', async (page, context) =>
    {
        const bubble = page.locator('#level .knob-bubble');
        const { f, c } = await fingerOn(page, context, 'level');

        assert.equal(await bubble.isVisible(), false);
        await f.to(c.x + 31, c.y);
        assert.equal(await bubble.isVisible(), true);
        assert.equal(await bubble.textContent(), '60 %');

        const b = await bubble.boundingBox();
        const face = await page.locator('#level .knob-face').boundingBox();
        const panel = await page.locator('#panel').boundingBox();

        assert.ok(b.y + b.height <= face.y, 'not above the knob');
        assert.ok(b.y < panel.y && b.y >= 0 && b.x >= 0, `at ${b.x},${b.y}`);
        /* The top layer is what keeps the panel from clipping it. */
        assert.ok(await bubble.evaluate((e) => e.matches(':popover-open')));
        await f.up();
        assert.equal(await bubble.isVisible(), false);
    }, { touch: true });

    await check('no value above the knob for a mouse', async (page) =>
    {
        await hold(page, 'level', [27, 0]);
        assert.equal(await value(page, 'level'), 60);
        assert.equal(await page.locator('#level .knob-bubble').isVisible(), false);
        await page.mouse.up();
    });

    await check('a finger on the number brings minus and plus, which step and leave the box open', async (page, context) =>
    {
        const f = await finger(page, context);
        const tap = async (where) =>
        {
            const r = await where.boundingBox();

            await f.tap(r.x + r.width / 2, r.y + r.height / 2);
        };
        const steps = page.locator('#level .knob-step');

        await tap(number(page, 'level'));
        assert.equal(await steps.count(), 2);
        for (const e of [steps.nth(0), steps.nth(1), box(page, 'level')])
        {
            const r = await e.boundingBox();

            assert.ok(r.width >= 44 && r.height >= 44, `${r.width}x${r.height}`);
        }
        await tap(steps.nth(1));
        await tap(steps.nth(1));
        assert.equal(await value(page, 'level'), 52);
        await tap(steps.nth(0));
        assert.equal(await value(page, 'level'), 51);
        assert.equal(await box(page, 'level').inputValue(), '51');
        assert.ok(await box(page, 'level').evaluate(
            (e) => e === document.activeElement));
    }, { touch: true });

    await check('a finger tapping twice goes back to the default', async (page, context) =>
    {
        const f = await finger(page, context);
        const c = await middle(page, 'level');

        await f.tap(c.x, c.y);
        assert.equal(await value(page, 'level'), 50);
        await f.tap(c.x, c.y);
        assert.equal(await value(page, 'level'), 25);
    }, { touch: true });

    await check('opening the box moves nothing, and it stays on the screen', async (page) =>
    {
        const where = () => page.evaluate(() => ({
            panel: [document.querySelector('#panel').scrollWidth,
                    document.documentElement.scrollWidth],
            knobs: [...document.querySelectorAll('turn-knob')].map((k) =>
            {
                const r = k.getBoundingClientRect();

                return [r.x, r.y, r.width, r.height];
            }),
        }));
        const before = await where();

        await number(page, 'level').click();
        assert.deepEqual(await where(), before);

        const r = await page.locator('#level .knob-edit').boundingBox();

        assert.ok(r.x >= 8, `the box starts at ${r.x}`);
    }, { viewport: { width: 390, height: 700 } });

    await check('the box with minus and plus stays on the screen at an edge', async (page, context) =>
    {
        const f = await finger(page, context);
        const r = await number(page, 'level').boundingBox();
        const width = () => page.$eval('#panel', (p) => p.scrollWidth);
        const before = await width();

        await f.tap(r.x + r.width / 2, r.y + 10);

        const edit = await page.locator('#level .knob-edit').boundingBox();

        assert.ok(edit.x >= 8 && edit.x + edit.width <= 382,
                  `${edit.x} to ${edit.x + edit.width}`);
        assert.equal(await width(), before);
    }, { touch: true });

    await check('only the pointer and the arc move; the cap stays as it was', async (page) =>
    {
        const parts = () => page.$eval('#level svg', (s) =>
        {
            const of = (which) => [...s.querySelectorAll(which)]
                .map((e) => e.outerHTML).join();

            return { cap: of('[data-part=cap]'),
                     moving: of('[data-part=pointer], [data-part=value]') };
        });
        const before = await parts();

        await drag(page, 'level', [52, 0]);

        const after = await parts();

        assert.ok(before.cap.length > 0);
        assert.equal(after.cap, before.cap);
        assert.notEqual(after.moving, before.moving);
    });

    await check('name above, value and unit below, a two-way arrow, and no animation', async (page) =>
    {
        const y = async (s) => (await page.locator(`#tone ${s}`).boundingBox()).y;

        assert.ok(await y('.knob-name') < await y('.knob-face'));
        assert.ok(await y('.knob-face') < await y('.knob-number'));
        assert.equal(await number(page, 'tone').textContent(), '600 Hz');
        assert.equal(await page.$eval('#tone .knob-face',
            (e) => getComputedStyle(e).cursor), 'ns-resize');
        await drag(page, 'tone', [52, 0]);

        const moving = await page.evaluate(() =>
            document.getAnimations().length +
            [...document.querySelectorAll('turn-knob, turn-knob *')].filter(
                (e) => getComputedStyle(e).transitionDuration !== '0s').length);

        assert.equal(moving, 0);
    });

    await check('one that cannot be changed is dimmed, readable and reachable, and nothing turns it', async (page) =>
    {
        const input = slider(page, 'locked');

        assert.equal(await input.getAttribute('aria-disabled'), 'true');
        assert.equal(await input.getAttribute('disabled'), null);
        assert.ok(+await page.$eval('#locked svg',
            (e) => getComputedStyle(e).opacity) < 1);
        assert.equal(await number(page, 'locked').textContent(), '7');
        await drag(page, 'locked', [52, 0]);
        assert.equal(await focused(page), 'locked');
        for (const key of ['ArrowUp', 'Home', 'Delete', 'Enter'])
            await page.keyboard.press(key);
        await page.mouse.wheel(0, -100);

        const c = await middle(page, 'locked');

        await page.mouse.dblclick(c.x, c.y);
        await number(page, 'locked').click({ force: true });
        assert.equal(await page.locator('.knob-box').count(), 0);
        await input.evaluate((e) =>
        {
            e.value = 1000;
            e.dispatchEvent(new Event('input', { bubbles: true }));
        });
        await wait(page);
        assert.equal(await value(page, 'locked'), 7);
        assert.deepEqual(await log(page), []);
        assert.equal(await page.locator('#locked [data-part=cap]').count(), 0);
    });

    await check('a screen reader meets a slider with its name and value', async (page) =>
    {
        const tone = page.getByRole('slider', { name: 'Tone' });

        assert.equal(await tone.count(), 1);
        assert.equal(await tone.getAttribute('aria-valuetext'), '600 hertz');
        await drag(page, 'tone', [52, 0]);
        assert.equal(await tone.getAttribute('aria-valuetext'),
                     `${await value(page, 'tone')} hertz`);
        assert.equal(await page.getByRole('slider',
            { name: 'Outside name' }).count(), 1);
        assert.equal(await page.$eval('#level svg',
            (e) => e.getAttribute('aria-hidden')), 'true');
    });

    await check('a screen reader\'s swipe on the slider is one arrow step', async (page) =>
    {
        const input = slider(page, 'level');

        await input.fill('600');
        assert.equal(await value(page, 'level'), 51);
        assert.deepEqual(await kinds(page), ['input', 'change']);
        await input.fill('100');
        assert.equal(await value(page, 'level'), 50);
    });

    await check('44 px to touch at every size', async (page) =>
    {
        for (const id of ['large', 'level', 'small'])
            for (const part of ['.knob-face', '.knob-number'])
            {
                const r = await page.locator(`#${id} ${part}`).boundingBox();

                assert.ok(r.width >= 44 && r.height >= 44,
                          `${id} ${part}: ${r.width}x${r.height}`);
            }
    });

    await check('a focus ring', async (page) =>
    {
        const ring = () => page.$eval('#level',
            (e) => getComputedStyle(e).outlineStyle);

        assert.equal(await ring(), 'none');
        /* From the panel, which is itself a stop in some browsers. */
        await page.$eval('#panel', (p) => { p.tabIndex = 0; p.focus(); });
        await page.keyboard.press('Tab');
        assert.equal(await focused(page), 'level');
        assert.equal(await ring(), 'solid');
    });

    for (const colorScheme of ['light', 'dark'])
        await check(`contrast in ${colorScheme}`, async (page) =>
        {
            const colors = await page.$eval('#level', (k) =>
            {
                const of = (s, p) =>
                    getComputedStyle(k.querySelector(s))[p];

                return {
                    back: getComputedStyle(document.body).backgroundColor,
                    text: of('.knob-number', 'color'),
                    value: of('[data-part=value]', 'stroke'),
                    track: of('[data-part=track]', 'stroke'),
                    pointer: of('[data-part=pointer]', 'stroke'),
                    cap: of('circle[data-part=cap]:last-of-type', 'fill'),
                };
            });

            for (const [a, b, least] of [['text', 'back', 4.5],
                                         ['value', 'back', 3],
                                         ['track', 'back', 3],
                                         ['pointer', 'cap', 3]])
                assert.ok(contrast(colors[a], colors[b]) >= least,
                          `${a} on ${b}: ${contrast(colors[a], colors[b])}`);
        }, { colorScheme });

    await check('in forced colors the drawing goes, the slider shows, and a drag still turns', async (page) =>
    {
        const opacity = (s) => page.$eval(`#level ${s}`,
            (e) => getComputedStyle(e).opacity);

        assert.equal(await opacity('svg'), '0');
        assert.equal(await opacity('input[type=range]'), '1');
        await drag(page, 'level', [27, 0]);
        assert.equal(await value(page, 'level'), 60);
    }, { forcedColors: 'active' });

    await check('at 200% text it all grows and nothing is cut off', async (page) =>
    {
        const size = () => page.$eval('#tone', (k) =>
            [k.offsetWidth, k.querySelector('svg').getBoundingClientRect().width]);
        const before = await size();

        await page.addStyleTag({ content: ':root { font-size: 200% }' });

        const after = await size();

        assert.deepEqual(after, before.map((n) => n * 2));
        await set(page, 'tone', 19999.9);

        const cut = await page.$eval('#tone', (k) =>
            [...k.querySelectorAll('.knob-name, .knob-number')].filter((e) =>
            {
                const r = e.getBoundingClientRect();
                const all = k.getBoundingClientRect();

                return r.left < all.left - 1 || r.right > all.right + 1;
            }).length);

        assert.equal(cut, 0);
    });

    /* Two side by side at the top, `one' to press and `two' beside it. */
    const shaped = (page, shape) => page.evaluate((kind) =>
    {
        for (const id of ['two', 'one'])
        {
            const k = document.createElement('turn-knob');

            Object.assign(k, { id, shape: kind, label: id, max: 100,
                               default: 25, value: 50, decimals: 0 });
            document.querySelector('#knobs').prepend(k);
        }
    }, shape);

    await check('a fader and a bar take keys, the wheel, typing and a reset, and a locked one nothing', async (page) =>
    {
        for (const shape of ['knob', 'fader', 'bar'])
        {
            await shaped(page, shape);
            await log(page);
            await slider(page, 'one').focus();
            await page.keyboard.press('ArrowUp');
            assert.equal(await value(page, 'one'), 51, shape);

            const c = await middle(page, 'one');

            await page.mouse.move(c.x, c.y);
            await page.mouse.wheel(0, -100);
            await page.waitForFunction(() => window.one.value === 52);
            await wait(page, SETTLED_MS);

            const n = await number(page, 'one').boundingBox();

            await page.mouse.click(n.x + n.width / 2, n.y + n.height / 2);
            await box(page, 'one').fill('70');
            await box(page, 'one').press('Enter');
            assert.equal(await value(page, 'one'), 70, shape);
            await page.keyboard.press('Delete');
            assert.equal(await value(page, 'one'), 25, shape);
            assert.equal((await kinds(page)).join(' '),
                         'input change '.repeat(4).trim(), shape);

            await page.$eval('#one', (k) => k.locked = true);
            await page.keyboard.press('ArrowUp');
            await drag(page, 'one', [40, -40]);
            await page.mouse.click(n.x + n.width / 2, n.y + n.height / 2);
            assert.equal(await box(page, 'one').count(), 0, shape);
            assert.equal(await value(page, 'one'), 25, shape);
            assert.equal(await value(page, 'two'), 50, shape);
            await page.evaluate(() => { window.one.remove(); window.two.remove(); });
        }
    });

    await check('turnTo goes where a turn would, says nothing, and position is how far along', async (page) =>
    {
        const got = await page.$eval('#tone', (k) =>
        {
            k.turnTo(0.5);
            return [k.value, Number(k.position.toFixed(3))];
        });

        assert.deepEqual(got, [632, 0.5]);
        assert.deepEqual(await log(page), []);
    });

    await check('a fader\'s cap goes as far as the mouse, up for more, and its neighbor stays', async (page) =>
    {
        await shaped(page, 'fader');

        const cap = () => page.$eval('#one [data-part=pointer]', (e) =>
        {
            const r = e.getBoundingClientRect();

            return r.top + r.height / 2;
        });
        const face = await page.locator('#one .knob-face').boundingBox();
        const was = await cap();

        await page.mouse.move(face.x + face.width - 2, was);
        await page.mouse.down();
        await page.mouse.move(face.x + face.width - 2, was - 32, { steps: 4 });
        await page.mouse.up();

        const now = await cap();

        assert.ok(Math.abs(was - now - 30) < 1.5, `${was} to ${now}`);
        assert.ok(await value(page, 'one') > 80);
        assert.equal(await value(page, 'two'), 50);
        assert.equal(await page.$eval('#one input',
            (e) => e.getAttribute('aria-orientation')), 'vertical');
    });

    await check('a finger drags a fader by its cap, and scrolls from the rest of it', async (page, context) =>
    {
        await shaped(page, 'fader');

        const f = await finger(page, context);
        const face = await page.locator('#one .knob-face').boundingBox();
        const x = face.x + face.width / 2;
        const y = face.y + face.height / 2;

        await f.down(x, y);
        await f.to(x, y - 30);
        await f.up();
        assert.ok(await value(page, 'one') > 70);
        assert.equal(await scrolled(page), 0);

        await set(page, 'one', 0);
        await log(page);
        await f.down(x, face.y + 20);
        await f.to(x, face.y - 50);
        await f.up();
        assert.equal(await value(page, 'one'), 0);
        assert.ok(await scrolled(page) > 20);
        assert.deepEqual(await log(page), []);
    }, { touch: true });

    await check('a finger drags a bar from its number, and a tap there types', async (page, context) =>
    {
        await shaped(page, 'bar');

        const f = await finger(page, context);
        const n = await number(page, 'one').boundingBox();
        const x = n.x + n.width / 2;
        const y = n.y + n.height / 2;

        await f.down(x, y);
        await f.to(x + 56, y);
        await f.up();
        assert.equal(await value(page, 'one'), 70);
        assert.equal(await box(page, 'one').count(), 0);
        /* Chromium makes no click of a tap right on the heels of a drag. */
        await wait(page, 400);
        await f.tap(x, y);
        await box(page, 'one').waitFor();
        assert.equal(await page.locator('#one .knob-step').count(), 2);
    }, { touch: true });

    await check('in forced colors a fader is an upright slider', async (page) =>
    {
        await shaped(page, 'fader');

        const at = await slider(page, 'one').boundingBox();

        assert.ok(at.height > 2 * at.width, JSON.stringify(at));
        assert.equal(await slider(page, 'one').evaluate(
            (e) => getComputedStyle(e).writingMode), 'vertical-lr');
    }, { forcedColors: 'active' });

    await check('the page to try: fits a phone, turns by itself, lists events, switches light and dark', async (page) =>
    {
        const before = await value(page, 'moving');

        await wait(page, 500);
        assert.notEqual(await value(page, 'moving'), before);
        assert.equal(await page.locator('#events li').count(), 0);
        assert.ok(await page.evaluate(
            () => document.documentElement.scrollWidth <= window.innerWidth));
        await page.locator('#moving').scrollIntoViewIfNeeded();

        await hold(page, 'moving', [200, 0]);

        assert.equal(await value(page, 'moving'), 100);
        await wait(page, 300);
        assert.equal(await value(page, 'moving'), 100, 'the hand wins');
        await page.mouse.up();
        assert.ok(await page.locator('#events li').count() > 0);
        for (const theme of ['dark', 'light'])
        {
            await page.locator(`[data-theme=${theme}]`).click();
            assert.equal(await page.evaluate(() =>
                document.documentElement.style.colorScheme), theme);
        }
    }, { page: 'demo.html', viewport: { width: 390, height: 800 } });
}

const installed = (engine) =>
    fs.existsSync(playwright[engine].executablePath());
const engines = process.env.BROWSERS?.split(',') ??
    ['chromium', 'firefox', ...installed('webkit') ? ['webkit'] : []];

await Promise.all(engines.map(async (engine) =>
{
    const browser = await playwright[engine].launch();

    await checks(browser, engine);
    await browser.close();
}));
server.close();
process.stdout.write(failures ? `${failures} failed\n` : 'all passed\n');
process.exitCode = failures ? 1 : 0;
