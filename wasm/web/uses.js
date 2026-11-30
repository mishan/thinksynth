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
 * uses.js -- what a piece or a graph needs from dsp/, read off its text:
 * the graphs a .gen names, the template libraries a graph uses, the
 * samples it plays. Where a room's seed and its loads and edits read them
 * (doc.js, relay.mjs, jam.js), so none of them finds less than the loader
 * opens, which scripts/gatherercheck.mjs holds this to. No imports: the
 * relay loads it as it is.
 */

/* A piece or a graph without its `#' comments, which may name files. */
export const uncommented = (text) =>
    text.replace(/("[^"\n]*")|#.*$/gm, (m, quoted) => quoted ?? '');

/* The .dsp files a .gen names: `dsp "amb01.dsp";' in an instrument block
   and `effect "fx/echo.dsp"' inside it (docs/GEN_FORMAT.md). An effect is a
   file the loader looks up exactly as it looks up an instrument, so a room
   that carried the one and not the other would fail every peer's load. */
export function dspNames (genText)
{
    const names = new Set();

    for (const m of genText.matchAll(/\b(?:dsp|effect)\s+"([^"]+)"/g))
        names.add(m[1]);

    return [...names];
}

/* The file `use "NAME";' reads, by the name the rest of dsp/ goes by. */
export const libraryFile = (name) => `templates/${name}.dspt`;

/* The libraries a text uses: each `use "NAME";' statement, a graph's own
   or an inline graph's inside a .gen (docs/DSP_FORMAT.md), as files. A
   statement as the loader reads one: starting a line or after a `;', `{'
   or `}', laid out however it is. */
export function usesOf (text)
{
    const names = new Set();

    for (const m of uncommented(text).matchAll(/(?<=^|[;{}])\s*use\s+"([^"\n]+)"\s*;/gm))
        names.add(libraryFile(m[1]));

    return [...names];
}

/* The libraries a text uses, and those they use, each once: a library
   may use others (docs/DSP_FORMAT.md). `read(name)' is a file's text, or
   null where there is none; one that uses itself is read once. */
export function librariesOf (text, read)
{
    const out = new Set();
    const todo = usesOf(text);

    while (todo.length > 0)
    {
        const lib = todo.shift();

        if (out.has(lib))
            continue;
        out.add(lib);

        const libText = read(lib);

        if (libText !== null)
            todo.push(...usesOf(libText));
    }

    return [...out];
}

/* The samples a graph names, under the name dsp/ holds them by. */
export function samplesOf (text)
{
    const out = new Set();

    for (const [, files] of uncommented(text).matchAll(/"([^"]*\.wav[^"]*)"/g))
        for (const file of files.split(/\s+/))
            if (file !== '')
                out.add(`samples/${file.replace(/@.*$/, '')}`);

    return [...out];
}

/* Every file of dsp/ a piece needs but its samples: the graphs it names,
   the libraries they use, the libraries its own inline graphs use, and
   the libraries those use.
   `read(name)' is a file's text, or null where there is none. */
export function filesFor (genText, read)
{
    const out = new Set(librariesOf(genText, read));

    for (const name of dspNames(uncommented(genText)))
    {
        out.add(name);

        const text = read(name);

        if (text !== null)
            for (const lib of librariesOf(text, read))
                out.add(lib);
    }

    return [...out];
}
