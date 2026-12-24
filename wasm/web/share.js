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
 * share.js -- a piece as a string short enough for a link, and back.
 *
 * The string is the format's version, `.', and base64url(deflate-raw(JSON)).
 * Version 1 carries the whole text. Version 2 names a shipped piece and
 * carries the lines changed from it, and is what a piece made from one
 * gets when that is shorter. What comes back is a stranger's: decode
 * checks every type, and stops inflating at TEXT_MAX_BYTES rather than
 * finding out how far the data goes. Errors are worded for the person who
 * followed the link.
 */

export const LINK_MAX_CHARS = 32000;
export const TEXT_MAX_BYTES = 1000000;

/* Compressed bytes handed to the inflater at a time: deflate makes at most
   about a thousand times its input, so this bounds what is held past the
   cap. */
const FEED_BYTES = 1024;

const BROKEN = 'This link is broken; it may have been cut short.';
const TOO_LONG = 'This piece is too long for a link; use Save.';
const TOO_OLD = 'This browser is too old to open a shared link.';

export function canShare ()
{
    try
    {
        new CompressionStream('deflate-raw');
        new DecompressionStream('deflate-raw');
        return true;
    }
    catch
    {
        return false;
    }
}

/* A version of a shipped piece, as short as a link can say it. */
export function hashText (text)
{
    let h = 0x811c9dc5;

    for (let i = 0; i < text.length; i++)
        h = Math.imul(h ^ text.charCodeAt(i), 0x01000193);

    return (h >>> 0).toString(36);
}

/* Past this many lines on each side, the changed span is one edit. */
const DIFF_MAX_CELLS = 4000000;

/* `to' as edits to `from', each [line, lines cut, ...lines put], in order. */
export function diffLines (from, to)
{
    const a = from.split('\n');
    const b = to.split('\n');
    let head = 0;
    let tail = 0;

    while (head < a.length && head < b.length && a[head] === b[head])
        head++;

    while (tail < a.length - head && tail < b.length - head &&
           a[a.length - 1 - tail] === b[b.length - 1 - tail])
        tail++;

    const x = a.slice(head, a.length - tail);
    const y = b.slice(head, b.length - tail);

    if (x.length === 0 && y.length === 0)
        return [];

    if (x.length * y.length > DIFF_MAX_CELLS)
        return [[head, x.length, ...y]];

    /* The longest common subsequence of what is left, from the end. */
    const w = y.length + 1;
    const keep = new Uint32Array((x.length + 1) * w);

    for (let i = x.length - 1; i >= 0; i--)
        for (let j = y.length - 1; j >= 0; j--)
            keep[i * w + j] = x[i] === y[j] ? keep[(i + 1) * w + j + 1] + 1
                : Math.max(keep[(i + 1) * w + j], keep[i * w + j + 1]);

    const edits = [];
    let edit = null;

    for (let i = 0, j = 0; i < x.length || j < y.length; )
    {
        if (i < x.length && j < y.length && x[i] === y[j])
        {
            edit = null;
            i++;
            j++;
            continue;
        }

        if (edit === null)
            edits.push(edit = [head + i, 0]);

        if (j < y.length &&
            (i === x.length || keep[i * w + j + 1] >= keep[(i + 1) * w + j]))
            edit.push(y[j++]);
        else
        {
            edit[1]++;
            i++;
        }
    }

    return edits;
}

/* `from' with `edits' made, or null for edits that do not fit it. */
export function applyLines (from, edits)
{
    const a = from.split('\n');
    const out = [];
    let at = 0;
    let size = 0;

    for (const e of edits)
    {
        if (!Array.isArray(e) || !Number.isInteger(e[0]) ||
            !Number.isInteger(e[1]) || e[0] < at || e[1] < 0 ||
            e[0] + e[1] > a.length || e.length < 2 ||
            (e[1] === 0 && e.length === 2) ||
            !e.slice(2).every((l) => typeof l === 'string'))
            return null;

        const put = [...a.slice(at, e[0]), ...e.slice(2)];

        for (const l of put)
            size += l.length + 1;

        if (size > TEXT_MAX_BYTES)
            return null;

        out.push(...put);
        at = e[0] + e[1];
    }

    out.push(...a.slice(at));
    return out.join('\n');
}

async function pack (version, it, prefix)
{
    const json = new Blob([JSON.stringify(it)]);

    if (json.size > TEXT_MAX_BYTES)
        throw new Error(TOO_LONG);

    const packed = new Uint8Array(await new Response(
        json.stream()
            .pipeThrough(new CompressionStream('deflate-raw')))
        .arrayBuffer());
    let bytes = '';

    for (const b of packed)
        bytes += String.fromCharCode(b);

    const link = `${prefix}${version}.` + btoa(bytes).replaceAll('+', '-')
        .replaceAll('/', '_').replace(/=+$/, '');

    if (link.length > LINK_MAX_CHARS)
        throw new Error(TOO_LONG);

    return link;
}

/* `prefix' and then the string for `it', { mode, text, voices, seed }:
   voices as { channel: name }, seed left out for a piece that pins one.
   `base', { name, text }, is the shipped piece it was made from, if any. */
export async function encode (it, prefix = '', base = null)
{
    if (base === null)
        return pack(1, it, prefix);

    /* Short keys, and what is empty left out: in a link this small, the
       names are most of it. */
    const edits = diffLines(base.text, it.text);
    const links = (await Promise.all([
        pack(1, it, prefix),
        pack(2, {
            b: base.name.replace(/\.gen$/, ''), h: hashText(base.text),
            ...(it.mode === 'seq' ? { m: 'seq' } : {}),
            ...(edits.length > 0 ? { e: edits } : {}),
            ...(Object.keys(it.voices).length > 0 ? { v: it.voices } : {}),
            ...(it.seed !== undefined ? { s: it.seed } : {}),
        }, prefix),
    ].map((p) => p.catch(() => null)))).filter((l) => l !== null);

    if (links.length === 0)
        throw new Error(TOO_LONG);

    return links.reduce((a, b) => (b.length < a.length ? b : a));
}

async function inflate (packed)
{
    let at = 0;
    const source = new ReadableStream({
        pull (c)
        {
            if (at >= packed.length)
                c.close();
            else
                c.enqueue(packed.subarray(at, at += FEED_BYTES));
        },
    }, { highWaterMark: 0 });
    const reader =
        source.pipeThrough(new DecompressionStream('deflate-raw')).getReader();
    const parts = [];
    let size = 0;

    for (;;)
    {
        const { done, value } = await reader.read().catch(() =>
        {
            throw new Error(BROKEN);
        });

        if (done)
            break;

        size += value.length;

        if (size > TEXT_MAX_BYTES)
        {
            reader.cancel().catch(() => {});
            throw new Error('The piece in this link is too big to open.');
        }

        parts.push(value);
    }

    return new Blob(parts).arrayBuffer();
}

const isObject = (v) =>
    typeof v === 'object' && v !== null && !Array.isArray(v);

/* `shipped(name)' is the text of the shipped piece called that, or null. */
export async function decode (string, shipped = async () => null)
{
    if (!canShare())
        throw new Error(TOO_OLD);

    const [, version, data] = /^([1-9]\d*)\.([A-Za-z0-9_-]+)$/.exec(string)
        ?? [];

    if (version === undefined)
        throw new Error(BROKEN);

    if (version !== '1' && version !== '2')
        throw new Error('This link was made with a newer thinksynth; reload.');

    let packed;

    try
    {
        packed = Uint8Array.from(
            atob(data.replaceAll('-', '+').replaceAll('_', '/')),
            (c) => c.charCodeAt(0));
    }
    catch
    {
        throw new Error(BROKEN);
    }

    const raw = await inflate(packed);
    let it;

    try
    {
        it = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(raw));
    }
    catch
    {
        throw new Error(BROKEN);
    }

    if (!isObject(it))
        throw new Error(BROKEN);

    let base;

    if (version === '2')
    {
        const { b, h: hash, m: mode = 'piece', e: edits = [], v: voices = {},
                s: seed } = it;
        const name = `${b}.gen`;

        if (typeof b !== 'string' || typeof hash !== 'string' ||
            !Array.isArray(edits))
            throw new Error(BROKEN);

        const from = /^[\w-]+$/.test(b) ? await shipped(name) : null;

        if (from === null)
            throw new Error('This link is for a piece this site does not ' +
                            'have.');

        if (hashText(from) !== hash)
            throw new Error(`This link was made from another version of ` +
                            `${name}, and cannot open.`);

        it = { mode, text: applyLines(from, edits), voices, seed };
        base = { name, text: from };
    }

    const { mode, text, voices, seed } = it;

    if (!['piece', 'seq'].includes(mode) || typeof text !== 'string' ||
        !isObject(voices) ||
        !Object.entries(voices).every(([channel, name]) =>
            /^(0|[1-9]\d{0,2})$/.test(channel) && typeof name === 'string') ||
        (seed !== undefined &&
         !(Number.isInteger(seed) && seed >= 0 && seed < 0x100000000)))
        throw new Error(BROKEN);

    return { mode, text, voices, seed, base };
}
