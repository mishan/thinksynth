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

#include "config.h"

#include <math.h>

#include <map>

#include "thArrays.h"

using std::string;
using std::vector;

/* More would be a file that is mostly copies; 64 is room for any channel
   count and any unison worth writing. */
#define TH_ARRAY_MAX 64

typedef vector<thLexToken> Tokens;
typedef std::map<string, int> Sizes;

static bool
isPunct (const thLexToken &t, const char *p)
{
    return t.kind == thLexToken::PUNCT && t.text == p;
}

static bool
isWord (const thLexToken &t, const char *w)
{
    return t.kind == thLexToken::WORD && t.text == w;
}

static bool
fail (const thLexToken &at, const string &what, string &why, thLexToken &bad)
{
    why = what;
    bad = at;

    return false;
}

/* One past the `}' that closes the block whose `{' is at or after `from',
   and past a `;' straight after it; `to' (or the END) if the block never
   closes before it, which the grammar then reports. `closed' says which. */
static size_t
blockEnd (const Tokens &tokens, size_t from, size_t to, bool *closed = NULL)
{
    size_t k = from;
    int depth = 0;

    if (closed != NULL)
        *closed = false;

    while (k < to && tokens[k].kind != thLexToken::END)
    {
        if (isPunct(tokens[k], "{"))
            depth++;
        else if (isPunct(tokens[k], "}") && --depth == 0)
        {
            k++;

            if (k < to && isPunct(tokens[k], ";"))
                k++;
            if (closed != NULL)
                *closed = true;

            return k;
        }

        k++;
    }

    return k;
}

/* [b, e) onto `out', with every `name[]' read as index `i' (or refused,
   for i < 0) and every `name[k]' as k. After `->', or as the name an
   assignment sets, the index is a number on the end of the name; anywhere
   else it is the element of an array node. */
static bool
substitute (const Tokens &in, size_t b, size_t e, int i, const Sizes &sizes,
            Tokens &out, string &why, thLexToken &bad)
{
    for (size_t k = b; k < e; k++)
    {
        const thLexToken &t = in[k];

        /* A `[]' of its own is the index as a number. */
        if (isPunct(t, "[") && k + 1 < e && isPunct(in[k + 1], "]"))
        {
            if (i < 0)
                return fail(t, "`[]' is outside an array node and the io "
                            "node, so it has no index", why, bad);

            thLexToken n = t;

            n.kind = thLexToken::NUMBER;
            n.num = i;
            n.text = std::to_string(i);
            n.end = in[k + 1].end;
            out.push_back(n);
            k++;
            continue;
        }

        if (t.kind != thLexToken::WORD || k + 2 >= e ||
            !isPunct(in[k + 1], "["))
        {
            out.push_back(t);
            continue;
        }

        int idx;
        size_t close;

        if (isPunct(in[k + 2], "]"))
        {
            if (i < 0)
                return fail(t, "`" + t.text + "[]' is outside an array "
                            "node and the io node, so it has no index",
                            why, bad);
            idx = i;
            close = k + 2;
        }
        else if (k + 3 < e && in[k + 2].kind == thLexToken::NUMBER &&
                 isPunct(in[k + 3], "]") &&
                 in[k + 2].num == floor(in[k + 2].num))
        {
            idx = (int)in[k + 2].num;
            close = k + 3;
        }
        else
            return fail(t, "an index is a whole number or nothing: `" +
                        t.text + "[1]' or `" + t.text + "[]'", why, bad);

        if (k > 0 && isPunct(in[k - 1], "@"))
            return fail(t, "a control has no elements: `@" + t.text + "[' "
                        "names nothing", why, bad);

        const bool port = k > 0 && isPunct(in[k - 1], "->");
        const bool sets = close + 1 < e && isPunct(in[close + 1], "=") &&
                          k > 0 && (isPunct(in[k - 1], ";") ||
                                    isPunct(in[k - 1], "{"));

        if (!port && !sets)
        {
            Sizes::const_iterator n = sizes.find(t.text);

            if (n == sizes.end())
                return fail(t, "`" + t.text + "' is not an array, so `" +
                            t.text + "[" + std::to_string(idx) +
                            "]' names nothing", why, bad);

            if (idx >= n->second)
                return fail(t, "`" + t.text + "' has " +
                            std::to_string(n->second) + " elements, so `" +
                            t.text + "[" + std::to_string(idx) +
                            "]' names nothing", why, bad);
        }
        thLexToken w = t;

        w.text = (port || sets)
            ? t.text + std::to_string(idx)
            : t.text + "[" + std::to_string(idx) + "]";
        w.end = in[close].end;
        out.push_back(w);
        k = close;
    }

    return true;
}

/* The io node's block, from its `{': each statement with a `[]' in it once
   per channel the block declares, the rest once. */
static bool
expandIO (const Tokens &in, size_t open, size_t end, const Sizes &sizes,
          Tokens &out, string &why, thLexToken &bad)
{
    /* What a `[]' line is repeated over: a `channels = N;' the block
       writes as a plain number, since nothing else is known before the
       graph is built. */
    int channels = 0;
    bool indexed = false;

    for (size_t k = open; k + 3 < end; k++)
    {
        if (isWord(in[k], "channels") && isPunct(in[k + 1], "=") &&
            in[k + 2].kind == thLexToken::NUMBER &&
            isPunct(in[k + 3], ";") &&
            in[k + 2].num == floor(in[k + 2].num) && in[k + 2].num >= 1 &&
            in[k + 2].num <= TH_ARRAY_MAX)
            channels = (int)in[k + 2].num;

        if (isPunct(in[k], "[") && isPunct(in[k + 1], "]"))
            indexed = true;
    }

    if (indexed && channels == 0)
        return fail(in[open], "a `[]' line in a node with no plugin is one "
                    "per channel, so the block wants `channels = N;' with N "
                    "a whole number from 1 to " +
                    std::to_string(TH_ARRAY_MAX), why, bad);

    out.push_back(in[open]);

    size_t s = open + 1;

    while (s < end)
    {
        if (isPunct(in[s], "}"))
            return substitute(in, s, end, -1, sizes, out, why, bad);

        size_t semi = s;

        while (semi < end && !isPunct(in[semi], ";") &&
               !isPunct(in[semi], "}"))
            semi++;

        if (semi < end && isPunct(in[semi], ";"))
            semi++;

        bool each = false;

        for (size_t k = s; k + 1 < semi; k++)
            if (isPunct(in[k], "[") && isPunct(in[k + 1], "]"))
                each = true;

        for (int c = 0; c < (each ? channels : 1); c++)
            if (!substitute(in, s, semi, each ? c : -1, sizes, out, why,
                            bad))
                return false;

        s = semi;
    }

    return true;
}

/* `template NAME {' at k, before e. */
static bool
templateAt (const Tokens &tokens, size_t k, size_t e)
{
    return isWord(tokens[k], "template") && k + 2 < e &&
           tokens[k + 1].kind == thLexToken::WORD && isPunct(tokens[k + 2], "{");
}

/* Every array's size in [b, e), a template's body left to its own; false
   for a size that is not one, read or not, or an array's name another node
   in it has too, which written out would hide from the template pass.
   `templ' is the template whose body it is. */
static bool
sizesIn (const Tokens &tokens, size_t b, size_t e, const string &templ,
         Sizes &sizes, string &why, thLexToken &bad)
{
    std::map<string, bool> declared;    /* name, and whether an array's */

    for (size_t j = b; j + 2 < e; j++)
        if (templ.empty() && templateAt(tokens, j, e))
            j = blockEnd(tokens, j + 2, e) - 1;
        else if (isWord(tokens[j], "node") && tokens[j + 1].kind == thLexToken::WORD)
        {
            const thLexToken &name = tokens[j + 1];
            const bool array = isPunct(tokens[j + 2], "[");
            const auto was = declared.find(name.text);

            if (was != declared.end() && (array || was->second))
                return fail(name, "`" + name.text + "' " +
                            (templ.empty() ? string("is already a node or a use")
                                           : "is two nodes of template `" + templ + "'"),
                            why, bad);
            declared[name.text] = array;

            if (!array)
                continue;
            if (j + 4 >= e || tokens[j + 3].kind != thLexToken::NUMBER ||
                !isPunct(tokens[j + 4], "]") ||
                tokens[j + 3].num != floor(tokens[j + 3].num) ||
                tokens[j + 3].num < 1 || tokens[j + 3].num > TH_ARRAY_MAX)
                return fail(name, "`node " + name.text + "[N]' wants a whole "
                            "number from 1 to " + std::to_string(TH_ARRAY_MAX),
                            why, bad);
            sizes[name.text] = (int)tokens[j + 3].num;
        }

    return true;
}

/* [b, e) onto `out', its arrays written out: the patch, or the body of
   template `templ', whose arrays are its own whatever the patch calls its. */
static bool
expand (const Tokens &tokens, size_t b, size_t e, const string &templ, Tokens &out,
        string &why, thLexToken &bad)
{
    /* Every array's size first, so a `[k]' can be checked whichever comes
       first in the file. */
    Sizes sizes;
    size_t k = b;

    if (!sizesIn(tokens, b, e, templ, sizes, why, bad))
        return false;

    while (k < e)
    {
        const thLexToken &t = tokens[k];

        /* A template's; one inside another is the template pass's to
           refuse. */
        if (templ.empty() && templateAt(tokens, k, e))
        {
            bool closed;
            const size_t end = blockEnd(tokens, k + 2, e, &closed);
            size_t close = end;

            /* Its `}', and a `;' after it; one that never closes is the
               template pass's to refuse. */
            if (closed)
                close -= isPunct(tokens[close - 1], ";") ? 2 : 1;

            out.insert(out.end(), tokens.begin() + k, tokens.begin() + k + 3);
            if (!expand(tokens, k + 3, close, tokens[k + 1].text, out, why, bad))
                return false;
            out.insert(out.end(), tokens.begin() + close, tokens.begin() + end);
            k = end;
            continue;
        }

        if (!isWord(t, "node") || k + 2 >= e ||
            tokens[k + 1].kind != thLexToken::WORD)
        {
            /* One token, or a `name[...]' and its brackets. */
            size_t next = k + 1;

            if (t.kind == thLexToken::WORD && next < e &&
                isPunct(tokens[next], "["))
            {
                while (next < e && !isPunct(tokens[next], "]") &&
                       tokens[next].kind != thLexToken::END)
                    next++;

                if (next < e && isPunct(tokens[next], "]"))
                    next++;

                /* And the `=' after it, so an assignment's name is seen
                   as one. */
                if (next < e && isPunct(tokens[next], "="))
                    next++;
            }

            if (!substitute(tokens, k, next, -1, sizes, out, why, bad))
                return false;

            k = next;
            continue;
        }

        /* `node NAME [ N ] ...': N copies. */
        if (isPunct(tokens[k + 2], "["))
        {
            const thLexToken &name = tokens[k + 1];

            /* A template's name, where a plugin's is `kind::name'. */
            if (k + 6 < e && tokens[k + 5].kind == thLexToken::WORD &&
                (isPunct(tokens[k + 6], "{") || isWord(tokens[k + 6], "knobs")))
                return fail(name, "a use of a template is not an array", why, bad);

            const int n = (int)tokens[k + 3].num;
            const size_t end = blockEnd(tokens, k + 5, e);

            for (int i = 0; i < n; i++)
            {
                thLexToken w = name;

                w.text = name.text + "[" + std::to_string(i) + "]";
                w.end = tokens[k + 4].end;
                out.push_back(t);
                out.push_back(w);

                if (!substitute(tokens, k + 5, end, i, sizes, out, why, bad))
                    return false;
            }

            k = end;
            continue;
        }

        /* `node NAME {': a node with no plugin, which is the io node. */
        if (isPunct(tokens[k + 2], "{"))
        {
            const size_t end = blockEnd(tokens, k + 2, e);

            out.push_back(t);
            out.push_back(tokens[k + 1]);

            if (!expandIO(tokens, k + 2, end, sizes, out, why, bad))
                return false;

            k = end;
            continue;
        }

        out.push_back(t);
        k++;
    }

    return true;
}

bool
thExpandArrays (Tokens &tokens, string &why, thLexToken &bad)
{
    Tokens out;

    out.reserve(tokens.size());

    if (!expand(tokens, 0, tokens.size(), "", out, why, bad))
        return false;

    /* Anything bracketed is a name now; a bracket left over was not part
       of one, and the grammar has no other use for it. */
    for (size_t j = 0; j < out.size(); j++)
        if (isPunct(out[j], "[") || isPunct(out[j], "]"))
            return fail(out[j], "a `" + out[j].text + "' that is not part of "
                        "an array's name or index", why, bad);

    tokens.swap(out);

    return true;
}
