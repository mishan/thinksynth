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

#include <ctype.h>
#include <stdio.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <utility>

#include "thArrays.h"
#include "thDspParser.h"
#include "thExpr.h"
#include "thNearest.h"
#include "thTemplates.h"
#include "thUnits.h"
#include "thUtil.h"

using std::string;
using std::vector;

typedef vector<thLexToken> Tokens;

namespace {

bool
isPunct (const thLexToken &t, const char *p)
{
    return t.kind == thLexToken::PUNCT && t.text == p;
}

bool
isWord (const thLexToken &t, const char *w)
{
    return t.kind == thLexToken::WORD && t.text == w;
}

bool
isUnit (const thLexToken &t)
{
    return t.kind == thLexToken::WORD &&
           (t.text == "ms" || thUnitWord(t.text) != NULL);
}

bool
reserved (const string &w)
{
    return w == "template" || w == "port";
}

/* An element's array, `tone' of `tone[1]'; any other name itself. */
string
arrayOf (const string &name)
{
    return name.substr(0, name.find('['));
}

string
quote (const string &s)
{
    return "`" + s + "'";
}

/* A library's token carries its own place, "templates/NAME.dspt L:C", in
   `within' until it is written out for a use; a use's says "in `u', ...",
   and one written out for a use inside a template both, the use's first. */
bool
fromLibrary (const thLexToken &t)
{
    return t.within.find("templates/") != string::npos;
}

/* True if `t' reads as one expression by .dsp's own rules; else what the
   grammar said, in `why'. */
bool
anExpression (const Tokens &t, string &why)
{
    Tokens e(t);

    thLexToken end = t.empty() ? thLexToken() : t.back();
    size_t pos = 0;
    thDspValue v;

    end.kind = thLexToken::END;
    end.text.clear();
    end.off = end.end;
    e.push_back(end);
    why.clear();

    const bool ok = thDspExpression(e, pos, [&](int, const string &msg) {
        if (why.empty())
            why = msg;
    }, [](int, const string &) { return true; }, v);

    if (ok)
        thExprFree(v.expr);
    if (ok && pos + 1 != e.size())
        why = "more after an expression: `" + e[pos].text + "'";

    return ok && pos + 1 == e.size();
}

/* True if the word at `k' names a node being read: `x->port', `x[1]->port'
   -- and not a port's name after `->', a field's after `.', or a
   control's after `@'. */
bool
readsNode (const Tokens &t, size_t k, size_t from, size_t to)
{
    if (t[k].kind != thLexToken::WORD || k + 1 >= to)
        return false;
    if (k > from && (isPunct(t[k - 1], "->") || isPunct(t[k - 1], ".") ||
                     isPunct(t[k - 1], "@") || isWord(t[k - 1], "node")))
        return false;
    return isPunct(t[k + 1], "->");
}

/* One past the `;' that ends the statement starting at `from', braces
   counted; the END's index if it never ends. */
size_t
statementEnd (const Tokens &t, size_t from, size_t to)
{
    int depth = 0;

    for (size_t k = from; k < to; k++)
    {
        if (t[k].kind == thLexToken::END)
            return k;
        if (isPunct(t[k], "{"))
            depth++;
        else if (isPunct(t[k], "}"))
            depth--;
        else if (isPunct(t[k], ";") && depth <= 0)
            return k + 1;
    }

    return to;
}

/* The `}' matching the `{' at `open'. */
size_t
closing (const Tokens &t, size_t open)
{
    int depth = 0;

    for (size_t k = open; k < t.size(); k++)
    {
        if (t[k].kind == thLexToken::END)
            return k;
        if (isPunct(t[k], "{"))
            depth++;
        else if (isPunct(t[k], "}") && --depth == 0)
            return k;
    }

    return t.size() - 1;
}

/* Past this, a patch or a template written out is refused: templates
   used inside templates multiply at each level, and a library pushed to
   a room must not hang its peers. */
#define TH_TEMPLATE_TOKENS 200000

struct Range
{
    size_t b, e;
};

struct Param
{
    string name;
    bool hasDefault;
    bool isString = false;                        /* its default a string     */
    Tokens value;                                 /* `@p = ... ;'            */
    vector<std::pair<string, Tokens> > fields;    /* `@p.f = ... ;', in order */
};

/* Where a parameter a use inside a template leaves to it is declared:
   the template, at any depth, its parameter, and the strings its use
   gives. */
struct Origin
{
    string templ, param;
    std::map<string, string> strings;
};

struct Template
{
    string name, description, tags;
    std::map<string, vector<Origin> > origins;    /* by parameter     */
    thLexToken at;
    Tokens body;
    Tokens source;          /* the body as written, before its uses were
                               written out: what an editor shows inside */
    vector<thUseBox> uses;  /* the records of the uses inside it, named
                               within it (`wind'), each level's */
    std::map<string, vector<std::pair<string, Tokens> > > portFields;
    std::map<string, thLexToken> fieldAt;
    vector<string> portOrder;
    vector<Param> params;
    std::map<string, size_t> param;
    vector<Range> nodes;                          /* each `node ... ;'        */
    std::set<string> inner;
    std::map<string, Range> ports;                /* each port's expression  */
};

/* Tokens as a person writes them: `freq->out * (1 + @x)'. */
string
written (const Tokens &t)
{
    string out;

    for (size_t i = 0; i < t.size(); i++)
    {
        const thLexToken &w = t[i];
        const bool tight = i == 0 || isPunct(w, ")") || isPunct(w, ",") ||
                           isPunct(w, "->") || isPunct(w, ".") ||
                           isPunct(t[i - 1], "(") || isPunct(t[i - 1], "@") ||
                           isPunct(t[i - 1], "->") || isPunct(t[i - 1], ".") ||
                           (isPunct(t[i - 1], "-") && (i == 1 || isPunct(t[i - 2], "(")));

        out += (tight ? "" : " ") +
               (w.kind == thLexToken::STRING ? "\"" + w.text + "\"" : w.text);
    }
    return out;
}

/* What `t' reads, each once, left to right: `node->port' and `@control'. */
vector<thUseLeaf>
leavesOf (const Tokens &t)
{
    vector<thUseLeaf> out;
    const auto add = [&](const thUseLeaf &l) {
        for (const thUseLeaf &o : out)
            if (o.isChan == l.isChan && o.node == l.node && o.arg == l.arg)
                return;
        out.push_back(l);
    };

    for (size_t k = 0; k < t.size(); k++)
        if (isPunct(t[k], "@") && k + 1 < t.size() && t[k + 1].kind == thLexToken::WORD)
        {
            thUseLeaf l;

            l.isChan = true;
            l.node = t[k + 1].text;
            add(l);
            k++;
        }
        else if (t[k].kind == thLexToken::WORD && k + 2 < t.size() &&
                 isPunct(t[k + 1], "->") && t[k + 2].kind == thLexToken::WORD)
        {
            thUseLeaf l;

            l.node = t[k].text;
            l.arg = t[k + 2].text;
            add(l);
            k += 2;
        }
    return out;
}

thUseText
textOf (const Tokens &t)
{
    thUseText x;

    x.text = written(t);
    x.leaves = leavesOf(t);
    return x;
}

/* The library a template is from, "" for the file's own. */
string
libraryOf (const Template &t)
{
    const string &w = t.at.within;
    const size_t b = w.find("templates/"), e = w.find(".dspt");

    return b == string::npos || e == string::npos ? string() : w.substr(b + 10, e - b - 10);
}

/* Each library a file uses, and its text, in the order they are loaded. */
typedef vector<std::pair<string, string> > Texts;

/* Library `name''s text in `given', or NULL if it has none. */
const string *
givenText (const Texts *given, const string &name)
{
    if (given != NULL)
        for (const auto &t : *given)
            if (t.first == name)
                return &t.second;
    return NULL;
}

/* The libraries a library's templates may use: its own, and those its
   `use' lines name, read from `given' when it has the library. */
std::set<string>
namedBy (const string &lib, const Texts *given)
{
    std::set<string> out{ lib };
    string text, why;
    Tokens t;
    const string *g = givenText(given, lib);

    if (g != NULL)
        text = *g;
    if ((g != NULL || thTemplateLibrary(lib, text, why)) && thLexString(text, t))
        for (const string &n : thTemplateUses(t))
            out.insert(n);
    return out;
}

struct Use
{
    string name;
    const Template *t;
    thLexToken at;
    std::map<string, Tokens> binds;
    string within;
    string prefix;                  /* `knobs "o1"' */
    std::set<string> implied;       /* bound by the prefix, not by a line */
};

/* Shared, not copied: a cached read hands its templates to every expansion. */
typedef std::map<string, std::shared_ptr<const Template> > Templates;

/* A file's library templates, read. An editor expands its patch again at
   every edit, each time reading every template of the libraries it uses
   before its own: the same tokens read the same, so they are read once.
   The texts are part of the key too: what a library's template may use is
   named by its library's own `use' lines, which no token carries. */
struct LibraryRead
{
    Texts texts;
    Tokens tokens;      /* the templates' statements, as the file has them */
    Templates templates;
    vector<string> order;
    long used;          /* of the budget */
};

/* One entry for each list of libraries, so a library edited all session
   long holds one, not one per edit; and few lists, as a session opens few
   patches, emptied when there would be more. Expansion runs on more than
   one thread (an evolve's workers each parse their own candidates), so
   the map is locked and an entry, once in, never changes. */
#define TH_LIBRARY_READS 16

std::mutex readsLock;
std::map<string, std::shared_ptr<const LibraryRead> > reads;

class Expander
{
public:
    /* `shared' and `budget' are another's, when this one reads a template
       for it: its templates, not a copy, and what it may still write out. */
    Expander (const Tokens &in, string &why, thLexToken &bad,
              Templates *shared = NULL, long *budget = NULL)
        : in_(in), why_(why), bad_(bad), templates_(shared ? *shared : own_),
          budget_(budget ? *budget : ownBudget_) { }

    bool run (Tokens &out);

    const Templates &templates (void) const { return templates_; }
    const vector<string> &templateOrder (void) const { return templateOrder_; }

    std::map<string, thTemplateKnob> sources (void) const
    {
        std::map<string, thTemplateKnob> out;

        for (const auto &k : knobs_)
            for (const Source &s : k.second.from)
                for (const Origin &g : origins(s))
                {
                    thTemplateKnob o;

                    o.templ = g.templ;
                    o.param = g.param;
                    o.strings = g.strings;
                    o.implied = s.u->implied.count(s.param) > 0;
                    o.bound = s.u->binds.count(s.param) > 0 && !o.implied;
                    if (out.count(k.first) == 0)
                        out[k.first] = o;
                    out[k.first].from.push_back(o);
                }
        return out;
    }

    /* Each use, and each use inside one, as an editor draws them. */
    void records (vector<thUseBox> &out);
    long recordCount (void) const;     /* what records() would write */

    /* Each arg outside a use reading a use's port, as written. */
    const vector<thPortRead> &portReads (void) const { return reads_; }

    /* Each knob two or more uses share, and the uses. */
    std::map<string, vector<string> > shared (void) const;

    /* Each knob a use leaves unbound, and the template its declaration is
       first taken from. */
    std::map<string, string> knobs (void) const
    {
        std::map<string, string> out;

        for (const auto &k : knobs_)
            out[k.first] = origins(k.second.from[0])[0].templ;
        return out;
    }

    /* Read a template's body, as `run' reads a patch, for template
       `outer': its uses written out, and the flat body left in `out'. */
    /* The libraries the file names in its own `use' lines: a template
       of one it reaches only through another is not the file's to use. */
    void naming (const vector<string> &libraries)
    {
        naming(std::set<string>(libraries.begin(), libraries.end()), "this file");
    }

    void naming (const std::set<string> &libraries, const string &who)
    {
        named_.insert(libraries.begin(), libraries.end());
        naming_ = true;
        who_ = who;
    }

    /* The libraries the file's tokens came from (withLibraries), so
       their templates, read once, can be read again from a cache. */
    void from (const Texts &texts) { texts_ = &texts; }

    void inside (const string &outer, const std::set<string> &later)
    {
        outer_ = outer;
        later_ = later;
    }

private:
    const Tokens &in_;
    string &why_;
    thLexToken &bad_;

    Templates own_;
    long ownBudget_ = TH_TEMPLATE_TOKENS;
    Templates &templates_;
    long &budget_;      /* tokens every template written out may still take */
    long records_ = 0;  /* records of uses written out so far */
    std::map<string, Use> uses_;
    vector<thPortRead> reads_;
    vector<string> templateOrder_, useOrder_;

    /* The knobs uses leave to the patch, by name: each template that
       declares one, and the use whose expansion it goes before when the
       patch declares nothing of it. */
    /* A knob's declaration comes from each parameter it stands for, in
       the use that leaves it to the patch: renamed to the knob, a field
       given by a string parameter as that use gives the string. */
    struct Source
    {
        const Template *t;
        string param;
        const Use *u;
    };
    struct Knob
    {
        vector<Source> from;
        string firstUse;
    };

    /* Where a source's parameter is declared: its own template, or where
       a use inside that one left it to it. */
    static vector<Origin> origins (const Source &s)
    {
        const auto o = s.t->origins.find(s.param);

        if (o != s.t->origins.end())
            return o->second;

        Origin g{ s.t->name, s.param, {} };

        for (const Param &p : s.t->params)
            if (p.isString)
            {
                const auto b = s.u->binds.find(p.name);

                g.strings[p.name] = (b != s.u->binds.end() ? b->second[0]
                                                           : p.value[3]).text;
            }
        return vector<Origin>(1, g);
    }

    /* Reading a template's body, not a patch: the template's name, and
       every template the file defines, here or after. */
    string outer_;
    std::set<string> later_, named_;
    const Texts *texts_ = NULL;
    bool naming_ = false;
    string who_;

    Tokens declared (const Source &s, const Tokens &decl, const string &name) const;
    std::map<string, Knob> knobs_;
    std::map<string, vector<Range> > patchControls_;

    bool fail (const thLexToken &at, const string &what)
    {
        why_ = what;
        bad_ = at;
        return false;
    }

    /* Ports reading ports twice over double at each use: a short chain
       is past any graph's size. Checked as a port grows, since a port
       reading wide ports passes any memory before it is whole. */
    bool tooBig (const thLexToken &at, const std::pair<string, string> &port)
    {
        return fail(at, quote(port.first + "->" + port.second) + " written out "
                    "is more than 20000 tokens: ports read through ports, each "
                    "more than once; put the arithmetic in a node");
    }

    /* `t', of a template's body, as written out for `u': a library's
       token takes the use's place, and its own goes in `within'. */
    static thLexToken asWrittenFor (thLexToken t, const Use &u)
    {
        const string from = t.within;

        if (fromLibrary(t))
        {
            t.line = u.at.line;
            t.col = u.at.col;
            t.off = u.at.off;
            t.end = u.at.end;
        }
        t.within = from.empty() ? u.within : u.within + " (" + from + ")";
        return t;
    }

    bool readTemplate (size_t b, size_t e);
    void readsOfPorts (size_t b, size_t e);
    bool checkTemplate (const Template &t);
    bool readUse (size_t b, size_t open, const Template &t, const string &prefix);

    bool merged (const string &name, Tokens &out);

    bool rename (const Template &t, Range r, const Use &u,
                 vector<std::pair<string, string> > &stack, Tokens &out);
    bool resolve (const Tokens &t, const string &within,
                  vector<std::pair<string, string> > &stack, Tokens &out);
    void wrap (const Tokens &t, Tokens &out);
};

bool
Expander::readTemplate (size_t b, size_t e)
{
    if (b + 2 >= in_.size() || in_[b + 1].kind != thLexToken::WORD ||
        !isPunct(in_[b + 2], "{"))
        return fail(in_[b], "a template is `template NAME { ... };'");

    const thLexToken &name = in_[b + 1];

    if (templates_.count(name.text))
    {
        const thLexToken &first = templates_.at(name.text)->at;
        const string lib = libraryOf(*templates_.at(name.text));

        return fail(name, "template " + quote(name.text) + " is already defined, " +
                    (fromLibrary(first) ? "by " + first.within
                                        : "at line " + std::to_string(first.line)) +
                    (naming_ && !lib.empty() && !named_.count(lib)
                     ? ", which a library " + who_ + " uses loads" : string()));
    }

    Template t;
    const size_t close = closing(in_, b + 2);

    if (in_[close].kind == thLexToken::END)
        return fail(name, "template " + quote(name.text) + " does not close: its "
                    "`{' has no `}'");
    if (close + 1 >= in_.size() || !isPunct(in_[close + 1], ";"))
        return fail(in_[close], "a template ends with `};'");

    t.name = name.text;
    t.at = name;
    t.body.assign(in_.begin() + b + 3, in_.begin() + close);
    t.source = t.body;

    /* Uses inside it are written out here, as a patch's are, so the body
       is flat and a use of this template is any template's. */
    for (size_t s = 0; s < t.body.size(); s = statementEnd(t.body, s, t.body.size()))
        if (isWord(t.body[s], "node") && s + 3 < t.body.size() &&
            t.body[s + 2].kind == thLexToken::WORD && !isPunct(t.body[s + 3], "::"))
        {
            Tokens in(t.body), flat;
            thLexToken end = in_[close];

            end.kind = thLexToken::END;
            end.text.clear();
            in.push_back(end);

            Expander inner(in, why_, bad_, &templates_, &budget_);
            const string lib = libraryOf(t);

            inner.inside(t.name, later_);
            if (!lib.empty())
                inner.naming(namedBy(lib, texts_), "library " + quote(lib));
            else if (naming_)
                inner.naming(named_, who_);
            if (!inner.run(flat))
                return false;
            /* Each record of a use inside counts as a token: a template
               with no nodes writes out nothing, yet two uses of one at each
               level double the records kept. */
            budget_ -= (long)flat.size() + inner.recordCount();
            if (flat.size() > TH_TEMPLATE_TOKENS || budget_ < 0)
                return fail(name, "template " + quote(t.name) + " written out is "
                            "more than the " + std::to_string(TH_TEMPLATE_TOKENS) +
                            " tokens every template in a file may take in all: "
                            "templates used inside templates multiply at each "
                            "level");
            /* Each once: two uses of one template give one declaration,
               and a chain of such would double it at every link. */
            inner.records(t.uses);
            for (const auto &k : inner.knobs_)
                for (const Source &src : k.second.from)
                    for (const Origin &g : origins(src))
                    {
                        vector<Origin> &o = t.origins[k.first];

                        if (std::none_of(o.begin(), o.end(), [&](const Origin &h) {
                                return h.templ == g.templ && h.param == g.param &&
                                       h.strings == g.strings; }))
                            o.push_back(g);
                    }
            t.body = flat;
            break;
        }

    const Tokens &body = t.body;

    for (size_t s = 0; s < body.size();)
    {
        const size_t end = statementEnd(body, s, body.size());
        const thLexToken &head = body[s];

        if (!isPunct(body[end - 1], ";"))
            return fail(body[end - 1], "expected `;' after this, in template " +
                        quote(t.name));

        if (isPunct(head, "@") && s + 1 < end && body[s + 1].kind == thLexToken::WORD)
        {
            const string p = body[s + 1].text;
            const bool field = s + 2 < end && isPunct(body[s + 2], ".");
            const auto known = t.param.find(p);

            /* A use leaving it unbound would make it the patch's control,
               and the channel's own level takes that name's place. */
            if (p == "amp")
                return fail(body[s + 1], quote("@amp") + " is the channel's level, "
                            "not a template's parameter");

            if (field)
            {
                const string f = s + 3 < end && body[s + 3].kind == thLexToken::WORD
                               ? body[s + 3].text : string("field");

                if (!(s + 5 < end && body[s + 3].kind == thLexToken::WORD &&
                      isPunct(body[s + 4], "=")))
                    return fail(body[s + 1], "a parameter's field is `@" + p + "." + f +
                                " = value;'");
                if (known == t.param.end())
                    return fail(body[s + 1], quote("@" + p + "." + f) +
                                " comes before " + quote("@" + p));

                t.params[known->second].fields.push_back(
                    std::make_pair(body[s + 3].text,
                                   Tokens(body.begin() + s, body.begin() + end)));
            }
            else
            {
                if (known != t.param.end())
                    return fail(body[s + 1], quote("@" + p) + " is declared twice");

                Param q;

                q.name = p;
                q.hasDefault = s + 2 < end && isPunct(body[s + 2], "=");
                if (q.hasDefault)
                {
                    q.value.assign(body.begin() + s, body.begin() + end);
                    q.isString = end == s + 5 && body[s + 3].kind == thLexToken::STRING;
                    if (end <= s + 4)
                        return fail(body[s + 1], quote("@" + p) + " = nothing");
                    for (size_t k = s + 3; k < end; k++)
                        if (isPunct(body[k], "->") || isPunct(body[k], "@"))
                            return fail(body[k], "a parameter's default is a number, "
                                        "with its unit, or a string, as a control's "
                                        "is: " + quote("@" + p) + " reads something");
                }
                else if (!(s + 2 < end && isPunct(body[s + 2], ";")))
                    return fail(body[s + 1], "a parameter is `@" + p + ";' or `@" +
                                p + " = default;'");

                t.param[p] = t.params.size();
                t.params.push_back(q);
            }
        }
        else if (isWord(head, "node") && s + 2 < end)
        {
            const thLexToken &n = body[s + 1];
            const size_t k = s + 2;

            if (k >= end)
                return fail(n, "a node is `node NAME type::plugin { ... };'");

            if (isPunct(body[k], "{"))
                return fail(n, "a node with no plugin has no place in a template: "
                            "the io node is the patch's");
            if (reserved(arrayOf(n.text)))
                return fail(n, quote(arrayOf(n.text)) + " is a word of the language");
            if (!t.inner.insert(n.text).second)
                return fail(n, quote(n.text) + " is two nodes of template " +
                            quote(t.name));

            t.nodes.push_back(Range{ s, end });
        }
        else if ((isWord(head, "description") || isWord(head, "tags")) &&
                 s + 2 < end && body[s + 1].kind == thLexToken::STRING &&
                 isPunct(body[s + 2], ";"))
            (head.text == "tags" ? t.tags : t.description) = body[s + 1].text;
        else if (isWord(head, "port") && s + 5 < end &&
                 body[s + 1].kind == thLexToken::WORD && isPunct(body[s + 2], ".") &&
                 body[s + 3].kind == thLexToken::WORD && isPunct(body[s + 4], "="))
        {
            const string &f = body[s + 3].text;

            if (f != "units" && f != "min" && f != "max" && f != "description")
                return fail(body[s + 3], "a port's fields are units, min, max and "
                            "description, not " + quote(f));

            if (end <= s + 6)
                return fail(body[s + 3], "port " + quote(body[s + 1].text) + "." + f +
                            " = nothing");
            t.portFields[body[s + 1].text].push_back(
                std::make_pair(f, Tokens(body.begin() + s + 5, body.begin() + end - 1)));
            if (!t.fieldAt.count(body[s + 1].text))
                t.fieldAt[body[s + 1].text] = body[s + 1];
        }
        else if (isWord(head, "port") && s + 3 < end &&
                 body[s + 1].kind == thLexToken::WORD && isPunct(body[s + 2], "="))
        {
            if (t.ports.count(body[s + 1].text))
                return fail(body[s + 1], "template " + quote(t.name) +
                            " has two ports " + quote(body[s + 1].text));
            if (end - 1 == s + 3)
                return fail(body[s + 1], "port " + quote(body[s + 1].text) +
                            " reads nothing");

            t.ports[body[s + 1].text] = Range{ s + 3, end - 1 };
            t.portOrder.push_back(body[s + 1].text);
        }
        else
            return fail(head, "a template holds parameters, nodes, ports and "
                        "its description and tags");

        s = end;
    }

    for (const auto &f : t.portFields)
        if (!t.ports.count(f.first))
            return fail(t.fieldAt.at(f.first), "template " + quote(t.name) + " gives fields to " +
                        quote(f.first) + ", which is not one of its ports");

    if (!checkTemplate(t))
        return false;

    templateOrder_.push_back(t.name);
    templates_[templateOrder_.back()] = std::make_shared<const Template>(std::move(t));

    return true;
}

/* " (its parameters: a, b)" -- a model cannot see the library file a
   line points into, so the list is in the message. */
string
listOf (const char *what, const vector<string> &names)
{
    string out = string(" (its ") + what + ": ";

    for (size_t i = 0; i < names.size(); i++)
        out += (i ? ", " : "") + names[i];

    return names.empty() ? string(" (it has no ") + what + ")" : out + ")";
}

/* Alone, before any use: what it reads is its parameters and its nodes,
   and nothing it says depends on what it is bound to. */
bool
Expander::checkTemplate (const Template &t)
{
    const Tokens &body = t.body;
    vector<Range> reads(t.nodes);

    for (const auto &p : t.ports)
        reads.push_back(p.second);

    for (const Range &r : reads)
        for (size_t k = r.b; k < r.e; k++)
        {
            if (isPunct(body[k], "@") && k + 1 < r.e &&
                body[k + 1].kind == thLexToken::WORD)
            {
                const string &p = body[k + 1].text;

                if (!t.param.count(p))
                {
                    vector<string> all;

                    for (const Param &q : t.params)
                        all.push_back(q.name);
                    return fail(body[k + 1], quote("@" + p) + " is not a parameter "
                                "of template " + quote(t.name) + thNearest(p, all) +
                                listOf("parameters", all));
                }
                if (k + 2 < r.e && (isUnit(body[k + 2]) || isPunct(body[k + 2], "%")))
                    return fail(body[k + 2], "a unit after " + quote("@" + p) +
                                ": what it means would depend on what a use "
                                "binds; put the unit in the binding");
                if (t.params[t.param.at(p)].isString &&
                    (!(k > r.b && isPunct(body[k - 1], "=") && k + 2 < r.e &&
                       isPunct(body[k + 2], ";")) ||
                     std::any_of(t.ports.begin(), t.ports.end(), [&](const auto &q) {
                         return k >= q.second.b && k < q.second.e; })))
                    return fail(body[k], quote("@" + p) + " is a string, read only as "
                                "a whole value");
                k++;
                continue;
            }

            if (readsNode(body, k, r.b, r.e) && !t.inner.count(body[k].text))
            {
                const vector<string> inner(t.inner.begin(), t.inner.end());

                return fail(body[k], quote(body[k].text) + " is outside template " +
                            quote(t.name) + ", which sees only its parameters and "
                            "its own nodes" + thNearest(body[k].text, inner));
            }
        }

    for (const auto &pf : t.portFields)
        for (const auto &f : pf.second)
            for (const thLexToken &k : f.second)
                if (isPunct(k, "@"))
                    return fail(k, "a port's fields are constants");

    /* A field may be given by a string parameter, `@x.group = @op;', and
       only a field that takes a string. */
    for (const Param &q : t.params)
        for (const auto &f : q.fields)
        {
            const Tokens &v = f.second;

            for (size_t k = 5; k + 1 < v.size(); k++)
            {
                if (!isPunct(v[k], "@"))
                    continue;

                const auto x = t.param.find(v[k + 1].text);

                if (x == t.param.end() || !t.params[x->second].isString || v.size() != 8)
                    return fail(v[k], "a field is given by a string parameter, and " +
                                quote("@" + v[k + 1].text) + " is not one");
                if (f.first != "label" && f.first != "units" && f.first != "group" &&
                    f.first != "values")
                    return fail(v[k], "a string gives only a label, units, a group or "
                                "values, not " + quote("." + f.first));
            }
        }

    return true;
}

bool
Expander::readUse (size_t b, size_t open, const Template &t, const string &prefix)
{
    Use u;
    const size_t close = closing(in_, open);

    u.name = in_[b + 1].text;
    u.t = &t;
    u.at = in_[b + 1];
    u.within = "in " + quote(u.name) + ", a use of template " + quote(t.name);
    u.prefix = prefix;

    if (in_[close].kind == thLexToken::END || close + 1 >= in_.size() ||
        !isPunct(in_[close + 1], ";"))
        return fail(in_[close], "a use ends with `};'");

    for (size_t s = open + 1; s < close;)
    {
        const size_t end = statementEnd(in_, s, close);

        if (!isPunct(in_[end - 1], ";"))
            return fail(in_[end - 1], "expected `;' after this binding");

        if (in_[s].kind != thLexToken::WORD || s + 1 >= end ||
            !isPunct(in_[s + 1], "="))
            return fail(in_[s], "a use's lines bind its template's parameters: "
                        "`name = value;'");

        const string &p = in_[s].text;

        if (!t.param.count(p))
        {
            vector<string> all;

            for (const Param &q : t.params)
                all.push_back(q.name);
            return fail(in_[s], "template " + quote(t.name) + " has no parameter " +
                        quote(p) + thNearest(p, all) + listOf("parameters", all));
        }
        if (u.binds.count(p))
            return fail(in_[s], quote(u.name) + " binds " + quote(p) + " twice");

        const size_t last = end > s + 2 && isPunct(in_[end - 1], ";") ? end - 1 : end;
        Tokens v(in_.begin() + s + 2, in_.begin() + last);

        if (v.empty())
            return fail(in_[s], quote(u.name) + " binds " + quote(p) + " to nothing");

        const bool isString = t.params[t.param.at(p)].isString;

        if (isString && !(v.size() == 1 && v[0].kind == thLexToken::STRING))
            return fail(in_[s], quote(p) + " is a string: bind it to one");

        for (size_t k = 0; k < v.size(); k++)
        {
            if (v[k].kind == thLexToken::STRING && !isString)
                return fail(v[k], quote(p) + " takes a number, not a string");
            v[k].within = v[k].within.empty() ? u.within
                                              : u.within + " (" + v[k].within + ")";
        }

        u.binds[p] = v;
        s = end;
    }

    for (const Param &p : t.params)
        if (!p.hasDefault && !u.binds.count(p.name))
            return fail(u.at, quote(u.name) + " leaves " + quote(p.name) +
                        " unbound, and template " + quote(t.name) +
                        " gives it no default");

    /* `knobs "o1"': each knob the use leaves to the patch is `@o1NAME',
       as if bound so, and the template's knob under that name. */
    if (!prefix.empty())
        for (const Param &p : t.params)
            if (p.hasDefault && !p.isString && !u.binds.count(p.name))
            {
                thLexToken at = u.at, name = u.at;

                if (prefix + p.name == "amp")
                    return fail(in_[open - 1], "knobs " + quote(prefix) + " makes " +
                                quote("@amp") + ", the channel's level");

                /* Distinct prefixes can still spell one name: `a' + `bc' is
                   `ab' + `c'. A use's own knob is no other use's. */
                for (const auto &w : uses_)
                    for (const string &q : w.second.implied)
                        if (w.second.binds.at(q)[1].text == prefix + p.name)
                            return fail(in_[open - 1], "knobs " + quote(prefix) +
                                        " makes " + quote("@" + prefix + p.name) +
                                        ", which " + quote(w.first) + " makes too");
                at.kind = thLexToken::PUNCT;
                at.text = "@";
                name.text = prefix + p.name;
                at.within = name.within = u.within;
                u.binds[p.name] = Tokens{ at, name };
                u.implied.insert(p.name);
            }

    uses_[u.name] = u;
    useOrder_.push_back(u.name);

    return true;
}

/* In parentheses, so it binds as one factor wherever it stands; the
   grammar builds `(a->b)' and `(5 ms)' as it builds `a->b' and `5 ms'. */
void
Expander::wrap (const Tokens &t, Tokens &out)
{
    thLexToken open = t.front(), shut = t.back();

    open.kind = shut.kind = thLexToken::PUNCT;
    open.text = "(";
    shut.text = ")";
    open.end = open.off;
    shut.off = shut.end;
    out.push_back(open);
    out.insert(out.end(), t.begin(), t.end());
    out.push_back(shut);
}

/* `t' with every `USE->port' written out. */
bool
Expander::resolve (const Tokens &t, const string &within,
                   vector<std::pair<string, string> > &stack, Tokens &out)
{
    for (size_t k = 0; k < t.size(); k++)
    {
        const auto u = t[k].kind == thLexToken::WORD ? uses_.find(t[k].text)
                                                     : uses_.end();

        if (u == uses_.end() || !readsNode(t, k, 0, t.size()))
        {
            out.push_back(t[k]);
            if (!within.empty() && out.back().within.empty())
                out.back().within = within;
            continue;
        }

        if (k + 2 >= t.size() || t[k + 2].kind != thLexToken::WORD)
            return fail(t[k + 1], "a port is read as `" + t[k].text + "->name'");

        const string &port = t[k + 2].text;
        const Template &tm = *u->second.t;
        const auto p = tm.ports.find(port);

        if (p == tm.ports.end())
        {
            return fail(t[k + 2], "template " + quote(tm.name) + " has no port " +
                        quote(port) + thNearest(port, tm.portOrder) +
                        listOf("ports", tm.portOrder));
        }

        const auto here = std::make_pair(u->first, port);

        if (stack.size() >= 256)
            return fail(t[k], quote(t[k].text + "->" + port) + " is read through "
                        "a chain of more than 256 ports");

        for (const auto &s : stack)
            if (s == here)
                return fail(t[k], "a chain of ports that comes back to itself "
                            "through no node: " + quote(t[k].text + "->" + port));

        Tokens expr;

        stack.push_back(here);
        if (!rename(tm, p->second, u->second, stack, expr))
            return false;
        stack.pop_back();

        if (expr.size() > 20000)
            return tooBig(t[k], here);

        wrap(expr, out);
        if (!stack.empty() && out.size() > 20000)
            return tooBig(t[k], stack.back());

        /* Bounded as it grows, not once the statement is whole: one node
           reading a wide port many times would pass any memory first. */
        if (out.size() > TH_TEMPLATE_TOKENS)
            return fail(t[k], (outer_.empty() ? string("the patch")
                                              : "template " + quote(outer_)) +
                        " written out is more than " +
                        std::to_string(TH_TEMPLATE_TOKENS) + " tokens: ports read "
                        "many times are written out at every read");
        k += 2;
    }

    return true;
}

/* [r.b, r.e) of `t''s body written out for `u'. */
bool
Expander::rename (const Template &t, Range r, const Use &u,
                  vector<std::pair<string, string> > &stack, Tokens &out)
{
    const Tokens &body = t.body;

    for (size_t k = r.b; k < r.e; k++)
    {
        thLexToken tok = asWrittenFor(body[k], u);

        if (isPunct(tok, "@") && k + 1 < r.e && body[k + 1].kind == thLexToken::WORD)
        {
            const auto b = u.binds.find(body[k + 1].text);
            const auto pi = t.param.find(body[k + 1].text);

            /* A string, bound or left at its default, is written bare: the
               grammar takes one only so. */
            if (pi != t.param.end() && t.params[pi->second].isString)
            {
                thLexToken str = asWrittenFor(t.params[pi->second].value[3], u);

                if (b != u.binds.end())
                    str = b->second[0];
                str.off = tok.off;
                str.end = tok.end;
                str.line = tok.line;
                str.col = tok.col;
                str.within = tok.within;
                out.push_back(str);
                k++;
                continue;
            }

            if (b != u.binds.end())
            {
                Tokens v;

                if (!resolve(b->second, u.within, stack, v))
                    return false;

                wrap(v, out);
                if (!stack.empty() && out.size() > 20000)
                    return tooBig(tok, stack.back());
                if (out.size() > TH_TEMPLATE_TOKENS)
                    return fail(tok, (outer_.empty() ? string("the patch")
                                                     : "template " + quote(outer_)) +
                                " written out is more than " +
                                std::to_string(TH_TEMPLATE_TOKENS) + " tokens: a "
                                "parameter read many times is written out at every "
                                "read");
                k++;
                continue;
            }
        }

        const bool declared = k > r.b && isWord(body[k - 1], "node");

        if (tok.kind == thLexToken::WORD && t.inner.count(tok.text) &&
            (declared || readsNode(body, k, r.b, r.e)))
            tok.text = u.name + "." + tok.text;

        out.push_back(tok);
    }

    return true;
}

/* A line of a parameter's declaration as knob `name''s: `@ratio' spelled
   `@o1ratio', a field given by a string parameter that use's string. */
Tokens
Expander::declared (const Source &s, const Tokens &decl, const string &name) const
{
    Tokens out(decl);

    if (out.size() > 1)
        out[1].text = name;
    for (size_t k = 2; k + 1 < out.size(); k++)
    {
        const auto x = isPunct(out[k], "@") ? s.t->param.find(out[k + 1].text)
                                            : s.t->param.end();

        if (x == s.t->param.end() || !s.t->params[x->second].isString)
            continue;

        const auto b = s.u->binds.find(x->first);
        thLexToken str = b != s.u->binds.end() ? b->second[0]
                                               : s.t->params[x->second].value[3];

        str.off = out[k].off;
        str.end = out[k].end;
        str.line = out[k].line;
        str.col = out[k].col;
        str.within = out[k].within;
        out[k] = str;
        out.erase(out.begin() + k + 1);
    }
    return out;
}

/* A knob's one declaration: the patch's own lines and its templates',
   field by field, the patch's word final. */
bool
Expander::merged (const string &name, Tokens &out)
{
    const Knob &k = knobs_.at(name);
    const auto own = patchControls_.find(name);
    std::map<string, Tokens> patch;
    vector<string> patchOrder;
    Tokens patchValue;

    if (own != patchControls_.end())
        for (const Range &r : own->second)
        {
            Tokens s(in_.begin() + r.b, in_.begin() + r.e);

            if (s.size() > 3 && isPunct(s[2], "."))
            {
                if (!patch.count(s[3].text))
                    patchOrder.push_back(s[3].text);
                patch[s[3].text] = s;
            }
            else
                patchValue = s;
        }

    const auto same = [](const Tokens &a, const Tokens &b) {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); i++)
            if (a[i].kind != b[i].kind || a[i].text != b[i].text)
                return false;
        return true;
    };
    const auto differ = [&](const string &what, const Source &a, const Source &b) {
        return fail(uses_.at(k.firstUse).at, quote("@" + name) + " is declared "
                    "differently " +
                    (a.t == b.t ? "by uses " + quote(a.u->name) + " and " + quote(b.u->name) +
                                  " of template " + quote(a.t->name)
                                : "by templates " + quote(a.t->name) + " and " +
                                  quote(b.t->name)) +
                    " (" + what + ")" + (outer_.empty()
                    ? "; the patch's own " + quote("@" + name) + " lines would settle it"
                    : "; bind them to parameters of template " + quote(outer_)));
    };

    const auto param = [](const Source &s) -> const Param & {
        return s.t->params[s.t->param.at(s.param)];
    };

    /* The value. */
    const Tokens first = declared(k.from[0], param(k.from[0]).value, name);

    if (!patchValue.empty())
        out.insert(out.end(), patchValue.begin(), patchValue.end());
    else
    {
        for (const Source &s : k.from)
            if (!same(declared(s, param(s).value, name), first))
                return differ("its default", k.from[0], s);
        out.insert(out.end(), first.begin(), first.end());
    }

    /* Each field the templates give, in the first's order, then the
       patch's own. */
    std::set<string> done;

    for (const Source &s : k.from)
        for (const auto &f : param(s).fields)
        {
            /* A parameter's description is the template's docs, not a
               control field -- but a template's own parameter's, kept. */
            if ((f.first == "description" && outer_.empty()) ||
                !done.insert(f.first).second)
                continue;

            const auto mine = patch.find(f.first);

            if (mine != patch.end())
            {
                out.insert(out.end(), mine->second.begin(), mine->second.end());
                continue;
            }

            const Tokens given = declared(s, f.second, name);

            for (const Source &o : k.from)
                for (const auto &g : param(o).fields)
                    if (g.first == f.first && !same(declared(o, g.second, name), given))
                        return differ("its ." + f.first, s, o);

            out.insert(out.end(), given.begin(), given.end());
        }

    for (const string &f : patchOrder)
        if (!done.count(f))
            out.insert(out.end(), patch[f].begin(), patch[f].end());

    return true;
}

bool
Expander::run (Tokens &out)
{
    /* What each statement is, in order. */
    enum Kind { OTHER, TEMPLATE, USE, CONTROL };
    struct Statement { Kind kind; size_t b, e; string name; };
    vector<Statement> order;
    std::set<string> defined;
    std::map<string, thLexToken> names;
    vector<Range> library;      /* the libraries' templates, before the file's */

    for (size_t s = 0; s < in_.size() && in_[s].kind != thLexToken::END;
         s = statementEnd(in_, s, in_.size()))
        if (isWord(in_[s], "template") && s + 1 < in_.size())
        {
            defined.insert(in_[s + 1].text);
            if (texts_ != NULL && fromLibrary(in_[s + 1]))
                library.push_back(Range{ s, statementEnd(in_, s, in_.size()) });
        }
    if (outer_.empty())
        later_ = defined;

    string key;

    for (const auto &l : texts_ != NULL ? *texts_ : Texts())
        key += l.first + "\n";

    const auto same = [&](const LibraryRead &r) {
        size_t i = 0;

        for (const Range &g : library)
            for (size_t k = g.b; k < g.e; k++, i++)
                if (i >= r.tokens.size() || r.tokens[i].kind != in_[k].kind ||
                    r.tokens[i].text != in_[k].text || r.tokens[i].num != in_[k].num ||
                    r.tokens[i].line != in_[k].line || r.tokens[i].col != in_[k].col ||
                    r.tokens[i].off != in_[k].off || r.tokens[i].end != in_[k].end ||
                    r.tokens[i].within != in_[k].within)
                    return false;
        return i == r.tokens.size() && r.texts == *texts_;
    };
    std::shared_ptr<const LibraryRead> read;

    if (!library.empty())
    {
        std::lock_guard<std::mutex> hold(readsLock);
        const auto r = reads.find(key);

        if (r != reads.end())
            read = r->second;
    }
    const long budget = budget_;

    if (read && same(*read))
    {
        templates_ = read->templates;
        templateOrder_ = read->order;
        budget_ -= read->used;
    }
    else
        read.reset();

    for (size_t s = 0; s < in_.size() && in_[s].kind != thLexToken::END;)
    {
        const size_t e = statementEnd(in_, s, in_.size());
        Statement st{ OTHER, s, e, "" };

        if (isWord(in_[s], "template"))
        {
            if (!outer_.empty())
                return fail(in_[s], "a template is defined at the top level, not "
                            "inside template " + quote(outer_));
            if (!(read && s < library.back().e) && !readTemplate(s, e))
                return false;
            if (!read && !library.empty() && e == library.back().e)
            {
                std::shared_ptr<LibraryRead> r = std::make_shared<LibraryRead>();

                r->texts = *texts_;
                for (const Range &g : library)
                    r->tokens.insert(r->tokens.end(), in_.begin() + g.b, in_.begin() + g.e);
                r->templates = templates_;
                r->order = templateOrder_;
                r->used = budget - budget_;

                std::lock_guard<std::mutex> hold(readsLock);

                if (reads.size() >= TH_LIBRARY_READS && !reads.count(key))
                    reads.clear();
                reads[key] = r;
            }
            st.kind = TEMPLATE;
        }
        else if (isWord(in_[s], "node") && s + 2 < e &&
                 in_[s + 1].kind == thLexToken::WORD)
        {
            const thLexToken &n = in_[s + 1];
            const size_t k = s + 2;

            const bool use = k < e && k + 1 < e && in_[k].kind == thLexToken::WORD &&
                             (isPunct(in_[k + 1], "{") || isWord(in_[k + 1], "knobs"));

            if (reserved(arrayOf(n.text)))
                return fail(n, quote(arrayOf(n.text)) + " is a word of the language");
            if (names.count(n.text))
                return fail(n, quote(n.text) + " is already a node or a use");
            names[n.text] = n;

            if (use)
            {
                const string &tn = in_[k].text;

                if (tn == outer_)
                    return fail(in_[k], "template " + quote(tn) + " cannot use itself");
                if (naming_ && templates_.count(tn))
                {
                    const string lib = libraryOf(*templates_.at(tn));

                    if (!lib.empty() && !named_.count(lib))
                        return fail(in_[k], "template " + quote(tn) + " is in library " +
                                    quote(lib) + ", which " + who_ + " does not name: "
                                    "add `use \"" + lib + "\";'");
                }
                if (!templates_.count(tn))
                    return fail(in_[k], later_.count(tn)
                                ? "template " + quote(tn) + " is used before it is "
                                  "defined"
                                : "no template called " + quote(tn) +
                                  thNearest(tn, vector<string>(defined.begin(),
                                                               defined.end())));
                size_t open = k + 1;
                string prefix;

                if (isWord(in_[k + 1], "knobs"))
                {
                    if (!(k + 3 < e && in_[k + 2].kind == thLexToken::STRING &&
                          isPunct(in_[k + 3], "{")))
                        return fail(in_[k + 1], "a use's knobs are named as "
                                    "`knobs \"PREFIX\"'");
                    prefix = in_[k + 2].text;
                    if (prefix.empty() || !isalpha((unsigned char)prefix[0]) ||
                        prefix.find_first_not_of("abcdefghijklmnopqrstuvwxyz"
                                                 "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
                            string::npos)
                        return fail(in_[k + 2], "a knobs prefix is a letter, then letters, "
                                    "digits and `_', not " + quote(prefix));
                    for (const auto &other : uses_)
                        if (other.second.prefix == prefix)
                            return fail(in_[k + 2], quote(prefix) + " is the knobs "
                                        "prefix of " + quote(other.first) + " too");
                    open = k + 3;
                }
                if (!readUse(s, open, *templates_.at(tn), prefix))
                    return false;
                st.kind = USE;
                st.name = n.text;
            }
        }
        /* A declaration, `@p = ...' or `@p.f = ...'; `@p;' only reads it. */
        else if (isPunct(in_[s], "@") && s + 2 < e &&
                 in_[s + 1].kind == thLexToken::WORD &&
                 (isPunct(in_[s + 2], "=") || isPunct(in_[s + 2], ".")))
        {
            st.kind = CONTROL;
            st.name = in_[s + 1].text;
            patchControls_[st.name].push_back(Range{ s, e });
        }

        /* `template' and `port' mean one thing each, everywhere but a
           controller's device name, which is the hardware's -- and a
           template's own port lines, read here inside it. */
        if (st.kind != TEMPLATE && !isWord(in_[s], "controller") &&
            !(!outer_.empty() && isWord(in_[s], "port")))
            for (size_t k = s; k < e; k++)
                if (in_[k].kind == thLexToken::WORD && reserved(in_[k].text))
                    return fail(in_[k], quote(in_[k].text) + " is a word of the "
                                "language: a template's, or its port's");

        order.push_back(st);
        s = e;
    }

    for (const Statement &st : order)
        if (st.kind == OTHER && isWord(in_[st.b], "io") && st.b + 1 < st.e &&
            uses_.count(in_[st.b + 1].text))
            return fail(in_[st.b + 1], quote(in_[st.b + 1].text) + " is a use of a "
                        "template, not the io node");

    /* What a bare `@name' binding reads rather than declares: a control
       the patch gives a value line, or a knob another parameter already
       is, unbound or named by a prefix. */
    std::set<string> taken;

    for (const auto &c : patchControls_)
        for (const Range &r : c.second)
            if (!(r.e > r.b + 2 && isPunct(in_[r.b + 2], ".")))
                taken.insert(c.first);

    /* Inside a template, `@p;' is a parameter of its own, read by name. */
    for (const Statement &st : order)
        if (!outer_.empty() && st.kind == OTHER && st.e == st.b + 3 &&
            isPunct(in_[st.b], "@") && in_[st.b + 1].kind == thLexToken::WORD)
            taken.insert(in_[st.b + 1].text);
    for (const string &name : useOrder_)
    {
        const Use &u = uses_.at(name);

        for (const Param &p : u.t->params)
            if (p.hasDefault && !p.isString && !u.binds.count(p.name))
                taken.insert(p.name);
            else if (u.implied.count(p.name))
                taken.insert(u.binds.at(p.name)[1].text);
    }

    /* The knobs uses leave unbound, in use order. */
    for (const Statement &st : order)
    {
        if (st.kind != USE)
            continue;

        const Use &u = uses_.at(st.name);

        for (const Param &p : u.t->params)
        {
            if (!p.hasDefault || p.isString)
                continue;

            /* Left unbound, the knob is the parameter's name; bound to a
               bare `@name' a prefix gave, or the patch declares nothing
               of, it is that name. */
            string name = p.name;
            const auto b = u.binds.find(p.name);

            if (b != u.binds.end())
            {
                const Tokens &v = b->second;

                if (v.size() != 2 || !isPunct(v[0], "@") || v[1].kind != thLexToken::WORD)
                    continue;
                name = v[1].text;
                if (name == "amp" || (!u.implied.count(p.name) && taken.count(name)))
                    continue;
            }

            Knob &k = knobs_[name];

            if (k.firstUse.empty())
                k.firstUse = u.name;
            k.from.push_back(Source{ u.t, p.name, &u });

            Tokens probe;

            if (k.from.size() > 1)
            {
                Knob saved = k;

                k.firstUse = u.name;
                if (!merged(name, probe))
                    return false;
                k = saved;
            }
        }
    }

    /* A knob a use inside a template leaves to it keeps that use's
       template's declaration: the template's own lines for the name would
       make the knob two declarations, and the editor could not tell which
       a field is. */
    if (!outer_.empty())
        for (const Statement &st : order)
        {
            const bool bare = st.kind == OTHER && st.e == st.b + 3 &&
                              isPunct(in_[st.b], "@");
            const string name = st.kind == CONTROL ? st.name
                              : bare ? in_[st.b + 1].text : string();
            const auto k = knobs_.find(name);

            if (!name.empty() && k != knobs_.end())
                return fail(in_[st.b + 1], quote("@" + name) + " is left to template " +
                            quote(outer_) + " by " + quote(k->second.firstUse) +
                            ", declared as its template declares it; to declare "
                            "another, bind it there to a parameter of template " +
                            quote(outer_));
        }

    std::set<string> placed;
    vector<std::pair<string, string> > stack;

    /* Each binding and port written out once whether anything reads it or
       not, so a missing port or a chain back to itself is refused where it
       is written rather than only when first read. */
    for (const string &name : useOrder_)
    {
        const Use &u = uses_.at(name);
        string why;

        for (const auto &b : u.binds)
        {
            Tokens scratch;

            /* A string reads as itself, and only where a string is read. */
            if (b.second.size() == 1 && b.second[0].kind == thLexToken::STRING)
                continue;

            if (!resolve(b.second, u.within, stack, scratch))
                return false;
            if (!anExpression(scratch, why))
            {
                fail(b.second.front(), quote(b.first) + " is bound to what does not "
                     "read: " + why);
                bad_.within = u.within;
                return false;
            }
        }
        for (const string &p : u.t->portOrder)
        {
            Tokens scratch;

            stack.push_back(std::make_pair(name, p));
            if (!rename(*u.t, u.t->ports.at(p), u, stack, scratch))
                return false;
            stack.pop_back();
            if (!anExpression(scratch, why))
            {
                return fail(asWrittenFor(u.t->body[u.t->ports.at(p).b], u), "port " +
                            quote(p) + " does not read: " + why);
            }
        }
    }

    for (const Statement &st : order)
    {
        if (st.kind == TEMPLATE)
            continue;

        if (st.kind == CONTROL && knobs_.count(st.name))
        {
            if (placed.insert(st.name).second && !merged(st.name, out))
                return false;
            continue;
        }

        if (st.kind == USE)
        {
            const Use &u = uses_.at(st.name);

            for (const auto &k : knobs_)
                if (k.second.firstUse == u.name && !patchControls_.count(k.first) &&
                    placed.insert(k.first).second && !merged(k.first, out))
                    return false;

            for (const Range &r : u.t->nodes)
                if (!rename(*u.t, r, u, stack, out))
                    return false;
            /* Its record, and its uses' inside it, count as tokens too:
               uses of templates with no nodes write out nothing. */
            records_ += 1 + (long)u.t->uses.size();
            if ((long)out.size() + records_ > TH_TEMPLATE_TOKENS)
                return fail(u.at, (outer_.empty() ? string("the patch")
                                                  : "template " + quote(outer_)) +
                            " written out is more than " +
                            std::to_string(TH_TEMPLATE_TOKENS) + " tokens: "
                            "templates used inside templates multiply at each "
                            "level");
            continue;
        }

        if (outer_.empty())
            readsOfPorts(st.b, st.e);
        if (!resolve(Tokens(in_.begin() + st.b, in_.begin() + st.e), "", stack, out))
            return false;
        if (out.size() > TH_TEMPLATE_TOKENS)
            return fail(in_[st.b], (outer_.empty() ? string("the patch")
                                                   : "template " + quote(outer_)) +
                        " written out is more than " +
                        std::to_string(TH_TEMPLATE_TOKENS) + " tokens: ports read "
                        "many times are written out at every read");
    }

    if (outer_.empty())
        out.push_back(in_.back());

    return true;
}

/* The args of the node statement [b, e) that read a use's port, as the
   file writes them. */
void
Expander::readsOfPorts (size_t b, size_t e)
{
    size_t open = b;

    if (!isWord(in_[b], "node"))
        return;
    while (open < e && !isPunct(in_[open], "{"))
        open++;
    for (size_t s = open + 1; s + 2 < e;)
    {
        size_t end = s;
        int depth = 0;

        while (end < e && !(depth == 0 && (isPunct(in_[end], ";") || isPunct(in_[end], "}"))))
        {
            depth += isPunct(in_[end], "(") ? 1 : isPunct(in_[end], ")") ? -1 : 0;
            end++;
        }
        if (in_[s].kind == thLexToken::WORD && s + 2 < end && isPunct(in_[s + 1], "="))
        {
            const Tokens expr(in_.begin() + s + 2, in_.begin() + end);
            thPortRead r;

            r.node = in_[b + 1].text;
            r.arg = in_[s].text;
            r.reads = textOf(expr);
            /* The arg's last line is the one that counts. */
            reads_.erase(std::remove_if(reads_.begin(), reads_.end(), [&](const thPortRead &o) {
                             return o.node == r.node && o.arg == r.arg; }),
                         reads_.end());
            for (const thUseLeaf &l : r.reads.leaves)
                if (!l.isChan && uses_.count(l.node))
                {
                    reads_.push_back(r);
                    break;
                }
        }
        if (end >= e || isPunct(in_[end], "}"))
            break;
        s = end + 1;
    }
}

long
Expander::recordCount (void) const
{
    long n = 0;

    for (const string &name : useOrder_)
        n += 1 + (long)uses_.at(name).t->uses.size();

    return n;
}

void
Expander::records (vector<thUseBox> &out)
{
    vector<std::pair<string, string> > stack;

    for (const string &name : useOrder_)
    {
        const Use &u = uses_.at(name);
        const Template &t = *u.t;
        const Tokens &src = t.source;
        thUseBox box;

        box.name = u.name;
        box.templ = t.name;
        for (const Param &p : t.params)
        {
            thUseParam q;
            const auto bound = u.binds.find(p.name);

            q.name = p.name;
            q.isString = p.isString;
            q.hasDefault = p.hasDefault && !p.isString;
            if (u.implied.count(p.name))
                q.knob = bound->second[1].text;
            else if (bound != u.binds.end())
            {
                q.bound = true;
                q.binding = textOf(bound->second);
            }
            else if (p.hasDefault && !p.isString)
                q.knob = p.name;
            box.params.push_back(q);
        }

        /* Its ports and its own nodes as the template writes them. */
        for (size_t s = 0, e; s < src.size(); s = e)
        {
            e = statementEnd(src, s, src.size());
            if (isWord(src[s], "port") && s + 3 < e && src[s + 1].kind == thLexToken::WORD &&
                isPunct(src[s + 2], "="))
            {
                thUsePort port;
                Tokens w;

                port.name = src[s + 1].text;
                port.reads = textOf(Tokens(src.begin() + s + 3, src.begin() + e - 1));
                if (t.ports.count(port.name) && rename(t, t.ports.at(port.name), u, stack, w))
                {
                    while (w.size() >= 2 && isPunct(w.front(), "(") && isPunct(w.back(), ")"))
                        w = Tokens(w.begin() + 1, w.end() - 1);
                    if (w.size() == 3 && w[0].kind == thLexToken::WORD && isPunct(w[1], "->"))
                        port.wire = w[0].text + "->" + w[2].text;
                }
                box.ports.push_back(port);
            }
            else if (isWord(src[s], "node") && s + 5 < e && src[s + 1].kind == thLexToken::WORD &&
                     src[s + 2].kind == thLexToken::WORD && isPunct(src[s + 3], "::"))
            {
                thUseNode n;
                size_t k = s + 5;

                n.name = u.name + "." + src[s + 1].text;
                n.type = src[s + 2].text + "::" + src[s + 4].text;
                while (k < e && !isPunct(src[k], "{"))
                    k++;
                for (size_t a = k + 1; a + 2 < e;)
                {
                    size_t end = a;
                    int depth = 0;

                    while (end < e && !(depth == 0 && (isPunct(src[end], ";") ||
                                                       isPunct(src[end], "}"))))
                    {
                        depth += isPunct(src[end], "(") ? 1 : isPunct(src[end], ")") ? -1 : 0;
                        end++;
                    }
                    if (src[a].kind == thLexToken::WORD && a + 2 < end && isPunct(src[a + 1], "="))
                        n.args.push_back(std::make_pair(
                            src[a].text, textOf(Tokens(src.begin() + a + 2, src.begin() + end))));
                    if (end >= e || isPunct(src[end], "}"))
                        break;
                    a = end + 1;
                }
                box.nodes.push_back(n);
            }
        }
        for (const Range &r : t.nodes)
            box.made.push_back(u.name + "." + t.body[r.b + 1].text);
        out.push_back(box);

        /* The uses inside it, named within this one. */
        for (thUseBox in : t.uses)
        {
            in.name = u.name + "." + in.name;
            in.parent = in.parent.empty() ? u.name : u.name + "." + in.parent;
            for (string &m : in.made)
                m = u.name + "." + m;
            for (thUseNode &n : in.nodes)
                n.name = u.name + "." + n.name;
            for (thUsePort &p : in.ports)
                if (!p.wire.empty())
                    p.wire = u.name + "." + p.wire;
            out.push_back(in);
        }
    }
}

std::map<string, vector<string> >
Expander::shared (void) const
{
    std::map<string, vector<string> > out;

    for (const auto &k : knobs_)
    {
        vector<string> uses;

        for (const Source &s : k.second.from)
            if (std::find(uses.begin(), uses.end(), s.u->name) == uses.end())
                uses.push_back(s.u->name);
        if (uses.size() > 1)
            out[k.first] = uses;
    }

    return out;
}

string
spell (const Tokens &t)
{
    string out;

    /* A leading minus against its number: `-1', as written. */
    for (size_t i = 0; i < t.size(); i++)
        out += (i == 0 || (i == 1 && isPunct(t[0], "-")) ? "" : " ") +
               (t[i].kind == thLexToken::STRING ? "\"" + t[i].text + "\"" : t[i].text);

    return out;
}

/* A field's value as JSON: its string, or its text as written. */
string
json (const Tokens &t)
{
    string s = t.size() == 1 && t[0].kind == thLexToken::STRING ? t[0].text : spell(t);
    string out = "\"";

    for (char c : s)
        if (c == '"' || c == '\\')
            out += string("\\") + c;
        else if ((unsigned char)c < 0x20)
        {
            char hex[8];

            snprintf(hex, sizeof(hex), "\\u%04x", (unsigned char)c);
            out += hex;
        }
        else
            out += c;

    return out + "\"";
}

/* Each library a user or the shipped tree has, by name. */
vector<string>
libraryNames (void)
{
    namespace fs = std::filesystem;
    vector<string> names;
    std::error_code ec;

    for (const string &dir : { thUtil::findDataDir("dsp", "THINK_DSP_PATH", DSP_PATH),
                               thUtil::userDataDir().empty() ? string()
                               : (fs::path(thUtil::userDataDir()) / "dsp").string() })
    {
        if (dir.empty() || !fs::is_directory(fs::path(dir) / "templates", ec))
            continue;
        for (fs::directory_iterator f(fs::path(dir) / "templates", ec), end;
             !ec && f != end; f.increment(ec))
            if (f->path().extension() == ".dspt")
                names.push_back(f->path().stem().string());
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());

    return names;
}

string
where (const string &name, const thLexToken &t)
{
    return "templates/" + name + ".dspt " + std::to_string(t.line) + ":" +
           std::to_string(t.col);
}

/* Library `name''s `text', lexed, each token's own place in `within':
   false if it does not lex, its ERROR token saying why. Kept, as a patch's
   libraries are loaded again at every edit: one entry per name, so a
   library changed all session long holds one, and served only for the
   same text, so a library changed is lexed again. */
#define TH_LIBRARIES_LEXED 64

bool
lexed (const string &name, const string &text, std::shared_ptr<const Tokens> &out)
{
    static std::mutex lock;
    static std::map<string, std::pair<string, std::shared_ptr<const Tokens> > > kept;

    {
        std::lock_guard<std::mutex> hold(lock);
        const auto k = kept.find(name);

        if (k != kept.end() && k->second.first == text)
        {
            out = k->second.second;
            return true;
        }
    }

    std::shared_ptr<Tokens> t = std::make_shared<Tokens>();
    const bool ok = thLexString(text, *t);

    for (thLexToken &k : *t)
        k.within = where(name, k);
    out = t;
    if (ok)
    {
        std::lock_guard<std::mutex> hold(lock);

        if (kept.size() >= TH_LIBRARIES_LEXED && !kept.count(name))
            kept.clear();
        kept[name] = std::make_pair(text, out);
    }
    return ok;
}

/* Library `name', which `at' uses, onto `out' after every library it
   uses itself, each once: `loaded' holds those already out, `chain' the
   ones being loaded, so two using each other are refused. Each token at
   `at', its own place in `within'. Its text is `given''s for it, when
   `given' has it, so what is made is what a cache keys on. */
bool
loadLibrary (const string &name, const thLexToken &at, std::set<string> &loaded,
             vector<string> &chain, Tokens &out, Texts &texts, string &why,
             thLexToken &bad, const Texts *given)
{
    /* What is said of it, after the library that uses it, if one does. */
    const string parent = chain.empty() ? string() : chain.back();
    const auto fail = [&](const string &what) {
        why = (parent.empty() ? string() : "templates/" + parent + ".dspt, using " +
               quote(name) + ": ") + what;
        bad = at;
        return false;
    };

    if (std::find(chain.begin(), chain.end(), name) != chain.end())
    {
        string loop;

        for (const string &c : chain)
            loop += c + " uses ";
        return fail("libraries using each other: " + loop + name);
    }
    if (loaded.count(name))
        return true;

    string text, said;
    std::shared_ptr<const Tokens> lexedLib;

    const string *g = givenText(given, name);

    if (g != NULL)
        text = *g;
    else if (!thTemplateLibrary(name, text, said))
        return fail(said);

    const bool lexes = lexed(name, text, lexedLib);
    const Tokens &lib = *lexedLib;

    if (!lexes)
    {
        for (const thLexToken &t : lib)
            if (t.kind == thLexToken::ERROR)
                return fail(where(name, t) + ": " + t.text);
        return fail("templates/" + name + ".dspt does not read");
    }

    bool late = false;

    chain.push_back(name);
    for (size_t b = 0, e; b < lib.size() && lib[b].kind != thLexToken::END; b = e)
        if ((e = statementEnd(lib, b, lib.size())) == b || !isPunct(lib[e - 1], ";"))
            return fail(where(name, lib[b]) + ": a template in a library ends "
                        "with `};'");
        else if (isWord(lib[b], "use"))
        {
            if (e != b + 3 || lib[b + 1].kind != thLexToken::STRING)
                return fail(where(name, lib[b]) + ": a library is used as "
                            "`use \"name\";'");
            if (late)
                return fail(where(name, lib[b]) + ": `use' comes before the "
                            "library's templates");
            if (!loadLibrary(lib[b + 1].text, at, loaded, chain, out, texts, why, bad, given))
                return false;
        }
        else if (!isWord(lib[b], "template"))
            return fail(where(name, lib[b]) + ": a library holds templates only, "
                        "not " + quote(lib[b].text));
        else
            late = true;
    chain.pop_back();

    for (size_t b = 0, e; b < lib.size() && lib[b].kind != thLexToken::END; b = e)
    {
        e = statementEnd(lib, b, lib.size());
        if (isWord(lib[b], "use"))
            continue;
        for (size_t k = b; k < e; k++)
        {
            thLexToken t = lib[k];

            t.line = at.line;
            t.col = at.col;
            t.off = at.off;
            t.end = at.end;
            out.push_back(t);
        }
    }
    loaded.insert(name);
    texts.push_back(std::make_pair(name, text));

    return true;
}

/* `in' with each `use "NAME";' its library's templates, and theirs, each
   token at the `use' and its own place in `within', so every line said is
   the patch's. */
bool
withLibraries (const Tokens &in, Tokens &out, Texts &texts, string &why, thLexToken &bad,
               const Texts *given = NULL)
{
    std::set<string> used, loaded;
    bool late = false;
    const auto fail = [&](const thLexToken &at, const string &what) {
        why = what;
        bad = at;
        return false;
    };

    for (size_t s = 0; s < in.size() && in[s].kind != thLexToken::END;)
    {
        const size_t e = statementEnd(in, s, in.size());

        if (!isWord(in[s], "use"))
        {
            late = late || isWord(in[s], "template") || isWord(in[s], "node");
            out.insert(out.end(), in.begin() + s, in.begin() + e);
            s = e;
            continue;
        }

        if (e != s + 3 || in[s + 1].kind != thLexToken::STRING || !isPunct(in[s + 2], ";"))
            return fail(in[s], "a library is used as `use \"name\";'");
        if (late)
            return fail(in[s], "`use' comes before the file's templates and nodes");

        const string &name = in[s + 1].text;
        vector<string> chain;

        if (!used.insert(name).second)
            return fail(in[s + 1], "library " + quote(name) + " is used twice");
        if (!loadLibrary(name, in[s + 1], loaded, chain, out, texts, why, bad, given))
            return false;
        s = e;
    }
    out.push_back(in.empty() ? thLexToken() : in.back());

    return true;
}

} /* namespace */

bool
thTemplateLibrary (const string &name, string &text, string &why)
{
    string upper = name;

    std::transform(upper.begin(), upper.end(), upper.begin(), ::toupper);
    if (name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyz"
                                               "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                               "0123456789_") != string::npos)
    {
        why = "a library's name is letters, digits and `_', not " + quote(name);
        return false;
    }
    if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL" ||
        ((upper.compare(0, 3, "COM") == 0 || upper.compare(0, 3, "LPT") == 0) &&
         upper.size() == 4 && isdigit((unsigned char)upper[3])))
    {
        why = "a library's name is not a device's, as " + quote(name) + " is on Windows";
        return false;
    }

    const string file = "templates/" + name + ".dspt";
    const unsigned char *data = NULL;
    size_t size = 0;

    if (thUtil::findEmbeddedFile(file, data, size))
    {
        text.assign((const char *)data, size);
        return true;
    }

    const string path = thUtil::findDataFile(file, "dsp", "THINK_DSP_PATH", DSP_PATH);

    if (!path.empty() && thUtil::findGraphText(path, text))
        return true;
    std::error_code ec;

    /* A file in the user's dir is anyone's: no device, no pipe, nothing
       the size of no patch, counted as it is read. */
    if (!path.empty())
    {
        std::ifstream in(path, std::ios::binary);
        char block[65536];
        string all;

        if (!std::filesystem::is_regular_file(path, ec))
        {
            why = file + " is not a file";
            return false;
        }
        while (in.read(block, sizeof(block)) || in.gcount() > 0)
        {
            all.append(block, (size_t)in.gcount());
            if (all.size() > (1u << 20))
            {
                why = file + " is over 1 MB, the size of no library";
                return false;
            }
            if (in.eof())
                break;
        }
        if (in.bad() || !in.eof())
        {
            why = file + " could not be read";
            return false;
        }
        text = all;
        return true;
    }

    const vector<string> names = libraryNames();
    string list;

    for (size_t i = 0; i < names.size(); i++)
        list += (i ? ", " : "") + names[i];
    why = "no template library " + quote(name) + thNearest(name, names) +
          (names.empty() ? "; there are no libraries" : "; libraries: " + list);
    return false;
}

vector<string>
thTemplateUses (const Tokens &tokens)
{
    vector<string> out;

    for (size_t s = 0; s < tokens.size() && tokens[s].kind != thLexToken::END;
         s = statementEnd(tokens, s, tokens.size()))
        if (isWord(tokens[s], "use") && s + 1 < tokens.size() &&
            tokens[s + 1].kind == thLexToken::STRING)
            out.push_back(tokens[s + 1].text);

    return out;
}

/* thTemplateUsesAll, with each library's text. */
static bool
usesAll (const Tokens &tokens, Texts &out, string &why)
{
    std::set<string> seen;
    vector<string> todo = thTemplateUses(tokens);

    for (size_t i = 0; i < todo.size(); i++)
    {
        string text, said;
        std::shared_ptr<const Tokens> lib;

        if (!seen.insert(todo[i]).second)
            continue;
        if (!thTemplateLibrary(todo[i], text, said) || !lexed(todo[i], text, lib))
        {
            why = "library " + quote(todo[i]) + " does not read" +
                  (said.empty() ? string() : ": " + said);
            return false;
        }
        for (const string &n : thTemplateUses(*lib))
            todo.push_back(n);
        out.push_back(std::make_pair(todo[i], std::move(text)));
    }

    return true;
}

bool
thTemplateUsesAll (const Tokens &tokens, vector<string> &out, string &why)
{
    Texts texts;
    const bool read = usesAll(tokens, texts, why);

    out.clear();
    for (const auto &t : texts)
        out.push_back(t.first);
    return read;
}

/* What is made of a file, kept: an editor asks the same of one text several
   times over at each edit, as it checks it, parses it and draws it, and the
   same tokens and library texts make the same. A few kept, as one text is
   asked of between others; locked, as the library reads are. */
struct Made
{
    Tokens in;
    Texts texts;
    bool ok;
    string why;
    thLexToken bad;
};

#define TH_FILES_KEPT 4

static bool
sameTokens (const Tokens &a, const Tokens &b)
{
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](const thLexToken &x, const thLexToken &y) {
               return x.kind == y.kind && x.text == y.text && x.num == y.num &&
                      x.line == y.line && x.col == y.col && x.off == y.off &&
                      x.end == y.end && x.within == y.within; });
}

/* `make' of `tokens', or what it made of them before. A file whose
   libraries do not read is made anew and not kept: the reads say why. */
template <typename T>
static std::shared_ptr<const T>
kept (const Tokens &tokens, const std::function<void(T &)> &make)
{
    static std::mutex lock;
    static std::shared_ptr<const T> files[TH_FILES_KEPT];
    static size_t next = 0;
    std::shared_ptr<T> now = std::make_shared<T>();
    string unread;

    if (!usesAll(tokens, now->texts, unread))
    {
        make(*now);
        return now;
    }
    {
        std::lock_guard<std::mutex> hold(lock);

        for (const auto &f : files)
            if (f && f->texts == now->texts && sameTokens(f->in, tokens))
                return f;
    }
    now->in = tokens;
    make(*now);

    std::lock_guard<std::mutex> hold(lock);

    files[next++ % TH_FILES_KEPT] = now;
    return now;
}

struct Knobs : Made
{
    std::map<string, string> knobs;
    std::map<string, thTemplateKnob> sources;
    std::map<string, vector<string> > shared;
};

static std::shared_ptr<const Knobs>
knobsOf (const Tokens &tokens)
{
    return kept<Knobs>(tokens, [&](Knobs &k) {
        Tokens expanded, in;
        Texts texts;

        k.ok = false;
        if (!withLibraries(tokens, in, texts, k.why, k.bad, &k.texts) ||
            !thExpandArrays(in, k.why, k.bad))
            return;

        Expander x(in, k.why, k.bad);

        x.naming(thTemplateUses(tokens));
        x.from(texts);

        if (!x.run(expanded))
            return;
        k.knobs = x.knobs();
        k.sources = x.sources();
        k.shared = x.shared();
        k.ok = true;
    });
}

bool
thTemplateKnobs (const Tokens &tokens, std::map<string, string> &out)
{
    const std::shared_ptr<const Knobs> k = knobsOf(tokens);

    if (k->ok)
        out = k->knobs;
    return k->ok;
}

bool
thTemplateKnobSources (const Tokens &tokens, std::map<string, thTemplateKnob> &out)
{
    const std::shared_ptr<const Knobs> k = knobsOf(tokens);

    if (k->ok)
        out = k->sources;
    return k->ok;
}

bool
thTemplateSharedKnobs (const Tokens &tokens,
                       std::map<string, vector<string> > &out, string &why,
                       thLexToken &bad)
{
    const std::shared_ptr<const Knobs> k = knobsOf(tokens);

    if (!k->ok)
    {
        why = k->why;
        bad = k->bad;
        return false;
    }
    out = k->shared;
    return true;
}

bool
thTemplateCatalog (const Tokens &tokens, string &out, string &why, thLexToken &bad)
{
    Tokens expanded, in;

    Texts texts;

    if (!withLibraries(tokens, in, texts, why, bad) || !thExpandArrays(in, why, bad))
        return false;

    Expander x(in, why, bad);

    x.naming(thTemplateUses(tokens));
    x.from(texts);

    if (!x.run(expanded))
        return false;

    out = "{\n  \"templates\": [";

    bool first = true;

    const vector<string> named = thTemplateUses(tokens);

    for (const string &name : x.templateOrder())
    {
        const Template &t = *x.templates().at(name);
        Tokens d, g;

        /* One the file reaches only through another library is not its. */
        if (!libraryOf(t).empty() &&
            std::find(named.begin(), named.end(), libraryOf(t)) == named.end())
            continue;

        out += string(first ? "" : ",") + "\n    { \"name\": " + json(Tokens(1, t.at)) +
               ", \"line\": " + std::to_string(t.at.line);
        first = false;

        thLexToken text;

        text.kind = thLexToken::STRING;
        text.text = t.description;
        out += ", \"description\": " + json(Tokens(1, text));
        text.text = t.tags;
        out += ", \"tags\": " + json(Tokens(1, text));

        out += ",\n      \"parameters\": [";
        for (size_t i = 0; i < t.params.size(); i++)
        {
            const Param &p = t.params[i];

            out += string(i ? "," : "") + "\n        { \"name\": \"" + p.name + "\"";
            if (p.hasDefault)
                out += ", \"default\": " +
                       json(Tokens(p.value.begin() + 3, p.value.end() - 1));
            for (const auto &f : p.fields)
                out += ", \"" + f.first + "\": " +
                       json(Tokens(f.second.begin() + 5, f.second.end() - 1));
            out += " }";
        }
        out += " ],\n      \"ports\": [";

        bool firstPort = true;

        for (const string &portName : t.portOrder)
        {
            const Range &range = t.ports.at(portName);

            out += string(firstPort ? "" : ",") + "\n        { \"name\": \"" +
                   portName + "\", \"reads\": " +
                   json(Tokens(t.body.begin() + range.b, t.body.begin() + range.e));
            firstPort = false;

            const auto f = t.portFields.find(portName);

            if (f != t.portFields.end())
                for (const auto &field : f->second)
                    out += ", \"" + field.first + "\": " + json(field.second);
            out += " }";
        }
        out += " ] }";
    }

    out += " ],\n  \"shared\": {";
    first = true;
    for (const auto &k : x.shared())
    {
        out += string(first ? "" : ",") + " \"" + k.first + "\": [";
        for (size_t i = 0; i < k.second.size(); i++)
            out += string(i ? ", " : "") + "\"" + k.second[i] + "\"";
        out += "]";
        first = false;
    }
    out += " }\n}\n";

    return true;
}

bool
thExpandTemplates (Tokens &tokens, string &why, thLexToken &bad)
{
    thTemplateRecord unused;

    return thExpandTemplates(tokens, why, bad, unused);
}

struct Expanded : Made
{
    Tokens out;
    thTemplateRecord record;
};

static bool
expandOnce (Tokens &tokens, string &why, thLexToken &bad, thTemplateRecord &record,
            const Texts *given = NULL)
{
    const vector<string> names = thTemplateUses(tokens);

    Texts texts;

    /* Most files use no library: those are not copied. */
    if (std::any_of(tokens.begin(), tokens.end(),
                    [](const thLexToken &t) { return isWord(t, "use"); }))
    {
        Tokens in;

        if (!withLibraries(tokens, in, texts, why, bad, given))
            return false;
        tokens.swap(in);
    }

    bool any = false;

    for (size_t k = 0; k < tokens.size(); k++)
        any = any || isWord(tokens[k], "template");

    /* With no template, `port' has no place but a controller's name --
       an array's included, before it is written out `port[0]'. */
    if (!any)
        for (size_t k = 0; k < tokens.size(); k++)
            if (isWord(tokens[k], "port") && !(k > 0 && isWord(tokens[k - 1], "controller")))
            {
                why = "`port' is a word of the language: a template's port's";
                bad = tokens[k];
                return false;
            }

    if (!thExpandArrays(tokens, why, bad))
        return false;
    if (!any)
        return true;

    Tokens out;
    Expander x(tokens, why, bad);

    x.naming(names);
    x.from(texts);

    if (!x.run(out))
        return false;

    tokens.swap(out);
    record.uses.clear();
    x.records(record.uses);
    record.reads = x.portReads();

    return true;
}

bool
thExpandTemplates (Tokens &tokens, string &why, thLexToken &bad,
                   thTemplateRecord &record)
{
    /* A file with no template is cheaper expanded than kept. */
    if (std::none_of(tokens.begin(), tokens.end(), [](const thLexToken &t) {
            return isWord(t, "use") || isWord(t, "template"); }))
        return expandOnce(tokens, why, bad, record);

    const std::shared_ptr<const Expanded> was =
        kept<Expanded>(tokens, [&](Expanded &e) {
            e.out = tokens;
            e.ok = expandOnce(e.out, e.why, e.bad, e.record, &e.texts);
        });

    tokens = was->out;
    if (!was->ok)
    {
        why = was->why;
        bad = was->bad;
        return false;
    }
    record = was->record;
    return true;
}
