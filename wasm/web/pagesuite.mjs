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
 * pagesuite.mjs -- what the solo page's browser suites start from.
 *
 *   import { browser, check, errors, suite, url } from './pagesuite.mjs';
 *
 * Imported before anything else: headless.mjs runs the whole script again.
 * The site in [BUILD_DIR] is served and Chromium launched on import, and
 * `suite' runs the checks, says what they came to and closes both.
 */

/* Under scripts/headless.sh unless THINK_TEST_HEADLESS=0: see headless.mjs. */
import './headless.mjs';

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { chromium } from 'playwright';

import { serve } from './serve.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));

export const top = path.join(here, '..', '..');
export const build = path.resolve(process.argv[2] ??
                                  path.join(top, 'build-web'));

let failures = 0;

export function check (cond, what)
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
    process.stdout.write(`no site in ${build}; build it first ` +
                         '-- see wasm/web/CMakeLists.txt.\n');
    process.exit(1);
}

const site = await serve(build, 0, '127.0.0.1', null);

/* The document rather than the tiled layout. Both are the page -- panes.js
   adopts what is in the markup and puts it back, and below 60em or under
   a finger the tiled one is not offered at all -- and these suites are
   about what the page plays rather than where it puts it. panecheck.mjs
   is the other one, and takes the same page across that threshold and
   back. */
export const url =
    `http://127.0.0.1:${site.address().port}/index.html?panes=0`;

/* What the pages threw, each a failure at the end. */
export const errors = [];

export const browser = await chromium.launch(
    { args: ['--autoplay-policy=no-user-gesture-required'] });

/* Exit status is the number of failures. */
export async function suite (checks, passed)
{
    try
    {
        await checks();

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

    process.stdout.write(`\n${failures === 0 ? passed
                                             : `${failures} failed`}\n`);
    process.exitCode = failures;
}
