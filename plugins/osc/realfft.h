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

#ifndef THINK_REALFFT_H
#define THINK_REALFFT_H

/*
 * The FFT osc::pad builds its tables with, and osc::wavetable its levels.
 *
 * `wr' and `wi' are cos and -sin of pi j / (M / 2) for a transform of M
 * points, j < M / 2; a transform of n = 2^m <= M points reads every
 * (M / n)-th, `stride'. A forward transform, in place, natural order out.
 *
 * Only <vector> and <utility>, which every plugin here already has: the
 * browser build compiles each plugin inside a namespace of its own, and a
 * standard header first met inside one does not survive it.
 */

#include <stddef.h>

#include <utility>
#include <vector>

static inline void thRealFft (std::vector<double> &re, std::vector<double> &im,
                              int m, const std::vector<double> &wr,
                              const std::vector<double> &wi, size_t stride)
{
    if (m <= 0 || m >= (int)(8 * sizeof(size_t)) - 1 || stride == 0)
        return;

    const size_t n = (size_t)1 << m;

    if (re.size() < n || im.size() < n ||
        wr.size() / stride < n / 2 || wi.size() / stride < n / 2)
        return;

    /* Bit reversal: j runs through the reversed counterparts of i, kept
       by adding one at the top bit and carrying downwards. */
    for (size_t i = 0, j = 0; i < n; i++)
    {
        if (i < j)
        {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }

        size_t bit = n >> 1;

        while (bit && (j & bit))
        {
            j ^= bit;
            bit >>= 1;
        }

        j |= bit;
    }

    if (n == 2)
    {
        const double r = re[1], i = im[1];

        re[1] = re[0] - r;
        im[1] = im[0] - i;
        re[0] += r;
        im[0] += i;

        return;
    }

    /* The first two passes have twiddles of 1 and -i, so they are adds:
       one pass of length 4 does both. */
    for (size_t base = 0; base < n; base += 4)
    {
        const double ar = re[base] + re[base + 1];
        const double ai = im[base] + im[base + 1];
        const double br = re[base] - re[base + 1];
        const double bi = im[base] - im[base + 1];
        const double cr = re[base + 2] + re[base + 3];
        const double ci = im[base + 2] + im[base + 3];
        const double dr = re[base + 2] - re[base + 3];
        const double di = im[base + 2] - im[base + 3];

        /* d times -i is (di, -dr). */
        re[base] = ar + cr;
        im[base] = ai + ci;
        re[base + 2] = ar - cr;
        im[base + 2] = ai - ci;
        re[base + 1] = br + di;
        im[base + 1] = bi - dr;
        re[base + 3] = br - di;
        im[base + 3] = bi + dr;
    }

    /* One twiddle in every `run' is read from the table and the rest made
       by multiplying by w, itself read exact: no more than three roundings
       from a value cos() and sin() gave, without streaming the whole table
       through the cache on every long pass. Every pass from length 8 up is
       a multiple of it. */
    const size_t run = 4;

    for (size_t len = 8; len <= n; len <<= 1)
    {
        const size_t half = len >> 1;
        const size_t step = stride * (n / len);
        const double sr = wr[step], si = wi[step];
        double *const pr = &re[0], *const pi = &im[0];

        for (size_t base = 0; base < n; base += len)
            for (size_t j0 = 0; j0 < half; j0 += run)
            {
                double twr = wr[j0 * step], twi = wi[j0 * step];

                for (size_t p = base + j0; p < base + j0 + run; p++)
                {
                    const size_t q = p + half;
                    const double tr = twr * pr[q] - twi * pi[q];
                    const double ti = twr * pi[q] + twi * pr[q];
                    const double t = twr;

                    pr[q] = pr[p] - tr;
                    pi[q] = pi[p] - ti;
                    pr[p] += tr;
                    pi[p] += ti;

                    twr = t * sr - twi * si;
                    twi = t * si + twi * sr;
                }
            }
    }
}

#endif /* THINK_REALFFT_H */
