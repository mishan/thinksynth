// What a held note does, for an instrument that is played rather than
// struck: its pitch against the note, how long it takes to speak, and how
// strong each harmonic is. Plain functions of the channels and their rate,
// so test/analyze.test.mjs can hold each to a signal whose answer is known.

import { fft } from './analyze.mjs';

// Where genwav plays an event: from the start of the 1024-sample window
// its time falls in (measured; a note at 1 s sounds from sample 44032).
export const WINDOW = 1024;

export const played = (seconds, rate) => Math.floor(seconds * rate / WINDOW + 1e-9) * WINDOW;

const pow2 = (n) => { let s = 1; while (s < n) s <<= 1; return s; };

// x convolved with the conjugate of y, as fft gives it: the inverse by the
// conjugate trick.
function crossCorrelate (a, b, size)
{
    const ar = new Float64Array(size), ai = new Float64Array(size);
    const br = new Float64Array(size), bi = new Float64Array(size);

    ar.set(a);
    br.set(b);
    fft(ar, ai);
    fft(br, bi);

    for (let k = 0; k < size; k++)
    {
        const re = ar[k] * br[k] + ai[k] * bi[k], im = ar[k] * bi[k] - ai[k] * br[k];

        ar[k] = re;
        ai[k] = -im;
    }

    fft(ar, ai);

    for (let k = 0; k < size; k++)
        ar[k] /= size;

    return ar;
}

// Two Butterworth sections at fc: what pitch is read from. Above the first
// few harmonics a tone's content only blurs whole-sample lags (a bright
// pulse a half sample off its period differs from itself by most of its
// energy), and none of it is needed to say where the period is.
function lowpass (x, fc, rate)
{
    const w = 2 * Math.PI * fc / rate, c = Math.cos(w), alpha = Math.sin(w) / Math.SQRT2;
    const b0 = (1 - c) / 2 / (1 + alpha), b1 = (1 - c) / (1 + alpha), a1 = -2 * c / (1 + alpha);
    const a2 = (1 - alpha) / (1 + alpha);
    let y = Float64Array.from(x);

    for (let pass = 0; pass < 2; pass++)
    {
        const out = new Float64Array(y.length);
        let x1 = 0, x2 = 0, y1 = 0, y2 = 0;

        for (let i = 0; i < y.length; i++)
        {
            const v = b0 * y[i] + b1 * x1 + b0 * x2 - a1 * y1 - a2 * y2;

            x2 = x1; x1 = y[i]; y2 = y1; y1 = v;
            out[i] = v;
        }

        y = out;
    }

    return y;
}

// YIN (de Cheveigne and Kawahara, 2002) on y[a, a + n + hi]: the
// difference of the frame with itself `lag' later, normalized by its mean
// over the shorter lags, so noise -- which differs from itself more the
// further it is moved -- stays near 1, and a period dips toward 0. The
// first lag from `lo' under 0.15, taken down to its local minimum, else the
// lowest; placed by a parabola. Clarity is 1 less the dip. A frame whose
// mean square is under `floor' is between notes, and has no pitch.
function framePitch (y, a, n, lo, hi, rate, floor)
{
    const len = n + hi + 1, size = pow2(len + n);
    const s = y.subarray(a, a + len), c = crossCorrelate(s.subarray(0, n), s, size);
    const sq = new Float64Array(len + 1);

    for (let i = 0; i < len; i++)
        sq[i + 1] = sq[i] + s[i] * s[i];

    if (sq[n] <= floor * n)
        return null;

    const d = new Float64Array(hi + 2), dn = new Float64Array(hi + 2);
    let sum = 0;

    dn[0] = 1;

    for (let lag = 1; lag <= hi + 1; lag++)
    {
        d[lag] = Math.max(0, sq[n] + (sq[lag + n] - sq[lag]) - 2 * c[lag]);
        sum += d[lag];
        dn[lag] = sum > 0 ? d[lag] * lag / sum : 1;
    }

    let k = -1;

    for (let lag = lo; lag <= hi; lag++)
        if (dn[lag] < 0.15)
        {
            k = lag;

            while (k < hi && dn[k + 1] < dn[k])
                k++;

            break;
        }

    if (k < 0)
    {
        k = lo;

        for (let lag = lo; lag <= hi; lag++)
            if (dn[lag] < dn[k])
                k = lag;
    }

    // A strong 2nd or 3rd harmonic dips under the threshold at a half, a
    // third or two thirds of the period, before the period itself: a lag 2,
    // 3/2 or 3 times as long that dips far deeper is the period. A tone
    // that is an octave up dips as deep at both, and stays an octave up.
    // Depths are the parabola's through each dip, so a period between two
    // whole lags is as deep as one on them.
    const depth = (j) =>
    {
        const p = dn[j - 1], q = dn[j], r = dn[j + 1], den = p - 2 * q + r;

        return den > 0 ? Math.max(0, q - (p - r) * (p - r) / (8 * den)) : q;
    };

    for (let again = true; again; )
    {
        again = false;

        for (const m of [2, 1.5, 3])
        {
            const at = Math.round(k * m);

            if (at + 2 > hi || depth(k) < 0.05)
                continue;

            let j = at;

            for (let t = at - 2; t <= at + 2; t++)
                if (dn[t] < dn[j])
                    j = t;

            while (j < hi && dn[j + 1] < dn[j])
                j++;

            while (j > lo && dn[j - 1] < dn[j])
                j--;

            if (depth(j) < 0.5 * depth(k))
            {
                k = j;
                again = true;
                break;
            }
        }
    }

    // Placed on the raw difference, which is a parabola near a minimum; the
    // normalized one is skewed by its running mean, at short periods most.
    const p = d[k - 1], q = d[k], r = d[k + 1], den = p - 2 * q + r;
    const off = den > 0 ? Math.max(-1, Math.min(1, 0.5 * (p - r) / den)) : 0;

    return { hz: rate / (k + off), clarity: Math.max(0, Math.min(1, 1 - dn[k])) };
}

const median = (v) =>
{
    const s = [...v].sort((a, b) => a - b), m = s.length >> 1;

    return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2;
};

const lags = (near, rate) => ({ lo: Math.max(2, Math.floor(rate / (near * 2.2))),
                                hi: Math.ceil(rate / (near / 2.2)) });

// A frame long enough for the longest lag twice over, hopped by half.
export const frameLength = (near, rate) => 2 * lags(near, rate).hi + 1;

// `hz' made exact by the fundamental's phase: Hann-windowed over n samples,
// it advances 2 pi f n / rate from one window to the next, so the advance
// left over after hz's own is hz's error. Averaged over every pair of
// windows the body holds, each weighted by the fundamental's strength in
// its weaker window, so a vibrato reads its middle and a gap reads nothing. A pitch read from
// where a difference function dips is off by a few cents on some bright
// real tones, a parabola not fitting the dip; the phase does not care what
// shape the wave is. hz must be within a tenth of a bin, which twenty
// periods a window and YIN's estimate give.
function refine (y, hz, rate)
{
    const n = Math.round(20 * rate / hz);
    const phase = (at) =>
    {
        let re = 0, im = 0;

        for (let i = 0; i < n; i++)
        {
            const w = 2 * Math.PI * hz * (at + i) / rate, h = 0.5 - 0.5 * Math.cos(2 * Math.PI * i / n);

            re += h * y[at + i] * Math.cos(w);
            im -= h * y[at + i] * Math.sin(w);
        }

        return { angle: Math.atan2(im, re), size: Math.hypot(re, im) };
    };
    let sum = 0, weight = 0, prev = null;

    for (let at = 0; at + n <= y.length; at += n)
    {
        const p = phase(at);

        if (prev !== null)
        {
            let d = p.angle - prev.angle;

            d -= 2 * Math.PI * Math.floor((d + Math.PI) / (2 * Math.PI));

            const w = Math.min(p.size, prev.size) ** 2;

            sum += w * (hz + d * rate / (2 * Math.PI * n));
            weight += w;
        }

        prev = p;
    }

    return weight > 0 ? sum / weight : hz;
}

// The pitch of one channel over [i0, i1), of the frames within 40 dB of
// its loudest (a pluck's tail, a tremolo's gaps are not counted): how
// clear they were, and their pitch -- in log, averaged over those within
// 300 cents of their median. A vibrato's frames crowd its extremes, where
// it turns, and the median sits in the sparse middle wherever a phase
// happens to put it.
function channelPitch (x, i0, i1, near, rate)
{
    const { lo, hi } = lags(near, rate), len = frameLength(near, rate), n = len - hi - 1;
    const pad = Math.min(i0, 2048);
    const y = lowpass(x.subarray(i0 - pad, i1), Math.min(4 * near, rate / 8), rate).subarray(pad);
    const hz = [], clarity = [];
    let top = 0;

    for (let at = 0; at + len <= y.length; at += len >> 1)
    {
        let e = 0;

        for (let i = at; i < at + n; i++)
            e += y[i] * y[i];

        top = Math.max(top, e / n);
    }

    for (let at = 0; at + len <= y.length; at += len >> 1)
    {
        const p = framePitch(y, at, n, lo, hi, rate, top / 1e4);

        if (!p)
            continue;

        clarity.push(p.clarity);
        hz.push(p.hz);
    }

    if (!clarity.length)
        return null;

    const c = median(clarity), mid = Math.log2(median(hz));
    const kept = hz.map(Math.log2).filter(v => Math.abs(v - mid) < 0.25);
    const f = refine(y, 2 ** (kept.reduce((a, v) => a + v, 0) / kept.length), rate);

    return { hz: +f.toFixed(2), clarity: +c.toFixed(2),
             cents: c >= 0.5 ? +(1200 * Math.log2(f / near)).toFixed(1) : null };
}

// The clearest channel's: two channels a few ms apart, summed, would comb
// away the fundamental they each have.
export function pitchOver (channels, i0, i1, near, rate)
{
    let best = null;

    for (const x of channels)
    {
        const p = channelPitch(x, i0, i1, near, rate);

        if (p && (!best || p.clarity > best.clarity))
            best = p;
    }

    return best;
}

// The mean square over channels, as 20 ms windows' RMS by where each
// window's middle is: rms[i] for the window centered at i0 + half + i.
function rms20 (channels, i0, i1, rate)
{
    const w = Math.round(0.02 * rate), n = i1 - i0, sums = new Float64Array(n + 1);

    for (let i = 0; i < n; i++)
    {
        let e = 0;

        for (const c of channels)
            e += c[i0 + i] * c[i0 + i];

        sums[i + 1] = sums[i] + e / channels.length;
    }

    const out = new Float64Array(Math.max(0, n - w + 1));

    for (let i = 0; i < out.length; i++)
        out[i] = Math.sqrt((sums[i + w] - sums[i]) / w);

    return { rms: out, half: w >> 1 };
}

// dB of harmonics 2..8 against the fundamental at f0: the energy within
// f0/4 of each k f0 under a Hann window, summed over channels, which holds
// a harmonic whole wherever it falls between bins and whatever phase each
// channel has it in.
export function harmonics (channels, i0, i1, f0, rate)
{
    const n = i1 - i0, size = pow2(n), power = new Float64Array(size / 2);

    for (const x of channels)
    {
        const re = new Float64Array(size), im = new Float64Array(size);

        for (let i = 0; i < n; i++)
            re[i] = x[i0 + i] * (0.5 - 0.5 * Math.cos(2 * Math.PI * i / (n - 1)));

        fft(re, im);

        for (let k = 0; k < size / 2; k++)
            power[k] += re[k] * re[k] + im[k] * im[k];
    }

    const band = (f) =>
    {
        const a = Math.max(1, Math.ceil((f - f0 / 4) * size / rate));
        const b = Math.min(size / 2 - 1, Math.floor((f + f0 / 4) * size / rate));
        let e = 0;

        for (let k = a; k <= b; k++)
            e += power[k];

        return e;
    };
    const one = band(f0), out = [];
    let total = 0;

    for (let k = 1; k < size / 2; k++)
        total += power[k];

    // No fundamental to speak of -- a missing one, a pitch read wrong --
    // and every harmonic over it is a number with nothing under it.
    if (one < total * 1e-3)
        return null;

    for (let k = 2; k <= 8; k++)
        out.push(k * f0 + f0 / 4 < rate / 2 && one > 0
                 ? +(10 * Math.log10(Math.max(band(k * f0), 1e-30) / one)).toFixed(1) : null);

    return out;
}

// What is not the note in [i0, i1): each channel less itself k periods of
// hz later, k up to 40 chosen so k periods land nearest a whole sample --
// a line read between samples low-passes, and a bright note's top
// harmonics would not cancel. Its level against the note's, in dB; its
// share in four bands (under 1 kHz, 1-3, 3-8, over 8); and how strongly its
// envelope beats at the note's own rate, in dB over the envelope's
// spectrum around it (from 0.7 to 1.3 times the note, its average over
// 4096-sample segments) -- breath noise through a nonlinearity comes out
// in bursts once a period, which is heard as a rasp, where breath beside
// the note is steady.
export function aperiodic (channels, i0, i1, hz, rate)
{
    let period = rate / hz;

    for (let k = 1, best = 1; k <= 40 && k * rate / hz < (i1 - i0) / 4; k++)
    {
        const d = k * rate / hz, off = Math.abs(d - Math.round(d));

        if (off < best)
        {
            best = off;
            period = d;
        }
    }

    const start = i0 + Math.ceil(period) + 1, n = i1 - start;

    if (n < 4096)
        return null;

    // Each channel's own: opposite channels' residuals would cancel.
    const res = channels.map(() => new Float64Array(n)), env = new Float64Array(n);
    let noise = 0, note = 0;

    channels.forEach((x, c) =>
    {
        for (let i = 0; i < n; i++)
        {
            const at = start + i - period, k = Math.floor(at), frac = at - k;
            const r = x[start + i] - (x[k] + (x[k + 1] - x[k]) * frac);

            res[c][i] = r;
            noise += r * r;
            note += x[start + i] * x[start + i];
        }
    });

    if (!(note > 0) || !(noise > 0))
        return null;

    let size = 4096;

    while (size * 2 <= n)
        size *= 2;

    const spectrum = (v) =>
    {
        const re = new Float64Array(size), im = new Float64Array(size);

        for (let i = 0; i < size; i++)
            re[i] = v[i] * (0.5 - 0.5 * Math.cos(2 * Math.PI * i / (size - 1)));

        fft(re, im);

        return Float64Array.from({ length: size / 2 }, (_, k) => re[k] * re[k] + im[k] * im[k]);
    };
    const bin = rate / size;
    const p = new Float64Array(size / 2);

    for (const r of res)
        spectrum(r).forEach((v, k) => { p[k] += v; });
    const edges = [0, 1000, 3000, 8000, Infinity], shares = [0, 0, 0, 0];
    let total = 0;

    for (let k = 1; k < p.length; k++)
    {
        const f = k * bin;

        total += p[k];

        for (let b = 0; b < 4; b++)
            if (f >= edges[b] && f < edges[b + 1])
                shares[b] += p[k];
    }

    // The envelope, smoothed over 16 samples, its mean taken out.
    let mean = 0;

    for (let i = 0; i < n; i++)
    {
        let e = 0;

        for (let j = Math.max(0, i - 8); j < Math.min(n, i + 8); j++)
            for (const r of res)
                e += Math.abs(r[j]) / res.length;

        env[i] = e / 16;
        mean += env[i];
    }

    mean /= n;

    for (let i = 0; i < n; i++)
        env[i] -= mean;

    // Welch: each 4096-sample segment's spectrum, hopped by half, averaged.
    const seg = 4096, q = new Float64Array(seg / 2);
    let segs = 0;

    for (let a = 0; a + seg <= n; a += seg / 2)
    {
        const re = new Float64Array(seg), im = new Float64Array(seg);

        for (let i = 0; i < seg; i++)
            re[i] = env[a + i] * (0.5 - 0.5 * Math.cos(2 * Math.PI * i / (seg - 1)));

        fft(re, im);

        for (let k = 0; k < seg / 2; k++)
            q[k] += re[k] * re[k] + im[k] * im[k];

        segs++;
    }

    const ebin = rate / seg, at = Math.round(hz / ebin);
    let pulse = 0;

    for (let k = Math.max(1, at - 1); k <= at + 1 && k < q.length; k++)
        pulse = Math.max(pulse, q[k]);

    const floor = [];

    for (let k = Math.ceil(0.7 * hz / ebin); k <= 1.3 * hz / ebin && k < q.length; k++)
        if (Math.abs(k - at) > 3)
            floor.push(q[k]);

    floor.sort((a, b) => a - b);

    const median = segs && floor.length ? floor[floor.length >> 1] : 0;

    return { aperiodicDb: +(10 * Math.log10(noise / note)).toFixed(1),
             aperiodicBands: shares.map(v => Math.round(100 * v / total)),
             noisePulseDb: median > 0 ? +(10 * Math.log10(pulse / median)).toFixed(1) : null };
}

// How far a held note's level swings, in dB: its mean absolute value over
// two periods at a time, the most against the least. A steady note is
// under a dB; lips beating against a hard clip were 6.
export function ripple (channels, i0, i1, hz, rate)
{
    const w = Math.max(1, Math.round(2 * rate / hz));

    if (i1 - i0 < 4 * w)
        return null;

    let sum = 0, hi = 0, lo = Infinity;

    for (let i = i0; i < i1; i++)
    {
        let a = 0;

        for (const c of channels)
            a += Math.abs(c[i]);

        sum += a;

        if (i >= i0 + w)
        {
            let b = 0;

            for (const c of channels)
                b += Math.abs(c[i - w]);

            sum -= b;
            hi = Math.max(hi, sum);
            lo = Math.min(lo, sum);
        }
    }

    return lo > 0 ? +(20 * Math.log10(hi / lo)).toFixed(2) : null;
}

// A held note from sample `on' to `end' (note-off, or the next note if that
// comes first), expected at `near' Hz, measured from 50 ms after it speaks
// (150 ms in at the soonest). Its frames 40 dB under its loudest -- a
// pluck's tail, a tremolo's gaps -- are not counted.
export function sustained (channels, rate, on, end, near)
{
    if (!(near > 0 && near < rate / 4))
        throw new Error(`no pitch near ${near} Hz to look for at ${rate} Hz`);

    const { rms, half } = rms20(channels, on, end, rate);

    if (!rms.length)
        return { short: true, pitch: null, speaksMs: null, harmonics: null };

    let loudest = 0;

    for (let i = 0; i < rms.length; i++)
        loudest = Math.max(loudest, rms[i]);

    if (loudest < 1e-3)
        return { silent: true, pitch: null, speaksMs: null, harmonics: null };

    let speaks = 0;

    while (rms[speaks] < loudest / 2)
        speaks++;

    const out = { speaksMs: Math.round((speaks + half) * 1000 / rate) };

    // Rising by a dB or more across its last 500 ms, as a line fitted
    // to its level in dB says: still swelling when it stopped, so it never
    // reached the level it speaks against. A steady note's ripple, or a
    // tremolo's of a dB either way, averages out across the fit.
    const span = Math.round(0.5 * rate);

    if (rms.length > span)
    {
        let sx = 0, sy = 0, sxx = 0, sxy = 0, m = 0;

        for (let i = rms.length - span; i < rms.length; i += Math.round(0.005 * rate))
        {
            const t = (i - rms.length) / rate, y = 20 * Math.log10(rms[i] + 1e-9);

            sx += t; sy += y; sxx += t * t; sxy += t * y; m++;
        }

        if ((m * sxy - sx * sy) / (m * sxx - sx * sx) * 0.5 >= 1)
            out.stillRising = true;
    }

    // The note before still sounding when this one starts, within 40 dB of
    // it, in the last 5 ms before: what is measured is the two together. A
    // note that ended a few ms before is not this.
    const w = Math.round(0.005 * rate);

    if (on >= w)
    {
        let e = 0;

        for (const c of channels)
            for (let i = on - w; i < on; i++)
                e += c[i] * c[i];

        if (Math.sqrt(e / w / channels.length) > loudest / 100)
            out.overlapped = true;
    }

    const from = on + Math.max(speaks + half + Math.round(0.05 * rate), Math.round(0.15 * rate));
    const to = Math.min(end, from + 2 * rate);

    if (to - from < frameLength(near, rate) * 1.5)
        return { ...out, short: true, pitch: null, harmonics: null };

    const pitch = pitchOver(channels, from, to, near, rate);
    const tune = pitch?.cents != null;

    return { ...out, pitch,
             harmonics: tune ? harmonics(channels, from, to, pitch.hz, rate) : null,
             rippleDb: tune ? ripple(channels, from, to, pitch.hz, rate) : null,
             ...(tune ? aperiodic(channels, from, to, pitch.hz, rate) ?? {} : {}) };
}
