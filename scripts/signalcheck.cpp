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
 * signalcheck -- thSignal.h's helpers, each against what it is meant to
 * be: a delay line read between samples and across its ends, one-poles
 * at their corner, a DC blocker's settling and passband, the LCG's whole
 * cycle, a resonator's pitch and static gain, a Thiran line's delay and
 * glide, a loop tuned by thsLoopDelay at its pitch, and the flush.
 *
 * A helper that rounds differently from the statement a plugin wrote
 * passes these; only the plugin's renders compared to the bit see it.
 */

#include "config.h"

#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "thSignal.h"

static int failed = 0;

static void
report (bool ok, const char *what, const char *got)
{
    printf("%s  %s: %s\n", ok ? "ok  " : "FAIL", what, got);
    failed += !ok;
}

/* The gain in dB of `step' on a sine of `period' samples, once settled:
   the RMS of the second half of `n' samples, out against in. */
template <class Step>
static double
sineGainDb (Step step, int period, int n)
{
    double in = 0, out = 0;

    for (int i = 0; i < n; i++)
    {
        const float x = (float)sin(2 * M_PI * i / period);
        const float y = step(x);

        if (i >= n / 2)
        {
            in += (double)x * x;
            out += (double)y * y;
        }
    }
    return 10 * log10(out / in);
}

static void
readLine ()
{
    const unsigned size = 8;
    float line[size];

    for (unsigned i = 0; i < size; i++)
        line[i] = (float)(i * i);

    /* Where a read lands: the two samples and the share of the second. */
    static const struct { unsigned write; float delay; unsigned a, b; double frac; const char *what; } rows[] = {
        { 5, 2, 3, 4, 0, "a whole delay" },
        { 5, 2.25f, 2, 3, 0.75, "between two samples" },
        { 0, 0.5f, 7, 0, 0.5, "straddling the ring's end" },
        { 2, 5.5f, 4, 5, 0.5, "write - delay < 0" },
        { 3, 11, 0, 1, 0, "a delay past the ring's size" },
    };

    for (const auto &r : rows)
    {
        const float got = thsReadLine(line, size, r.write, r.delay);
        const double want = (1 - r.frac) * line[r.a] + r.frac * line[r.b];
        const bool ok = r.frac == 0 ? got == (float)want : fabs(got - want) < 1e-6;
        char text[96];

        snprintf(text, sizeof(text), "write %u delay %g reads %g, want %g", r.write,
                 (double)r.delay, (double)got, want);
        report(ok, (std::string("thsReadLine, ") + r.what).c_str(), text);
    }
}

static void
onePoles ()
{
    const float rate = 48000;

    for (int period : { 100, 1000 })
    {
        const float pole = thsPole(rate / (float)period, rate);
        float y = 0, z = 0;
        const double low = sineGainDb([&](float x) { return y = thsLowpass(y, x, pole); },
                                      period, 48 * period);
        const double follow = sineGainDb([&](float x) { return z = thsFollow(z, x, 1 - pole); },
                                         period, 48 * period);
        char text[96];

        snprintf(text, sizeof(text), "at a corner of rate/%d, %.3f and %.3f dB", period, low,
                 follow);
        report(fabs(low + 3.0103) < 0.05 && fabs(follow + 3.0103) < 0.05,
               "thsPole, thsLowpass and thsFollow -3 dB at the corner", text);
    }

    float y = 0;

    for (int i = 0; i < 2000; i++)
        y = thsLowpass(y, 1, thsPole(480, rate));

    char text[64];

    snprintf(text, sizeof(text), "%.7f", (double)y);
    report(fabs(y - 1) < 1e-6, "thsLowpass passes DC", text);

    /* A step reaches 1 - 1/e in 1/k samples. */
    for (int samples : { 48, 1000 })
    {
        float z = 0;
        int n = 0;

        while (z < 1 - 1 / M_E && n < 10 * samples)
            z = thsFollow(z, 1, 1.0f / (float)samples), n++;
        snprintf(text, sizeof(text), "k = 1/%d crosses at sample %d", samples, n);
        report(abs(n - samples) <= 1, "thsFollow's time constant", text);
    }
}

static void
dcBlock ()
{
    const float rate = 48000, corner = 2;
    const float pole = thsPole(corner, rate);
    /* DC falls by e every rate / (2 pi corner) samples. */
    const int settled = (int)ceil(log(1e4) * rate / (2 * M_PI * corner));
    thsDcBlock dc;
    float at = 0;

    for (int i = 0; i <= settled; i++)
        at = dc.tick(1, pole);

    char text[96];

    snprintf(text, sizeof(text), "%.4g after %d samples", (double)at, settled);
    report(fabs(at / 1e-4 - 1) < 0.01, "thsDcBlock's DC falls to 1e-4 in time", text);

    thsDcBlock pass;
    const double db = sineGainDb([&](float x) { return pass.tick(x, pole); }, 240, 96000);

    snprintf(text, sizeof(text), "200 Hz at %.4f dB", db);
    report(fabs(db) < 0.01, "thsDcBlock passes 100 times its corner", text);
}

static void
lcg ()
{
    std::vector<bool> seen(1 << 24);
    thsLcg24 dice;
    bool once = true, inside = true;
    double sum = 0;
    float lo = 1, hi = -1;

    for (int i = 0; i < 1 << 24; i++)
    {
        const float w = dice.white();

        if (dice.state >= 1u << 24)
        {
            once = false;
            break;
        }
        once = once && !seen[dice.state];
        seen[dice.state] = true;
        inside = inside && w >= -1 && w <= 1 - 0x1p-23f;
        lo = w < lo ? w : lo;
        hi = w > hi ? w : hi;
        sum += w;
    }

    char text[128];

    snprintf(text, sizeof(text), "white %g..%g, mean %g", (double)lo, (double)hi,
             sum / (1 << 24));
    /* Each under 2^24, so a float holds it exactly. */
    report(once && dice.state == 0x2545F4u, "thsLcg24 visits all 2^24 states once", text);
    report(inside && lo == -1 && hi == 1 - 0x1p-23f && sum / (1 << 24) == -0x1p-24,
           "thsLcg24's white spans [-1, 1 - 2^-23], its mean -2^-24", text);
}

/* The pitch an impulse rings at, in Hz: five periods between its first
   zero crossing and its eleventh, each placed between two samples. */
template <class Tick>
static double
ringsAt (Tick tick, float rate)
{
    std::vector<double> crossings;
    float last = tick(1);

    for (int i = 1; crossings.size() < 11 && i < 10000000; i++)
    {
        const float y = tick(0);

        if ((last < 0) != (y < 0))
            crossings.push_back(i - 1 + last / (last - y));
        last = y;
    }
    return crossings.size() < 11 ? 0 : 5 * rate / (crossings[10] - crossings[0]);
}

static void
resonator ()
{
    /* Not lower: by 20 Hz at 192 kHz the float state, which a window
       boundary needs, costs 5 cents of its own. */
    const float fl = 30, q = 16, rate = 192000;
    thsResonator res;

    res.set(fl, q, 2, rate);

    const double hz = ringsAt([&](float x) { return res.tick(x); }, rate);

    /* The same filter with float coefficients, which is why it is not. */
    const float r = expf(-(float)M_PI * fl / q / rate);
    const float a1 = -2 * r * cosf(2 * (float)M_PI * fl / rate), a2 = r * r;
    const float gain = 2 * (1 + a1 + a2);
    float y1 = 0, y2 = 0;
    const double floatHz = ringsAt([&](float x) {
        const float y = gain * x - a1 * y1 - a2 * y2;
        y2 = y1;
        y1 = y;
        return y;
    }, rate);
    const double cents = 1200 * log2(hz / fl), floatCents = 1200 * log2(floatHz / fl);
    char text[96];

    snprintf(text, sizeof(text), "%+.3f cents; float coefficients %+.1f", cents, floatCents);
    report(fabs(cents) < 1 && floatHz > 0 && fabs(floatCents) > 5,
           "thsResonator rings at 30 Hz, Q 16, 192 kHz", text);

    thsResonator dc;
    float y = 0;

    dc.set(1000, q, 2, 48000);
    for (int i = 0; i < 48000; i++)
        y = dc.tick(1);
    snprintf(text, sizeof(text), "%.6f", (double)y);
    report(fabs(y - 2) < 1e-4, "thsResonator's static gain is g", text);
}

/* thsThiran's delay: its group delay at a low frequency and its gain,
   from its impulse response. */
static void
thiranDelay ()
{
    const unsigned size = 64;
    static const struct { double delay, want; const char *what; } rows[] = {
        { 0.5, 0.5, "its floor" },
        { 1, 1, "a whole sample" },
        { 1.5, 1.5, "a half sample, from above" },
        { 1.4999, 1.4999, "a half sample, from below" },
        { 2.25, 2.25, "a quarter sample" },
        { 7.3, 7.3, "f 1.3" },
        { 62.5, 62.5, "its ceiling" },
        { 0.2, 0.5, "under its floor" },
        { NAN, 0.5, "a NaN" },
        { 100, 62.5, "over its ceiling" },
    };

    for (const auto &r : rows)
    {
        float line[size] = {};
        thsThiran ap;
        std::vector<double> h;

        for (unsigned n = 0; n < 4 * size; n++)
        {
            line[n % size] = n == 0;
            h.push_back(ap.read(line, size, n % size, r.delay));
        }

        /* Group delay, Re(sum n h e^-jwn / H), at 20 Hz of 44.1 kHz; and
           the gain at a quarter of the rate. */
        const double w = 2 * M_PI * 20 / 44100;
        std::complex<double> hw, nhw, quarter;

        for (size_t n = 0; n < h.size(); n++)
        {
            hw += h[n] * std::polar(1.0, -w * n);
            nhw += (double)n * h[n] * std::polar(1.0, -w * n);
            quarter += h[n] * std::polar(1.0, -M_PI / 2 * n);
        }

        const double group = (nhw / hw).real();
        char text[96];

        snprintf(text, sizeof(text), "delay %g: group delay %.6f, gain at rate/4 %.7f",
                 r.delay, group, std::abs(quarter));
        report(fabs(group - r.want) < 1e-4 && fabs(std::abs(quarter) - 1) < 1e-6,
               (std::string("thsThiran, ") + r.what).c_str(), text);
    }
}

/* A sine through a thsThiran line whose delay glides across whole samples
   and then holds on one: while it moves the output stays the sine read
   that far back and no sample steps further from the last than the
   ideal one does, and once it holds, what the glide left in the allpass
   has died away. With the fraction in [0, 1) a whole delay is a pole on
   the unit circle, and that remainder rings at Nyquist for good. */
static void
glide ()
{
    const unsigned size = 64;
    static const struct { double rate, hz, from, to, swing, swingHz; const char *what; } rows[] = {
        { 44100, 1000, 1.5, 40, 0, 0, "a slide up 38.5 samples, 1 kHz at 44.1 kHz" },
        { 96000, 3000, 40.5, 2, 0, 0, "a slide down 38.5 samples, 3 kHz at 96 kHz" },
        { 44100, 2000, 30, 30, 3, 6, "a vibrato of 3 samples at 6 Hz, 2 kHz at 44.1 kHz" },
        { 96000, 500, 30, 30, 20, 40, "a vibrato of 20 samples at 40 Hz, 500 Hz at 96 kHz" },
    };

    for (const auto &r : rows)
    {
        /* A quarter second of glide, which ends each vibrato on its
           center, and as long held. */
        const unsigned moving = (unsigned)r.rate / 4;
        const double w = 2 * M_PI * r.hz / r.rate;
        float line[size] = {};
        thsThiran ap;
        double err = 0, held = 0, step = 0, idealStep = 0, last = 0, lastIdeal = 0;

        for (unsigned n = 0; n < 2 * moving; n++)
        {
            const double delay = n >= moving ? r.to : r.from + (r.to - r.from) * n / moving +
                                 r.swing * sin(2 * M_PI * r.swingHz * n / r.rate);
            const double ideal = sin(w * (n - delay));

            line[n % size] = (float)sin(w * n);

            const double y = ap.read(line, size, n % size, delay);

            /* After the line has filled and the allpass settled. */
            if (n > size)
            {
                err = fmax(err, fabs(y - ideal));
                step = fmax(step, fabs(y - last));
                idealStep = fmax(idealStep, fabs(ideal - lastIdeal));
            }
            if (n > moving + size)
                held = fmax(held, fabs(y - ideal));
            last = y;
            lastIdeal = ideal;
        }

        char text[160];

        snprintf(text, sizeof(text),
                 "off the ideal by %.2g, held by %.2g; largest step %.4f, the ideal's %.4f", err,
                 held, step, idealStep);
        report(idealStep > 0.01 && err < 5e-3 && held < 1e-6 && step < idealStep * 1.01,
               (std::string("thsThiran glides, ") + r.what).c_str(), text);
    }
}

/* A waveguide loop: the line read through a thsThiran, a thsLowpass and
   a gain, written back, with `in' added. */
struct Loop
{
    std::vector<float> line;
    unsigned write = 0;
    thsThiran ap;
    float lp = 0;
    double delay;
    float pole, gain;

    Loop (unsigned size, double delay, float pole, float gain)
        : line(size), delay(delay), pole(pole), gain(gain) {}

    float tick (float in)
    {
        const float y = ap.read(line.data(), (unsigned)line.size(), write, delay);

        lp = thsFlush(thsLowpass(lp, y, pole));
        line[write] = in + gain * lp;
        write = write + 1 < line.size() ? write + 1 : 0;
        return y;
    }
};

/* Where `x' rings near `hz': how far the phase of its Hann-windowed DFT
   at `hz' moves between two spans of `span' samples from `from'. A
   decaying partial's phase moves by its own frequency's turn, and a span
   of many periods keeps its neighbors out. */
static double
ringsNear (const std::vector<float> &x, size_t from, size_t span, double hz, double rate)
{
    std::complex<double> at[2];

    for (int k = 0; k < 2; k++)
        for (size_t m = 0; m < span; m++)
        {
            const size_t n = from + k * span + m;
            const double hann = 0.5 - 0.5 * cos(2 * M_PI * m / span);

            at[k] += hann * x[n] * std::polar(1.0, -2 * M_PI * hz * n / rate);
        }
    return hz + std::arg(at[1] / at[0]) * rate / (2 * M_PI * span);
}

/* A loop tuned by thsLoopDelay rings at its pitch: every semitone from
   E1 to E7, and periods on a half sample, where no section reaches and
   the nearer edge is taken, with a loss filter or none. Taking the
   fraction for the Thiran's phase delay would be over a cent sharp near
   E7 at 44.1 kHz. A steeper loss also pulls a loop flat by its damping,
   which thsLoopDelay does not model. */
static void
loopPitch ()
{
    static const double rates[] = { 44100, 96000 };
    static const float poles[] = { 0, 0.3f };

    for (double rate : rates)
    {
        double worst = 0;
        char text[128] = "";

        std::vector<double> pitches = { rate / 16.5, rate / 24.5 };

        for (int note = 28; note <= 100; note++)
            pitches.push_back(440 * pow(2, (note - 69) / 12.0));

        for (float pole : poles)
            for (double hz : pitches)
            {
                const double delay = thsLoopDelay(hz, rate, thsLowpassDelay(pole, hz, rate));
                const size_t period = (size_t)(rate / hz), span = 20 * period;
                Loop loop((unsigned)period + 4, delay, pole, 0.999f);
                std::vector<float> x;

                for (size_t n = 0; n < 2 * period + 2 * span; n++)
                    x.push_back(loop.tick(n == 0));

                const double cents = 1200 * log2(ringsNear(x, 2 * period, span, hz, rate) / hz);

                if (!std::isfinite(cents) || fabs(cents) >= worst)
                {
                    worst = std::isfinite(cents) ? fabs(cents) : INFINITY;
                    snprintf(text, sizeof(text), "worst %+.3f cents, %.1f Hz, pole %g", cents,
                             hz, (double)pole);
                }
            }

        report(worst < 0.6, (std::string("thsLoopDelay tunes a loop at ") +
                             std::to_string((int)rate) + " Hz").c_str(), text);
    }
}

static void
flush ()
{
    static const struct { float x, want; const char *what; } rows[] = {
        { 1, 1, "1 stays" },
        { -0.25f, -0.25f, "-0.25 stays" },
        { 2e-30f, 2e-30f, "2e-30 stays" },
        { 0, 0, "0 stays" },
        { 5e-31f, 0, "5e-31 is 0" },
        { -5e-31f, 0, "-5e-31 is 0" },
        { 1e-40f, 0, "a subnormal is 0" },
        { NAN, 0, "a NaN is 0" },
    };

    for (const auto &r : rows)
    {
        const float got = thsFlush(r.x);
        char text[64];

        snprintf(text, sizeof(text), "%g", (double)got);
        report(got == r.want, (std::string("thsFlush, ") + r.what).c_str(), text);
    }

    /* A loop left to decay, and one a NaN gets into: each rings, stores no
       subnormal on the way down, and ends with nothing left. */
    for (bool nan : { false, true })
    {
        Loop loop(32, 20.3, 0.5f, 0.5f);
        float peak = 0;
        bool subnormal = false, finite = true;

        for (int n = 0; n < 20000; n++)
        {
            const float y = loop.tick(n == 0 ? 1 : n == 100 && nan ? NAN : 0);

            peak = fmaxf(peak, fabsf(y));
            finite = finite && (n < 100 || std::isfinite(y));
            for (float v : loop.line)
                subnormal = subnormal || std::fpclassify(v) == FP_SUBNORMAL;
            subnormal = subnormal || std::fpclassify(loop.ap.last) == FP_SUBNORMAL ||
                        std::fpclassify(loop.lp) == FP_SUBNORMAL;
        }

        bool empty = loop.ap.last == 0 && loop.lp == 0;

        for (float v : loop.line)
            empty = empty && v == 0;

        char text[96];

        snprintf(text, sizeof(text), "peak %g, %s, %s, %s", (double)peak,
                 subnormal ? "a subnormal stored" : "no subnormal",
                 finite ? "finite" : "not finite", empty ? "empty" : "state left");
        report(peak > 0.1f && !subnormal && finite && empty,
               nan ? "thsFlush clears a loop a NaN got into" : "thsFlush clears a loop's tail",
               text);
    }
}

int
main ()
{
    readLine();
    onePoles();
    dcBlock();
    lcg();
    resonator();
    thiranDelay();
    glide();
    loopPitch();
    flush();
    return failed ? 1 : 0;
}
