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
/*
 * ringstest.mjs -- Rings, and the part picked in every view of a piece.
 *
 *   node ringstest.mjs [BUILD_DIR]
 */

import { browser, check, errors, suite, url } from './pagesuite.mjs';

import { pickMode, play, started, stop } from './controls.mjs';

/* Three chains on three channels: a ring that stays as written, one that
   changes every time round, a third of a second of it, and a tape loop. */
const PIECE = `name "Rings";
seed 5;
tempo 120;
instrument a { dsp "organ0.dsp"; };
instrument b { dsp "organ0.dsp"; };
instrument c { dsp "organ0.dsp"; };
section one 2 bars { };
section two 2 bars { };
chain still {
    stage ring gen::euclid { steps = 8; fills = 3; notes = "C3";
        period = 0.25 beats; hold = 0.1 s; };
    sink { instrument = a; };
};
chain loose {
    stage ring gen::euclid { steps = 16; fills = 5; notes = "C4 E4 G4";
        period = 0.02 s; hold = 0.01 s; drift = 1; };
    stage soft xform::level { gain = 0.5; };
    sink { instrument = b; };
};
chain tape {
    stage line gen::eno_line { notes = "C5"; period = 2 s; hold = 1 s; };
    sink { instrument = c; };
};
`;

await suite(async () =>
{
    const page = await browser.newPage({ viewport: { width: 1400,
                                                     height: 900 } });

    page.on('pageerror', (e) => errors.push(e.message));
    await page.goto(url.replace('?panes=0', ''));
    await pickMode(page, 'piece');
    await started(page);

    const settled = () => page.evaluate(() => window.solo.settled());
    const text = () => page.evaluate(() => window.solo.genText());
    const part = () => page.evaluate(() => window.solo.part());
    const view = (id) =>
        page.click(`.frameviews label:has([value="${id}"])`);
    const until = (fn, ...args) =>
        page.waitForFunction(fn, args, { timeout: 15000 })
            .then(() => true, () => false);
    const ringOf = (name) => page.evaluate((n) =>
        window.solo.rings().find((r) => r.chainName === n), name);
    const chainText = async (name) =>
    {
        const t = await text();
        const a = t.indexOf(`chain ${name} {`);

        return t.slice(a, t.indexOf('\n};', a));
    };
    const open = async (body) =>
    {
        await page.setInputFiles('#openfile', {
            name: 'rings.gen', mimeType: 'text/plain',
            buffer: Buffer.from(body) });
        await settled();
    };

    await open(PIECE);
    await until(() => window.solo.rings().length === 3);

    const shown = await page.evaluate(() => ({
        rings: window.solo.rings().map((r) => r.chainName),
        pic: document.getElementById('ringscanvas').getBoundingClientRect()
            .width,
    }));

    check(shown.rings.join() === 'still,loose,tape' && shown.pic > 200,
          'a piece with rings opens on them, one for each: ' +
          JSON.stringify(shown));

    /* Where a step of a ring is, on the screen. */
    const at = async (name, step) =>
    {
        const r = await ringOf(name);
        const p = await page.evaluate(([c, s, n]) =>
            window.solo.ringStep(c, s, n), [r.chain, r.stage, step]);
        const box = await page.locator('#ringscanvas').boundingBox();

        return [box.x + p.x, box.y + p.y];
    };

    /* One pick, from each view. */
    const before = await text();

    await page.mouse.click(...await at('loose', 3));
    check(await until(() => window.solo.part()?.chainName === 'loose') &&
          await until(() => document.getElementById('paramchan').value ===
                            '1') && await text() === before,
          'a press on a ring picks its part and its channel, and writes ' +
          'nothing');

    await view('sessionview');
    await page.click('#sessiongrid [data-c="0"]:has-text("tape")');
    check(await until(() => window.solo.part()?.chainName === 'tape') &&
          await page.$eval('#partdrift', (d) => d.hidden),
          'a name pressed in Session picks that part, which has no changes ' +
          'to keep');

    const marked = () => page.$$eval('#sessiongrid [aria-current]',
                                     (all) => all.map((th) => th.textContent)
                                         .join());

    check(/^\W*tape$/.test(await marked()),
          `and is the one marked there: ${await marked()}`);

    await view('composerview');

    const [x, y, w] = await page.evaluate(() => window.solo.stageAt(0, 0));
    const canvas = await page.locator('#composer').boundingBox();

    await page.mouse.click(canvas.x + x + w / 2, canvas.y + y + 8);
    check(await until(() => window.solo.part()?.chainName === 'still'),
          'a stage pressed on the canvas picks its part');

    await page.selectOption('#keychan', { label: '2' });
    check(await until(() => window.solo.part()?.chainName === 'loose'),
          'and a channel picked picks the part that plays on it');


    /* Somewhere on the canvas with nothing on it. */
    await page.mouse.click(canvas.x + canvas.width - 6,
                           canvas.y + canvas.height - 6);
    await page.waitForTimeout(400);
    check((await part()).chainName === 'loose',
          'a press on the bare canvas leaves the part that was picked');

    await view('ringsview');

    /* A ring turned. */
    await page.mouse.move(...await at('still', 0));
    await page.mouse.down();
    await page.mouse.move(...await at('still', 1), { steps: 4 });
    await page.mouse.move(...await at('still', 2), { steps: 4 });
    await page.mouse.up();
    check(await until(() => /rotate = 6;/.test(window.solo.genText())) &&
          /rotate = 6;/.test(await chainText('still')) &&
          !/rotate/.test(await chainText('loose')),
          'a ring dragged round by two steps is turned by two in the piece');
    await settled();
    check(await until(() => document.querySelectorAll(
              '#partquick turn-knob')[1]?.value === 6),
          'and its Turn knob is where that left it');

    /* Another part picked with the ring still in the hand. */
    await page.mouse.move(...await at('still', 0));
    await page.mouse.down();
    await page.mouse.move(...await at('still', 1), { steps: 4 });
    await page.selectOption('#keychan', { label: '2' });

    const passed = await until(
        () => window.solo.part()?.chainName === 'loose');

    await page.mouse.up();
    check(passed &&
          await until(() => /rotate = 5;/.test(window.solo.genText())) &&
          !/rotate/.test(await chainText('loose')),
          'a ring let go after another is picked is still the one turned');
    await settled();

    const said = (name) => until(([n]) => document.getElementById('ringsheard')
        .textContent.startsWith(`${n}: `), name);

    await page.focus('#ringscanvas');
    await page.keyboard.press('ArrowUp');

    const first = await said('still');

    await page.focus('#keychan');
    await page.selectOption('#keychan', { label: '1' });
    await page.selectOption('#keychan', { label: '2' });
    await until(() => window.solo.part()?.chainName === 'loose');
    await page.focus('#ringscanvas');
    check(first && await said('loose'),
          'the ring picked is said as the keyboard comes to it');
    await page.keyboard.press('ArrowUp');
    await until(() => window.solo.part()?.chainName === 'still');
    await page.keyboard.press('ArrowRight');
    check(await until(() => /rotate = 4;/.test(window.solo.genText())),
          'and the right arrow turns it one more');

    const spoken = () => page.textContent('#ringsheard');

    check(await until(() => /^still: 8 steps, hits on (\d, ){2}\d$/.test(
              document.getElementById('ringsheard').textContent)),
          `which a screen reader is told: ${await spoken()}`);
    await page.keyboard.press('ArrowDown');
    check(await until(() => window.solo.part()?.chainName === 'loose'),
          'the down arrow picks the next ring in');

    /* A knob. */
    const knob = '#partquick turn-knob input[type="range"]';
    const names = await page.$$eval('#partquick turn-knob',
                                    (all) => all.map((k) => k.label));

    check(names.join() === 'Hits,Turn,Drift,Changes at once',
          `its knobs are beside it: ${names.join(', ')}`);

    await page.locator(knob).first().focus();
    await page.keyboard.press('ArrowUp');
    check(await until(() => /fills = 6;/.test(window.solo.genText())) &&
          /fills = 6;/.test(await chainText('loose')),
          'a hit more by its knob is written into the piece');

    /* As many hits as there are steps, however many that is now. */
    const most = () => page.$eval('#partquick turn-knob', (k) => k.max);
    const mostWas = await most();

    await page.click('#partall summary');
    await page.fill('#partrows [data-row="steps"] input[type="number"]', '20');
    await page.keyboard.press('Enter');
    check(mostWas === 16 && await until(() => document.querySelector(
              '#partquick turn-knob').max === 20),
          `more steps leave room for more hits: ${mostWas}, ${await most()}`);
    await settled();
    await page.click('#undo');
    await settled();

    /* A knob for the ring that does not drift, in one step. */
    await view('sessionview');

    const undrifted = await text();

    await page.click('#sessiondrift');
    await settled();
    check(/^@drift = 0;/m.test(await text()) &&
          /drift = @drift;/.test(await chainText('still')) &&
          /drift = 1;/.test(await chainText('loose')) &&
          await page.$eval('#sessiondrift', (b) => b.hidden) &&
          await until(() => /^@drift/.test(document.activeElement
              .closest('tr')?.cells[0].textContent)),
          'Add Drift gives it a knob, and the keyboard goes to its row');
    await page.click('#undo');
    await settled();
    check(await text() === undrifted &&
          await page.$eval('#sessiondrift', (b) => !b.hidden),
          'and one Undo takes that back');

    /* Kept, and put back; from a view with no ring in it. */
    await play(page);
    check(await until(() => !document.getElementById('partkeep').disabled),
          'a ring drifts in the part panel whichever view is showing');

    const drifted = await until(() => window.solo.rings()
        .find((r) => r.chainName === 'loose')?.changes !== '');

    await stop(page);
    await settled();

    const changes = (await ringOf('loose')).changes;

    check(drifted && !/changes/.test(await text()),
          `a ring that drifts says where it has got to: ${changes}`);

    await page.click('#partkeep');
    check(await until(([c]) => window.solo.genText()
              .includes(`changes = "${c}";`), changes),
          'Keep writes that into the piece');
    await settled();
    check(await until(() => /and kept$/.test(
              document.getElementById('partsaid').textContent)) &&
          await page.$eval('#partkeep', (b) => b.disabled),
          'and there is then no more to keep');
    await page.click('#undo');
    await settled();
    check(!/changes/.test(await text()), 'and Undo takes it out');

    /* A tape loop and a grid: picked, and not turned or drawn on. */
    await open(PIECE + `chain grid {
    stage ring gen::grid { notes = "C2 D2"; rows = 2; steps = 4;
        cells = "x.../x.x."; listen = 0; };
    sink { instrument = c; };
};
`);
    await until(() => window.solo.rings().length === 4);
    await view('ringsview');

    const asOpened = await text();

    for (const [name, words] of [['tape', 'at most one note each time round'],
                                 ['grid', '4 steps, hits on 1, 3']])
    {
        await page.mouse.click(...await at('still', 0));
        await until(() => window.solo.part()?.chainName === 'still');
        await page.mouse.move(...await at(name, 0));
        await page.mouse.down();
        await page.mouse.move(...await at('still', 4), { steps: 6 });
        await page.mouse.up();

        const took = await until(
            ([n]) => window.solo.part()?.chainName === n, name);

        await page.focus('#ringscanvas');
        await page.keyboard.press('ArrowRight');
        await settled();
        check(took && await until(([t]) => document
                  .getElementById('ringsheard').textContent === t,
                  `${name}: ${words}`) &&
              await text() === asOpened &&
              await page.$eval('#partdrift', (d) => d.hidden),
              `a ${name}'s ring picks it, a drag writes nothing, and it has ` +
              `no changes to keep: ${await spoken()}`);
    }

    await view('sessionview');

    /* A part on two channels, and two rings in it. */
    await open(PIECE.replace('instrument c {',
                             'instrument d { dsp "organ0.dsp"; };\ninstrument c {')
        .replace('chain tape {', `chain twin {
    stage low gen::euclid { steps = 8; fills = 2; notes = "C2"; };
    stage high gen::euclid { steps = 8; fills = 2; notes = "C5"; };
    sink { instrument = b; };
    sink { instrument = d; };
};
chain tape {`));

    const second = await page.$$eval('#keychan option', (all) => all
        .map((o) => o.label).find((l) => /^3\b/.test(l)));

    await page.selectOption('#keychan', { label: second });
    check(await until(() => window.solo.part()?.chainName === 'twin'),
          'the second channel a part plays on picks it');
    await view('ringsview');
    await page.focus('#ringscanvas');
    check(await until(() => /^twin low: /.test(
              document.getElementById('ringsheard').textContent)),
          `its rings are told apart in words: ${await spoken()}`);
    await view('sessionview');

    /* A part on no channel, left for a channel's. */
    await open(PIECE.replace('sink { instrument = c; };',
                             'sink { knob = @swell; };')
        .replace('section one', '@swell = 1;\nsection one'));
    await page.click('#sessiongrid [data-c="0"]:has-text("tape")');

    const silent = await until(
        () => window.solo.part()?.chainName === 'tape') &&
        /^tape$/.test(await marked());

    await page.selectOption('#keychan', { label: '1' });
    check(silent && await until(
              () => window.solo.part()?.chainName === 'still'),
          'a channel picked leaves a part that plays on none');

    await view('ringsview');
    await open(PIECE.replace('drift = 1;', 'changes = "5>6";'));
    await until(() => window.solo.rings()
        .find((r) => r.chainName === 'loose')?.changes === '5>6');
    await page.mouse.click(...await at('loose', 0));
    await until(() => window.solo.part()?.chainName === 'loose');
    await page.click('#partback');
    check(await until(() => window.solo.rings()
              .find((r) => r.chainName === 'loose')?.changes === '') &&
          /changes = "";/.test(await chainText('loose')),
          'As written puts back a pattern that was kept');

    /* Each kind of loop is enough for a piece to have the view. */
    const offered = [];

    for (const stage of ['gen::eno_line { period = 2 s; }',
                         'gen::grid { steps = 4; }',
                         'gen::arp { }'])
    {
        await open(`name "One";
chain one { stage s ${stage}; sink { channel = 1; }; };
`);
        offered.push(await page.$$eval('.frameviews [value="ringsview"]',
            (all) => all.some((i) => i.closest('label').checkVisibility())));
    }

    check(offered.join() === 'true,true,false',
          `a tape loop or a grid alone is a piece with rings: ${offered}`);

    await page.close();
}, 'ringstest: the rings and the part picked agree in every view');
