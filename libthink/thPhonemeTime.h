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
 * How long each phoneme takes to say, for the oscillator that says it and
 * for a composer that has to leave it room. Header-only, as thPhoneme.h is.
 */

#ifndef TH_PHONEME_TIME_H
#define TH_PHONEME_TIME_H 1

#include "thPhoneme.h"

struct thPhonemeTime
{
    /* Its parts in order, in ms at a pace of 1: a diphthong's two vowels, a
       stop's closure, burst and breath, or an affricate's closure and hiss.
       Anything else is one. */
    float ms[3];
    int   stops;            /* how many of the first are a stop's */
};

/* In the order of thPhonemeNames. An affricate's hiss is half the length of
   its fricative alone, which is most of what tells CH from SH. */
static const thPhonemeTime thPhonemeTimes[] = {
    { { 170 }, 0 },                     /* AA */
    { { 180 }, 0 },                     /* AE */
    { { 110 }, 0 },                     /* AH */
    { { 170 }, 0 },                     /* AO */
    { { 230 * 0.55f, 230 * 0.45f }, 0 },/* AW */
    { { 230 * 0.55f, 230 * 0.45f }, 0 },/* AY */
    { { 120 }, 0 },                     /* EH */
    { { 160 }, 0 },                     /* ER */
    { { 190 * 0.55f, 190 * 0.45f }, 0 },/* EY */
    { { 110 }, 0 },                     /* IH */
    { { 160 }, 0 },                     /* IY */
    { { 180 * 0.55f, 180 * 0.45f }, 0 },/* OW */
    { { 290 * 0.55f, 290 * 0.45f }, 0 },/* OY */
    { { 110 }, 0 },                     /* UH */
    { { 170 }, 0 },                     /* UW */
    { { 60, 10 }, 2 },                  /* B */
    { { 140, 60 }, 1 },                 /* CH */
    { { 50, 10 }, 2 },                  /* D */
    { { 50 }, 0 },                      /* DH */
    { { 100 }, 0 },                     /* F */
    { { 50, 25 }, 2 },                  /* G */
    { { 60 }, 0 },                      /* HH */
    { { 100, 40 }, 1 },                 /* JH */
    { { 60, 25, 50 }, 3 },              /* K */
    { { 70 }, 0 },                      /* L */
    { { 70 }, 0 },                      /* M */
    { { 70 }, 0 },                      /* N */
    { { 70 }, 0 },                      /* NG */
    { { 70, 10, 50 }, 3 },              /* P */
    { { 70 }, 0 },                      /* R */
    { { 120 }, 0 },                     /* S */
    { { 120 }, 0 },                     /* SH */
    { { 60, 10, 50 }, 3 },              /* T */
    { { 100 }, 0 },                     /* TH */
    { { 70 }, 0 },                      /* V */
    { { 60 }, 0 },                      /* W */
    { { 60 }, 0 },                      /* Y */
    { { 80 }, 0 },                      /* Z */
    { { 80 }, 0 },                      /* ZH */
    { { 80 }, 0 },                      /* _ */
};

static_assert(sizeof(thPhonemeTimes) / sizeof(thPhonemeTimes[0]) == TH_PHONEMES,
              "one row per phoneme in thPhoneme.h");

/* The pace a part goes by at when the words go at `pace'. A slow one leaves
   a stop at its natural length: a longer closure is heard as a gap in the
   word. */
static inline float thPhonemePace (float pace, bool stop)
{
    return stop && pace < 1 ? 1 : pace;
}

/* Whether the phoneme at `i' has its breath: P, T and K do before the
   voicing, but not after an S that starts the syllable: the vowel of "stop"
   is voiced straight after its burst. A stop that ends a syllable, "just"
   too, keeps its breath, which is most of what is heard of it. */
static inline bool thPhonemeBreathed (const int *codes, int i)
{
    if (thPhonemeTimes[codes[i] - 1].stops < 3)
        return false;
    if (i == 0 || strcmp(thPhonemeName(codes[i - 1]), "S") != 0)
        return true;
    for (int k = 0; k < i; k++)
        if (thPhonemeIsVowel(codes[k]))
            return true;
    return false;
}

#endif /* TH_PHONEME_TIME_H */
