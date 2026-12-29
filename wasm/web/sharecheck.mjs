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
 * sharecheck.mjs -- a shared link's string, from Node.
 *
 *   node wasm/web/sharecheck.mjs
 *
 * No module, no page: share.js's round trip over every shipped piece and
 * over random text, and what it refuses. What the page does with a link is
 * linkpagetest.mjs.
 *
 * Exit status is the number of failures.
 */

import { readdirSync, readFileSync } from 'node:fs';
import { deflateRawSync } from 'node:zlib';

import { LINK_MAX_CHARS, TEXT_MAX_BYTES, applyLines, canShare, decode,
         diffLines, encode, hashText } from './share.js';

let failures = 0;

const check = (ok, what, detail = '') =>
{
    console.log(`${ok ? 'ok   ' : 'FAIL '} ${what}${ok || !detail ? '' : `: ${detail}`}`);
    failures += ok ? 0 : 1;
};

const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);
const refusal = (run) => run.then(() => 'accepted', (e) => e.message);

check(canShare(), 'this Node has deflate-raw');

/* Every shipped piece, whole. */
{
    const gen = new URL('../../gen/', import.meta.url);
    const names = readdirSync(gen).filter((n) => n.endsWith('.gen'));
    const bad = [];

    for (const name of names)
    {
        const it = { mode: 'piece', text: readFileSync(new URL(name, gen), 'utf8'),
                     voices: { 0: 'ladder.dsp' }, seed: 0xffffffff };

        try
        {
            if (!same(await decode(await encode(it)), it))
                bad.push(name);
        }
        catch (e)
        {
            bad.push(`${name}: ${e.message}`);
        }
    }

    check(names.length > 0 && bad.length === 0,
          'every shipped piece goes into a link and comes back', bad.join(', '));
}

/* Random text, the lengths and the alphabets mixed. */
{
    let state = 1;
    const random = (n) =>
        (state = (state * 1103515245 + 12345) % 2147483648) % n;
    const bits = ['a', ' ', '\n', '"', '\\', '{', '}', '\u0000', '\u00e9',
                  '\u266f', '\u4e2d', '\ud834\udd1e'];
    let bad = '';

    for (let i = 0; i < 300 && bad === ''; i++)
    {
        const it = {
            mode: random(2) === 0 ? 'piece' : 'seq',
            text: Array.from({ length: random(400) },
                             () => bits[random(bits.length)]).join(''),
            voices: random(2) === 0 ? {}
                : { [random(16)]: 'leads/SuperRes.patch' },
            seed: random(2) === 0 ? undefined : random(2147483648),
        };

        const back = await encode(it).then(decode).catch((e) => e.message);

        if (!same(back, it))
            bad = JSON.stringify(it);
    }

    check(bad === '', 'and so does random text', bad);
}

const packed = (bytes) => `1.${deflateRawSync(bytes).toString('base64url')}`;
const json = (value) => packed(JSON.stringify(value));
const good = { mode: 'piece', text: '', voices: {} };

check(await refusal(decode(json(good))) === 'accepted',
      'the string the refusals below are variations on is accepted');

for (const [what, string, want] of [
    ['no version', 'abcd', /broken/],
    ['nothing after the version', '1.', /broken/],
    ['not base64url', '1.ab+/', /broken/],
    ['base64 of no whole bytes', '1.a', /broken/],
    ['bytes that are not deflate', '1.____', /broken/],
    ['a string cut short', json(good).slice(0, -6), /broken/],
    ['not UTF-8', packed(Buffer.from(
        '{"mode":"piece","text":"\xff","voices":{}}', 'latin1')), /broken/],
    ['not JSON', packed('{"mode":'), /broken/],
    ['JSON that is a list', json([]), /broken/],
    ['JSON that is null', json(null), /broken/],
    ['a mode of its own', json({ ...good, mode: 'patch' }), /broken/],
    ['text that is a number', json({ ...good, text: 3 }), /broken/],
    ['no voices', json({ ...good, voices: undefined }), /broken/],
    ['voices in a list', json({ ...good, voices: [] }), /broken/],
    ['a voice on no channel', json({ ...good, voices: { x: 'a.dsp' } }), /broken/],
    ['a voice that is not a name', json({ ...good, voices: { 0: {} } }), /broken/],
    ['a seed that is a string', json({ ...good, seed: '1' }), /broken/],
    ['a negative seed', json({ ...good, seed: -1 }), /broken/],
    ['a seed past 32 bits', json({ ...good, seed: 0x100000000 }), /broken/],
    ['a later version', '3.abcd', /newer thinksynth; reload/],
    ['more than the cap once inflated',
     json({ ...good, text: 'a'.repeat(TEXT_MAX_BYTES) }), /too big/],
])
{
    const got = await refusal(decode(string));

    check(want.test(got), `refused: ${what}`, got);
}

/* A short string that inflates fifty times past the cap: what comes out of
   the inflater is counted, so refusing it after inflating it all fails. */
{
    const bomb = packed(Buffer.alloc(50 * TEXT_MAX_BYTES));
    const Real = globalThis.DecompressionStream;
    let out = 0;

    globalThis.DecompressionStream = class
    {
        constructor (format)
        {
            const real = new Real(format);

            this.writable = real.writable;
            this.readable = real.readable.pipeThrough(new TransformStream({
                transform (chunk, c)
                {
                    out += chunk.length;
                    c.enqueue(chunk);
                },
            }));
        }
    };

    const got = await refusal(decode(bomb));

    globalThis.DecompressionStream = Real;
    check(bomb.length < 100000 && /too big/.test(got) &&
          out > TEXT_MAX_BYTES && out < 3 * TEXT_MAX_BYTES,
          'inflating stops at the cap',
          `${got}; ${out} bytes inflated from ${bomb.length} characters`);
}

/* The longest link, and one past it. Text that does not compress. */
{
    let state = 7;
    const noise = (n) => Array.from({ length: n }, () =>
        String.fromCharCode(33 + (state = (state * 48271) % 2147483647) % 94))
        .join('');
    const prefix = 'https://thinksynth.org/#share=';
    const short = await encode({ ...good, text: noise(20000) }, prefix);
    const long = await refusal(encode({ ...good, text: noise(40000) }, prefix));

    check(short.startsWith(`${prefix}1.`) && short.length <= LINK_MAX_CHARS &&
          /too long for a link; use Save/.test(long),
          'a link past the limit is refused, naming Save',
          `${short.length}; ${long}`);

    /* Small as a link, and more than decode will inflate. */
    const flat = await refusal(encode(
        { ...good, text: 'a'.repeat(TEXT_MAX_BYTES) }));

    check(/too long for a link; use Save/.test(flat),
          'and so is one that would not open', flat);

    /* The prefix counts toward the limit. */
    const code = await encode({ ...good, text: 'a' });
    const padded = await refusal(encode({ ...good, text: 'a' },
        'x'.repeat(LINK_MAX_CHARS - code.length + 1)));

    check(/too long/.test(padded), 'and the address counts toward it', padded);
}

/* A shipped piece, and one changed from it: the piece named and the lines
   changed, which opens as the same text. */
{
    const gen = new URL('../../gen/', import.meta.url);
    const names = readdirSync(gen).filter((n) => n.endsWith('.gen'));
    const shipped = async (name) =>
        names.includes(name) ? readFileSync(new URL(name, gen), 'utf8') : null;
    let state = 3;
    const random = (n) =>
        (state = (state * 1103515245 + 12345) % 2147483648) % n;
    let longest = 0;
    const bad = [];

    for (const name of names)
    {
        const from = await shipped(name);
        const lines = from.split('\n');

        /* Unchanged, then two to six lines cut, put or changed. */
        for (let round = 0; round < 6; round++)
        {
            const to = [...lines];

            for (let k = round === 0 ? 0 : 2 + random(5); k > 0; k--)
            {
                const at = random(to.length + 1);
                const what = random(3);

                if (what === 0)
                    to.splice(at, 1);
                else
                    to.splice(at, what === 1 ? 0 : 1, `# edit ${random(1000)}`);
            }

            const it = { mode: 'piece', text: to.join('\n'),
                         voices: { 1: 'ladder.dsp' }, seed: 7 };
            const link = await encode(it, '', { name, text: from });
            const back = await decode(link, shipped).catch((e) => e.message);

            if (round === 0)
                longest = Math.max(longest, link.length);

            if (!link.startsWith('2.') || back?.text !== it.text ||
                back.base?.name !== name || back.seed !== 7)
                bad.push(`${name} round ${round}: ${link.slice(0, 12)}`);
        }
    }

    check(bad.length === 0 && longest < 100,
          'a shipped piece, as it is or with a few lines changed, goes ' +
          `into a short link and comes back (longest ${longest})`,
          bad.slice(0, 5).join(', '));

    /* The edits and the text they make, over random texts. */
    let wrong = '';

    for (let i = 0; i < 500 && wrong === ''; i++)
    {
        const text = () => Array.from({ length: random(12) },
            () => ['a', 'b', '', 'c c', '\r'][random(5)]).join('\n');
        const [a, b] = [text(), text()];

        if (applyLines(a, diffLines(a, b)) !== b)
            wrong = JSON.stringify([a, b]);
    }

    check(wrong === '', 'the changed lines make the text they came from',
          wrong);

    /* Rewritten past what its changes save: the whole text. */
    const from = await shipped('ebb.gen');
    const other = await shipped('airports.gen');
    const rewritten = await encode({ ...good, text: other },
                                   '', { name: 'ebb.gen', text: from });

    check(rewritten.startsWith('1.'),
          'a piece changed more than its lines save goes as the whole text');

    const two = (it) => `2${packed(JSON.stringify(
        { b: 'ebb', h: hashText(from), ...it })).slice(1)}`;
    let asked = [];
    const watched = async (name) =>
    {
        asked.push(name);
        return shipped(name);
    };

    for (const [what, string, want] of [
        ['a piece the site does not have', two({ b: 'nowhere' }),
         /site does not have/],
        ['a name that is a path', two({ b: '../ebb' }),
         /site does not have/],
        ['another version of the piece', two({ h: hashText(from + ' ') }),
         /another version of ebb.gen/],
        ['edits that are not a list', two({ e: {} }), /broken/],
        ['edits out of order', two({ e: [[5, 1], [2, 1]] }), /broken/],
        ['edits that overlap', two({ e: [[2, 3], [4, 1]] }), /broken/],
        ['an edit past the end', two({ e: [[1e6, 1]] }), /broken/],
        ['an edit that does nothing', two({ e: [[2, 0]] }), /broken/],
        ['an edit putting a number', two({ e: [[2, 0, 3]] }), /broken/],
        ['a negative cut', two({ e: [[2, -1, 'x']] }), /broken/],
    ])
    {
        asked = [];

        const got = await refusal(decode(string, watched));

        check(want.test(got) && !asked.some((n) => n.includes('/')),
              `refused: ${what}`, `${got}; asked for ${asked}`);
    }
}

/* A browser without the stream. */
{
    const Real = globalThis.DecompressionStream;

    delete globalThis.DecompressionStream;

    const able = canShare();
    const got = await refusal(decode(json(good)));

    globalThis.DecompressionStream = Real;
    check(!able && /too old/.test(got),
          'with no DecompressionStream a link says the browser is too old', got);
}

process.exit(failures);
