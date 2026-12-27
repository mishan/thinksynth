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
 * Words as syllables, for the stages that say them: xform::say's spelling,
 * which its own comment sets out. Header-only, as english.h is.
 */

#ifndef TH_SPOKEN_WORDS_H
#define TH_SPOKEN_WORDS_H 1

#include <cstring>
#include <string>
#include <vector>

#include "thPhoneme.h"
#include "english.h"

struct Syllable
{
    std::vector<unsigned char> codes;   /* thPhoneme.h's */
    bool stressed = true;   /* false where the spelling has a 0 */
    bool ends = false;      /* the last of its word */
    bool function = false;  /* of a word that carries grammar, not meaning */

    bool pause (void) const
    {
        return codes.size() == 1 && codes[0] == thPhonemeCode("_");
    }
};

/* The short words a speaker hurries over. */
static bool isFunctionWord (const std::string &word)
{
    static const char *const words[] = {
        "A", "AN", "AND", "AS", "AT", "FOR", "HER", "HIS", "IN", "IS", "IT",
        "IT'S", "OF", "ON", "THE", "TO", "WAS", "WERE",
    };

    for (const char *w : words)
        if (word == w)
            return true;

    return false;
}

/* `phonemes', space-separated ARPAbet, split at its vowels: each vowel
   takes the consonants before it, and of a run of consonants between two
   vowels the first stays with the one before. The CMU dictionary's stress
   digits (AH0, AW1) say which are stressed. */
static void syllabify (const std::string &phonemes,
                       std::vector<Syllable> &out)
{
    std::vector<unsigned char> codes;
    std::vector<bool> stressed;
    size_t at = 0;

    /* Whitespace between names, any case. */
    while (at < phonemes.size())
    {
        std::string name;
        bool weak = false;

        while (at < phonemes.size() && phonemes[at] != ' ' &&
               phonemes[at] != '\t' && phonemes[at] != '\n')
        {
            const char c = phonemes[at++];

            if (c >= '0' && c <= '9')
                weak = c == '0';
            else
                name += englishUpper(c);
        }

        const int c = thPhonemeCode(name.c_str());

        if (c > 0)
        {
            codes.push_back((unsigned char)c);
            stressed.push_back(!weak);
        }

        at++;
    }

    std::vector<size_t> vowels;

    for (size_t i = 0; i < codes.size(); i++)
        if (thPhonemeIsVowel(codes[i]))
            vowels.push_back(i);

    if (codes.empty())
        return;

    size_t from = 0;

    for (size_t v = 0; v == 0 || v < vowels.size(); v++)
    {
        size_t cut = codes.size();

        if (v + 1 < vowels.size())
            cut = vowels[v] + 1 + (vowels[v + 1] - vowels[v] > 2 ? 1 : 0);

        Syllable s;

        s.codes.assign(codes.begin() + from, codes.begin() + cut);
        s.stressed = vowels.empty() || stressed[vowels[v]];
        s.ends = cut == codes.size();
        out.push_back(s);
        from = cut;
    }
}

/* The last vowel of `s', or 0. */
static unsigned char vowelOf (const Syllable &s)
{
    for (size_t i = s.codes.size(); i-- > 0; )
        if (thPhonemeIsVowel(s.codes[i]))
            return s.codes[i];

    return 0;
}

/* `text' as its syllables, by the spelling xform::say documents. */
static void readWords (const char *text, std::vector<Syllable> &out)
{
    const std::string t = text ? text : "";
    Syllable pause;
    size_t i = 0;

    pause.codes.push_back((unsigned char)thPhonemeCode("_"));
    pause.ends = true;
    out.clear();

    while (i < t.size())
    {
        const char c = t[i];

        if (c == '[')
        {
            size_t end = t.find(']', i);

            if (end == std::string::npos)
                end = t.size();

            /* `-' between syllables; without one, the run is a word and
               is split at its vowels like any other. */
            const std::string inside = t.substr(i + 1, end - i - 1);

            if (inside.find('-') == std::string::npos)
                syllabify(inside, out);
            else
            {
                size_t from = 0, last = 0;

                while (from <= inside.size())
                {
                    size_t dash = inside.find('-', from);

                    if (dash == std::string::npos)
                        dash = inside.size();

                    std::vector<Syllable> one;

                    syllabify(inside.substr(from, dash - from) + " ", one);

                    Syllable joined;

                    for (const Syllable &s : one)
                    {
                        joined.stressed = joined.stressed && s.stressed;
                        joined.codes.insert(joined.codes.end(),
                                            s.codes.begin(), s.codes.end());
                    }
                    if (!joined.codes.empty())
                    {
                        out.push_back(joined);
                        last = out.size();
                    }

                    from = dash + 1;
                }
                if (last > 0)
                    out[last - 1].ends = true;
            }

            i = end + 1;
        }
        else if (c == '~')
        {
            unsigned char v = 0;

            for (size_t k = out.size(); k-- > 0 && !v; )
                v = vowelOf(out[k]);

            Syllable held;

            if (v)
                held.codes.push_back(v);
            held.ends = true;
            if (!out.empty())
                out.back().ends = out.back().pause();
            out.push_back(held);
            i++;
        }
        else if (c == '_')
        {
            out.push_back(pause);
            i++;
        }
        else if (englishLetter(c) || c == '\'')
        {
            size_t end = i;

            while (end < t.size() &&
                   (englishLetter(t[end]) || t[end] == '\'' ||
                    t[end] == '-'))
                end++;

            std::string word;

            for (size_t k = i; k < end; k++)
                if (t[k] != '-')
                    word += englishUpper(t[k]);

            const size_t first = out.size();

            syllabify(englishSpell(word) + " ", out);
            for (size_t k = first; k < out.size(); k++)
                out[k].function = isFunctionWord(word);
            i = end;
        }
        else
        {
            if (strchr(",.;:!?", c) && !out.empty() && !out.back().pause())
                out.push_back(pause);
            i++;
        }
    }
}

#endif /* TH_SPOKEN_WORDS_H */
