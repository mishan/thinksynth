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

/*
 * A looped pattern that changes a little each time round, and can be put
 * back.
 *
 * Every hit remembers the step it was written on, so a change is a
 * distance from what was written and never a loss of it: the picture can
 * show both, the text a person keeps names both, and the oldest change can
 * be undone to make room for a new one.
 *
 * Two hits never trade places. A moved hit stays strictly between its
 * neighbors, where they are and where they were written, which is also what
 * makes putting any one of them back always possible.
 */

#ifndef THC_DRIFT_H
#define THC_DRIFT_H 1

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

#include "thcRandom.h"

struct thcDrift
{
    struct Hit {
        int      home;              /* the step it was written on */
        int      at;                /* the step it plays on */
        int      offset;            /* places its note has moved */
        unsigned age;               /* when it last changed; larger is later */

        bool changed (void) const { return at != home || offset != 0; }
    };

    /* How far a note may wander from the one written. */
    static const int REACH = 4;

    std::vector<Hit> hits;          /* in order, of home and of at alike */
    int              steps = 0;
    unsigned         clock = 0;

    /* The pattern as written: a hit on each of `homes', which rise. */
    void lay (int length, const std::vector<int> &homes)
    {
        steps = length;
        clock = 0;
        hits.clear();

        for (int h : homes)
            hits.push_back({ h, h, 0, 0 });
    }

    int changes (void) const
    {
        return (int)std::count_if(hits.begin(), hits.end(),
                                  [](const Hit &h) { return h.changed(); });
    }

    const Hit *hitAt (int step) const
    {
        for (const Hit &h : hits)
            if (h.at == step)
                return &h;

        return NULL;
    }

    bool mayMove (size_t i, int to) const
    {
        if (to < 0 || to >= steps)
            return false;

        if (i > 0 && to <= std::max(hits[i - 1].home, hits[i - 1].at))
            return false;

        return i + 1 >= hits.size() ||
               to < std::min(hits[i + 1].home, hits[i + 1].at);
    }

    /* One change, and at most one hit put back to make room for it. The
     * first hit is left alone: it is what tells a listener where the top is.
     *
     * `reach' is how far a note may go, 0 for a pattern whose notes cannot
     * change; `pitch' says what the i-th hit sounds this time round with its
     * note moved so far, or less than 0 for a rest: two distances may be one
     * note, and a change is one that is heard. */
    template <class Pitch>
    void wander (std::mt19937 &rng, int most, int reach, Pitch pitch)
    {
        if (changes() >= most)
        {
            Hit *oldest = NULL;

            for (Hit &h : hits)
                if (h.changed() && (oldest == NULL || h.age < oldest->age))
                    oldest = &h;

            oldest->at = oldest->home;
            oldest->offset = 0;

            /* Over by more than one, after `most' was turned down: back a
               hit at a time. */
            if (changes() >= most)
                return;
        }

        struct Choice { size_t hit; int by; };
        std::vector<Choice> moves, notes;

        for (size_t i = 1; i < hits.size(); i++)
        {
            const int now = pitch(i, hits[i].offset);

            if (now < 0)
                continue;

            for (int by : { -1, 1 })
                if (mayMove(i, hits[i].at + by))
                    moves.push_back({ i, by });

            for (int by : { -2, -1, 1, 2 })
            {
                const int to = hits[i].offset + by;

                if (std::abs(to) <= reach && pitch(i, to) != now &&
                    (to == 0 || pitch(i, to) != pitch(i, 0)))
                    notes.push_back({ i, by });
            }
        }

        if (moves.empty() && notes.empty())
            return;

        const bool note = moves.empty() ||
                          (!notes.empty() && thcUniformIndex(rng, 0, 9) < 6);
        const std::vector<Choice> &from = note ? notes : moves;
        const Choice c = from[thcUniformIndex(rng, 0, from.size() - 1)];

        (note ? hits[c.hit].offset : hits[c.hit].at) += c.by;
        hits[c.hit].age = ++clock;
    }

    /* The changes as a person reads them, steps counted from 1, the oldest
     * first: "5>6 9:+2 13>12:-1" is the hit written on step 5 played on 6,
     * the one on 9 two notes up, and the one on 13 both. */
    std::string text (void) const
    {
        std::vector<Hit> order;

        for (const Hit &h : hits)
            if (h.changed())
                order.push_back(h);

        std::stable_sort(order.begin(), order.end(),
                         [](const Hit &a, const Hit &b)
                         { return a.age < b.age; });

        std::string out;

        for (const Hit &h : order)
        {
            out += (out.empty() ? "" : " ") + std::to_string(h.home + 1);

            if (h.at != h.home)
                out += ">" + std::to_string(h.at + 1);

            if (h.offset != 0)
                out += (h.offset > 0 ? ":+" : ":") + std::to_string(h.offset);
        }

        return out;
    }

    /* `text' read back onto the pattern as written. A change to the first
     * hit, to a step with no hit, or to a place the hit may not go, is passed
     * over: the numbers the pattern is made from may have been edited since
     * it was kept. */
    void read (const char *s)
    {
        while (s != NULL && *s)
        {
            char *end;
            const long home = strtol(s, &end, 10);

            if (end == s)
            {
                s++;
                continue;
            }

            long at = home, offset = 0;

            if (*end == '>')
                at = strtol(end + 1, &end, 10);

            if (*end == ':')
                offset = strtol(end + 1, &end, 10);

            s = end;

            for (size_t i = 1; i < hits.size(); i++)
            {
                Hit &h = hits[i];

                if (h.home + 1 != home)
                    continue;

                if (at >= 1 && at <= steps && mayMove(i, (int)at - 1))
                    h.at = (int)at - 1;

                if (offset >= -127 && offset <= 127)
                    h.offset = (int)offset;

                h.age = ++clock;
            }
        }
    }
};

#endif /* THC_DRIFT_H */
