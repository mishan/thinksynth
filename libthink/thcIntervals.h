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
 * A THC_PARAM_INTERVALS, read: "5 6 11p 19p", the intervals a voice may
 * sit at from another, in keys of a tuning, a trailing `p' marking the
 * ones the style counts as perfect. The loader reads it to refuse a bad
 * list at its line, and the composer reads it again to use it.
 */

#ifndef THC_INTERVALS_H
#define THC_INTERVALS_H 1

#include <map>
#include <sstream>
#include <string>

/* Interval in keys -> perfect. False, leaving `out' alone, for an empty
   list, a repeat, or a word that is not a whole number from 1 to 127,
   which is as far as a key can be from another. */
inline bool thcParseIntervals (const std::string &text,
                               std::map<int, bool> &out)
{
    std::istringstream words(text);
    std::map<int, bool> parsed;
    std::string word;

    while (words >> word)
    {
        const bool perfect = word.back() == 'p';
        int steps = 0;

        if (perfect)
            word.pop_back();

        if (word.empty() || word.size() > 3)
            return false;

        for (char c : word)
        {
            if (c < '0' || c > '9')
                return false;

            steps = steps * 10 + (c - '0');
        }

        if (steps < 1 || steps > 127 || !parsed.emplace(steps, perfect).second)
            return false;
    }

    if (parsed.empty())
        return false;

    out.swap(parsed);
    return true;
}

#endif /* THC_INTERVALS_H */
