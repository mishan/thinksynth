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

/* say -- words, a syllable to a note.
 *
 * The melody is whatever the chain made; this stage puts the words on it.
 * `words' is English, spelled as written, and each note that passes takes
 * the next syllable with it as phonemes (thcEvent's `say'), for a voice
 * built on osc::speak to sing. The words run out and start again, so a
 * verse over a looping figure needs saying once.
 *
 * SPELLING TO SOUND is the NRL rules (english.h), with a short list of the
 * words they get wrong. Where they are wrong anyway, brackets take ARPAbet
 * as written: "[R OW - B AA T]", with `-' between syllables. A word is
 * split into syllables at its vowels -- `computer' is three notes -- and a
 * `-' in a word is only a reading aid.
 *
 * `~' HOLDS A SYLLABLE OVER ANOTHER NOTE: the note it lands on sings the
 * last vowel said, past any pause, and nothing else, which is a
 * melisma. `_' is a note that says nothing at all, each one its own, and
 * so is punctuation -- , . ; : ! ? -- one note for a run of it and none
 * after a `_': a breath, which is how a listener hears where a phrase
 * ends.
 *
 * A CHORD IS ONE SYLLABLE. Notes that arrive at the same instant -- what
 * xform::harmonize makes of one -- all take the syllable the first did,
 * so a choir says a word together rather than a word each. A strummed
 * chord's notes arrive apart and take a syllable each, so a sung chord
 * wants `spread = 0'.
 *
 * LEGATO HOLDS A NOTE INTO THE NEXT, by `legato' and at most half its
 * length, when the next syllable is sounded: a mono voice built on
 * osc::speak then slides into it, its mouth moving from one syllable to
 * the next, rather than starting again from silence, where a speech
 * recognizer hears under half the words. A pause and the end of the
 * words let the voice go. A next note shorter than the overlap ends
 * before this one does, and the voice drops back to this note's pitch
 * until it ends too.
 *
 * DETERMINISM. None of it is random: the words are a function of how many
 * notes have passed, and a rewind is a fresh stage.
 */

#include <cmath>
#include <vector>

#include "thcomposer.h"
#include "words.h"

enum { P_WORDS, P_LEGATO, P_COUNT };

static int paramIndex[P_COUNT];

extern "C" THINK_PLUGIN_API int
composer_init (thcComposerInfo *info)
{
    static const thcParamDef defs[P_COUNT] = {
        { "words", "English, a syllable to a note; [K AH M] is ARPAbet, "
          "~ holds the last vowel, _ and punctuation are silent notes",
          THC_PARAM_STRING, 0, 0, 0, "", NULL },
        { "legato", "how far a syllable is held into a sounded next one",
          THC_PARAM_FLOAT, 0, 4, 0.125, NULL, "s" },
    };

    for (int i = 0; i < P_COUNT; i++)
        paramIndex[i] = info->register_param(info->host, &defs[i]);

    info->set_flags(info->host, THC_TRANSFORMER);
    info->set_desc(info->host,
        "Put the next syllable of the words on every note.");

    return 0;
}

struct State {
    const thcParams     *params;
    std::vector<Syllable> syllables;
    size_t               next;      /* the syllable the next note takes */
    double               lastAt;    /* when the last note arrived */
    bool                 any;       /* whether one has */
};

extern "C" THINK_PLUGIN_API void *
composer_create (const thcParams *params)
{
    State *st = new State;

    st->params = params;
    st->next = 0;
    st->lastAt = 0;
    st->any = false;

    readWords(params->get_string(params->ctx, paramIndex[P_WORDS]),
              st->syllables);

    return st;
}

extern "C" THINK_PLUGIN_API void
composer_destroy (void *state)
{
    delete static_cast<State *>(state);
}

extern "C" THINK_PLUGIN_API void
composer_param_changed (void *state, int index)
{
    State *st = static_cast<State *>(state);

    if (index != paramIndex[P_WORDS])
        return;

    /* New words start from their first syllable. */
    readWords(st->params->get_string(st->params->ctx, index), st->syllables);
    st->next = 0;
    st->any = false;
}

extern "C" THINK_PLUGIN_API void
composer_receive (void *state, const thcEvent *ev, thcEventSink *out)
{
    State *st = static_cast<State *>(state);

    if (ev->type != THC_EV_NOTE || st->syllables.empty())
    {
        out->emit(out->ctx, ev);
        return;
    }

    /* A note at the instant of the last is the same chord: the same
       syllable, so the next stays where it is. */
    const bool chord = st->any && ev->at - st->lastAt < 1e-6 &&
                       st->lastAt - ev->at < 1e-6;
    size_t take = st->next;

    if (chord)
        take = (st->next + st->syllables.size() - 1) % st->syllables.size();
    else
        st->next = (st->next + 1) % st->syllables.size();

    st->lastAt = ev->at;
    st->any = true;

    thcEvent copy = *ev;
    const std::vector<unsigned char> &s = st->syllables[take].codes;
    size_t k = 0;

    for (; k < s.size() && k < THC_NOTE_SAY - 1; k++)
        copy.u.note.say[k] = s[k];
    for (; k < THC_NOTE_SAY; k++)
        copy.u.note.say[k] = 0;

    const size_t after = take + 1;
    const unsigned char pause = (unsigned char)thPhonemeCode("_");
    const auto sounded = [&](size_t i) {
        return !st->syllables[i].codes.empty() &&
               st->syllables[i].codes[0] != pause;
    };

    if (copy.u.note.duration > 0 && after < st->syllables.size() &&
        sounded(take) && sounded(after))
        copy.u.note.duration += fmin(
            fmax(0, st->params->get(st->params->ctx, paramIndex[P_LEGATO])),
            copy.u.note.duration / 2);

    out->emit(out->ctx, &copy);
}
