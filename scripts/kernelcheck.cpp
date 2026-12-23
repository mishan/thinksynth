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
 * kernelcheck -- the plugins' kernels against the arithmetic they stand
 * for (libthink/thKernel.h, docs/KERNELS.md).
 *
 * A kernel is float and approximate where the plugin it came from was
 * double and exact, so what is held down is how close: each against a
 * double reference of the same formula, over inputs a patch could send.
 */

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "thKernel.h"
#include "../plugins/delay/allpass.h"
#include "../plugins/delay/chorus.h"
#include "../plugins/delay/echo.h"
#include "../plugins/env/ad.h"
#include "../plugins/env/adsr.h"
#include "../plugins/math/sin.h"
#include "../plugins/misc/drift.h"
#include "../plugins/misc/latch.h"
#include "../plugins/misc/midi2freq.h"
#include "../plugins/misc/slew.h"
#include "../plugins/mixer/pan.h"
#include "../plugins/dice.h"
#include "../plugins/dist/saturate.h"
#include "../plugins/fft/fft.h"
#include "../plugins/fft/stft.h"
#include "../plugins/filt/allpass.h"
#include "../plugins/filt/eq.h"
#include "../plugins/filt/svf.h"
#include "../plugins/osc/blep.h"
#include "../plugins/osc/noise.h"
#include "../plugins/osc/pd.h"
#include "../plugins/osc/fmop.h"
#include "../plugins/osc/simple.h"

static int failed = 0;

static void
report (const char *name, double worst, double limit)
{
    if (worst <= limit)
        printf("ok    %s (worst %.2g)\n", name, worst);
    else
    {
        printf("FAIL  %s\n  worst %.3g, over %.3g\n", name, worst, limit);
        failed++;
    }
}

/* The polyBLEP residual for a step at 0 of a cycle stepping dt a sample. */
static double
refBlep (double t, double dt)
{
    if (t < dt)
        return 2 * (t / dt) - (t / dt) * (t / dt) - 1;
    if (t > 1 - dt)
        return ((t - 1) / dt) * ((t - 1) / dt) + 2 * ((t - 1) / dt) + 1;
    return 0;
}

/* Where a step of h falls d of a sample before the next: its residual on
   this sample and on the next. */
static double refStepBefore (double h, double d) { return h / 2 * d * d; }
static double refStepAfter (double h, double d) { return h / 2 * (2 * d - d * d - 1); }

/* osc::simple's shapes, from where in the cycle and the level. */
static double
refSimple (int waveform, double r, double hi)
{
    const double a = 4 * r - 1, b = 4 * r - 3;

    switch (waveform)
    {
    case 1: return hi * (2 * r - 1);
    case 2: return r < 0.5 ? -hi : hi;
    case 3: return r < 0.5 ? hi * a : -hi * b;
    case 4: return r < 0.5 ? hi * std::sqrt(1 - a * a) : -hi * std::sqrt(1 - b * b);
    case 5: return r < 0.5 ? hi * (1 - a * a) : hi * (b * b - 1);
    default: return hi * std::sin(2 * M_PI * r);
    }
}

/* osc::pd's waves in double, from the maps as pd.cpp draws them: the
   knees from the amount and the pitch, then the bent phase. */
struct RefPd
{
    int wave;
    double d, d2, mean, r, m;

    static double knee (double d0, double c, double a, double dt)
    {
        const double least = std::min(d0, std::max(0.01, dt * c / 0.225));

        return 1 / (1 / d0 + a * (1 / least - 1 / d0));
    }

    RefPd (int w, double a, double reso, double freq, double rate)
        : wave(w), d(0.5), d2(0.5), mean(0), r(1), m(0)
    {
        const double dt = std::min(freq, rate / 2) / rate;

        if (w == 0 || w == 1)
            d = knee(0.5, 0.5, a, dt);
        else if (w == 2)
            d = knee(1, 1, a, dt);
        else if (w == 3)
            d = knee(0.5, 1, a, dt);
        else if (w == 4)
        {
            d = knee(0.5, 1, a, dt);
            d2 = knee(1, 1, a, dt);
        }
        else
            r = std::max(1.0, std::min(1 + a * (reso - 1), 0.2 / dt));

        /* The DC, by a sum where the kernel has a closed form. */
        const int n = 1 << 16;
        double sum = 0;

        for (int i = 0; i < n; i++)
            sum += raw((i + 0.5) / n);
        (w >= 5 ? m : mean) = sum / n;
    }

    double window (double p) const
    {
        return wave == 5 ? 1 - p : wave == 6 ? (p < 0.5 ? 2 * p : 2 - 2 * p)
                         : (p < 0.5 ? 1 : 2 - 2 * p);
    }

    static double bend (double x, double k)
    {
        return x < k ? 0.5 * x / k : 0.5 + 0.5 * (x - k) / (1 - k);
    }

    /* The wave before its DC is taken off. */
    double raw (double p) const
    {
        double g;

        if (wave >= 5)
            return window(p) * (1 - std::cos(2 * M_PI * r * p));
        if (wave == 0)
            g = bend(p, d);
        else if (wave == 1)
            g = p < d ? 0.5 * p / d : p < 0.5 ? 0.5 : p < 0.5 + d ? 0.5 + 0.5 * (p - 0.5) / d : 1;
        else if (wave == 2)
            g = p < d ? p / d : 1;
        else if (wave == 3)
            g = p < 0.5 ? 0.5 * bend(2 * p, d) : 1 - 0.5 * bend(2 - 2 * p, d);
        else
            g = p < 0.5 ? 0.5 * bend(2 * p, d) : 2 * p - 1 < d2 ? 0.5 + 0.5 * (2 * p - 1) / d2 : 1;
        return std::cos(2 * M_PI * g);
    }

    double at (double p) const
    {
        return wave >= 5 ? 0.5 * (raw(p) - m) : (raw(p) - mean) / (1 + std::fabs(mean));
    }
};

/* |e|, or infinity for a NaN, which std::max would pass over. */
static double
err (double e)
{
    return std::isfinite(e) ? std::fabs(e) : INFINITY;
}

/* The magnitude of harmonic h of a cycle sampled n times. */
static double
harmonic (const std::vector<double> &y, int h)
{
    double re = 0, im = 0;
    const size_t n = y.size();

    for (size_t i = 0; i < n; i++)
    {
        re += y[i] * std::cos(2 * M_PI * h * (double)i / n);
        im += y[i] * std::sin(2 * M_PI * h * (double)i / n);
    }
    return 2 * std::sqrt(re * re + im * im) / n;
}

static std::vector<double>
pdCycle (const thkPd::Ctl &c, int n)
{
    std::vector<double> y(n);

    for (int i = 0; i < n; i++)
        y[i] = thkPd::shape((float)i / n, c);
    return y;
}

static void
checkPd ()
{
    static const char *const NAMES[] = { "saw", "square", "pulse", "double",
                                         "sawpulse", "resosaw", "resotri",
                                         "resotrap" };
    const float amounts[] = { 0, 0.3f, 0.7f, 1 };
    const float resos[] = { 1, 3.7f, 16 };
    const float freqs[] = { 55, 440, 4000, 15000, 22050 };

    /* The kernel against the reference, every wave, amount, ratio and
       pitch, at phases that miss the knees by more than a float's step. */
    {
        double worst = 0;

        for (int w = 0; w < thkPd::WAVES; w++)
            for (float a : amounts)
                for (float reso : resos)
                    for (float f : freqs)
                    {
                        const thkPd::Ctl c = thkPd::ctl(f, (float)w, a, reso, 44100);
                        const RefPd ref(w, a, reso, f, 44100);

                        for (int i = 0; i < 997; i++)
                        {
                            const float p = (i + 0.37f) / 997;

                            worst = std::max(worst, err(thkPd::shape(p, c) - ref.at(p)));
                        }
                    }
        report("osc::pd's waves against their maps in double", worst, 2e-4);
    }

    /* Unbent, each bent wave is a cosine: off it by under -100 dB. */
    {
        double worst = 0;

        for (int w = 0; w < thkPd::RESOSAW; w++)
        {
            const thkPd::Ctl c = thkPd::ctl(441, (float)w, 0, 8, 44100);
            thkPd osc;
            float sync, edge;

            /* Against the phase the kernel stands at, so that what is
               measured is the wave and not a float's step drifting. */
            for (int n = 0; n < 10000; n++)
            {
                const double at = osc.phase;

                worst = std::max(worst, std::fabs(osc.tick(c, 0, 0, sync, edge) -
                                                  std::cos(2 * M_PI * at)));
            }
        }
        report("osc::pd's bent waves are a cosine at amount 0", worst, 1e-5);
    }

    /* A whole number of turns a cycle, at any amount, ratio and pitch, up
       to Nyquist: no step where the cycle wraps. */
    {
        double worst = 0;

        for (int w = 0; w < thkPd::WAVES; w++)
            for (float a : { 0.0f, 0.5f, 1.0f })
                for (float reso : resos)
                    for (float f : { 110.0f, 9000.0f, 13000.0f, 18000.0f, 22050.0f })
                    {
                        const thkPd::Ctl c = thkPd::ctl(f, (float)w, a, reso, 44100);

                        worst = std::max(worst, (double)std::fabs(thkPd::shape(1 - 1e-6f, c) -
                                                          thkPd::shape(0, c)));
                    }
        report("osc::pd's waves meet themselves at the wrap", worst, 1e-3);
    }

    /* No DC at any amount or ratio, the holds' included. */
    {
        double worst = 0;

        for (int w = 0; w < thkPd::WAVES; w++)
            for (float a : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f })
                for (float reso : { 1.0f, 2.5f, 7.3f, 16.0f })
                    for (float f : { 110.0f, 2000.0f, 9000.0f })
                    {
                        const std::vector<double> y =
                            pdCycle(thkPd::ctl(f, (float)w, a, reso, 44100), 4096);
                        double sum = 0;

                        for (double v : y)
                            sum += v;
                        worst = std::max(worst, std::fabs(sum / 4096));
                    }
        report("osc::pd's waves have no DC", worst, 1e-4);
    }

    /* What each wave is, bent all the way at 110 Hz. */
    {
        const std::vector<double> saw = pdCycle(thkPd::ctl(110, 0, 1, 8, 44100), 4096);
        double sawWorst = 0;

        for (int h = 2; h <= 8; h++)
            sawWorst = std::max(sawWorst, std::fabs(20 * std::log10(
                harmonic(saw, h) / harmonic(saw, 1) * h)));
        report("osc::pd's saw: its first eight harmonics within 6 dB of 1 / n",
               sawWorst, 6);

        const std::vector<double> sq = pdCycle(thkPd::ctl(110, 1, 1, 8, 44100), 4096);
        double evens = 0;

        for (int h = 2; h <= 16; h += 2)
            evens = std::max(evens, harmonic(sq, h) / harmonic(sq, 1));
        report("osc::pd's square has no even harmonics (-90 dB)", evens, 3.2e-5);

        const std::vector<double> dbl = pdCycle(thkPd::ctl(110, 3, 1, 8, 44100), 4096);

        report("osc::pd's double keeps its second harmonic (within 20 dB)",
               harmonic(dbl, 1) / harmonic(dbl, 2), 10);

        int off = 0;

        for (int w = thkPd::RESOSAW; w < thkPd::WAVES; w++)
        {
            const std::vector<double> y = pdCycle(thkPd::ctl(110, (float)w, 1, 8, 44100),
                                                  4096);
            int loudest = 1;

            for (int h = 2; h <= 32; h++)
                if (harmonic(y, h) > harmonic(y, loudest))
                    loudest = h;
            off = std::max(off, std::abs(loudest - 8));
        }
        report("osc::pd's resonant waves peak within a harmonic of reso", off, 1);
    }

    /* Folding. Sampled, every harmonic past Nyquist lands back in the
       band; their energy, by Parseval from a fine cycle, against the
       band's. */
    {
        for (int w = 0; w < thkPd::WAVES; w++)
        {
            double worst = -1000;

            for (double f : { 440.0, 2000.0, 4000.0 })
            {
                const std::vector<double> y =
                    pdCycle(thkPd::ctl((float)f, (float)w, 1, 16, 44100), 1 << 16);
                const int top = (int)(22050 / f);
                double total = 0, mean = 0, band = 0;

                for (double v : y)
                {
                    total += v * v;
                    mean += v;
                }
                mean /= (double)y.size();
                total = total / (double)y.size() - mean * mean;
                for (int h = 1; h <= top; h++)
                {
                    const double mag = harmonic(y, h);

                    band += mag * mag / 2;
                }
                worst = std::max(worst, 10 * std::log10(std::max(total - band, 1e-30) / band));
            }

            const double limit = w == thkPd::PULSE ? -30 : -33;
            char what[96];

            snprintf(what, sizeof(what),
                     "osc::pd's %s folds under %g dB at 440, 2000 and 4000 Hz",
                     NAMES[w], limit);
            report(what, worst, limit);
        }
    }

    /* A restart a quarter into the sample after 37, and one that falls
       just past a natural wrap: each the step from where the cycle was cut
       to its start, corrected on either side. */
    {
        double worst = 0;
        const struct { int wave; float amount, reso, start; int before; float r; } cases[] = {
            { 0, 0.7f, 8, 0, 37, 0.25f },
            { 6, 0.6f, 5.3f, 0, 37, 0.25f },
            { 0, 0.7f, 8, 0.995f, 0, 0.75f },
            { 7, 0.9f, 3.1f, 0.995f, 0, 0.75f },
        };

        for (const auto &k : cases)
        {
            const thkPd::Ctl c = thkPd::ctl(441, (float)k.wave, k.amount, k.reso, 44100);
            const RefPd ref(k.wave, k.amount, k.reso, 441, 44100);
            const double step = (double)c.dt, d = 1 - k.r;
            thkPd osc;
            float sync, edge;
            double phase = k.start;

            for (int n = 0; n < k.before; n++)
            {
                osc.tick(c, k.start, 0, sync, edge);
                phase += c.dt;
            }

            double at = phase + k.r * step;

            at -= std::floor(at);

            const double h = ref.at(0) - ref.at(at);
            const double want[3] = {
                ref.at(phase) + refStepBefore(h, d),
                ref.at(d * step) + refStepAfter(h, d),
                ref.at((d + 1) * step),
            };

            for (int n = 0; n < 3; n++)
                worst = std::max(worst, err(osc.tick(c, k.start, n ? 0 : k.r, sync, edge) -
                                            want[n]));
        }
        report("osc::pd restarts partway into a sample, and past a wrap", worst, 1e-4);
    }

    /* A bad number in plays as its default; nothing comes out non-finite. */
    {
        const float bad[] = { NAN, INFINITY, -INFINITY };
        int wrong = 0;

        for (float b : bad)
        {
            const thkPd::Ctl unbent = thkPd::ctl(440, 3, 0, 8, 44100);
            const thkPd::Ctl unresonant = thkPd::ctl(440, 5, 1, 1, 44100);

            wrong += thkPd::shape(0.3f, thkPd::ctl(440, 3, b, 8, 44100)) !=
                     thkPd::shape(0.3f, unbent);
            wrong += thkPd::shape(0.3f, thkPd::ctl(440, 5, 1, b, 44100)) !=
                     thkPd::shape(0.3f, unresonant);

            for (int w = 0; w < thkPd::WAVES; w++)
            {
                const thkPd::Ctl c = thkPd::ctl(b, (float)w, b, b, 44100);
                thkPd osc;
                float sync, edge;

                for (int n = 0; n < 1000; n++)
                    wrong += !std::isfinite(osc.tick(c, b, n % 7 ? 0 : b, sync, edge));
            }
        }
        for (float w : { NAN, INFINITY, -INFINITY, 9.0f, -3.0f })
            wrong += thkPd::shape(0.3f, thkPd::ctl(440, w, 0.5f, 8, 44100)) !=
                     thkPd::shape(0.3f, thkPd::ctl(440, 0, 0.5f, 8, 44100));
        report("osc::pd: a bad number plays its default, and comes out finite",
               wrong, 0);
    }
}

int
main ()
{
    double worst = 0;

    /* Every 1/4096 of a turn, over a hundred turns either way. */
    for (int i = -409600; i <= 409600; i++)
    {
        /* Against the angle it was handed: a float at a hundred turns
           can't hold one finer than its own step. */
        const float x = (float)(i / 4096.0 + 1e-4);

        worst = std::max(worst, std::fabs(thkSin2pi(x) - std::sin(2 * M_PI * (double)x)));
    }
    report("the sine, over a hundred turns either way", worst, 1.5e-6);

    /* The envelopes' log, over the 1 to e their curves take it over, and
       beyond it as logf. */
    worst = 0;
    for (double x = 1; x <= 2.718281828; x += 1e-5)
        worst = std::max(worst, std::fabs(thkLn1e((float)x) - std::log((double)(float)x)));
    report("the envelopes' log, from 1 to e", worst, 5e-7);
    report("the envelopes' log, 1 to 0 and e to 1",
           std::fabs(thkLn1e(1)) + std::fabs(thkLn1e(2.71828182845904523536f) - 1), 1.2e-7);
    report("the envelopes' log, either side of 1 to e, as logf",
           std::fabs(thkLn1e(0.5f) - logf(0.5f)) + std::fabs(thkLn1e(3) - logf(3)), 0);

    report("the crest and the trough are 1 and -1 exactly",
           std::fabs(thkSin2pi(0.25f) - 1) + std::fabs(thkSin2pi(-0.25f) + 1) +
           std::fabs(thkSin2pi(1.25f) - 1), 0);

    report("just short of a whole turn either way is next to 0",
           std::fabs(thkSin2pi(-1e-9f)) + std::fabs(thkSin2pi(1 - 1e-9f)) +
           std::fabs(thkSin2pi(-3 - 1e-9f)), 1e-6);

    const float odd[] = { NAN, INFINITY, -INFINITY, 1e7f, -1e7f };
    worst = 0;
    for (float x : odd)
        worst = std::max(worst, (double)std::fabs(thkSin2pi(x)));
    report("a sine of nothing a float can turn is 0", worst, 0);

    /* The operator against y = sin(2 pi phase + index mod + fb avg(y)) in
       double, its phase stepped in float as the plugin always has: so a
       window boundary is no event (fmop.cpp). */
    thkFmop op;
    float phase = 0;
    double y1 = 0, y2 = 0;

    worst = 0;
    for (int n = 0; n < 32000; n++)
    {
        const double mod = std::sin(n * 0.013), index = 2 + std::sin(n * 0.0007);
        const double fb = 0.3, freq = 220, ratio = 1.5, rate = 32000;
        const double want = std::sin(2 * M_PI * phase + index * mod +
                                     fb * (y1 + y2) * 0.5);
        const float got = op.tick(thkFmop::ctl((float)freq, (float)ratio, (float)fb,
                                               (float)rate),
                                  (float)mod, (float)index, 0);

        worst = std::max(worst, std::fabs(got - want));
        y2 = y1;
        y1 = want;
        phase += (float)(freq * ratio / rate);
        if (phase >= 1)
            phase -= std::floor(phase);
    }
    report("the FM operator, a second of it", worst, 1e-5);

    /* A note's frequency, against the double the plugin used to keep:
       a rounding or two, and the clamps. */
    worst = 0;
    for (float note = -40; note < 160; note += 0.0137f)
    {
        const double want = std::min(440 * std::pow(2.0, (note - 69) / 12.0),
                                     32000 / 2.0 - 1);

        worst = std::max(worst, std::fabs(thkMidi2freq(note, 32000) - want) / want);
    }
    report("a note's frequency, relative to the double", worst, 2.5e-7);
    worst = std::fabs(thkMidi2freq(NAN, 32000)) +
            std::fabs(thkMidi2freq(-INFINITY, 32000)) +
            std::fabs(thkMidi2freq(INFINITY, 32000) - 15999) +
            std::fabs(thkMidi2freq(4210, 32000) - 15999);
    report("nothing is 0 Hz, and past the top is the top", worst, 0);

    /* math::sin against the double sine of the same float turns, out to a
       video patch's thousands of them; a 0 wavelength or amp is 1. */
    worst = 0;
    for (const float wavelength : { 1.0f, 0.05f, 0.0f })
        for (const float amp : { 1.0f, 0.4f, 0.0f })
            for (float index = -3000; index < 3000; index += 0.0731f)
            {
                const float turns = index / (wavelength == 0 ? 1 : wavelength);
                const double want = std::sin(turns * 2 * M_PI) * (amp == 0 ? 1 : amp);

                worst = std::max(worst, std::fabs(thkSin(index, wavelength, amp) - want));
            }
    report("math::sin, against the double", worst, 1.3e-6);

    /* The pan's sides against cos and sin of (pan + 1) pi / 4, and their
       powers summing to 1 wherever it's put; past the ends is the end. */
    worst = 0;
    for (float pan = -1.2f; pan <= 1.2f; pan += 0.001f)
    {
        const double t = (std::max(-1.0f, std::min(1.0f, pan)) + 1) * (M_PI / 4);
        const thkPan::Ctl c = thkPan::ctl(pan);

        worst = std::max(worst, std::max(std::fabs(c.left - std::cos(t)),
                                         std::fabs(c.right - std::sin(t))));
    }
    report("the pan's two sides, from end to end", worst, 2e-7);
    worst = 0;
    for (float pan = -1; pan <= 1; pan += 0.001f)
    {
        const thkPan::Ctl c = thkPan::ctl(pan);

        worst = std::max(worst, (double)std::fabs(c.left * c.left + c.right * c.right - 1));
    }
    report("the pan's sides' powers sum to the input's", worst, 3e-7);
    report("a pan that isn't a number is the middle",
           std::fabs(thkPan::ctl(NAN).left - (float)M_SQRT1_2) +
           std::fabs(thkPan::ctl(NAN).right - (float)M_SQRT1_2), 1.5e-6);

    /* osc::simple at 100 samples a cycle: each waveform where its shape
       says -- the square low for the first half, as its sign trick has it
       -- and a cycle begun every 100 samples, the first on the 100th. */
    {
        struct Point { int waveform, at; float want; };
        static const Point POINTS[] = {
            { 0, 25, 1 }, { 0, 75, -1 }, { 1, 1, -1 }, { 1, 50, 0 }, { 2, 10, -0.8f },
            { 2, 60, 0.8f }, { 3, 25, 0 }, { 3, 50, 1 }, { 5, 25, 1 }, { 5, 75, -1 },
        };
        char why[120] = "";

        for (const Point &p : POINTS)
        {
            thkSimple osc;
            const thkSimple::Ctl c = thkSimple::ctl(441, 1, p.waveform == 2 ? 0.8f : 1, 0,
                                                    (float)p.waveform, 44100);
            float sync, y = 0;

            /* The phase steps before it's read: sample n is n + 1 in. */
            for (int n = 0; n < p.at; n++)
                y = osc.tick(c, 0, 0, 0, sync);
            if (std::fabs(y - p.want) > 0.03f)
                snprintf(why, sizeof(why), "waveform %d at %d: %.3f, wanted %.3f",
                         p.waveform, p.at, y, p.want);
        }
        report("osc::simple's waveforms, where their shapes say", why[0] ? 1 : 0, 0);
        if (why[0])
            printf("  %s\n", why);

        thkSimple osc;
        const thkSimple::Ctl c = thkSimple::ctl(441, 1, 1, 0, 1, 44100);
        int last = -1, worstGap = 0, n = 0;

        for (int i = 0; i < 1000; i++)
        {
            float sync;

            osc.tick(c, 0, 0, 0, sync);
            if (sync > 0)
            {
                if (last >= 0)
                    worstGap = std::max(worstGap, std::abs(i - last - 100));
                last = i;
                n++;
            }
        }
        report("osc::simple begins a cycle every 100 samples", n == 9 ? worstGap : 99, 0);
    }

    /* osc::simple's every waveform, every sample of three cycles of 100,
       at a level of 0.8, against its shape in double; and the saw with
       its first part 30 of them. */
    {
        double worstShape = 0;

        for (int waveform = 0; waveform <= 6; waveform++)
        {
            const float pw = waveform == 6 ? 0.3f : 0;
            const int shape = waveform == 6 ? 1 : waveform;
            const thkSimple::Ctl c = thkSimple::ctl(441, 1, 0.8f, pw, (float)shape, 44100);
            thkSimple osc;

            for (int n = 0; n < 300; n++)
            {
                float sync;
                const double pos = n % 100 + 1, first = pw ? 100 * (double)pw : 50;
                const double r = pos < first ? pos / (2 * first)
                                             : (pos - first) * 0.5 / (100 - first) + 0.5;

                worstShape = std::max(worstShape, std::fabs(osc.tick(c, 0, 0, 0, sync) -
                                                            refSimple(shape, r, 0.8)));
            }
        }
        report("osc::simple's every waveform, every sample", worstShape, 1e-5);
    }

    /* osc::blep at 100 samples a cycle: the saw a line away from its edge
       and the pulse its levels, a cycle begun every 100 samples, the first
       on the 100th, and the edge saying how far into the sample the wrap
       fell. */
    {
        struct Point { int wave, at; float want; };
        static const Point POINTS[] = {
            { 0, 25, -0.5f }, { 0, 50, 0 }, { 0, 75, 0.5f }, { 1, 25, 1 }, { 1, 75, -1 },
        };
        char why[120] = "";

        for (const Point &p : POINTS)
        {
            thkBlep osc;
            const thkBlep::Ctl c = thkBlep::ctl(441, (float)p.wave, 0.5f, 44100);
            float sync, edge, y = 0;

            /* Sample n reads the phase before it steps: n / 100. */
            for (int n = 0; n <= p.at; n++)
                y = osc.tick(c, 0, 0, sync, edge);
            if (std::fabs(y - p.want) > 1e-4f)
                snprintf(why, sizeof(why), "wave %d at %d: %.4f, wanted %.4f", p.wave,
                         p.at, y, p.want);
        }
        report("osc::blep's saw and pulse away from their edges", why[0] ? 1 : 0, 0);
        if (why[0])
            printf("  %s\n", why);

        thkBlep osc;
        const thkBlep::Ctl c = thkBlep::ctl(441, 0, 0.5f, 44100);
        int last = -1, gaps = 0, n = 0;
        float worstEdge = 0;

        for (int i = 0; i < 1000; i++)
        {
            float sync, edge;

            osc.tick(c, 0, 0, sync, edge);
            if (sync > 0)
            {
                gaps = std::max(gaps, last >= 0 ? std::abs(i - last - 100) : 0);
                last = i;
                n++;
                worstEdge = std::max(worstEdge, edge >= 0 && edge <= 1 ? 0.0f : 1.0f);
            }
        }
        report("osc::blep begins a cycle every 100 samples, its edge in the sample",
               n == 9 ? gaps + worstEdge : 99, 0);
    }

    /* osc::blep's saw, pulse and triangle against the polyBLEP formula in
       double, its phase stepped in float as the kernel's is: 440 Hz, so
       the wraps fall anywhere in a sample, over a hundred cycles, the
       triangle the pulse integrated with its leak. */
    {
        const float dt = 440.0f / 44100, pw = 0.3f;
        double worstWave[3] = { 0, 0, 0 };

        for (int wave = 0; wave < 3; wave++)
        {
            const thkBlep::Ctl c = thkBlep::ctl(440, (float)wave, pw, 44100);
            thkBlep osc;
            float phase = 0;
            double tri = -(double)pw * (1 - pw);

            for (int n = 0; n < 10000; n++)
            {
                float sync, edge;
                const double t2 = std::fmod((double)phase + 1 - pw, 1.0);
                const double pulse = (phase < pw ? 1 : -1) + refBlep(phase, dt) -
                                     refBlep(t2, dt);
                double want = 2 * (double)phase - 1 - refBlep(phase, dt);

                if (wave == 1)
                    want = pulse;
                else if (wave == 2)
                {
                    tri = dt * (pulse - (2 * (double)pw - 1)) + (1 - dt / 64.0) * tri;
                    want = tri / (pw * (1 - (double)pw));
                }
                worstWave[wave] = std::max(worstWave[wave],
                                           std::fabs(osc.tick(c, 0, 0, sync, edge) - want));
                phase += dt;
                if (phase >= 1)
                    phase -= std::floor(phase);
            }
        }
        report("osc::blep's saw across its wraps", worstWave[0], 1e-4);
        report("osc::blep's pulse across both its edges", worstWave[1], 1e-4);
        report("osc::blep's triangle, leak and all", worstWave[2], 1e-4);

        /* A reset a quarter into sample 37, at about 0.37 of a cycle: the
           step down to the start corrected either side of where it fell,
           and the cycle begun again three quarters of a step before the
           next sample. The pulse is low there, so its step is up. */
        double worstReset = 0;

        for (int wave = 0; wave < 2; wave++)
        {
            const thkBlep::Ctl c = thkBlep::ctl(441, (float)wave, pw, 44100);
            const double step = (double)c.dt, d = 0.75;
            thkBlep osc;
            float sync, edge, phase = 0;

            for (int n = 0; n < 37; n++)
            {
                osc.tick(c, 0, 0, sync, edge);
                phase += c.dt;
            }

            const double at = phase + 0.25 * step;
            const double h = wave ? 2 : -2 * at;
            const double want[3] = {
                (wave ? -1 : 2 * (double)phase - 1) + refStepBefore(h, d),
                (wave ? 1 : 2 * d * step - 1) + refStepAfter(h, d),
                wave ? 1 : 2 * (d + 1) * step - 1,
            };

            for (int k = 0; k < 3; k++)
                worstReset = std::max(worstReset, std::fabs(osc.tick(c, 0, k ? 0 : 0.25f,
                                                                     sync, edge) - want[k]));
        }
        report("osc::blep's saw and pulse reset partway into a sample", worstReset, 1e-5);
    }

    /* The noise's white is dice.h's stream through the double it went
       through, bit for bit. */
    {
        thkNoise noise;
        float dice[2];
        int differ = 0;

        noise.seed(12345);
        thDiceSeedBits(dice, 12345);
        for (int i = 0; i < 100000; i++)
        {
            const float want = (float)(2 * thDiceNext(dice) - 1);
            const float got = noise.tick(thkNoise::ctl(0, 1));

            differ += memcmp(&want, &got, sizeof(float)) != 0;
        }
        report("the noise is dice.h's stream, to the bit", differ, 0);
    }

    /* Pink and brown from that stream through their filters in double,
       from the published coefficients -- Kellett's for pink, a pole at
       0.995 for brown -- each scaled to put five of its standard
       deviations, worked out from them, at the peak: a second's pass of
       twenty, every sample. Pink's sigma in noise.h is a measurement, a
       quarter of a thousandth over its formula. */
    {
        static const double P[3] = { 0.99765, 0.96300, 0.57000 };
        static const double G[3] = { 0.0990460, 0.2965164, 1.0526913 };
        const double gw = 0.1848, pb = 0.995;
        double var = gw * gw;

        for (int i = 0; i < 3; i++)
        {
            var += 2 * gw * G[i];
            for (int j = 0; j < 3; j++)
                var += G[i] * G[j] / (1 - P[i] * P[j]);
        }

        const double sigma[3] = { 0, std::sqrt(var / 3), std::sqrt((1 - pb) / (1 + pb) / 3) };

        for (int color = 1; color <= 2; color++)
        {
            thkNoise noise;
            float dice[2];
            double b[3] = { 0, 0, 0 }, brown = 0, worstAbs = 0, got2 = 0, want2 = 0;

            noise.seed(777);
            thDiceSeedBits(dice, 777);
            for (int i = 0; i < 20 * 44100; i++)
            {
                const double w = 2 * thDiceNext(dice) - 1;

                for (int j = 0; j < 3; j++)
                    b[j] = P[j] * b[j] + G[j] * w;
                brown = pb * brown + (1 - pb) * w;

                double want = (color == 1 ? b[0] + b[1] + b[2] + gw * w : brown) /
                              (5 * sigma[color]);

                want = std::max(-1.0, std::min(1.0, want));

                const float got = noise.tick(thkNoise::ctl((float)color, 1));

                worstAbs = std::max(worstAbs, std::fabs(got - want));
                got2 += (double)got * got;
                want2 += want * want;
            }
            report(color == 1 ? "pink noise, its filter, every sample"
                              : "brown noise, its filter, every sample", worstAbs, 4e-4);
            report(color == 1 ? "pink noise, its level" : "brown noise, its level",
                   std::fabs(std::sqrt(got2 / want2) - 1), 4e-4);
        }
    }

    /* The filter's low passes a held level and its high takes it out;
       resonance near the top rings but stays put. */
    {
        thkSvf f;
        const thkSvf::Ctl c = thkSvf::ctl(1000, 0.9f, 44100);
        float low = 0, band, high = 1;

        for (int i = 0; i < 44100; i++)
            low = f.tick(c, 0.5f, band, high);
        report("filt::svf's low passes a held level, its high none of it",
               std::fabs(low - 0.5f) + std::fabs(high), 1e-5);
    }

    /* The filter's three outputs at a quarter, at and four times its
       cutoff against the bilinear transform of 1 / (s^2 + k s + 1) and
       its band and high, k = 2 - 2 res: at the cutoff the low and high
       are Q, 1 / k, the band 1. 1200 Hz at 48k, so every tone is a whole
       number of samples a cycle, a tenth of full scale in, a second to
       settle and a second measured. */
    {
        static const float RES[] = { 0, 0.5f, 0.9f };
        static const double FREQ[] = { 300, 1200, 4800 };
        const double rate = 48000, fc = 1200;
        double worstRel = 0;

        for (float res : RES)
            for (double f : FREQ)
            {
                const thkSvf::Ctl c = thkSvf::ctl((float)fc, res, (float)rate);
                const double k = 2 - 2 * (double)res;
                const double W = std::tan(M_PI * f / rate) / std::tan(M_PI * fc / rate);
                const double D = std::hypot(1 - W * W, k * W);
                const double want[3] = { 1 / D, k * W / D, W * W / D };
                double si[3] = { 0, 0, 0 }, co[3] = { 0, 0, 0 };
                thkSvf svf;

                for (int n = 0; n < 2 * 48000; n++)
                {
                    const double ph = 2 * M_PI * f * n / rate;
                    float y[3];

                    y[0] = svf.tick(c, (float)(0.1 * std::sin(ph)), y[1], y[2]);
                    if (n >= 48000)
                        for (int o = 0; o < 3; o++)
                        {
                            si[o] += y[o] * std::sin(ph);
                            co[o] += y[o] * std::cos(ph);
                        }
                }
                for (int o = 0; o < 3; o++)
                    worstRel = std::max(worstRel,
                                        std::fabs(std::hypot(si[o], co[o]) * 2 / 48000 / 0.1 /
                                                  want[o] - 1));
            }
        report("filt::svf's low, band and high, Q and all, around its cutoff", worstRel, 1e-4);
    }

    /* filt::eq's impulse response, each type over a spread of
       frequencies, gains and qs at two rates, against the cookbook's
       biquads (Bristow-Johnson) run in double from the same numbers: the
       same analog prototypes by another derivation. 4096 samples is the
       onset of a long high-q response and not all of it, which is enough
       to catch a coefficient a percent out. */
    {
        static const double FREQ[] = { 30, 100, 1000, 5000, -0.45 };
        static const double GAIN[] = { -24, -6, 6, 24 };
        static const double PEAKQ[] = { 0.1, 0.707, 4, 18 };
        static const double SHELFQ[] = { 0.1, 0.707, 1.5, 2 };
        struct Case { int type; double f, g, q, rate; };
        std::vector<Case> cases;

        for (int type = thkEq::PEAK; type <= thkEq::HIGHSHELF; type++)
            for (double rate : { 32000.0, 48000.0 })
                for (double f : FREQ)
                    for (double g : GAIN)
                        for (double q : type == thkEq::PEAK ? PEAKQ : SHELFQ)
                            cases.push_back({ type, f < 0 ? -f * rate : f, g, q, rate });
        cases.push_back({ thkEq::HIGHSHELF, 0.49 * 48000, 24, 0.1, 48000 });

        double worstRel = 0;

        for (const Case &k : cases)
        {
            const double A = std::pow(10, k.g / 40), w = 2 * M_PI * k.f / k.rate;
            const double cs = std::cos(w), al = std::sin(w) / (2 * k.q);
            const double sa = 2 * std::sqrt(A) * al;
            double b[3], a[3];

            if (k.type == thkEq::PEAK)
            {
                b[0] = 1 + al * A; b[1] = -2 * cs; b[2] = 1 - al * A;
                a[0] = 1 + al / A; a[1] = -2 * cs; a[2] = 1 - al / A;
            }
            else if (k.type == thkEq::LOWSHELF)
            {
                b[0] = A * ((A + 1) - (A - 1) * cs + sa);
                b[1] = 2 * A * ((A - 1) - (A + 1) * cs);
                b[2] = A * ((A + 1) - (A - 1) * cs - sa);
                a[0] = (A + 1) + (A - 1) * cs + sa;
                a[1] = -2 * ((A - 1) + (A + 1) * cs);
                a[2] = (A + 1) + (A - 1) * cs - sa;
            }
            else
            {
                b[0] = A * ((A + 1) + (A - 1) * cs + sa);
                b[1] = -2 * A * ((A - 1) + (A + 1) * cs);
                b[2] = A * ((A + 1) + (A - 1) * cs - sa);
                a[0] = (A + 1) - (A - 1) * cs + sa;
                a[1] = 2 * ((A - 1) - (A + 1) * cs);
                a[2] = (A + 1) - (A - 1) * cs - sa;
            }

            const thkEq::Ctl c = thkEq::ctl((float)k.type, (float)k.f, (float)k.g,
                                            (float)k.q, (float)k.rate);
            thkEq eq;
            double x1 = 0, x2 = 0, y1 = 0, y2 = 0, peak = 0, worstCase = 0;

            for (int n = 0; n < 4096; n++)
            {
                const double x = n == 0;
                const double y = (b[0] * x + b[1] * x1 + b[2] * x2 - a[1] * y1 - a[2] * y2) /
                                 a[0];

                x2 = x1; x1 = x; y2 = y1; y1 = y;
                peak = std::max(peak, std::fabs(y));
                const double err = std::fabs(eq.tick(c, (float)x) - y);

                /* std::max keeps the old worst against a NaN. */
                worstCase = std::isfinite(err) ? std::max(worstCase, err) : INFINITY;
            }
            worstRel = std::max(worstRel, worstCase / peak);
        }
        report("filt::eq's peak and shelves against the cookbook's biquads", worstRel, 2e-5);
    }

    /* The real FFT against the DFT done the long way in double, at every
       size, on a noise whose every bin is in use; and the inverse undoing
       it. */
    for (int n = 256; n <= THK_FFT_MAX; n *= 2)
    {
        std::vector<float> x(n), back(n), re(n / 2 + 1), im(n / 2 + 1), keepRe, keepIm;
        uint32_t seed = 12345u + (uint32_t)n;

        for (float &v : x)
        {
            seed = seed * 1664525u + 1013904223u;
            v = (float)((double)seed / 4294967296.0 * 2 - 1);
        }
        thkFftReal(x.data(), re.data(), im.data(), n);
        keepRe = re;
        keepIm = im;
        thkFftRealInverse(keepRe.data(), keepIm.data(), back.data(), n);

        double worst = 0, top = 0, trip = 0;

        for (int k = 0; k <= n / 2; k++)
        {
            double wr = 0, wi = 0;

            for (int i = 0; i < n; i++)
            {
                const double a = -2 * M_PI * (double)((long)k * i % n) / n;

                wr += x[i] * std::cos(a);
                wi += x[i] * std::sin(a);
            }
            top = std::max(top, std::hypot(wr, wi));
            worst = std::max(worst, std::hypot(re[k] - wr, im[k] - wi));
        }
        for (int i = 0; i < n; i++)
            trip = std::max(trip, std::fabs((double)back[i] - x[i]));

        const std::string at = " at " + std::to_string(n);

        report(("the real FFT against the DFT, relative to its largest bin," + at).c_str(),
               top > 0 ? worst / top : INFINITY, 1e-6);
        report(("the inverse FFT undoing the forward" + at).c_str(), trip, 1e-6);
        report(("the FFT's DC and Nyquist with no imaginary part" + at).c_str(),
               std::fabs(im[0]) + std::fabs(im[n / 2]), 0);

        /* Something left in those imaginary parts comes out as nothing. */
        std::vector<float> withRe = re, withIm = im, without(n);

        withIm[0] = 1;
        withIm[n / 2] = -1;
        keepRe = re;
        keepIm = im;
        thkFftRealInverse(keepRe.data(), keepIm.data(), without.data(), n);
        thkFftRealInverse(withRe.data(), withIm.data(), back.data(), n);
        report(("the inverse FFT ignoring DC's and Nyquist's imaginary parts" + at).c_str(),
               back == without ? 0 : 1, 0);
    }

    /* The running transform, changing nothing: the input back a frame
       late, to float error, and the dry signal it hands back the input a
       frame late exactly; an impulse comes out at the frame and nowhere
       else. */
    for (int n = 256; n <= THK_FFT_MAX; n *= 2)
    {
        std::vector<float> ring(n), acc(n), x(6 * n);
        thkStft s = { ring.data(), acc.data(), n, 0, 0 };
        uint32_t seed = 777u + (uint32_t)n;
        double worst = 0, dryOff = 0;

        for (float &v : x)
        {
            seed = seed * 1664525u + 1013904223u;
            v = (float)((double)seed / 4294967296.0 - 0.5);
        }
        for (int i = 0; i < (int)x.size(); i++)
        {
            float dry;
            const float y = s.tick(x[i], dry, [](float *, float *, int) {});
            const float want = i >= n ? x[i - n] : 0;

            if (i >= n)
                worst = std::max(worst, std::fabs((double)y - want));
            dryOff += dry == want ? 0 : 1;
        }

        std::vector<float> ring2(n), acc2(n);
        thkStft im = { ring2.data(), acc2.data(), n, 0, 0 };
        int at = -1, peaks = 0;
        double stray = 0;

        for (int i = 0; i < 3 * n; i++)
        {
            float dry;
            const float y = im.tick(i == 0 ? 1.0f : 0.0f, dry, [](float *, float *, int) {});

            if (std::fabs(y) > 0.5f)
            {
                at = i;
                peaks++;
            }
            else
                stray = std::max(stray, (double)std::fabs(y));
        }

        /* And what the node does to the spectrum is what comes out: every
           bin doubled is the input doubled, a frame late. */
        std::vector<float> ring3(n), acc3(n);
        thkStft twice = { ring3.data(), acc3.data(), n, 0, 0 };
        double doubled = 0;

        for (int i = 0; i < (int)x.size(); i++)
        {
            float dry;
            const float y = twice.tick(x[i], dry, [n](float *re, float *im, int size) {
                for (int b = 0; b <= size / 2; b++)
                {
                    re[b] *= 2;
                    im[b] *= 2;
                }
                if (size != n)
                    re[0] = INFINITY;
            });

            if (i >= n)
                doubled = std::max(doubled, std::fabs((double)y - 2 * x[i - n]));
        }

        const std::string sz = " at " + std::to_string(n);

        report(("the running transform giving its input back a frame late" + sz).c_str(),
               worst, 1e-6);
        report(("the running transform's dry signal, the input a frame late exactly" + sz).c_str(),
               dryOff, 0);
        report(("an impulse through the running transform, a frame late and alone" + sz).c_str(),
               at == n && peaks == 1 ? stray : INFINITY, 1e-6);
        report(("the running transform's spectrum doubled, its input doubled" + sz).c_str(),
               doubled, 2e-6);
    }

    /* thkAtan2Turns against libm's, round the circle and at every scale. */
    {
        double worst = 0;

        for (int i = -4000; i <= 4000; i++)
            for (float m : { 1e-30f, 1e-6f, 1.0f, 3e5f })
            {
                const double a = 2 * M_PI * i / 8000.0;
                const float x = m * (float)cos(a), y = m * (float)sin(a);
                double d = thkAtan2Turns(y, x) - atan2((double)y, (double)x) / (2 * M_PI);

                d -= floor(d + 0.5);
                worst = std::isfinite(d) ? std::max(worst, std::fabs(d)) : INFINITY;
            }
        report("thkAtan2Turns, atan2 in turns", worst, 3.3e-5);
        report("thkAtan2Turns at the origin", std::fabs(thkAtan2Turns(0, 0)), 0);
    }

    /* A size it cannot do writes zeros rather than running off its arrays. */
    {
        double worst = 0;

        for (int n : { 0, 2, 384, 1000, 8192 })
        {
            std::vector<float> x(n > 0 ? n : 1, 1), re(n / 2 + 1, 1), im(n / 2 + 1, 1);

            thkFftReal(x.data(), re.data(), im.data(), n);
            for (int i = 0; i <= n / 2; i++)
                worst += std::fabs(re[i]) + std::fabs(im[i]);
            thkFftRealInverse(re.data(), im.data(), x.data(), n);
            for (int i = 0; i < n; i++)
                worst += std::fabs(x[i]);
        }
        report("the FFT at a size it cannot do writes zeros", worst, 0);
    }

    /* tanh in float, against the double's. */
    worst = 0;
    for (float x = -12; x <= 12; x += 0.0007f)
        worst = std::max(worst, std::fabs(thkTanh(x) - std::tanh((double)x)));
    report("dist::saturate's tanh", worst, 2.5e-7);

    /* Down where 1 - 2 / (e^2x + 1) would cancel to nothing: to its
       size. */
    worst = 0;
    for (double e = -12; e <= -1; e += 0.01)
        for (int sign = -1; sign <= 1; sign += 2)
        {
            const float x = (float)(sign * std::pow(10.0, e));

            worst = std::max(worst, std::fabs(thkTanh(x) / std::tanh((double)x) - 1));
        }
    report("dist::saturate's tanh of a small input, relative to it", worst, 3e-7);

    static const float FACTOR[] = { 0.25f, 1, 3, 8 };

    worst = 0;
    for (float factor : FACTOR)
        for (float in = -1; in <= 1; in += 0.001f)
            worst = std::max(worst, std::fabs(thkSaturate(in, factor) -
                                              std::tanh((double)factor * in)));
    report("dist::saturate by a factor", worst, 2.5e-7);

    /* The envelopes' shapes: (sample, level, sounding) where it matters. */
    struct Shape
    {
        const char *name;
        int         kind;           /* 0 ad, 1 adsr free, 2 adsr gated */
        int         releaseAt;      /* the trigger falls here, or 0 */
        int         resetAt;        /* free: reset rises here, or 0 */
        struct { int n; float level; bool play; } at[5];
    };
    static const Shape SHAPES[] = {
        { "env::ad: half a sine up, half down, then done", 0, 0, 0,
          { { 0, 0, true }, { 50, 0.4f, true }, { 99, 0.8f, true },
            { 399, 0, true }, { 400, 0, false } } },
        { "env::adsr free-running: up, down to the sustain, held", 1, 0, 0,
          { { 0, 0, true }, { 99, 0.792f, true }, { 400, 0.3f, true },
            { 2000, 0.3f, true }, { 2001, 0.3f, true } } },
        { "env::adsr gated: up, sustain, released to silence", 2, 1000, 0,
          { { 0, 0, true }, { 400, 0.3f, true }, { 1000, 0.3f, true },
            { 1150, 0.052f, true }, { 1300, 0, false } } },
        { "env::adsr gated: released mid-decay, from where it was", 2, 251, 0,
          { { 0, 0, true }, { 250, 0.610f, true }, { 350, 0.232f, true },
            { 451, 0.002f, true }, { 452, 0, false } } },
        /* As the gated one: its trigger is a value, not the note's. */
        { "env::adsr free-running: released by its trigger, to silence", 1, 1000, 0,
          { { 0, 0, true }, { 400, 0.3f, true }, { 1000, 0.3f, true },
            { 1150, 0.052f, true }, { 1300, 0, false } } },
        { "env::adsr free-running: a reset starts it again from silence", 1, 0, 1200,
          { { 0, 0, true }, { 400, 0.3f, true }, { 1199, 0.3f, true },
            { 1200, 0, true }, { 1250, 0.4f, true } } },
    };

    for (const Shape &sh : SHAPES)
    {
        thkAd ad;
        thkAdsrFree fr;
        thkAdsrGated gt;
        char why[160] = "";
        int k = 0;

        for (int n = 0; n <= 2001 && k < 5; n++)
        {
            float play = 0, y;

            if (sh.kind == 0)
                y = ad.tick(thkAd::ctl(100, 300, 0.8f), 0, play);
            else if (sh.kind == 1)
                y = fr.tick(thkAdsr(100, 300, 0.3f, 200, 0.8f),
                            !sh.releaseAt || n < sh.releaseAt ? 1 : 0,
                            n == sh.resetAt && n ? 1 : 0, play);
            else
                y = gt.tick(thkAdsr(100, 300, 0.3f, 200, 0.8f), n < sh.releaseAt ? 1 : 0, 0, play);
            if (n == sh.at[k].n)
            {
                if (std::fabs(y - sh.at[k].level) > 0.01f || (play > 0) != sh.at[k].play)
                    snprintf(why, sizeof(why), "at %d: %.3f, %s; wanted %.3f, %s", n,
                             y, play > 0 ? "sounding" : "done", sh.at[k].level,
                             sh.at[k].play ? "sounding" : "done");
                k++;
            }
        }
        report(sh.name, why[0] ? 1 : 0, 0);
        if (why[0])
            printf("  %s\n", why);
    }

    /* run() against tick(), to the bit, output and state after every call:
       calls of every length the engine makes, the trigger held through
       each call and moved between them -- down while waiting, up, down
       mid-decay, up mid-release, down -- and a reset in the sustain and in
       the release, over times of none, of a fraction of a sample, and a
       sustain of nothing. */
    {
        static const struct { float a, d, s, r; } CTLS[] = {
            { 100, 300, 0.3f, 200 }, { 0, 300, 0.3f, 200 }, { 100, 0, 0.3f, 200 },
            { 100, 300, 0, 200 }, { 100, 300, 0.3f, 0 }, { 100.5f, 299.25f, 0.6f, 1.5f },
        };
        static const int CALLS[] = { 1, 7, 100, 1280 };
        const int N = 3000;
        char why[160] = "";

        for (const auto &ct : CTLS)
            for (int call : CALLS)
                for (int kind = 0; kind < 2 && !why[0]; kind++)
                {
                    const thkAdsrCtl c = thkAdsr(ct.a, ct.d, ct.s, ct.r, 0.8f);
                    thkAdsrFree fr, frRun;
                    thkAdsrGated gt, gtRun;
                    static float out[N], play[N];

                    for (int at = 0; at < N && !why[0]; at += call)
                    {
                        const int n = std::min(call, N - at);
                        const float trigger = (at >= 100 && at < 350) ||
                                              (at >= 1400 && at < 2200) ? 1 : 0;
                        const float reset = (at >= 2000 && at < 2000 + call) ||
                                            (at >= 2700 && at < 2700 + call) ? 1 : 0;

                        if (kind == 0)
                            frRun.run(c, trigger, reset, n, out + at, play + at);
                        else
                            gtRun.run(c, trigger, reset, n, out + at, play + at);
                        for (int i = 0; i < n && !why[0]; i++)
                        {
                            float p;
                            const float y = kind == 0 ? fr.tick(c, trigger, reset, p)
                                                      : gt.tick(c, trigger, reset, p);

                            if (memcmp(&y, &out[at + i], sizeof y) || p != play[at + i])
                                snprintf(why, sizeof(why),
                                         "%s, a %g d %g s %g r %g, calls of %d, sample %d: "
                                         "%a, %g; tick %a, %g", kind ? "gated" : "free",
                                         ct.a, ct.d, ct.s, ct.r, call, at + i, out[at + i],
                                         play[at + i], y, p);
                        }
                        const bool same = kind == 0
                            ? fr.position == frRun.position && fr.phase == frRun.phase
                            : gt.position == gtRun.position && gt.phase == gtRun.phase &&
                              gt.was == gtRun.was &&
                              !memcmp(&gt.level, &gtRun.level, sizeof gt.level) &&
                              !memcmp(&gt.from, &gtRun.from, sizeof gt.from);

                        if (!why[0] && !same)
                            snprintf(why, sizeof(why),
                                     "%s, a %g d %g s %g r %g, calls of %d: state after "
                                     "sample %d is not tick()'s", kind ? "gated" : "free",
                                     ct.a, ct.d, ct.s, ct.r, call, at + n - 1);
                    }
                }
        report("env::adsr's run() is its tick(), to the bit", why[0] ? 1 : 0, 0);
        if (why[0])
            printf("  %s\n", why);
    }

    /* env::ad's run() against its tick(), to the bit, output and state:
       calls of several lengths, a reset mid-attack, mid-decay and once
       done, over times of none, of a fraction of a sample, negative and
       not a number. */
    {
        static const struct { float a, d; } CTLS[] = {
            { 100, 300 }, { 0, 300 }, { 100, 0 }, { 0, 0 }, { 100.5f, 299.25f },
            { -5, 300 }, { NAN, 300 },
        };
        static const int CALLS[] = { 1, 7, 100, 1280 };
        const int N = 3000;
        char why[160] = "";

        for (const auto &ct : CTLS)
            for (int call : CALLS)
            {
                const thkAd::Ctl c = thkAd::ctl(ct.a, ct.d, 0.8f);
                thkAd ad, adRun;
                static float out[N], play[N];

                for (int at = 0; at < N && !why[0]; at += call)
                {
                    const int n = std::min(call, N - at);
                    const auto near = [&](int t) { return at >= t && at < t + call; };
                    const float reset = near(50) || near(1250) || near(1500) || near(2000)
                                        ? 1 : 0;

                    adRun.run(c, reset, n, out + at, play + at);
                    for (int i = 0; i < n && !why[0]; i++)
                    {
                        float p;
                        const float y = ad.tick(c, reset, p);

                        if (memcmp(&y, &out[at + i], sizeof y) || p != play[at + i])
                            snprintf(why, sizeof(why),
                                     "a %g d %g, calls of %d, sample %d: %a, %g; tick %a, %g",
                                     ct.a, ct.d, call, at + i, out[at + i], play[at + i], y, p);
                    }
                }
                if (!why[0] && (ad.position != adRun.position || ad.phase != adRun.phase))
                    snprintf(why, sizeof(why), "a %g d %g, calls of %d: run() ends at %u in %d, "
                             "tick() at %u in %d", ct.a, ct.d, call, adRun.position, adRun.phase,
                             ad.position, ad.phase);
            }
        report("env::ad's run() is its tick(), to the bit", why[0] ? 1 : 0, 0);
        if (why[0])
            printf("  %s\n", why);
    }

    /* An impulse through the allpass: -g at once, then (1 - g^2) g^(k-1)
       at each k delays; a gain past the bound is the bound's. */
    {
        static const float GAIN[] = { 0, 0.5f, -0.7f, 0.999f, 2 };
        const unsigned int D = 7;

        worst = 0;
        for (float gain : GAIN)
        {
            const double g = std::min(std::max((double)gain, -0.999), 0.999);
            float line[D] = {};
            thkAllpass ap;

            for (unsigned int n = 0; n < 40 * D; n++)
            {
                const double want = n == 0 ? -g : n % D ? 0
                                  : (1 - g * g) * std::pow(g, n / D - 1);

                worst = std::max(worst, std::fabs(ap.tick(line, D, n == 0, gain) - want));
            }
        }
        report("delay::allpass's impulse response", worst, 1e-6);
    }

    /* A dozen filt::allpass in series, as Spring has them, on a full-scale
       signal of steps, against the same chain in double. Its peaks are well
       past full scale, and come out as they are. */
    {
        const double rate = 44100;
        double least = 1e9;

        worst = 0;
        for (float freq : { 50.0f, 700.0f, 3000.0f, 12000.0f })
        {
            const float a = thkFilterAllpass::ctl(freq, rate);
            thkFilterAllpass ap[12];
            double x1[12] = {}, y1[12] = {}, top = 0;
            uint32_t seed = 1;

            for (int n = 0; n < 20000; n++)
            {
                if (n % 5 == 0)
                    seed = seed * 1664525 + 1013904223;

                float y = seed >> 31 ? 1 : -1;
                double want = y;

                for (int k = 0; k < 12; k++)
                {
                    const double x = want;

                    y = ap[k].tick(a, y);
                    want = a * x + x1[k] - a * y1[k];
                    x1[k] = x;
                    y1[k] = want;
                }
                worst = std::max(worst, std::fabs(y - want));
                top = std::max(top, std::fabs(want));
            }
            least = std::min(least, top);
        }
        report("filt::allpass's chain passes peaks over full scale", worst, 1e-3);
        report("and has them to pass", 1.5 / least, 1);
    }

    /* Whatever reaches it, in its input, its frequency or the state it
       starts from, it stays finite and then forgets. */
    {
        const float wild[] = { 0, 3e38f, -3e38f, thkHeld(INFINITY), thkHeld(-INFINITY),
                               thkHeld(NAN) };
        int bad = 0;

        worst = 0;
        for (float in : wild)
            for (float freq : wild)
                for (float x1 : wild)
                    for (float y1 : wild)
                    {
                        const float a = thkFilterAllpass::ctl(freq, 44100);
                        const float b = thkFilterAllpass::ctl(1000, 44100);
                        thkFilterAllpass ap, fresh;

                        ap.x1 = x1;
                        ap.y1 = y1;
                        for (int n = 0; n < 100; n++)
                            bad += !thkFinite(ap.tick(a, n % 3 ? in : -in));
                        for (int n = 0; n < 2000; n++)
                        {
                            const float x = n % 40 < 20 ? 0.5f : -0.5f;
                            const float got = ap.tick(b, x), want = fresh.tick(b, x);

                            bad += !thkFinite(got);
                            if (n >= 1000)
                                worst = std::max(worst, (double)fabsf(got - want));
                        }
                    }
        report("filt::allpass is finite whatever reaches it", bad, 0);
        report("and forgets it", worst, 1e-6);
    }

    /* The echo's ring, its repeats filtered and driven, against the same
       loop in double: an impulse, then noise. */
    {
        struct Loop { float feedback, dry, tone, low, drive, boost; };
        static const Loop LOOPS[] = {
            { 0.6f, 0, 0, 0, 0, 0 }, { 0.6f, 0.3f, 0, 0, 0, 0 },
            { 0.8f, 0, 3000, 200, 0, 0 }, { 0.9f, 0.5f, 5000, 0, 2, 0.4f },
        };
        const unsigned int S = 37;
        const double rate = 44100, pi = 3.14159265358979323846;
        uint32_t seed = 1;

        worst = 0;
        for (const Loop &l : LOOPS)
        {
            float ring[S] = {};
            double ref[S] = {}, lp = 0, hpIn = 0, hpOut = 0;
            thkEcho e;

            for (unsigned int n = 0; n < 50 * S; n++)
            {
                seed = seed * 1664525u + 1013904223u;

                const float in = n == 0 ? 1 : n < 10 * S ? 0 : (float)(seed >> 8) / 16777216 - 0.5f;
                const unsigned int at = n % S;
                const double delay = ref[at];
                double back = delay;

                if (l.tone > 0)
                    back = lp += (1 - std::exp(-2 * pi * l.tone / rate)) * (back - lp);
                if (l.low > 0)
                {
                    hpOut = std::exp(-2 * pi * l.low / rate) * (hpOut + back - hpIn);
                    hpIn = back;
                    back = hpOut;
                }
                if (l.boost > 0)
                    back *= 1 + l.boost;

                const double bend = l.boost > 0 ? std::max((double)l.drive, 1.0) : l.drive;

                if (bend > 0)
                    back = std::tanh(bend * back) / bend;
                ref[at] = l.feedback * back + (1 - (double)l.feedback) * in;

                const double want = (1 - (double)l.dry) * delay + (double)l.dry * in;
                const float got = e.tick(ring, S, in, (float)S, l.feedback, l.dry, l.tone,
                                         l.low, l.drive, l.boost, (float)rate);

                worst = std::max(worst, std::fabs(got - want));
            }
        }
        report("delay::echo's ring, filtered and driven", worst, 1e-5);
    }

    /* Where the echo reads: a whole delay whole rings longer or shorter
       reads where it does, and a NaN as none; no ring passes the input
       through. And how long a ring it asks for. */
    {
        const unsigned int S = 37;
        static const float BEHIND[][2] = {
            { 5, 5 + 1000 * 37 }, { -3, -3 - 1000 * 37 }, { 0, NAN },
        };
        int wrong = 0;

        for (const auto &b : BEHIND)
        {
            float ra[S] = {}, rb[S] = {};
            thkEcho ea, eb;
            uint32_t seed = 7;

            for (unsigned int n = 0; n < 10 * S; n++)
            {
                seed = seed * 1664525u + 1013904223u;

                const float in = (float)(seed >> 8) / 16777216 - 0.5f;

                wrong += ea.tick(ra, S, in, b[0], 0.5f, 0, 0, 0, 0, 0, 44100) !=
                         eb.tick(rb, S, in, b[1], 0.5f, 0, 0, 0, 0, 0, 44100);
            }
        }

        thkEcho none;

        wrong += none.tick(NULL, 0, 0.25f, 3, 0.5f, 0, 0, 0, 0, 0, 44100) !=
                 0.25f;
        wrong += thkEchoRing(0, 100) != 0 || thkEchoRing(-5, 100) != 0 ||
                 thkEchoRing(NAN, 100) != 0 || thkEchoRing(10.7f, 100) != 10 ||
                 thkEchoRing(1e12f, 100) != 6000;
        report("delay::echo reads whole rings on alike, a NaN as none",
               wrong, 0);
    }

    /* A line shorter than where the allpass was is read from its start. */
    {
        float line[3] = { 1, 2, 3 };
        thkAllpass ap;

        ap.pos = 5;

        const float got = ap.tick(line, 3, 0, 0);

        report("delay::allpass starts a shortened line from its start",
               got != 1 || ap.pos != 1, 0);
    }

    /* misc::latch: what came in while the latch was up, held after. */
    {
        static const float WANT[] = { 0, 0, 0, 3, 4, 4, 4, 4, 4, 4, 10, 10 };
        thkLatch l;
        int wrong = 0;

        for (int n = 0; n < 12; n++)
            wrong += l.tick((float)n, n == 3 || n == 4 || n == 10 ? 1 : 0) != WANT[n];
        report("misc::latch takes while its latch is up, and holds", wrong, 0);
    }

    /* misc::slew from 0 to a step of 1, against 1 - exp(-n / time); a
       time under a sample passes the input. Its first input is where it
       starts, a NaN is passed once, and it starts again at the next. */
    {
        worst = 0;
        for (float time : { 0.5f, 1.0f, 7.0f, 2400.0f })
        {
            thkSlew s;
            const float k = thkSlew::ctl(time);

            s.tick(k, 0);
            for (int n = 1; n <= 5000; n++)
            {
                const double want = time < 1 ? 1 : 1 - std::exp(-n / (double)time);

                worst = std::max(worst, std::fabs(s.tick(k, 1) - want));
            }
        }
        report("misc::slew's step against 1 - exp(-n / time)", worst, 1e-5);

        thkSlew s;
        const float k = thkSlew::ctl(10);
        const float first = s.tick(k, 0.5f);
        const float nan = s.tick(k, NAN);
        const float again = s.tick(k, 0.25f);

        report("misc::slew starts at its input, passes a NaN once and starts again",
               (first != 0.5f) + !std::isnan(nan) + (again != 0.25f), 0);

        /* Under a sample, the input exactly, from anywhere. */
        thkSlew b;
        const float pass = thkSlew::ctl(0);

        b.tick(pass, 1e8f);
        report("misc::slew under a sample passes its input", b.tick(pass, 1) != 1, 0);
    }

    /* misc::drift against its half cosine from one target to the next,
       within its depth of its center and no faster than the cosine can
       move: pi * depth * rate a second. The same seeds
       wander alike, and another piece seed elsewhere. */
    {
        const float rate = 3, depth = 2, center = 5, samples = 1000;
        thkDrift a, b, c;
        float last = center;
        double far = 0, steep = 0, off = 0;
        int alike = 0, apart = 0;

        for (int n = 0; n < 20000; n++)
        {
            const double from = a.state[thkDrift::S_FROM], to = a.state[thkDrift::S_TO];
            const double t = a.state[thkDrift::S_PHASE];
            const float out = a.tick(rate, depth, center, 1, samples, 7);

            if (n > 0)
                off = std::max(off, std::fabs(out - (center + depth * (from + (to - from) *
                                                     (1 - std::cos(M_PI * t)) / 2))));
            far = std::max(far, (double)std::fabs(out - center) - depth);
            if (n > 0)
                steep = std::max(steep, std::fabs(out - last) -
                                        M_PI * depth * rate / samples);
            last = out;
            alike += b.tick(rate, depth, center, 1, samples, 7) == out;
            apart += c.tick(rate, depth, center, 1, samples, 8) == out;
        }
        report("misc::drift against center + depth * (a + (b - a) * (1 - cos(pi t)) / 2)",
               off, 1e-6);
        report("misc::drift stays within its depth", far, 1e-6);
        report("misc::drift moves no faster than its half cosine", steep, 1e-5);
        report("misc::drift wanders by its seeds", (alike != 20000) + (apart > 100), 0);
    }

    /* thSinTurns of a number of turns too big to have a fraction, as a
       chorus at a rate past any audio reaches: 0, not a long long's
       overflow. */
    {
        int wrong = 0;

        for (double x : { 0x1p52, 0x1p63, 3.3e26, -3.3e26, 1e300 })
            wrong += thSinTurns(x) != 0;
        report("thSinTurns of whole turns past 2^52 is 0", wrong, 0);
    }

    /* delay::chorus with no depth and all wet is its delay: the input
       `delay' samples back, mixed in as the plugin mixes, across the line
       growing for a longer one: what it held is still as far back, and
       what it never held is silence. */
    {
        std::vector<float> line, in;
        thkChorus ch;
        uint32_t seed = 3;
        int wrong = 0, oldest = 0;

        for (int n = 0; n < 600; n++)
        {
            const int delay = n < 200 ? 5 : n < 400 ? 40 : 150;

            seed = seed * 1664525u + 1013904223u;
            in.push_back((float)(seed >> 8) / 16777216 - 0.5f);
            if (line.size() > 1 && (size_t)delay + 3 > line.size())
                oldest = n - (int)line.size();

            const float out = ch.tick(line, in.back(), 2, 0, (float)delay, 1, 1, 0, 0, 44100);
            const float wet = n - delay >= oldest ? in[n - delay] : 0;

            wrong += out != in.back() + (wet - in.back());
        }
        report("delay::chorus at no depth is its delay as its line grows", wrong, 0);
    }

    /* A knob's glide arrives exactly, from anywhere to anywhere, within 40
       time constants; the farthest here, 20000 to within 1e-9 of 0, is 31. */
    {
        static const float AT[] = { 0, 0.001f, 0.5f, 1, 30, 100, 440, 700,
                                    1200, 5000, 9000, 12000, 20000, -1, -440 };
        static const float RATES_HZ[] = { 22050, 44100, 48000, 96000, 192000 };
        static const float MS[] = { 1, TH_SMOOTH_MS, 20, 100 };
        int stalled = 0;

        for (float rate : RATES_HZ)
            for (float ms : MS)
                for (float from : AT)
                    for (float to : AT)
                    {
                        const double windows = 40 * ms * rate / 1000 / 64 + 1;
                        float y = from, out[64];

                        for (int w = 0; w < windows && y != to; w++)
                            thGlide(out, 64, y, to, ms, rate);
                        stalled += y != to;
                    }
        report("a glide arrives at its target", stalled, 0);
    }

    checkPd();

    printf("%d failure%s\n", failed, failed == 1 ? "" : "s");
    return failed ? 1 : 0;
}
