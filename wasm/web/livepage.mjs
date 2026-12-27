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
 * livepage.mjs -- a listening page with knobs, as a folder of static files.
 *
 *   node wasm/web/livepage.mjs PAGE.js DIR [SDK]
 *
 * PAGE.js says what is heard and which knobs it has (docs/SDK.md); SDK is
 * build-web/sdk unless given, and may be another branch's.
 */

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

import { filesFor, samplesOf } from './uses.js';

const here = path.dirname(fileURLToPath(import.meta.url));

export async function buildPage (pageFile, dir,
                                 sdk = path.join(here, '..', '..', 'build-web',
                                                 'sdk'))
{
    const { default: page } = await import(pathToFileURL(
        path.resolve(pageFile)));
    const knobs = page.groups.flatMap((g) => g.knobs);
    const plain = Object.fromEntries(knobs.map((k) => [k.name, k.def]));
    const gen = page.texts.flatMap((text) => ['A', 'B'].map((n) =>
        page.piece(text, { ...plain, ...page.start?.[n] }))).join('\n');
    const read = (name) =>
    {
        const file = path.join(sdk, 'dsp', name);

        return fs.existsSync(file) ? fs.readFileSync(file, 'utf8') : null;
    };
    const graphs = Object.fromEntries(filesFor(gen, read)
        .map((name) => [name, read(name)]));
    const missing = Object.keys(graphs).filter((n) => graphs[n] === null);

    if (missing.length > 0)
        throw new Error(`not in ${sdk}/dsp: ${missing.join(', ')}`);

    const samples = [...new Set([gen, ...Object.values(graphs)]
        .flatMap(samplesOf))].filter((name) => fs.existsSync(path.join(sdk, 'dsp', name)));
    const put = (name, body) =>
    {
        const file = path.join(dir, name);

        fs.mkdirSync(path.dirname(file), { recursive: true });
        fs.writeFileSync(file, body);
    };

    for (const name of ['index.html', 'live.css', 'live.js'])
        put(name, fs.readFileSync(path.join(here, 'live', name)));
    put('page.js', fs.readFileSync(pageFile));

    /* As data: a host that shares pages may not take a .dsp. */
    put('graphs.json', JSON.stringify(graphs));
    put('sdk/dsp/index.json', JSON.stringify(samples));
    for (const name of samples)
        put(`sdk/dsp/${name}`, fs.readFileSync(path.join(sdk, 'dsp', name)));

    /* The search is no use here, and as large as the engine. */
    for (const name of fs.readdirSync(sdk).filter(
        (n) => /\.(js|wasm)$/.test(n) && !n.startsWith('thinkevolve.')))
        put(`sdk/${name}`, withoutPaths(name,
            fs.readFileSync(path.join(sdk, name))));
}

/* The folder the engine was built in, and Emscripten's made-up home, read
   as somebody's own to whatever scans a page before it is shared. */
function withoutPaths (name, body)
{
    if (name.endsWith('.js'))
        return body.toString().replaceAll('/home/web_user', '/web_user');

    return Buffer.from(body.toString('latin1').replace(
        /\/[\w./-]+(?=\/dsp\/\0)/g, (m) => '/.'.repeat(m.length / 2) +
                                         '/'.repeat(m.length % 2)), 'latin1');
}

if (process.argv[1] === fileURLToPath(import.meta.url))
{
    const [pageFile, dir, sdk] = process.argv.slice(2);

    if (!dir)
    {
        process.stderr.write('livepage.mjs PAGE.js DIR [SDK]\n');
        process.exit(2);
    }
    await buildPage(pageFile, dir, sdk);
}
