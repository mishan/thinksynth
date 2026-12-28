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
 */

/*
 * livecheck.mjs -- a page livepage.mjs makes, played in a headless Chromium
 * at a phone's width: what is heard follows the knobs, the setting chosen
 * and the text typed.
 *
 *   node wasm/web/livecheck.mjs [build-web/sdk]
 */

import './headless.mjs';

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

import { chromium } from 'playwright';

import { buildPage } from './livepage.mjs';
import { serve } from './serve.mjs';

let failures = 0;

function check (cond, what)
{
    process.stdout.write(`${cond ? 'ok  ' : 'FAIL'}  ${what}\n`);
    failures += cond ? 0 : 1;
}

const PAGE = `export default {
    title: 'A check',
    texts: ['C3 E3 G3 C3', 'A2 C3'],
    start: { A: { voice: 'speak' }, B: { voice: 'sing', step: 0.6 } },
    groups: [{ title: 'Playing', knobs: [
        { name: 'step', label: 'Step', min: 0.1, max: 3, step: 0.1, def: 0.3 },
        { name: 'level', label: 'Level', min: 0, max: 1, step: 0.1, def: 0.8,
          now: true },
    ] }],
    piece: (text, s) => \`name "check";
tempo 240;
@level = \${s.level};
instrument v { dsp "\${s.voice}.dsp"; amp = 100; level = @level; };
chain c {
    stage n gen::lsystem { axiom = "\${'F'.repeat(text.split(' ').length)}";
        depth = 0; notes = "\${text}"; step = \${s.step} s; hold = 0.1 s; };
    sink { instrument = v; };
};
section all \${text.split(' ').length * s.step} s { };
section end;\`,
};`;

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'livecheck-'));

fs.writeFileSync(path.join(dir, 'check.mjs'), PAGE);
await buildPage(path.join(dir, 'check.mjs'), path.join(dir, 'page'),
                process.argv[2]);

const site = await serve(path.join(dir, 'page'), 0, '127.0.0.1', null);
const browser = await chromium.launch();

try
{
    const page = await browser.newPage({ viewport: { width: 360,
                                                     height: 800 } });
    const errors = [];

    page.on('pageerror', (e) => errors.push(e.message));
    page.on('response', (r) => r.ok() || errors.push(`${r.status()} ${r.url()}`));

    /* What reaches the speakers, by the context's own clock. */
    await page.addInitScript(() =>
    {
        const connect = AudioNode.prototype.connect;

        window.loud = [];
        window.outputs = 0;
        AudioNode.prototype.connect = function (to, ...rest)
        {
            if (to === this.context.destination)
            {
                const ear = new AnalyserNode(this.context);

                window.outputs++;
                const heard = new Float32Array(ear.fftSize);

                connect.call(this, ear);
                setInterval(() =>
                {
                    ear.getFloatTimeDomainData(heard);
                    if (Math.max(...heard) > 0.02)
                        window.loud.push(this.context.currentTime);
                }, 10);
            }
            return connect.call(this, to, ...rest);
        };
    });
    await page.goto(`http://127.0.0.1:${site.address().port}/`);

    const button = (name) => page.getByRole('button', { name });
    const knob = (name, value) => page.getByLabel(name).fill(String(value));
    const stopped = () => page.waitForFunction(() =>
        document.querySelector('.bar button').textContent === 'Play');
    const forget = () => page.evaluate(() => { window.loud = []; });
    const sounds = (timeout = 5000) => page.waitForFunction(() => window.loud.length > 0,
                                             null, { timeout });

    /* From the first of it to the last, in seconds. */
    const once = async () =>
    {
        await forget();
        await button('Play').click();
        await sounds();
        await stopped();
        return page.evaluate(() => window.loud.at(-1) - window.loud[0]);
    };

    await button('Loop').click();

    /* Everything touched while the synth is still loading. */
    await page.route('**/thinkweb.wasm', (r) =>
        setTimeout(() => r.continue(), 1000));
    await button('Play').click();
    await button('Setting B').click();
    await knob('Level', 0.5);
    await button('Reset this setting').click();
    await button('Stop').click();
    await button('Play').click();
    await button('Setting A').click();
    check(await sounds(30000).then(() => true, () => false),
          'knobs, settings and Stop pressed as it loads, it plays');
    check(await page.evaluate(() => window.outputs) === 1,
          '...and one synth was started for all of them');
    await stopped();

    const four = await once();
    await button('Setting B').click();
    const slow = await once();
    await page.getByLabel('Or type your own').fill('A2 "C3"');
    const two = await once();

    check(Math.abs(slow - four - 0.9) < 0.15,
          `four notes 0.3 s further apart take 0.9 s longer: ${
              four.toFixed(2)} s, then ${slow.toFixed(2)} s`);
    check(Math.abs(slow - two - 1.2) < 0.15,
          `two typed notes are two fewer: ${two.toFixed(2)} s`);

    await knob('Step', 3);
    const rest = await once();

    check(Math.abs(rest - two - 2.4) < 0.15,
          `a rest of more than a bar is waited out: ${rest.toFixed(2)} s`);
    await button('Reset this setting').click();

    /* Long enough that a knob heard only from the next time through is
       still not heard when the wait below runs out. */
    await page.getByLabel('Or type your own').fill('C3 '.repeat(30));
    await knob('Level', 0);
    await button('Play').click();
    await page.waitForFunction(() =>
        document.getElementById('status').textContent.startsWith('Playing'));
    await forget();
    await page.waitForTimeout(2000);
    check(await page.evaluate(() => window.loud.length) === 0,
          'a level of 0 is silence');
    await knob('Level', 1);
    check(await sounds().then(() => true, () => false),
          '...and turned up as it plays, it is heard');
    await button('Stop').click();
    await stopped();

    check(/\bB \(playing\): step=0.6 level=1\b/.test(
              await page.locator('pre').textContent()),
          'the settings to send back are the ones heard');
    check(await page.evaluate(() =>
              document.documentElement.scrollWidth <= innerWidth),
          'the page fits a phone');
    check(errors.length === 0, `nothing failed to load${errors.length ?
        `: ${errors.join('; ')}` : ''}`);
}
finally
{
    await browser.close();
    site.close();
    fs.rmSync(dir, { recursive: true });
}

process.exit(failures === 0 ? 0 : 1);
