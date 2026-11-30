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

#include <algorithm>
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

/* What a `[]' stands for where it is read: element `i' of `n', which
   is `of' ("an array", "a sum", "the io node's channels"); i < 0 where
   there is no index. */
struct Index
{
    int i, n;
    const char *of;
};

static const Index NONE = { -1, 0, "" };

static const size_t OPEN = (size_t)-1;

/* One past the `)' or `]' that closes the bracket at `open', or OPEN if
   none does before a `;' or a brace -- `wrong' then, if it was so, the
   opener and the closer of another kind that met it. */
static size_t
closing (const Tokens &in, size_t open, size_t e,
         std::pair<size_t, size_t> *wrong = NULL)
{
    vector<size_t> opened;

    for (size_t k = open; k < e; k++)
    {
        if (isPunct(in[k], ";") || isPunct(in[k], "{") || isPunct(in[k], "}"))
            return OPEN;
        if (isPunct(in[k], "(") || isPunct(in[k], "["))
            opened.push_back(k);
        else if (isPunct(in[k], ")") || isPunct(in[k], "]"))
        {
            if (opened.empty())
                return OPEN;
            if (isPunct(in[opened.back()], "(") != isPunct(in[k], ")"))
            {
                if (wrong != NULL)
                    *wrong = std::make_pair(opened.back(), k);
                return OPEN;
            }
            opened.pop_back();
            if (opened.empty())
                return k + 1;
        }
    }

    return OPEN;
}

/* One past what closes `what', the list or sum whose bracket is at
   `open'; false, said, if it is closed by another kind or not at all. */
static bool
closed (const Tokens &in, size_t open, size_t e, const string &what,
        size_t &close, string &why, thLexToken &bad)
{
    std::pair<size_t, size_t> wrong(OPEN, OPEN);

    if ((close = closing(in, open, e, &wrong)) != OPEN)
        return true;
    if (wrong.first == OPEN)
        return fail(in[open], what + " never closes", why, bad);

    return fail(in[wrong.second], (wrong.first == open ? what : "a `" +
                in[wrong.first].text + "'") + " is closed by `" +
                in[wrong.second].text + "'", why, bad);
}

/* True for the `[' at k that opens a list: not a name's index, `x[',
   and not a bare `[]'. */
static bool
listAt (const Tokens &in, size_t k, size_t b, size_t e)
{
    return isPunct(in[k], "[") && !(k + 1 < e && isPunct(in[k + 1], "]")) &&
           !(k > b && in[k - 1].kind == thLexToken::WORD);
}

/* True for the `sum' at k that opens a sum: `sum(', and not a control,
   a port or a field of that name. */
static bool
sumAt (const Tokens &in, size_t k, size_t b, size_t e)
{
    return isWord(in[k], "sum") && k + 1 < e && isPunct(in[k + 1], "(") &&
           !(k > b && (isPunct(in[k - 1], "@") || isPunct(in[k - 1], "->") ||
                       isPunct(in[k - 1], ".")));
}

static bool substitute (const Tokens &in, size_t b, size_t e, const Index &at,
                        const Sizes &sizes, Tokens &out, string &why,
                        thLexToken &bad, bool inSum = false);

/* The list whose `[' is at `open' and `]' at close - 1, as its entry for
   `at': `(entry)', or the entry bare if it is a string or a lone `@x'. */
static bool
listEntry (const Tokens &in, size_t open, size_t close, const Index &at,
           const Sizes &sizes, Tokens &out, string &why, thLexToken &bad,
           bool inSum)
{
    if (at.i < 0)
        return fail(in[open], "a list is read in an array node's block, a "
                    "`[]' line of the io node, or inside `sum(...)', where "
                    "it has an element to give", why, bad);

    /* Its entries: split at commas outside any bracket. */
    vector<std::pair<size_t, size_t> > entries;
    size_t from = open + 1;
    int depth = 0;

    for (size_t k = open + 1; k + 1 < close; k++)
    {
        if (listAt(in, k, open + 1, close - 1))
            return fail(in[k], "a list inside a list has no element to give",
                        why, bad);
        if (isPunct(in[k], "(") || isPunct(in[k], "["))
            depth++;
        else if (isPunct(in[k], ")") || isPunct(in[k], "]"))
            depth--;
        else if (depth == 0 && isPunct(in[k], ","))
        {
            entries.push_back(std::make_pair(from, k));
            from = k + 1;
        }
    }
    entries.push_back(std::make_pair(from, close - 1));

    for (const auto &en : entries)
        if (en.first == en.second)
            return fail(in[open], "an entry of a list is empty", why, bad);

    if ((int)entries.size() != at.n)
        return fail(in[open], "a list of " + std::to_string(entries.size()) +
                    " in " + at.of + " of " + std::to_string(at.n), why, bad);

    const size_t b = entries[at.i].first, e = entries[at.i].second;
    const bool bare = (e == b + 1 && in[b].kind == thLexToken::STRING) ||
                      (e == b + 2 && isPunct(in[b], "@") &&
                       in[b + 1].kind == thLexToken::WORD);
    thLexToken p = in[open];

    p.kind = thLexToken::PUNCT;
    if (!bare)
    {
        p.text = "(";
        out.push_back(p);
    }
    if (!substitute(in, b, e, at, sizes, out, why, bad, inSum))
        return false;
    if (!bare)
    {
        p.text = ")";
        out.push_back(p);
    }

    return true;
}

/* The sum whose `sum' is at `k' and `)' at close - 1: `((E0) + (E1) +
   ...)', each Ei the body with its `[]'s and lists read as element i.
   Its count is that of the arrays its body reads as `name[]', or of its
   lists where it reads none. */
static bool
sumOf (const Tokens &in, size_t k, size_t close, const Sizes &sizes,
       Tokens &out, string &why, thLexToken &bad, bool inSum)
{
    const size_t b = k + 2, e = close - 1;
    int n = 0, listed = 0;

    if (inSum)
        return fail(in[k], "a sum inside a sum: its `[]' would be either's",
                    why, bad);

    for (size_t j = b; j < e; j++)
        if (sumAt(in, j, b, e))
            return fail(in[j], "a sum inside a sum: its `[]' would be either's",
                        why, bad);
        else if (in[j].kind == thLexToken::WORD && j + 2 < e &&
                 isPunct(in[j + 1], "[") && isPunct(in[j + 2], "]") &&
                 !(j > b && isPunct(in[j - 1], "->")))
        {
            const Sizes::const_iterator s = sizes.find(in[j].text);

            if (s == sizes.end())
                continue;           /* said below, where it is read */
            if (n != 0 && s->second != n)
                return fail(in[j], "a sum over arrays of " + std::to_string(n) +
                            " and " + std::to_string(s->second) + ": it adds "
                            "one term an element", why, bad);
            n = s->second;
        }
        else if (listed == 0 && listAt(in, j, b, e))
        {
            const size_t c = std::min(closing(in, j, e), e);

            listed = 1;
            for (size_t m = j + 1, d = 0; m + 1 < c; m++)
                if (isPunct(in[m], "(") || isPunct(in[m], "["))
                    d++;
                else if (isPunct(in[m], ")") || isPunct(in[m], "]"))
                    d--;
                else if (d == 0 && isPunct(in[m], ","))
                    listed++;
        }

    if (n == 0)
        n = listed;
    if (n > TH_ARRAY_MAX)
        return fail(in[k], "a sum of " + std::to_string(n) + " terms: at most " +
                    std::to_string(TH_ARRAY_MAX), why, bad);
    if (n == 0)
    {
        /* A name that is not an array says so before this does. */
        Tokens scratch;

        if (!substitute(in, b, e, Index{ 0, 1, "a sum" }, sizes, scratch, why,
                        bad, true))
            return false;
        return fail(in[k], "a sum reads no array or list, so it has no terms",
                    why, bad);
    }

    thLexToken p = in[k];

    p.kind = thLexToken::PUNCT;
    p.text = "(";
    out.push_back(p);
    for (int j = 0; j < n; j++)
    {
        if (j > 0)
        {
            p.text = "+";
            out.push_back(p);
        }
        p.text = "(";
        out.push_back(p);
        if (!substitute(in, b, e, Index{ j, n, "a sum" }, sizes, out, why, bad,
                        true))
            return false;
        p.text = ")";
        out.push_back(p);
    }
    p.text = ")";
    out.push_back(p);

    return true;
}

/* [b, e) onto `out', with every `name[]' read as index `at.i' (or
   refused, where there is none) and every `name[k]' as k, every list as
   its entry and every sum written out. After `->', or as the name an
   assignment sets, the index is a number on the end of the name;
   anywhere else it is the element of an array node. */
static bool
substitute (const Tokens &in, size_t b, size_t e, const Index &at,
            const Sizes &sizes, Tokens &out, string &why, thLexToken &bad,
            bool inSum)
{
    const int i = at.i;

    for (size_t k = b; k < e; k++)
    {
        const thLexToken &t = in[k];

        if (sumAt(in, k, b, e))
        {
            size_t close;

            if (!closed(in, k + 1, e, "a `sum('", close, why, bad) ||
                !sumOf(in, k, close, sizes, out, why, bad, inSum))
                return false;
            k = close - 1;
            continue;
        }

        if (listAt(in, k, b, e))
        {
            size_t close;

            if (!closed(in, k, e, "a list's `['", close, why, bad) ||
                !listEntry(in, k, close, at, sizes, out, why, bad, inSum))
                return false;
            k = close - 1;
            continue;
        }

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
        if (sumAt(in, k, open, end))
        {
            k = std::min(closing(in, k + 1, end), end) - 1;
            continue;
        }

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
            return substitute(in, s, end, NONE, sizes, out, why, bad);

        size_t semi = s;

        while (semi < end && !isPunct(in[semi], ";") &&
               !isPunct(in[semi], "}"))
            semi++;

        if (semi < end && isPunct(in[semi], ";"))
            semi++;

        bool each = false;

        /* A sum's `[]' is its own. */
        for (size_t k = s; k + 1 < semi; k++)
            if (sumAt(in, k, s, semi))
                k = std::min(closing(in, k + 1, semi), semi) - 1;
            else if (isPunct(in[k], "[") && isPunct(in[k + 1], "]"))
                each = true;

        for (int c = 0; c < (each ? channels : 1); c++)
            if (!substitute(in, s, semi,
                            each ? Index{ c, channels, "the io node's channels" }
                                 : NONE,
                            sizes, out, why, bad))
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
            /* One token, a sum, a `[]', a list, or a `name[...]' and its
               brackets. */
            size_t next = k + 1;

            if (sumAt(tokens, k, b, e))
                next = std::min(closing(tokens, k + 1, e), e);
            else if (isPunct(t, "["))
                next = next < e && isPunct(tokens[next], "]") ? next + 1
                                                              : std::min(closing(tokens, k, e), e);
            else if (t.kind == thLexToken::WORD && next < e &&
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

            if (!substitute(tokens, k, next, NONE, sizes, out, why, bad))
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

                if (!substitute(tokens, k + 5, end, Index{ i, n, "an array" }, sizes,
                                out, why, bad))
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
