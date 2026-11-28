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
 * cycle, a resonator's pitch and static gain.
 *
 * A helper that rounds differently from the statement a plugin wrote
 * passes these; only the plugin's renders compared to the bit see it.
 */

#include "config.h"

#include <cmath>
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

int
main ()
{
    readLine();
    onePoles();
    dcBlock();
    lcg();
    resonator();
    return failed ? 1 : 0;
}
