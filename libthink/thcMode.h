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
 * A THC_PARAM_MODE, read: which keys a degree scale selects, and what each
 * key sounds at.
 *
 * A composer counts in keys, and with 12 keys to the octave a key is a
 * semitone and `% 12' is a pitch class. Under a tuning neither holds, so
 * a stage given a mode asks this instead: membership per key, the period
 * in keys, and every key's pitch in fractional semitones, so that a
 * distance -- quantize's nearest, harmonize's span, cloud's reach -- is
 * still measured by ear.
 *
 * Read once per param change, never per note. A payload that does not
 * read leaves period 0, which every caller takes as "no mode".
 */

#ifndef THC_MODE_H
#define THC_MODE_H 1

#include <cmath>
#include <cstdlib>
#include <locale>
#include <sstream>

struct thcMode
{
    int    period = 0;              /* keys per repeat; 0: no mode */
    double pitch[128];
    bool   member[128];
    int    nearest[128];            /* the closest member by pitch */

    void load (const char *text)
    {
        period = 0;

        if (!text || !*text)
            return;

        std::istringstream in(text);

        in.imbue(std::locale::classic());

        int repeat, first = -1;

        if (!(in >> repeat) || repeat < 1 || repeat > 128)
            return;

        for (int k = 0; k < 128; k++)
        {
            if (!(in >> pitch[k] >> member[k]) || !std::isfinite(pitch[k]))
                return;

            if (member[k] && first < 0)
                first = k;
        }

        if (first < 0)
            return;

        /* Pitch rises with the key, so the nearest member only ever moves
           up. A member at or below key k is always nearer than one below
           it, however small the gap. Above k, a tie keeps the lower key;
           the tolerance, relative to the distances so that two tiny ones
           still differ, is for two neighbors an equal step away whose
           pitches came out of a cents sum a rounding apart. */
        int best = first;

        for (int k = 0, next = first + 1; k < 128; k++)
        {
            for (; next < 128; next++)
            {
                if (!member[next])
                    continue;

                const double up = std::fabs(pitch[next] - pitch[k]);
                const double down = std::fabs(pitch[best] - pitch[k]);

                if (pitch[next] > pitch[k] &&
                    up + 1e-9 * std::fmax(up, down) >= down)
                    break;

                best = next;
            }

            nearest[k] = best;
        }

        period = repeat;
    }

    /* Is `key' in the scale: the mode's member, else the stage's own set
       of twelve pitch classes. */
    bool contains (int key, const bool (&classes)[12]) const
    {
        return period ? member[key] : classes[key % 12];
    }

    /* A generator's ladder: the member `position' members from the one
       nearest `first' (0..127), up or down, or -1 off the keyboard. */
    int ladder (int first, int position) const
    {
        int key = nearest[first];

        for (const int step = position < 0 ? -1 : 1; position != 0; )
        {
            key += step;

            if (key < 0 || key > 127)
                return -1;

            if (member[key])
                position -= step;
        }

        return key;
    }

    /* Semitones between two keys, as heard. A key off the keyboard has no
       pitch here and is counted as a semitone a key. */
    double distance (int a, int b) const
    {
        if (period && a >= 0 && a < 128 && b >= 0 && b < 128)
            return std::fabs(pitch[a] - pitch[b]);

        return std::abs(a - b);
    }
};

#endif /* THC_MODE_H */
