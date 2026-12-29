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
 * suites.mjs -- several browser suites at once, each in its own process.
 *
 *   node suites.mjs BUILD_DIR SUITE...
 *   node suites.mjs ../../build-web pagetest linkpagetest picturetest
 *
 * A suite is mostly waiting, for sound to play and pictures to arrive, so
 * together they take about as long as the longest. Each one's output is
 * printed whole as it ends. Exit status is how many suites failed.
 */

import './headless.mjs';

import { spawn } from 'node:child_process';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const [build, ...names] = process.argv.slice(2);

if (names.length === 0)
{
    process.stderr.write('usage: node suites.mjs BUILD_DIR SUITE...\n');
    process.exit(2);
}

const run = (name) => new Promise((resolve) =>
{
    const began = Date.now();
    const said = [];
    const child = spawn(process.execPath,
                        [path.join(here, `${name}.mjs`), path.resolve(build)],
                        { stdio: ['ignore', 'pipe', 'pipe'] });

    child.stdout.on('data', (d) => said.push(d));
    child.stderr.on('data', (d) => said.push(d));
    child.on('close', (code, signal) =>
    {
        const s = Math.round((Date.now() - began) / 1000);

        process.stdout.write(`== ${name}\n${Buffer.concat(said)}== ${name}: ` +
                             `${code === 0 ? 'passed'
                                           : `failed (${signal ?? code})`}` +
                             ` in ${s} s\n\n`);
        resolve(code === 0);
    });
});

const passed = await Promise.all(names.map(run));

process.exitCode = passed.filter((ok) => !ok).length;
