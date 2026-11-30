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
 * gatherercheck -- what a room, the relay and the SDK gather of a piece
 * (wasm/web/uses.js) is what the native loader opens.
 *
 *   node scripts/gatherercheck.mjs GENWAV PLUGINS
 *
 * For every shipped piece, and for scripts/gatherer/'s, which use template
 * libraries from a graph and from an inline graph: genwav --files names the
 * files of dsp/ the load found, and filesFor has to name the same graphs
 * and libraries, and samplesOf every sample among them. A registered
 * inline graph (`b#1a2b.dsp') is no file and is set aside.
 */

import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { filesFor, samplesOf } from '../wasm/web/uses.js';

const [genwav, plugins] = process.argv.slice(2);
const top = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const out = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'gatherercheck-')),
                      'files.json');
let failures = 0, compared = 0;

const sets = [
    { gen: path.join(top, 'gen'), dsp: path.join(top, 'dsp') },
    { gen: path.join(top, 'scripts', 'gatherer', 'gen'),
      dsp: path.join(top, 'scripts', 'gatherer', 'dsp') },
];

for (const { gen, dsp } of sets)
    for (const file of fs.readdirSync(gen).filter((f) => f.endsWith('.gen')).sort())
    {
        const piece = path.join(gen, file);
        const text = fs.readFileSync(piece, 'utf8');
        const read = (name) =>
        {
            try
            {
                return fs.readFileSync(path.join(dsp, name), 'utf8');
            }
            catch
            {
                return null;
            }
        };

        try
        {
            execFileSync(genwav, ['-p', plugins, '--check', '--files', out, piece],
                         { env: { ...process.env, THINK_DSP_PATH: dsp },
                           stdio: ['ignore', 'ignore', 'pipe'] });
        }
        catch
        {
            /* A load that fails still writes what it opened, and a piece
               missing a pack's samples is held to the rest; only a genwav
               that wrote nothing is a failure of its own. */
            if (!fs.existsSync(out))
            {
                failures++;
                process.stdout.write(`FAIL  ${file}: genwav wrote no --files\n`);
                continue;
            }
        }

        const opened = JSON.parse(fs.readFileSync(out, 'utf8'))
            .filter((n) => !n.includes('#'));

        fs.rmSync(out, { force: true });

        const gathered = filesFor(text, read);
        const samples = new Set([text, ...gathered.map(read)]
            .filter((t) => t !== null).flatMap(samplesOf));
        const want = opened.filter((n) => !n.startsWith('samples/')).sort();
        const missing = [...want.filter((n) => !gathered.includes(n)),
                         ...opened.filter((n) => n.startsWith('samples/') &&
                                                 !samples.has(n))];
        const extra = gathered.filter((n) => !want.includes(n) && read(n) !== null);

        compared++;
        if (missing.length > 0 || extra.length > 0)
        {
            failures++;
            process.stdout.write(`FAIL  ${file}: the loader opened ${opened.join(', ')}` +
                                 (missing.length ? `; not gathered: ${missing.join(', ')}` : '') +
                                 (extra.length ? `; gathered, not opened: ${extra.join(', ')}` : '') +
                                 '\n');
        }
    }

fs.rmSync(path.dirname(out), { recursive: true, force: true });

if (compared === 0)
{
    failures++;
    process.stdout.write('FAIL  no piece was compared\n');
}

process.stdout.write(failures === 0
    ? `ok    ${compared} pieces: what is gathered of each is what its load opens\n`
    : `${failures} failed\n`);
process.exitCode = failures;
