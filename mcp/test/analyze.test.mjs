// The held-note measures against signals whose answers are known: each
// built here, so a measure that drifts fails on a number, not on a taste.
// The pitch is held to two principles over a grid rather than to a few
// cases: any periodic tone reads its own pitch, whatever its note, its
// timbre and the rate; no noise reads as a pitch, whatever its color.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { harmonics, sustained } from '../lib/sustain.mjs';

const R = 44100;

// Band-limited: `partials(k)' is the k-th harmonic's amplitude, summed up
// to Nyquist. f may be a function of t, integrated, so a vibrato is one.
function tone ({ f, seconds = 1.5, partials = (k) => (k === 1 ? 1 : 0), env = () => 1,
                 rate = R, delay = 0, phases = () => 0 })
{
    const x = new Float32Array(Math.round(seconds * rate));
    const top = typeof f === 'function' ? f(0) : f;
    const a = [];

    for (let k = 1; k * top * 1.01 < rate / 2; k++)
        a.push(partials(k));

    const ph = a.map((_, k) => phases(k + 1));
    let phase = -2 * Math.PI * top * delay;

    for (let i = 0; i < x.length; i++)
    {
        const t = i / rate, hz = typeof f === 'function' ? f(t) : f;
        let v = 0;

        for (let k = 0; k < a.length; k++)
            if (a[k])
                v += a[k] * Math.sin((k + 1) * phase + ph[k]);

        x[i] = 0.3 * env(t) * v;
        phase += 2 * Math.PI * hz / rate;
    }

    return x;
}

const TIMBRES = {
    sine: (k) => (k === 1 ? 1 : 0),
    saw: (k) => 1 / k,
    square: (k) => (k % 2 ? 1 / k : 0),
    pulse5: (k) => Math.sin(Math.PI * k * 0.05) / k,
    // The second or the third over the first, as a reed or a brass note
    // can have it: a dip at a half, a third or two thirds of the period
    // that is not the period.
    second: (k) => [0, 0.3, 1, 0.3][k] ?? 0,
    second4: (k) => [0, 0.25, 1][k] ?? 0,
    third4: (k) => [0, 0.25, 0, 1][k] ?? 0,
    second8: (k) => [0, 0.125, 1, 0.2][k] ?? 0,
};

const hzOf = (note) => 440 * 2 ** ((note - 69) / 12);

// Within `cents' of `want': a number, so a pitch it could not read fails.
function inTune (p, cents = 2, want = 0)
{
    assert.ok(typeof p?.cents === 'number' && Math.abs(p.cents - want) < cents, JSON.stringify(p));
}

// A real generator: Math.imul keeps every product exact.
function mulberry32 (seed)
{
    return () =>
    {
        seed = (seed + 0x6D2B79F5) | 0;

        let t = Math.imul(seed ^ (seed >>> 15), 1 | seed);

        t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;

        return ((t ^ (t >>> 14)) >>> 0) / 2 ** 32 * 2 - 1;
    };
}

// In random phase as well as sine phase: a waveform's shape, which the
// phases set, skews where a parabola puts a peak, by several cents on a
// bright tone whose harmonics are not all in sine phase.
test('any periodic tone reads its own pitch: every note, timbre, rate and phase', () =>
{
    const wrong = [];
    const dice = mulberry32(23);

    for (const rate of [44100, 48000])
        for (let note = 24; note <= 108; note += 3)
            for (const [name, partials] of Object.entries(TIMBRES))
            {
                const turns = Array.from({ length: 512 }, () => Math.PI * (1 + dice()));
                const phases = note % 2 ? () => 0 : (k) => turns[k % 512];
                const f = hzOf(note), x = tone({ f, seconds: 0.6, partials, rate, phases });
                const p = sustained([x], rate, 0, x.length, f).pitch;

                if (!p || p.cents === null || Math.abs(p.cents) > 1 || p.clarity < 0.8)
                    wrong.push(`${name} at ${note}, ${rate}: ${JSON.stringify(p)}`);
            }

    assert.deepEqual(wrong, []);
});

test('an octave either way is an octave', () =>
{
    for (const [f, near, cents] of [[880, 440, 1200], [220, 440, -1200], [130.81, 65.41, 1200]])
    {
        const x = tone({ f, partials: TIMBRES.saw });
        const p = sustained([x], R, 0, x.length, near).pitch;

        inTune(p, 2, cents);
    }
});

test('no noise reads as a pitch, whatever its color', () =>
{
    const pitched = [];

    for (const pole of [0, 0.5, 0.9, 0.99, 0.995, 0.998, 0.999])
        for (const near of [55, 220, 440, 1000, 2000, 4000])
        {
            const white = mulberry32(17);
            let y = 0;
            const x = Float32Array.from({ length: R }, () => (y = pole * y + (1 - pole) * white()));
            const peak = x.reduce((m, v) => Math.max(m, Math.abs(v)), 0);

            x.forEach((v, i) => { x[i] = 0.3 * v / peak; });

            const p = sustained([x], R, 0, x.length, near).pitch;

            if (typeof p?.clarity !== 'number' || p.cents != null)
                pitched.push(`pole ${pole} near ${near}: ${JSON.stringify(p)}`);
        }

    assert.deepEqual(pitched, []);
});

test('noise over DC has no pitch', () =>
{
    const white = mulberry32(3);
    const x = Float32Array.from({ length: R * 1.5 }, () => 0.6 + 0.2 * white());

    const p = sustained([x], R, 0, x.length, 440).pitch;

    assert.ok(typeof p?.clarity === 'number' && p.cents === null, JSON.stringify(p));
});

test('harmonics read their level wherever they fall between bins', () =>
{
    const want = [-6, -12, -20, -30];

    for (const f of [440, 440.37, 311.13])
    {
        // A power of two long, so no zero padding makes the bins finer.
        const x = tone({ f, seconds: 65536 / R,
                         partials: (k) => (k === 1 ? 1 : k <= 5 ? 10 ** (want[k - 2] / 20) : 0) });
        const h = harmonics([x], 0, x.length, f, R);

        want.forEach((d, i) => assert.ok(Math.abs(h[i] - d) < 0.5, `${f} Hz, harmonic ${i + 2}: ${h[i]}`));
        assert.ok(h[4] < -80, `${f} Hz: no 6th, read ${h[4]}`);
    }
});

// The vibrato spreads each harmonic k times as wide as the fundamental, so
// a harmonic read at its peak bin alone would read low.
test('a vibrato is in tune at its middle, its harmonics whole', () =>
{
    const x = tone({ f: t => 440 * 2 ** (40 / 1200 * Math.sin(2 * Math.PI * 5 * t)), seconds: 2.5,
                     partials: (k) => (k === 1 ? 1 : k === 4 ? 10 ** (-6 / 20) : 0) });
    const s = sustained([x], R, 0, x.length, 440);

    inTune(s.pitch);
    assert.ok(Math.abs(s.harmonics[2] + 6) < 1, `4th harmonic ${s.harmonics[2]} dB`);
});

test('a note speaks where its swell is half way, and a swell cut short says so', () =>
{
    const s = sustained([tone({ f: 440, env: t => Math.min(1, t / 0.06) })], R, 0, 1.5 * R, 440);

    assert.ok(Math.abs(s.speaksMs - 30) <= 2, `${s.speaksMs} ms`);
    assert.equal(s.stillRising, undefined);

    const cut = sustained([tone({ f: 440, env: t => t / 2 })], R, 0, 1 * R, 440);

    assert.equal(cut.stillRising, true);
});

// Its tail is a room's hiss, 50 dB down: measured through it, the frames
// of hiss would outnumber the note's.
test('a pluck is measured while it sounds, not through the hiss after', () =>
{
    const hiss = mulberry32(5);
    const x = tone({ f: 220, seconds: 2, partials: TIMBRES.saw, env: t => Math.exp(-t / 0.08) });

    x.forEach((v, i) => { x[i] = v + 0.3 * 10 ** (-50 / 20) * hiss(); });

    const s = sustained([x], R, 0, x.length, 220);

    inTune(s.pitch);
    assert.ok(s.pitch.clarity > 0.8, JSON.stringify(s.pitch));
});

// 5 ms is half a period at 100 Hz: summed, the two would cancel the
// fundamental each has.
test('two channels a few ms apart are each in tune, not combed', () =>
{
    const left = tone({ f: 100, partials: TIMBRES.saw });
    const right = tone({ f: 100, partials: TIMBRES.saw, delay: 0.005 });

    inTune(sustained([left, right], R, 0, left.length, 100).pitch);
});

// The right a saw, the left a sine: the instrument's 2nd harmonic is the
// right's alone, half the power of the two fundamentals'.
test('harmonics are the channels\' together', () =>
{
    const left = tone({ f: 100 }), right = tone({ f: 100, partials: TIMBRES.saw });
    const h = sustained([left, right], R, 0, left.length, 100).harmonics;

    assert.ok(Math.abs(h[0] - 10 * Math.log10(0.25 / 2)) < 0.5, `2nd ${h[0]} dB`);
});

// Gated off for most of each beat, to a hiss 50 dB down: the frames of
// hiss are between notes, not frames of no clarity that outvote the note.
test('a gated tremolo is in tune', () =>
{
    const hiss = mulberry32(9);
    const x = tone({ f: 440, seconds: 2, env: t => ((t * 4) % 1 < 0.35 ? 1 : 0) });

    x.forEach((v, i) => { x[i] = v + 0.3 * 10 ** (-50 / 20) * hiss(); });

    const s = sustained([x], R, 0, x.length, 440);

    inTune(s.pitch);
});

test('silence, and a note too short to measure, say so', () =>
{
    assert.equal(sustained([new Float32Array(R)], R, 0, R, 440).silent, true);

    for (const seconds of [0.01, 0.16])
    {
        const s = sustained([tone({ f: 440, seconds })], R, 0, Math.round(seconds * R), 440);

        assert.equal(s.short, true, `${seconds} s`);
        assert.equal(s.pitch, null);
    }
});

test('a note is measured up to where the next begins', () =>
{
    const a = tone({ f: 440, seconds: 0.4 }), b = tone({ f: 660, seconds: 1.6 });
    const x = new Float32Array(a.length + b.length);

    x.set(a);
    x.set(b, a.length);

    const p = sustained([x], R, 0, a.length, 440).pitch;

    inTune(p, 1);
});

// The frames of a vibrato crowd its turning points; the median of them
// sits in the sparse middle, wherever the phase it started at puts it.
test('a wide vibrato on a low note is in tune at its middle, from any phase', () =>
{
    for (const [note, cents] of [[36, 100], [24, 50]])
        for (let k = 0; k < 8; k++)
        {
            const f0 = hzOf(note), phase = k / 8;
            const x = tone({ f: t => f0 * 2 ** (cents / 1200 * Math.sin(2 * Math.PI * (6 * t + phase))),
                             seconds: 2.4, partials: TIMBRES.saw });

            inTune(sustained([x], R, 0, x.length, f0).pitch, 5);
        }
});

test('a steady note, or a tremolo, is not rising when it stops', () =>
{
    const flagged = [];

    for (let note = 24; note <= 108; note += 12)
        for (const seconds of [0.5, 0.9, 1.4, 2])
            for (const [name, env] of [['steady', () => 1],
                                       ['tremolo', t => 10 ** (Math.sin(2 * Math.PI * 6 * t) / 20)]])
            {
                const x = tone({ f: hzOf(note), seconds, partials: TIMBRES.saw, env });

                if (sustained([x], R, 0, x.length, hzOf(note)).stillRising)
                    flagged.push(`${name} ${note} ${seconds} s`);
            }

    assert.deepEqual(flagged, []);
});

test('a missing fundamental has no harmonics over it', () =>
{
    const x = tone({ f: hzOf(60), partials: (k) => (k >= 2 && k <= 10 ? 1 / k : 0) });

    assert.equal(harmonics([x], 0, x.length, hzOf(60), R), null);
});

// Most of the sound well above the fundamental, where the lowpass the pitch
// is read from takes it away: the frames are measured against what is
// left, not against the whole sound.
test('a note whose energy is far above its fundamental still reads', () =>
{
    const x = tone({ f: hzOf(24), partials: (k) => (k <= 4 ? 0.01 : k >= 10 && k <= 30 ? 1 : 0) });

    inTune(sustained([x], R, 0, x.length, hzOf(24)).pitch);
});

test('a note struck while the one before still sounds says so', () =>
{
    const a = tone({ f: 440, seconds: 2 }), b = tone({ f: 660, seconds: 1 });
    const x = Float32Array.from(a, (v, i) => (i < R ? v : 0.1 * v + b[i - R]));

    assert.equal(sustained([x], R, R, 2 * R, 660).overlapped, true);
    assert.equal(sustained([x], R, 0, R, 440).overlapped, undefined);

    // Ended 0.5 s before, and 5 ms before: neither sounds at the onset.
    for (const gap of [R / 2, Math.round(0.005 * R)])
    {
        const after = Float32Array.from(a, (v, i) => (i < R - gap ? v : i < R ? 0 : b[i - R]));

        assert.equal(sustained([after], R, R, 2 * R, 660).overlapped, undefined, `${gap} samples`);
    }
});

// A rumble under a note -- a loop's slow mode, a wind's breath, mains hum
// -- shifts where each frame's difference function dips: osc::lip's loud
// notes, with 27 Hz 12 dB under their fundamental, read 4 cents flat.
test('a note over a low rumble reads its own pitch', () =>
{
    for (const [f, hum] of [[445.083, 27], [220, 50], [880, 13]])
    {
        const x = tone({ f, partials: TIMBRES.saw });

        x.forEach((v, i) => { x[i] = v + 0.3 * 10 ** (-12 / 20) * Math.sin(2 * Math.PI * hum * i / R); });

        inTune(sustained([x], R, 0, x.length, f).pitch, 1);
    }
});

// Breath and a rasp, built: noise at a known level beside a note, and the
// same noise beating once a period, as a jet's cubic beats it.
test('what is not the note: its level, its bands, and whether it beats at the pitch', () =>
{
    const f = 392, level = -20;
    const steady = tone({ f, partials: TIMBRES.saw });
    const white = mulberry32(31), white2 = mulberry32(31);
    const g = 0.3 * 10 ** (level / 20);
    const breath = steady.map((v, i) => v + g * white());
    const rasp = steady.map((v, i) => v + g * Math.SQRT2 * (1 + Math.cos(2 * Math.PI * f * i / R)) / Math.sqrt(3) * white2());
    const clean = sustained([steady], R, 0, steady.length, f);
    const b = sustained([breath], R, 0, breath.length, f), r = sustained([rasp], R, 0, rasp.length, f);

    assert.ok(clean.aperiodicDb < -60, `a steady note: ${clean.aperiodicDb} dB`);

    // Uniform noise's power is a third of its peak's square, and less itself
    // a period later it is twice that; the saw's is half its fundamental's
    // square times the sum of 1/k^2, pi^2/6.
    const want = level + 10 * Math.log10(2 * (1 / 3) / (Math.PI ** 2 / 12));

    assert.ok(Math.abs(b.aperiodicDb - want) < 1.5, `breath at ${b.aperiodicDb} dB, want ${want.toFixed(1)}`);
    assert.ok(Math.abs(b.aperiodicBands[3] - 64) < 8, `white over 8 kHz: ${b.aperiodicBands}`);
    assert.ok(Number.isFinite(b.noisePulseDb) && b.noisePulseDb < 6, `steady breath beats ${b.noisePulseDb} dB`);
    assert.ok(r.noisePulseDb > 15, `a rasp beats ${r.noisePulseDb} dB`);

    // A channel's polarity is not the note's: two channels opposite read as one.
    for (const x of [breath, rasp])
    {
        const one = sustained([x], R, 0, x.length, f);
        const two = sustained([x, x.map(v => -v)], R, 0, x.length, f);

        assert.deepEqual([two.aperiodicDb, two.aperiodicBands, two.noisePulseDb],
                         [one.aperiodicDb, one.aperiodicBands, one.noisePulseDb]);
    }
});

test('a held note that is steady, and one that warbles', () =>
{
    const steady = tone({ f: 445, partials: TIMBRES.saw });
    const warble = tone({ f: 445, partials: TIMBRES.saw, env: t => 1 + 0.5 * Math.sin(2 * Math.PI * 27 * t) });

    const still = sustained([steady], R, 0, steady.length, 445).rippleDb;

    assert.ok(Number.isFinite(still) && still < 0.5, `a steady note ripples ${still} dB`);
    assert.ok(sustained([warble], R, 0, warble.length, 445).rippleDb > 6);
});
