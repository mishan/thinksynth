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
 * dspexpand -- a .dsp with its templates written out, as the grammar sees
 * it, each inner node `v.env' spelled `v_env' so the result loads as a
 * patch of its own.
 *
 *   scripts/dspexpand dsp/trumpet.dsp > trumpet-expanded.dsp
 *   scripts/dspexpand --catalog dsp/trumpet.dsp
 *
 * --catalog prints instead what its templates say of themselves, as JSON:
 * description, tags, parameters, ports, and the knobs uses share.
 *
 * Exit status 2 for a file that does not read or expand, with the error.
 */

#include "config.h"

#include <stdio.h>

#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>

#include "dsptext.h"
#include "thTemplates.h"

int
main (int argc, char *argv[])
{
    const bool catalog = argc == 3 && std::string(argv[1]) == "--catalog";

    if (argc != 2 && !catalog)
    {
        fprintf(stderr, "usage: %s [--catalog] file.dsp\n", argv[0]);
        return 2;
    }

    const char *file = argv[argc - 1];
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    std::vector<thLexToken> tokens;
    std::string why;
    thLexToken bad;

    text << in.rdbuf();

    if (!in.good() && !in.eof())
    {
        fprintf(stderr, "%s: cannot read\n", file);
        return 2;
    }

    if (!thLexString(text.str(), tokens))
    {
        const thLexToken *e = thLexError(tokens);

        fprintf(stderr, "%s:%d: %s\n", file, e ? e->line : 0,
                e ? e->text.c_str() : "lexical error");
        return 2;
    }

    if (catalog)
    {
        std::string json;

        if (!thTemplateCatalog(tokens, json, why, bad))
        {
            fprintf(stderr, "%s:%d: %s%s%s\n", file, bad.line, why.c_str(),
                    bad.within.empty() ? "" : "; ", bad.within.c_str());
            return 2;
        }
        fputs(json.c_str(), stdout);
        return 0;
    }

    if (!thExpandTemplates(tokens, why, bad))
    {
        fprintf(stderr, "%s:%d: %s%s%s\n", file, bad.line, why.c_str(),
                bad.within.empty() ? "" : "; ", bad.within.c_str());
        return 2;
    }

    /* `v.env' printed `v_env': a patch with a node of that name already
       prints two. */
    std::set<std::string> plain;

    for (size_t k = 1; k < tokens.size(); k++)
        if (tokens[k - 1].kind == thLexToken::WORD && tokens[k - 1].text == "node" &&
            tokens[k].kind == thLexToken::WORD && tokens[k].text.find('.') == std::string::npos)
            plain.insert(tokens[k].text);
    for (size_t k = 1; k < tokens.size(); k++)
        if (tokens[k - 1].kind == thLexToken::WORD && tokens[k - 1].text == "node" &&
            tokens[k].text.find('.') != std::string::npos)
        {
            std::string spelled = tokens[k].text;

            std::replace(spelled.begin(), spelled.end(), '.', '_');
            if (plain.count(spelled))
            {
                fprintf(stderr, "%s: `%s' prints as `%s', which the patch already "
                        "names a node\n", file, tokens[k].text.c_str(), spelled.c_str());
                return 2;
            }
        }

    fputs(dspSpell(tokens, true).c_str(), stdout);

    return 0;
}
