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

#ifndef TH_TEMPLATES_H
#define TH_TEMPLATES_H 1

#include <map>
#include <string>
#include <vector>

#include "thExport.h"
#include "thLexer.h"

/* Templates, written out before the grammar sees them, as arrays are.
 *
 *   template voice {
 *       @note;                      a parameter a use must bind
 *       @attack = 5 ms;             one with a default: left unbound, a knob
 *       @attack.label = "Attack";
 *       node env env::adsr { a = @attack; trigger = @note; };
 *       port play = env->play;      what a use shows outside
 *   };
 *   node v voice { note = ionode->trigger; };
 *   node ionode { play = v->play; };
 *
 * A use's nodes are the template's, named `v.env', which no source token
 * spells, with each `@p' the use's binding, in parentheses, or, left
 * unbound, the patch's control `@p', its fields the
 * template's and the patch's own lines merged, the patch's word final.
 * `v->play' anywhere is the port's expression written out the same way.
 * Every token written out for a use carries the use in `within'.
 *
 * A `use "NAME";' line is its library's templates (thTemplateLibrary),
 * as if written there; their tokens stand at the line using them, their
 * own place in the library in `within'.
 *
 * The arrays are written out first (thExpandArrays), in the libraries'
 * templates too. Done to the token stream for the reason arrays are:
 * units, expressions and folds then see ordinary nodes. False, with `why'
 * and `bad' set, for a template, a use or an array that is not well
 * formed. */
THINK_API bool thExpandTemplates (std::vector<thLexToken> &tokens,
                                  std::string &why, thLexToken &bad);

/* What a use of a template was, kept after it is written out, as an
 * expression's thExprBox is: an editor draws the use as one box
 * (NodeGraph), and opens it onto its template's own nodes.
 *
 * A leaf is what a text reads: `node->port' or `@control'. */
struct thUseLeaf
{
    bool isChan = false;
    std::string node, arg;
};

/* A piece of text, as written, and what it reads. */
struct thUseText
{
    std::string text;
    std::vector<thUseLeaf> leaves;
};

struct thUseParam
{
    std::string name;
    bool isString = false;
    bool bound = false;     /* by a line of the use, not left to a knob */
    bool hasDefault = false;    /* numeric, with a template default to give it back to */
    thUseText binding;      /* bound: the line's value, as the use writes it */
    std::string knob;       /* unbound and numeric: the knob, `vibrato' or
                               `o1ratio' under a prefix */
};

struct thUsePort
{
    std::string name;
    thUseText reads;        /* the port's text, as the template writes it */
    std::string wire;       /* a plain wire, the node and port written out --
                               `player.mix->out' -- or "" */
};

/* One of a use's own nodes, as its template writes it: named as written
   out (`player.lips'), each arg's text the template's. */
struct thUseNode
{
    std::string name, type;
    std::vector<std::pair<std::string, thUseText> > args;
};

struct thUseBox
{
    std::string name;       /* `player', or `player.wind' inside it */
    std::string templ;
    std::string parent;     /* "" for the patch's own use */
    std::vector<thUseParam> params;     /* in the template's order */
    std::vector<thUsePort> ports;
    std::vector<thUseNode> nodes;       /* its own, not its uses' */
    std::vector<std::string> made;      /* every node written out for it */
};

/* An arg outside any use reading a use's port, as written: the expanded
   graph has the port's text in its place. */
struct thPortRead
{
    std::string node, arg;
    thUseText reads;
};

struct thTemplateRecord
{
    std::vector<thUseBox> uses;         /* each level's, the patch's first */
    std::vector<thPortRead> reads;
};

/* thExpandTemplates, and what it wrote out, in `record'. */
THINK_API bool thExpandTemplates (std::vector<thLexToken> &tokens,
                                  std::string &why, thLexToken &bad,
                                  thTemplateRecord &record);

/* What `use "NAME";' reads: templates/NAME.dspt, embedded in a plugin or
 * found as samples are (thUtil::findDataFile): a host's registered text
 * first, THINK_DSP_PATH and the working directory (a developer's
 * overrides) before the shipped tree, the user's data dir last, so a file
 * there cannot replace a shipped name. False, with `why', for a name that
 * is not letters, digits and `_', a file over 1 MB, or none (naming the
 * nearest and the libraries there are). */
THINK_API bool thTemplateLibrary (const std::string &name, std::string &text,
                                  std::string &why);

/* The libraries a file's `use' lines name, in order. */
THINK_API std::vector<std::string> thTemplateUses (const std::vector<thLexToken> &tokens);

/* Every library `tokens' uses, and every one those use, each once; false,
   with `why', if one cannot be read. */
THINK_API bool thTemplateUsesAll (const std::vector<thLexToken> &tokens,
                                  std::vector<std::string> &out, std::string &why);

/* What a file's templates say of themselves, as JSON, for whoever finds
 * and uses a template as it does a node: each one's description and tags,
 * its parameters with defaults and fields, its ports with what each reads
 * and its fields; and each knob two or more uses share, with the uses. */
THINK_API bool thTemplateCatalog (const std::vector<thLexToken> &tokens,
                                  std::string &out, std::string &why,
                                  thLexToken &bad);

/* The knobs a file's uses leave unbound, which are the patch's controls,
 * each with the template whose declaration it takes; false if the file
 * does not expand. */
THINK_API bool thTemplateKnobs (const std::vector<thLexToken> &tokens,
                                std::map<std::string, std::string> &out);

/* Each knob two or more uses leave unbound, and so share, with the uses;
 * false, with `why' and `bad', if the file does not expand. */
/* Where a knob's declaration comes from: its template, the parameter it
 * stands for (`ratio' for a use's `@o1ratio'), and the strings that use
 * gives the template's string parameters, which a field may be given by. */
struct thTemplateKnob
{
    std::string templ, param;
    std::map<std::string, std::string> strings;
    bool implied = false;   /* named by a use's `knobs' prefix */
    bool bound = false;     /* named by a line of the use: `level = @louder;' */
    std::vector<thTemplateKnob> from;  /* every parameter, in all uses, it stands
                                          for; the first is the fields above */
};

THINK_API bool thTemplateKnobSources (const std::vector<thLexToken> &tokens,
                                      std::map<std::string, thTemplateKnob> &out);

THINK_API bool thTemplateSharedKnobs (const std::vector<thLexToken> &tokens,
                                      std::map<std::string, std::vector<std::string> > &out,
                                      std::string &why, thLexToken &bad);

#endif /* TH_TEMPLATES_H */
