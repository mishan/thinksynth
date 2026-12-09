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

#ifndef THC_EUCLID_H
#define THC_EUCLID_H

/* Whether step i of E(fills, steps) carries an onset. This is the
 * standard arithmetic characterization: the onsets are the steps where
 * the running total of fills/steps crosses an integer. */
inline bool
thcEuclidOnsetAt (int i, int steps, int fills, int rotate)
{
    if (steps <= 0 || fills <= 0)
        return false;

    if (fills >= steps)
        return true;

    int k = ((i + rotate) % steps + steps) % steps;

    return (k * fills) % steps < fills;
}

#endif
