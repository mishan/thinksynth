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

#ifndef TH_NEAREST_H
#define TH_NEAREST_H 1

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

inline std::size_t
thEditDistance (const std::string &a, const std::string &b)
{
    std::vector<std::size_t> row(b.size() + 1);

    for (std::size_t j = 0; j <= b.size(); j++)
        row[j] = j;
    for (std::size_t i = 1; i <= a.size(); i++)
    {
        std::size_t diag = row[0];

        row[0] = i;
        for (std::size_t j = 1; j <= b.size(); j++)
        {
            const std::size_t up = row[j];

            row[j] = std::min(std::min(row[j] + 1, row[j - 1] + 1),
                              diag + (a[i - 1] != b[j - 1]));
            diag = up;
        }
    }
    return row[b.size()];
}

/* "; did you mean 'x'?" for the nearest of `names': within two edits --
   and nearer than the name is long, which every short name would otherwise
   be to every other -- or else one that begins the other, as `freq' does
   `frequency'. Nothing if none is. */
inline std::string
thNearest (const std::string &name, const std::vector<std::string> &names)
{
    std::string best, begins;
    std::size_t at = 3;

    for (const std::string &n : names)
    {
        const std::size_t d = thEditDistance(name, n);
        const std::string &shorter = n.size() < name.size() ? n : name;
        const std::string &longer = n.size() < name.size() ? name : n;

        if (d < at && d < name.size())
        {
            best = n;
            at = d;
        }
        else if (begins.empty() && shorter.size() >= 3 &&
                 longer.compare(0, shorter.size(), shorter) == 0)
            begins = n;
    }
    if (best.empty())
        best = begins;
    return best.empty() ? "" : "; did you mean '" + best + "'?";
}

#endif /* TH_NEAREST_H */
