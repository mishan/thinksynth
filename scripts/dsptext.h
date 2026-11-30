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

#ifndef DSPTEXT_H
#define DSPTEXT_H 1

#include <string>
#include <vector>

#include "thLexer.h"

/* A name no source spells -- a template's inner node, `v.env', or an
   array's element, `tone[1]' -- as one a source can: `v_env', `tone_1'. */
static inline std::string
dspSpellName (std::string name)
{
    std::string out;

    for (char c : name)
        if (c == '.' || c == '[')
            out += '_';
        else if (c != ']')
            out += c;

    return out;
}

/* Tokens back into .dsp text a lexer reads as the same tokens: comments
   and layout gone, a statement a line; names spelled by dspSpellName when
   `underscores' is set. */
static inline std::string
dspSpell (const std::vector<thLexToken> &tokens, bool underscores)
{
    std::string out;
    int depth = 0;

    for (const thLexToken &t : tokens)
    {
        if (t.kind == thLexToken::END)
            break;

        std::string text = t.text;

        if (t.kind == thLexToken::STRING)
            text = "\"" + text + "\"";
        else if (t.kind == thLexToken::WORD && underscores)
            text = dspSpellName(text);

        if (!out.empty() && out.back() != '\n')
            out += ' ';
        out += text;

        if (t.kind == thLexToken::PUNCT && t.text == "{")
            depth++;
        else if (t.kind == thLexToken::PUNCT && t.text == "}")
            depth--;
        else if (t.kind == thLexToken::PUNCT && t.text == ";" && depth == 0)
            out += '\n';
    }

    return out + "\n";
}

#endif /* DSPTEXT_H */
