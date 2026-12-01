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

#include <stdio.h>
#include <stdlib.h>

#include <cmath>

#include "think.h"

#include "DspCategories.h"
#include "NodeEdit.h"
#include "NodeGraph.h"
#include "NodePanel.h"

/* Not words, so never a parameter's name. */
static const char *const NAME_ROW = "#name";
static const char *const EXPR_ROW = "#expr";

/* The header's fields, as the panel lists them. */
static const char *const FIELDS[][2] = {
    { "name", "Name" }, { "author", "Author" }, { "category", "Category" },
    { "description", "Description" }
};

NodePanel::NodePanel (void)
    : graph_(NULL), box_(-1)
{
}

void NodePanel::setBox (const NodeGraph *graph, int box)
{
    graph_ = graph;
    box_ = box;
}

static const NodeGraph::Box *boxOf (const NodeGraph *graph, int box)
{
    if (graph == NULL || box < 0 || box >= (int)graph->boxes().size())
        return NULL;

    return &graph->boxes()[(size_t)box];
}

/* True for a parameter a person may type a number into: a value of its own,
   not written by the plugin, and one the file actually gives. */
static bool offered (const NodeGraph::Param &p)
{
    return p.kind == NodeGraph::Param::VALUE && !p.isOutput && p.hasValue;
}

/* A use's toggle for `param': set here, or its template's. */
static const char HERE[] = ".here";

bool NodePanel::settable (const NodeGraph *graph, int box)
{
    const NodeGraph::Box *b = boxOf(graph, box);

    if (b == NULL || graph->inside())
        return false;

    for (size_t i = 0; i < b->params.size(); i++)
        if (offered(b->params[i]))
            return true;

    return false;
}

/* A plain number, spelled the way the file does.
 *
 * `%g' and not the panel's own spelling: what is shown here is what a
 * .dsp holds, and the number goes back into one. A value written 0.5
 * should read 0.5 and not 0.5000. */
static string plainly (double v)
{
    char buf[64];

    snprintf(buf, sizeof buf, "%g", v);

    return buf;
}

/* What the tooltip says, in increasing order of how much it is worth
 * reading, with the last one present winning.
 *
 * The arg's own name is a fallback for when the caption is a label that
 * hides it -- the shell supplies that one, since an empty desc falls back to
 * the row's id. The plugin's description is what the plugin author wrote
 * about that arg; the .dsp's own comment beats it, because it is about this
 * patch rather than about the plugin in general, and whoever wrote it was
 * looking at this node when they did.
 *
 * Then what the plugin says the arg is defined over, which is not the row's
 * lo and hi: those are a control's travel and a node arg has none. It is the
 * only thing that tells filt::moog's cutoff (0 to 1, a fraction of the rate)
 * from filt::res2pole2's (hertz). */
static string describe (const NodeGraph::Param &p, const string &why)
{
    string desc = p.desc;

    if (!p.comment.empty())
        desc = p.comment;

    if (!why.empty())
        desc = desc.empty() ? why : desc + "  " + why;

    if (p.hasRange)
    {
        char span[80];

        snprintf(span, sizeof span, "%g to %g", p.rangeMin, p.rangeMax);

        desc = desc.empty() ? span : desc + "  (" + span + ")";
    }

    return desc;
}

static bool exprParam (const NodeGraph::Box *b, const string &arg)
{
    for (const NodeGraph::Param &p : b->params)
        if (p.name == arg)
            return p.isExpr;

    return false;
}

static thPanelRow rowFor (const NodeGraph::Param &p)
{
    thPanelRow row;

    row.id = p.name;
    row.label = p.label.empty() ? p.name : p.label;
    row.units = p.units;
    row.value = p.value;

    if (p.isOutput && p.kind == NodeGraph::Param::VALUE)
    {
        /* Shown as a number, and not offered: the plugin writes it on every
           window. Before anything has been rendered it reads 0, which is
           honest rather than interesting. */
        row.kind = thPanelRow::READONLY;
        row.editable = false;
        row.text = p.hasValue ? plainly(p.value) : string();
        row.desc = describe(p, "An output of this node. The plugin writes "
                               "it.");

        return row;
    }

    if (p.kind != NodeGraph::Param::VALUE)
    {
        row.kind = thPanelRow::READONLY;
        row.editable = false;
        row.text = p.source;

        switch (p.kind)
        {
            case NodeGraph::Param::POINTER:
                row.desc = describe(p, "Driven by another node. Change the "
                                       "wire, not the value.");
                break;

            /* Not the same thing as a channel arg, and saying so matters: a
               note arg is per-note -- velocity, the note number -- and
               changing the channel would not touch it. */
            case NodeGraph::Param::NOTE:
                row.desc = describe(p, "Comes from the note being played.");
                break;

            /* A name, not a number, so there is nothing here a slider or a
               controller could do. `source' already carries it with its
               quotes on, which is what the file says. */
            case NodeGraph::Param::TEXT:
                row.desc = describe(p, "A name the plugin resolves. Edit it "
                                       "in the file.");
                break;

            /* In most DSPs every setting worth touching is a chanarg, so
               showing only "@cutoff" would be a list of names with no
               numbers in it. Editing one means rewriting the channel block
               rather than this node -- and that is the channel's own panel,
               which is a different panel over a different thing. */
            default:
                /* Bare: `source' is the spelling and carries its `@',
                   which stays in the text below; this is the name a lookup
                   would use. */
                row.knob = p.source.compare(0, 1, "@") == 0
                    ? p.source.substr(1) : p.source;
                row.desc = describe(p, "Comes from a channel parameter.");

                if (p.hasValue)
                    row.text = p.source + " = " + plainly(p.value);
                break;
        }

        return row;
    }

    /* A plain number the file gives, and the only kind anyone may type
       into. */
    row.desc = describe(p, "");
    row.editable = p.hasValue;

    /* A range the .dsp never gave would make a box that clamps to zero, so
       fall back to something wide enough to be no constraint. The value has
       to fit regardless of what the .dsp claimed -- some files set one
       outside their own declared range. */
    row.lo = p.min;
    row.hi = p.max;

    if (row.lo == 0 && row.hi == 0)
    {
        row.lo = -100000;
        row.hi = 100000;
    }

    /* A parameter the plugin reads as a whole number steps by one and takes
       no decimals. `waveform' is `switch ((int)x)': a box offering 3.4
       offers a triangle spelled in a way that suggests it is not one. */
    const bool whole = (p.step == 1);

    for (size_t i = 0; i < p.valueNames.size(); i++)
        if (!p.valueNames[i].empty())
            row.choices.push_back(make_pair(p.valueNames[i], (int)i));

    if (whole && !row.choices.empty())
    {
        /* Where every value has a name, the travel is the list and not
           whatever the .dsp declared. Shipped patches used to say
           `.max = 5.1' for six waveforms -- padding for a slider that could
           not otherwise reach the last one -- and honouring that would
           offer a seventh position that does nothing. */
        row.kind = thPanelRow::CHOICE;
        row.lo = row.choices.front().second;
        row.hi = row.choices.back().second;
        row.step = 1;
        row.decimals = 0;
        row.valueChars = thPanelValueChars(row.hi, 0);

        const int at = thPanelChoiceIndex(row.choices, row.value);

        row.text = (at < 0) ? string() : row.choices[at].first;

        return row;
    }

    if (row.value < row.lo) row.lo = row.value;
    if (row.value > row.hi) row.hi = row.value;

    /* A number box and no slider. A node arg's min and max are not a
       control's travel -- most args have none and get the fallback above --
       so a slider would be a handle sweeping a range nobody declared. */
    row.kind = thPanelRow::NUMBER;
    row.decimals = whole ? 0 : 4;
    row.step = pow(10.0, -row.decimals);
    row.valueChars = thPanelValueChars(row.hi, row.decimals);
    row.text = plainly(row.value);

    return row;
}

/* `node'.`arg' as the file writes it, where it is arithmetic the text can
   have replaced. */
bool NodePanel::written (const string &node, const string &arg,
                         string &out) const
{
    return text_ != NULL &&
           NodeEdit::Text::expression(*text_, node, arg, out);
}

static thPanelRow textRow (const string &id, const string &label,
                           const string &text)
{
    thPanelRow r;

    r.id = id;
    r.label = label;
    r.kind = thPanelRow::TEXT;
    r.editable = true;
    r.text = text;

    return r;
}

NodePanel::Header NodePanel::headerOf (const thSynthTree *tree)
{
    Header h;

    if (tree == NULL)
        return h;

    const thArg *author = tree->getChanArg("author");

    h.name = tree->name();
    h.author = author != NULL ? author->comment() : string();
    h.description = tree->desc();
    h.category = tree->category();

    return h;
}

bool NodePanel::build (thPanel &out) const
{
    out = thPanel();
    out.kind = thPanel::NODE_VALUE;
    out.a = box_;

    const NodeGraph::Box *b = boxOf(graph_, box_);
    thPanelBuilder build;

    /* With nothing selected, the patch itself: what the patch selector
       shows of it. */
    if (b == NULL)
    {
        if (header_ == NULL || box_ >= 0)
            return false;

        const string *values[] = { &header_->name, &header_->author,
                                   &header_->category, &header_->description };

        out.title = "This patch";
        out.subtitle = "Click a node to see its parameters.";

        for (int i = 0; i < 4; i++)
        {
            thPanelRow r = textRow(FIELDS[i][0], FIELDS[i][1], *values[i]);

            if (i == 2)
                for (int c = 0; thDspCategories[c] != NULL; c++)
                    r.suggestions.push_back(thDspCategories[c]);

            build.add(r, "", "");
        }

        build.finish(out);
        return true;
    }

    /* Which node, and what it is: a panel over one box of thirty has to say
       which one, and the plugin's spelling is how a reader knows what the
       rows mean. */
    out.title = b->name;
    out.subtitle = b->plugin;

    string text;

    /* A probe and an expression have no name of their own in the text. */
    if (text_ != NULL && !b->isProbe && !b->isExpr)
    {
        build.add(textRow(NAME_ROW, "Name", b->isControl ? b->ctlArg : b->name), "", "");
    }

    /* The arithmetic an arg is written as, in the file's own spelling:
       the box's rendering folds constants, and entering it untouched would
       write the fold over the author's. A line an array or the io node's
       `[]' shares is only shown. */
    if (b->isExpr)
    {
        thPanelRow r = textRow(EXPR_ROW, "Expression", b->exprText);

        if (!written(b->exprNode, b->exprArg, text))
        {
            r.kind = thPanelRow::READONLY;
            r.editable = false;
        }
        else
            r.text = text;

        out.subtitle = "An arg written as arithmetic";
        build.add(r, "", "");
    }

    /* What the plugin writes apart from what it is given: the outputs
       after the inputs rather than among them in the order of their names,
       and under a heading of their own when there is more than one. */
    for (int outputs = 0; outputs < 2; outputs++)
        for (size_t i = 0; i < b->params.size(); i++)
        {
            if (b->params[i].isOutput != (outputs == 1))
                continue;

            const NodeGraph::Param &p = b->params[i];
            thPanelRow r = rowFor(p);

            if (p.isExpr && written(b->name, p.name, text))
            {
                r.kind = thPanelRow::TEXT;
                r.editable = true;
                r.text = text;
            }
            if (p.knob)
                r.desc = describe(p, "Its template's knob, left unbound: "
                                     "set it on its strip, or set it here.");
            if (b->isUse && p.kind == NodeGraph::Param::VALUE && !p.hasValue)
            {
                r.kind = thPanelRow::READONLY;
                r.editable = false;
                r.text = p.source;
            }

            build.add(r, outputs ? "Outputs" : "", "");

            if (!b->isUse || !p.defaulted || text_ == NULL)
                continue;

            thPanelRow here;

            here.id = p.name + HERE;
            here.label = r.label + " set here";
            here.kind = thPanelRow::TOGGLE;
            here.editable = true;
            here.value = p.knob ? 0 : 1;
            here.desc = "On, this use's own; off, its template's default "
                        "and knob.";
            build.add(here, "", "");
        }

    build.finish(out);

    /* Inside a use, looking: shown, not offered. */
    if (graph_->inside())
        for (thPanelRow &r : out.rows)
            r.editable = false;

    return !out.rows.empty();
}

thPanelResult NodePanel::propose (const string &row, const string &valueText,
                                  thPanelEdit &out) const
{
    out = thPanelEdit();
    out.kind = thPanelEdit::NODE_VALUE;
    out.row = row;
    out.valueText = valueText;
    out.a = box_;

    const NodeGraph::Box *b = boxOf(graph_, box_);
    string text;

    /* Text typed back as it stands is allowed and nothing to do. */
    const auto against = [&] (const string &now)
    {
        return valueText == now ? thPanelResult::echo() : thPanelResult();
    };

    if (b == NULL)
    {
        const string *values[] = { NULL, NULL, NULL, NULL };

        if (header_ != NULL)
        {
            values[0] = &header_->name;
            values[1] = &header_->author;
            values[2] = &header_->category;
            values[3] = &header_->description;
        }

        for (int i = 0; header_ != NULL && box_ < 0 && i < 4; i++)
            if (row == FIELDS[i][0])
            {
                out.kind = thPanelEdit::NODE_INFO;
                return against(*values[i]);
            }

        return thPanelResult::refuse("no such node");
    }

    if (graph_->inside())
        return thPanelResult::refuse("inside a use, nothing is edited");

    if (row == NAME_ROW)
    {
        if (text_ == NULL || b->isProbe || b->isExpr)
            return thPanelResult::refuse("no name to change here");

        out.kind = thPanelEdit::NODE_RENAME;
        return against(b->isControl ? b->ctlArg : b->name);
    }

    /* An expression's box speaks for its arg. */
    const bool own = row == EXPR_ROW && b->isExpr;
    const string node = own ? b->exprNode : b->name;
    const string arg = own ? b->exprArg : row;

    if ((own || exprParam(b, row)) && written(node, arg, text))
    {
        out.kind = thPanelEdit::NODE_EXPRESSION;
        out.node = node;
        out.row = arg;
        return against(text);
    }

    if (row == EXPR_ROW)
        return thPanelResult::refuse("that arithmetic is edited in the text");

    const size_t cut = row.size() - (sizeof HERE - 1);

    if (b->isUse && row.size() > sizeof HERE - 1 && row.compare(cut, string::npos, HERE) == 0)
    {
        for (const NodeGraph::Param &p : b->params)
            if (p.name == row.substr(0, cut) && p.defaulted && text_ != NULL &&
                (valueText == "0" || valueText == "1"))
            {
                out.kind = thPanelEdit::NODE_BIND;
                out.node = b->name;
                out.row = p.name;
                out.value = valueText == "1" ? p.value : 0;
                return against(p.knob ? "0" : "1");
            }

        return thPanelResult::refuse(row.substr(0, cut) + " is not set here "
                                     "or given back by " + valueText);
    }

    size_t at = 0;

    while (at < b->params.size() && b->params[at].name != row)
        at++;

    if (at == b->params.size())
        return thPanelResult::refuse("no parameter called " + row);

    const NodeGraph::Param &p = b->params[at];

    /* A shown row is not an offered one, and a panel drawn before the graph
       was rewired may still have one. The thing to change is the wire. */
    if (!offered(p))
        return thPanelResult::refuse(row + " is not a value this node owns");

    const thPanelRow described = rowFor(p);

    double want = 0;

    if (described.kind == thPanelRow::CHOICE)
    {
        size_t i = 0;

        while (i < described.choices.size() &&
               described.choices[i].first != valueText)
            i++;

        if (i == described.choices.size())
            return thPanelResult::refuse(row + " has no value called " +
                                         valueText);

        want = described.choices[i].second;
    }
    else
    {
        /* The model's, not a copy: this one asked whether a digit had been
           read only after skipping the trailing blanks, which takes "   "
           for a good 0 and splices it into the .dsp. */
        if (!thPanelNumberIn(valueText, want))
            return thPanelResult::refuse(valueText + " is not a number");
    }

    out.value = want;

    /* The catching-up guard, and here it does a second job: a panel is
       rebuilt from the file after every splice, so a row reporting the
       value it was just given would splice the same line again. */
    if (p.value == want)
        return thPanelResult::echo();

    return thPanelResult();
}
