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
 * The string is `1.' and base64url(deflate-raw(JSON)), the 1 being the
 * format's version. What comes back is a stranger's: decode checks every
 * type, and stops inflating at TEXT_MAX_BYTES rather than finding out how
 * far the data goes. Errors are worded for the person who followed the link.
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

/* `prefix' and then the string for `it', { mode, text, voices, seed }:
   voices as { channel: name }, seed left out for a piece that pins one. */
export async function encode (it, prefix = '')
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

    const link = `${prefix}1.` + btoa(bytes).replaceAll('+', '-')
        .replaceAll('/', '_').replace(/=+$/, '');

    if (link.length > LINK_MAX_CHARS)
        throw new Error(TOO_LONG);

    return link;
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

export async function decode (string)
{
    if (!canShare())
        throw new Error(TOO_OLD);

    const [, version, data] = /^([1-9]\d*)\.([A-Za-z0-9_-]+)$/.exec(string)
        ?? [];

    if (version === undefined)
        throw new Error(BROKEN);

    if (version !== '1')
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

    const { mode, text, voices, seed } = isObject(it) ? it : {};

    if (!['piece', 'seq'].includes(mode) || typeof text !== 'string' ||
        !isObject(voices) ||
        !Object.entries(voices).every(([channel, name]) =>
            /^(0|[1-9]\d{0,2})$/.test(channel) && typeof name === 'string') ||
        (seed !== undefined &&
         !(Number.isInteger(seed) && seed >= 0 && seed < 0x100000000)))
        throw new Error(BROKEN);

    return { mode, text, voices, seed };
}
