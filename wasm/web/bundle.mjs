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
 * bundle.mjs -- the room page's script and everything it imports, as one
 * file in the build directory; and the solo page's code editor, as another.
 *
 *   node wasm/web/bundle.mjs BUILD_DIR
 *
 * Run by the CMake build after the wasm link. The solo page has no
 * dependencies and is copied as it is; the room page has an editor, a
 * CRDT and a provider, which come from node_modules and go nowhere a
 * browser could fetch them from, so they are bundled into jam.js with
 * everything they touch. The worklet imports only the module and tape.js
 * and is not bundled.
 *
 * The solo page stays a set of modules loaded as they are, except
 * sourcebox.js: its editor is CodeMirror, from the same node_modules, so
 * it is bundled under its own name and main.js imports it as a module
 * like any other. Each output carries its own copy of CodeMirror; the two
 * pages never load both.
 *
 * Four imports have to be pointed somewhere else. The tape reader, the
 * cairo stand-in's replayer and the tiler live outside this directory --
 * the first in wasm/, shared with the Node host, the others in the
 * cairo-canvas2d and mullion packages, which have no knowledge of this
 * tree at all -- and the build copies each in beside the pages under the
 * name the browser loads it by. A module that is loaded both ways, bundled here and fetched there,
 * therefore imports the copied name; the plugin below is how the bundler
 * finds the original.
 *
 * And the site's THIRD_PARTY_NOTICES.txt: docs/' own, with the license of
 * every npm package the two bundles carry, since minifying drops theirs.
 */

import fs from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import * as esbuild from 'esbuild';

const here = path.dirname(fileURLToPath(import.meta.url));
const out = process.argv[2];

if (out === undefined)
{
    process.stderr.write('usage: bundle.mjs BUILD_DIR\n');
    process.exit(2);
}

/* The packages are resolved rather than spelled out, so that the paths
   stay npm's business and not a guess about where node_modules is. */
const require = createRequire(import.meta.url);
const COPIED_IN = {
    './replay.js': require.resolve('cairo-canvas2d'),
    './panes.js': require.resolve('mullion'),
    './popover.js': require.resolve('mullion/popover.js'),
    './tape.js': path.join(here, '..', 'tape.mjs'),
    './knob/knob.js': path.join(here, '..', '..', 'knob', 'knob.js'),
};

const copiedIn = {
    name: 'copied-in',
    setup (build)
    {
        build.onResolve({ filter: /^\.\/(replay|panes|popover|tape|knob\/knob)\.js$/ }, (args) =>
            ({ path: COPIED_IN[args.path] }));
    },
};

const built = await esbuild.build({
    entryPoints: [path.join(here, 'jam.js'), path.join(here, 'sourcebox.js')],
    plugins: [copiedIn],
    bundle: true,

    /* Emscripten's glue stays a file of its own: it is generated, it
       finds its .wasm from its own URL, and the node editor imports it at
       runtime for the page's own instance of the module (nodeview.js). */
    external: ['./thinkweb.js'],
    format: 'esm',
    target: ['es2022'],

    /* Minified: about half the bytes, and so half the precache and half
       the parse on a phone. Gzip already takes most of the transfer, so
       the download saves less -- 172 KB to 107 KB for sourcebox.js. The
       source maps give devtools the original names back. */
    minify: true,
    sourcemap: true,
    outdir: out,
    metafile: true,
    logLevel: 'warning',
});

/* The site's notices, with the licenses of every npm package the
   bundles carry: minified, their own headers are gone. A package with
   no license file of its own fails the build rather than going out
   without one. */
const top = path.resolve(here, '..', '..');
const packages = new Set();
const missing = [];

for (const input of Object.keys(built.metafile.inputs))
{
    const at = input.lastIndexOf('node_modules/');

    /* A package linked in from outside the tree has no node_modules in
       its path, and would otherwise go out unlisted. */
    if (at < 0)
    {
        if (path.relative(top, path.resolve(input)).startsWith('..'))
            missing.push(input);
        continue;
    }

    const rest = input.slice(at + 'node_modules/'.length).split('/');
    const dir = path.resolve(input.slice(0, at), 'node_modules',
                             ...rest.slice(0, rest[0].startsWith('@') ? 2 : 1));

    packages.add(dir);
}

let notices = fs.readFileSync(path.join(top, 'docs', 'THIRD_PARTY_NOTICES.txt'),
                              'utf8');

notices = notices.trimEnd() + '\n\n\nThe web page\'s scripts\n' +
          '======================\n\n' +
          'jam.js and sourcebox.js are built with these packages from npm.\n';

for (const dir of [...packages].sort())
{
    const pkg = JSON.parse(fs.readFileSync(path.join(dir, 'package.json'), 'utf8'));
    const file = fs.readdirSync(dir).sort()
        .find((n) => /^(licen[cs]e|copying)(\.(md|txt))?$/i.test(n));

    if (file === undefined)
    {
        missing.push(pkg.name);
        continue;
    }

    const head = `${pkg.name} ${pkg.version}`;

    notices += `\n\n${head}\n${'-'.repeat(head.length)}\n\n` +
               fs.readFileSync(path.join(dir, file), 'utf8').trim() + '\n';
}

if (missing.length)
{
    process.stderr.write(`bundle.mjs: no license for ${missing.join(', ')}\n`);
    process.exit(1);
}

fs.writeFileSync(path.join(out, 'THIRD_PARTY_NOTICES.txt'), notices);
