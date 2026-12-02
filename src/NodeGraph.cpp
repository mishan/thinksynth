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
#include <algorithm>
#include <cmath>
#include <set>

#include <filesystem>

#include "think.h"
#include "NodeGraph.h"
#include "NodeEdit.h"

/* Geometry. Chosen so the median graph (13 nodes, 8 layers) fits a normal
   window without scrolling; the largest (56 nodes, 17 layers) will scroll. */
#define BOX_W        128.0
#define BOX_HEAD      20.0    /* title bar */
#define PORT_PITCH    14.0
#define BOX_PAD        6.0
/* 70 before the controls were attached, when a column could have a long wire
   from a control in layer 0 crossing it and needed the room. They are strips
   on their hosts now, so the wires between columns are short, and 70 was
   spending 26 pixels a layer on nothing. On a 17-layer patch that is 440
   pixels of width, which is the difference between fitting on a screen and
   not. */
#define LAYER_GAP     44.0
#define ROW_GAP       24.0
#define MARGIN        20.0

/* Controls: the height of the slider row, and how far the track is inset from
   the box edges so the handle never overlaps the port. */
#define CTL_ROW       26.0

/* The row an expression's text gets, between the title bar and the ports.
   Public to the canvas through exprTextRow(), because the two have to agree:
   this is where the box reserves the space and the canvas is where the
   baseline is drawn. */
#define EXPR_ROW      16.0
#define CTL_INSET     14.0
#define CTL_HANDLE     5.0

/* An attached control: a strip stacked above its host. Much shorter than a
   node, because it carries a label, a track and a number and nothing else --
   no title bar, no ports.
 
   Above rather than beside. Beside was the first attempt and it cost a column
   its own width again -- ts1.dsp went from 2148 to 3058 pixels wide while
   using only 352 of them vertically. A graph runs left to right, so width is
   the axis that runs out first and height is the one going spare; stacking
   upwards spends the free one. The strip is the same width as the box it sits
   on, so a column is no wider than it ever was. */
#define ATTACH_W     BOX_W
#define ATTACH_H      20.0
#define ATTACH_GAP     2.0    /* between stacked strips          */
#define ATTACH_PAD     4.0    /* between the stack and its host  */
#define GROUP_HEAD    12.0    /* the heading above a group's rows */

/* Between stacked bands when a graph is wrapped. Generous, because the wire
   that comes back from the end of one band to the start of the next has to
   read as a return rather than as a wire to the box above. */
#define BAND_GAP      70.0

/* Orders box indices by the position layering gave them.
 *
 * A functor rather than a lambda. The build does now ask for a modern C++ --
 * see CMakeLists.txt -- but it asks for it because think.h needs <atomic>, not
 * because anything wanted lambdas, and this file is the one piece of the node
 * editor deliberately kept independent of the engine. No reason to spend a
 * language feature on a three-line comparison. */
namespace {
    struct ByOrder {
        const vector<NodeGraph::Box> &boxes;

        ByOrder (const vector<NodeGraph::Box> &b) : boxes(b) { }

        bool operator() (int a, int b) const
        {
            return boxes[a].order < boxes[b].order;
        }
    };
}

NodeGraph::NodeGraph (void)
    : width_(0), height_(0), layers_(0), wrapWidth_(0), bands_(1), bandSize_(0)
{
}

bool NodeGraph::edgeWraps (int edge) const
{
    if (bandSize_ <= 0 || edge < 0 || edge >= (int)edges_.size())
        return false;

    const Edge &e = edges_[edge];

    /* Both ends checked against the upper bound as well as for -1. An Edge
       starts life with both indices at -1 and is filled in afterwards, so a
       partially built one can exist; every other helper here guards both
       sides and this guarded only the low one. */
    if (e.fromBox < 0 || e.fromBox >= (int)boxes_.size() ||
        e.toBox < 0 || e.toBox >= (int)boxes_.size())
        return false;

    return boxes_[e.fromBox].layer / bandSize_ !=
           boxes_[e.toBox].layer / bandSize_;
}

/* A port by name.
 *
 * Direction is a preference, not a requirement. Demanding it meant that a port
 * declared the wrong way -- a plugin built against the old header, where
 * everything defaults to ARG_IN, or any other mismatch between metadata and
 * use -- both failed to match *and* got a second port created beside it with
 * the same name, which then read as a valid input and hid the mistake. The
 * .dsp is the authority on what is connected; the registration is only the
 * authority on what to call it. */
int NodeGraph::findPort (const Box &b, const string &name, bool wantInput)
{
    int fallback = -1;

    for (size_t k = 0; k < b.ports.size(); k++)
        if (b.ports[k].name == name)
        {
            if (b.ports[k].isInput == wantInput)
                return (int)k;

            if (fallback < 0)
                fallback = (int)k;
        }

    return fallback;
}

/* Does this node's plugin call `name' internal state?
 *
 * Pass 1 deliberately leaves ARG_STATE off the boxes -- a delay line's ring
 * buffer is not something to wire. But a .dsp can name one anyway, and without
 * this the edge builder would helpfully invent a port for it and undo that
 * decision. 69 args across the plugins are state; no shipped .dsp references
 * one, so this is a guard against files yet to be written rather than against
 * the corpus. */
static bool isStateArg (thNode *n, const string &name)
{
    thPlugin *p = n ? n->plugin() : NULL;

    if (p == NULL)
        return false;

    for (int k = 0; k < p->argCount(); k++)
        if (p->getArgName(k) == name)
            return p->getArgDir(k) == thPlugin::ARG_STATE;

    return false;
}

/* Adds a port unless the box already has one by that name and direction.
 *
 * The io node's ports come from two places -- what the engine defines, and
 * what this file happens to reference -- and the two overlap on almost every
 * patch. Every shipped .dsp wires out0 and out1; 74 of 92 wire play; all 92
 * set channels. Without this they would be listed twice. */
static void addPortOnce (NodeGraph::Box &b, const string &name, bool isInput)
{
    for (size_t k = 0; k < b.ports.size(); k++)
        if (b.ports[k].name == name && b.ports[k].isInput == isInput)
            return;

    NodeGraph::Port port;

    port.name = name;
    port.isInput = isInput;
    port.x = port.y = 0;

    b.ports.push_back(port);
}

/* Is `name' an arg the engine itself reads off the io node?
 *
 * The io node has no plugin, so nothing declares its directions and they have
 * to be recovered from what the engine does with it. thMidiChan reads six
 * things: OUTPUTPREFIX plus a channel digit for the audio it mixes, `play' to
 * learn the note has finished, `channels' to size the mix, and -- at
 * construction -- `poly', `mono' and `choke', which say how many voices the
 * channel allocates and whether a second note retunes the first or cuts it
 * off. Those are the io node's real inputs.
 *
 * Everything else on the io node goes the other way. thMidiNote writes note,
 * velocity and trigger; thMidiChan creates amp; and -- by far the commonest
 * case -- the author parks patch constants there for other nodes to read, 312
 * distinct names of them across the corpus. None of those are things the
 * audio sink consumes, and drawing them as its inputs was wrong.
 *
 * Spelled with the engine's own constants rather than a literal list, so that
 * raising TH_MAX_CHANNELS or renaming OUTPUTPREFIX cannot leave this behind.
 * The single digit is deliberate and matches thMidiChan: the comment on
 * TH_MAX_CHANNELS notes that ten is where the naming would need two. */
bool NodeGraph::isIoEngineInput (const string &name)
{
    if (name == "play" || name == "channels" || name == "poly" ||
        name == "mono" || name == "choke")
        return true;

    const string prefix = OUTPUTPREFIX;

    if (name.size() != prefix.size() + 1 ||
        name.compare(0, prefix.size(), prefix) != 0)
        return false;

    const char c = name[prefix.size()];

    return c >= '0' && c < (char)('0' + TH_MAX_CHANNELS);
}

/* Snapshots a node's args into display parameters.
 *
 * Every arg is listed, including the ones bound to another node or to a
 * channel arg -- seeing that `cutoff' is driven by `env->out' rather than by a
 * number is exactly what a panel is for, and hiding wired args would make the
 * list change shape as things get connected. */
void NodeGraph::collectParams (thSynthTree *tree, thNode *n, Box &b)
{
    thPlugin *p = n->plugin();

    const thArgMap &args = n->args();

    for (thArgMap::const_iterator a = args.begin(); a != args.end(); ++a)
    {
        thArg *arg = a->second;

        if (arg == NULL)
            continue;

        /* Plugin-internal state -- a delay line's ring buffer, an envelope's
           position. Not something anyone should be shown, let alone set. */
        bool isPort = false;
        bool isOutput = false;
        bool isState = false;

        float step = 0;
        vector<string> valueNames;
        string desc;
        string pluginUnits;
        bool hasRange = false;
        float rangeMin = 0, rangeMax = 0;

        if (p)
        {
            for (int k = 0; k < p->argCount(); k++)
                if (p->getArgName(k) == a->first)
                {
                    isState = (p->getArgDir(k) == thPlugin::ARG_STATE);
                    isPort = (p->getArgDir(k) == thPlugin::ARG_IN);
                    isOutput = (p->getArgDir(k) == thPlugin::ARG_OUT);

                    /* Straight from the plugin. A node's own arg *is* the
                       plugin's arg, so unlike a control there is no wire to
                       follow and nobody else to disagree with. */
                    step = p->getArgStep(k);
                    valueNames = p->getArgValues(k);
                    desc = p->getArgDesc(k);
                    pluginUnits = p->getArgUnits(k);
                    hasRange = p->argHasRange(k);
                    rangeMin = p->getArgMin(k);
                    rangeMax = p->getArgMax(k);
                    break;
                }
        }

        if (isState)
            continue;

        Param prm;

        prm.name = a->first;
        prm.label = arg->label();

        /* The .dsp's unit wins where there is one: it is about this arg in
           this patch, and the plugin's is about the arg in general. A node arg
           has none, which is the case the plugin's exists for. */
        prm.units = arg->units().empty() ? pluginUnits : arg->units();

        prm.comment = arg->comment();
        prm.min = arg->min();
        prm.max = arg->max();
        prm.step = step;
        prm.valueNames = valueNames;
        prm.desc = desc;
        prm.hasRange = hasRange;
        prm.rangeMin = rangeMin;
        prm.rangeMax = rangeMax;
        prm.isPort = isPort;
        prm.isOutput = isOutput;

        switch (arg->type())
        {
            case thArg::ARG_POINTER:
                prm.kind = Param::POINTER;
                prm.source = arg->nodePtrName() + "->" + arg->argPtrName();
                break;

            case thArg::ARG_CHANNEL:
            {
                prm.kind = Param::CHANARG;

                /* The chanarg's name lives in argPtrName_, not nodePtrName_ --
                   a channel arg has no node half. */
                const string &chan = arg->argPtrName();

                prm.source = "@" + chan;

                /* In most DSPs every meaningful setting is a chanarg, so a
                   panel that showed only "@cutoff" would be a list of names
                   with no numbers in it. The tree knows what @cutoff is. */
                thArg *ca = tree ? tree->getChanArg(chan) : NULL;

                if (ca && ca->type() == thArg::ARG_VALUE && ca->len() > 0)
                {
                    prm.value = (*ca)[0];
                    prm.hasValue = true;

                    /* The range and label belong to the chanarg too. */
                    if (ca->min() != 0 || ca->max() != 0)
                    {
                        prm.min = ca->min();
                        prm.max = ca->max();
                    }

                    if (prm.label.empty())
                        prm.label = ca->label();
                }

                break;
            }

            case thArg::ARG_NOTE:
                prm.kind = Param::NOTE;
                prm.source = "@" + arg->argPtrName();
                break;

            /* Not a number, so `hasValue' stays false and nothing offers
               to slide it. The quotes are in `source' because what the
               file holds is `file = "linn_kick.wav"' and the quotes are
               part of that -- a panel showing linn_kick.wav without them
               would read as a bare word, which is the one thing the
               grammar does not accept there. */
            case thArg::ARG_TEXT:
                prm.kind = Param::TEXT;
                prm.source = "\"" + arg->text() + "\"";
                break;

            case thArg::ARG_VALUE:
            default:
                prm.kind = Param::VALUE;
                /* A multi-sample arg has no single value to show; the first
                   sample is a reasonable stand-in and len() says the rest. */
                prm.value = (arg->len() > 0) ? (*arg)[0] : 0.0f;
                prm.hasValue = true;
                break;
        }

        b.params.push_back(prm);
    }
}

/* `node->port' or `@control', as a file spells a leaf. */
static string spelled (const thUseLeaf &l)
{
    return l.isChan ? "@" + l.node : l.node + "->" + l.arg;
}

/* A wire from where `resolve' says `l' comes from into `toBox'.`toPort'; the
   port added to the source if it has none by that name. False, and no
   wire, for a leaf with no box. */
bool NodeGraph::wireLeaf (const thUseLeaf &l, int toBox, int toPort,
                          const Resolve &resolve)
{
    string port;
    const int from = resolve(l, port);

    if (from < 0)
        return false;

    Edge e;

    e.fromBox = from;
    e.toBox = toBox;
    e.toPort = toPort;
    e.fromPort = port.empty() ? 0 : findPort(boxes_[from], port, false);
    if (e.fromPort < 0)
    {
        Port p;

        p.name = port;
        p.isInput = false;
        p.x = p.y = 0;
        boxes_[from].ports.push_back(p);
        e.fromPort = (int)boxes_[from].ports.size() - 1;
    }
    edges_.push_back(e);
    return true;
}

/* Into `toBox'.`arg': one read alone as a wire, anything else that reads
   as an expression box named `name'. */
void NodeGraph::feedText (thSynthTree *tree, const string &name,
                          const thUseText &t, int toBox, const string &arg,
                          const Resolve &resolve)
{
    int toPort = findPort(boxes_[toBox], arg, true);

    if (toPort < 0)
    {
        Port port;

        port.name = arg;
        port.isInput = true;
        port.x = port.y = 0;
        boxes_[toBox].ports.push_back(port);
        toPort = (int)boxes_[toBox].ports.size() - 1;
    }
    if (t.leaves.empty())
        return;
    if (t.leaves.size() == 1 && t.text == spelled(t.leaves[0]))
    {
        wireLeaf(t.leaves[0], toBox, toPort, resolve);
        return;
    }

    Box b;

    b.isExpr = true;
    b.name = name;
    b.plugin = "expression";
    b.exprText = t.text;
    b.exprNode = boxes_[toBox].name;
    b.exprArg = arg;

    /* A read's arithmetic is the desugar's like any arg's, so a probe has
       its last node; a binding's is written in wherever its template reads
       it, and has none. */
    for (const thExprBox &x : tree->exprBoxes())
        if (x.node == b.exprNode && x.arg == arg && !x.made.empty())
            b.exprOutNode = x.made.back();

    vector<thUseLeaf> fed;

    for (const thUseLeaf &l : t.leaves)
    {
        string unused;

        if (resolve(l, unused) < 0)
            continue;

        Port port;

        port.name = spelled(l);
        port.isInput = true;
        port.x = port.y = 0;
        b.ports.push_back(port);
        fed.push_back(l);
    }

    Port out;

    out.name = "out";
    out.isInput = false;
    out.x = out.y = 0;
    b.ports.push_back(out);
    boxes_.push_back(b);

    const int eb = (int)boxes_.size() - 1;

    for (size_t k = 0; k < fed.size(); k++)
        wireLeaf(fed[k], eb, (int)k, resolve);

    Edge e;

    e.fromBox = eb;
    e.fromPort = (int)boxes_[eb].ports.size() - 1;
    e.toBox = toBox;
    e.toPort = toPort;
    edges_.push_back(e);
}

/* A node's box: its ports from its plugin, its params from its args. */
NodeGraph::Box NodeGraph::nodeBox (thSynthTree *tree, thNode *n)
{
    Box b;

    b.name = n->name();

    thPlugin *p = n->plugin();

    if (p)
    {
        /* thPluginManager stores a filesystem path
           ("plugins/misc/midi2freq.so"); show it the way the .dsp spells
           it, "misc::midi2freq", so the box matches the source. */
        string path = p->path();

        /* The last two components -- <category>/<name> -- become
           "category::name". Done through fs::path rather than by hunting
           for '/', because a plugin root derived from the executable's
           own location carries native separators, which on Windows are
           backslashes. */
        const std::filesystem::path pp(path);

        const std::string name = pp.stem().string();
        const std::string category = pp.parent_path().filename().string();

        if (!category.empty() && !name.empty())
            b.plugin = category + "::" + name;
        else
            b.plugin = path;

        for (int k = 0; k < p->argCount(); k++)
        {
            if (!p->argIsPort(k))
                continue;       /* plugin-internal state, not a port */

            Port port;

            port.name = p->getArgName(k);
            port.isInput = (p->getArgDir(k) == thPlugin::ARG_IN);
            port.x = port.y = 0;

            b.ports.push_back(port);
        }
    }

    collectParams(tree, n, b);

    return b;
}

/* The parameters of `u' its port `port' reads, through its own nodes and
   its inner uses' ports. A node's every output reads its every input. */
static set<string> portReads (const thTemplateRecord &record, const thUseBox &u,
                              const string &port)
{
    set<string> params, seen;
    vector<thUseLeaf> work;

    for (const thUsePort &p : u.ports)
        if (p.name == port)
            work = p.reads.leaves;
    while (!work.empty())
    {
        const thUseLeaf l = work.back();
        const string at = u.name + "." + l.node;

        work.pop_back();
        if (l.isChan)
        {
            params.insert(l.node);
            continue;
        }
        if (!seen.insert(l.node + "->" + l.arg).second)
            continue;
        for (const thUseNode &n : u.nodes)
            if (n.name == at)
                for (const auto &a : n.args)
                    work.insert(work.end(), a.second.leaves.begin(), a.second.leaves.end());
        for (const thUseBox &in : record.uses)
            if (in.name == at && in.parent == u.name)
                for (const string &q : portReads(record, in, l.arg))
                    for (const thUseParam &prm : in.params)
                        if (prm.name == q && prm.bound)
                            work.insert(work.end(), prm.binding.leaves.begin(),
                                        prm.binding.leaves.end());
    }

    return params;
}

/* A use's box (thUseBox): an input per numeric parameter, its params its
   bindings or the knob it leaves unbound, and an output per port. */
NodeGraph::Box NodeGraph::useBox (thSynthTree *tree, const thUseBox &u)
{
    Box b;

    b.isUse = true;
    b.name = u.name;
    b.useTempl = u.templ;
    b.plugin = u.templ;

    for (const thUseParam &q : u.params)
    {
        Param prm;

        prm.name = q.name;
        if (q.isString)
        {
            prm.kind = Param::TEXT;
            prm.source = q.binding.text;
            b.params.push_back(prm);
            continue;
        }

        prm.isPort = true;
        prm.defaulted = q.hasDefault;
        if (!q.bound)
        {
            thArg *ca = tree->getChanArg(q.knob);

            prm.kind = Param::CHANARG;
            prm.knob = true;
            prm.source = "@" + q.knob;
            if (ca != NULL && ca->type() == thArg::ARG_VALUE && ca->len() > 0)
            {
                prm.value = (*ca)[0];
                prm.hasValue = true;
                prm.min = ca->min();
                prm.max = ca->max();
                prm.label = ca->label();
            }
        }
        else
        {
            const string &text = q.binding.text;
            double v = 0;
            const bool lone = q.binding.leaves.size() == 1;

            prm.source = text;
            if (NodeEdit::valueOf(text, v))
            {
                prm.kind = Param::VALUE;
                prm.value = (float)v;
                prm.hasValue = true;
                prm.source.clear();
            }
            else if (q.binding.leaves.empty())
                prm.kind = Param::VALUE;        /* arithmetic of numbers: shown */
            else if (lone && q.binding.leaves[0].isChan &&
                     text == "@" + q.binding.leaves[0].node)
            {
                thArg *ca = tree->getChanArg(q.binding.leaves[0].node);

                prm.kind = Param::CHANARG;
                if (ca != NULL && ca->type() == thArg::ARG_VALUE && ca->len() > 0)
                {
                    prm.value = (*ca)[0];
                    prm.hasValue = true;
                }
            }
            else if (lone && !q.binding.leaves[0].isChan &&
                     text == q.binding.leaves[0].node + "->" + q.binding.leaves[0].arg)
                prm.kind = Param::POINTER;
            else
            {
                /* As a node's arg written as arithmetic is: a wire from
                   its expression box. */
                prm.kind = Param::POINTER;
                prm.isExpr = true;
            }
        }
        b.params.push_back(prm);

        Port in;

        in.name = q.name;
        in.isInput = true;
        in.x = in.y = 0;
        b.ports.push_back(in);
    }

    for (const thUsePort &p : u.ports)
    {
        Port out;
        const size_t at = p.wire.find("->");

        out.name = p.name;
        out.isInput = false;
        out.x = out.y = 0;
        for (const string &q : portReads(tree->templateRecord(), u, p.name))
            out.reads.push_back(q);
        if (at != string::npos)
        {
            out.tapNode = p.wire.substr(0, at);
            out.tapPort = p.wire.substr(at + 2);
        }
        b.ports.push_back(out);
    }

    return b;
}

bool NodeGraph::build (thSynthTree *tree)
{
    boxes_.clear();
    edges_.clear();
    byName_.clear();
    inside_ = false;

    if (tree == NULL)
        return false;

    thNode *ionode = tree->IONode();

    const thSynthTree::NodeMap &nodes = tree->nodes();

    /* Pass 1: a box per node, with ports from its plugin.
     *
     * Ports come from the plugin's registration rather than from the args the
     * .dsp happens to bind, so an unconnected input still shows up and can be
     * wired. Nodes with no plugin (the io node) have no registration, so their
     * ports are recovered from their args below. */
    map<string, int> sourceOfIo;

    /* The nodes thSynthTree::desugarExprs made. Left out of the drawing
       entirely: they are collapsed back into one box per expression in pass
       3b, and a `math::mul' named `osc2.freq#3' on the canvas is the
       desugar's working rather than anything the author wrote. */
    map<string, const thExprBox *> madeBy;

    for (size_t i = 0; i < tree->exprBoxes().size(); i++)
    {
        const thExprBox &x = tree->exprBoxes()[i];

        for (size_t k = 0; k < x.made.size(); k++)
            madeBy[x.made[k]] = &x;
    }

    /* The nodes written out for a use of a template, which is drawn as one
       box instead (pass 3a), and the args outside any use that read a
       use's port, drawn from the record as the file spells them (pass 4b):
       the expanded graph has the port's text in their place. */
    const thTemplateRecord &record = tree->templateRecord();
    std::set<string> madeByUse, readArgs;

    for (const thUseBox &u : record.uses)
        if (u.parent.empty())
            madeByUse.insert(u.made.begin(), u.made.end());
    for (const thPortRead &r : record.reads)
        readArgs.insert(r.node + "\n" + r.arg);

    for (thSynthTree::NodeMap::const_iterator i = nodes.begin();
         i != nodes.end(); ++i)
    {
        thNode *n = i->second;

        if (n == NULL)
            continue;

        if (madeBy.count(n->name()) || madeByUse.count(n->name()))
            continue;

        Box b = nodeBox(tree, n);

        boxes_.push_back(b);
        byName_[b.name] = (int)boxes_.size() - 1;
    }

    /* Pass 2: the io node has no plugin, so its ports come from its args.
     *
     * It is also split in two. Anything other nodes read from it (note,
     * velocity, trigger) belongs to a source box; anything it reads itself
     * (out0, out1, play, channels) belongs to a sink box. */
    if (ionode)
    {
        map<string, int>::iterator found = byName_.find(ionode->name());

        if (found != byName_.end())
        {
            Box &sink = boxes_[found->second];

            sink.isIoSink = true;
            sink.plugin = "audio out";

            const thArgMap &args = ionode->args();

            for (thArgMap::const_iterator a = args.begin(); a != args.end(); ++a)
            {
                if (a->second == NULL)
                    continue;

                /* Two ways to earn an input on the audio sink: the engine
                   reads it, or this file wires something into it.

                   The second case is what keeps the io node usable as a relay
                   -- 23 args across the corpus are written by a node and read
                   back by others, and one (`hurr' in a test patch) is written
                   and never read at all. Those are inputs whatever their name,
                   and a name-only rule would have dropped their wires. */
                const bool wired =
                    a->second->type() == thArg::ARG_POINTER ||
                    a->second->type() == thArg::ARG_CHANNEL;

                if (!isIoEngineInput(a->first) && !wired)
                    continue;

                Port port;

                port.name = a->first;
                port.isInput = true;
                port.x = port.y = 0;

                sink.ports.push_back(port);
            }

            /* The ports the engine defines, whether or not this file has got
               round to using them yet.
             *
             * Discovering ports from what the file references works for every
             * patch that already exists and fails completely for the one being
             * written. A brand new .dsp holds `channels = 2' and nothing else,
             * so the audio out had a single port and the midi in had none --
             * nowhere to drag from, nowhere to drag to, and no way to build a
             * working patch in the editor at all. The first wire has nothing
             * to hang on.
             *
             * So the io node advertises what the engine will read and write
             * regardless: thMidiChan::process reads OUTPUTPREFIX plus a digit,
             * `play' and `channels'; thMidiNote writes note, velocity and
             * trigger. Anything else the file mentions is still discovered as
             * before -- `poly' and `mono' among them, which the engine reads
             * but which a patch that does not set them has no port for and no
             * use for.
             *
             * Not `amp': patches do read `ionode->amp', but every one of them
             * declares it in the io block first. It is a convention among
             * patch authors, not something the engine puts there, and the
             * editor should not invent it. */
            int channels = 2;

            {
                thArg *ch = ionode->getArg("channels");

                if (ch != NULL && ch->len() > 0)
                    channels = (int)(*ch)[0];

                if (channels < 1) channels = 1;
                if (channels > TH_MAX_CHANNELS) channels = TH_MAX_CHANNELS;
            }

            for (int c = 0; c < channels; c++)
            {
                char nm[32];

                snprintf(nm, sizeof(nm), "%s%d", OUTPUTPREFIX, c);
                addPortOnce(sink, nm, true);
            }

            addPortOnce(sink, "play", true);
            addPortOnce(sink, "channels", true);

            /* The source half. Its remaining ports are filled in during edge
               building, as we discover which of the io node's args others
               read. */
            Box src;

            src.name = ionode->name();
            src.plugin = "midi in";
            src.isIoSource = true;

            addPortOnce(src, "note", false);
            addPortOnce(src, "velocity", false);
            addPortOnce(src, "trigger", false);

            /* And in<N> for a channel effect, which is what the engine writes
             * into one instead of a note: the graph reads them the way an
             * instrument reads `note'.
             *
             * Advertised only for a graph that declares in0, because only
             * such a graph is an effect -- an instrument has no input and
             * three phantom ports on its midi-in box would be three more
             * wires nobody can make. Which side they go is decided by the
             * same rule as everything else here: the engine writes them, so
             * they are the source's. */
            if (tree->takesInput())
            {
                src.plugin = "channel in";

                for (int c = 0; c < channels; c++)
                {
                    char nm[32];

                    snprintf(nm, sizeof(nm), "%s%d", INPUTPREFIX, c);
                    addPortOnce(src, nm, false);
                }
            }

            boxes_.push_back(src);
            sourceOfIo[ionode->name()] = (int)boxes_.size() - 1;
        }
    }

    /* Pass 3: a control box per top-level `@name' block.
     *
     * Created before edges so that pass 4 can wire chanarg references to them.
     * Every one of the 206 declarations in the corpus carries .widget = 1,
     * .min and .max, so there is no question of which ones deserve a slider --
     * declaring a chanarg *is* declaring a control. */
    map<string, int> controlOf;

    {
        const thArgMap &chan = tree->chanArgs();

        for (thArgMap::const_iterator a = chan.begin(); a != chan.end(); ++a)
        {
            thArg *arg = a->second;

            if (arg == NULL)
                continue;

            /* Only the ones declaring a widget.
             *
             * `name "TS-1"', `author' and `description' are stored as chanargs
             * too -- 110 of the 316 in the corpus -- and they are strings, not
             * knobs. Every one of the 206 real controls sets .widget; none of
             * the metadata does. The format already draws this line, so there
             * is no need to guess at it by name. */
            if (arg->widgetType() == thArg::HIDE)
                continue;

            Box b;

            b.isControl = true;
            b.ctlArg = a->first;
            b.name = "@" + a->first;
            b.ctlLabel = arg->label().empty() ? a->first : arg->label();
            b.ctlGroup = arg->group();
            b.ctlValue = (arg->len() > 0) ? (*arg)[0] : 0.0f;
            b.ctlMin = arg->min();
            b.ctlMax = arg->max();

            /* Whether this control means a whole number, and what its values
               are called. Worked out by thSynthTree::typeChanArgs from what the
               plugin on the other end of the wire says, or declared outright by
               the .dsp -- either way it arrives here already decided, and the
               graph only has to carry it. */
            b.ctlStep = arg->step();
            b.ctlValueNames = arg->valueNames();

            /* A range of nothing would make a slider that cannot move. Only
               33 of the 206 omit a label; none omit a range, but a patch
               written by hand might. */
            if (b.ctlMax <= b.ctlMin)
            {
                b.ctlMin = 0;
                b.ctlMax = (b.ctlValue > 1.0f) ? b.ctlValue * 2.0f : 1.0f;
            }

            /* ctlMin and ctlMax stay exactly what the file declared, even when
               the value names say otherwise -- see ctlDrawMax(). */

            b.plugin = "control";

            Port port;

            port.name = a->first;
            port.isInput = false;
            port.x = port.y = 0;

            b.ports.push_back(port);

            boxes_.push_back(b);
            controlOf[a->first] = (int)boxes_.size() - 1;
            byName_[b.name] = (int)boxes_.size() - 1;
        }
    }

    /* Pass 3a: one box per use of a template, in place of the nodes
     * written out for it (thUseBox). An input per numeric parameter and an
     * output per port; its params its bindings, as the file writes them,
     * or the knob a parameter left unbound is. Before the edges, so a wire
     * from one of its ports has a box to start at. */
    for (const thUseBox &u : record.uses)
    {
        if (!u.parent.empty())
            continue;

        boxes_.push_back(useBox(tree, u));
        byName_[u.name] = (int)boxes_.size() - 1;
    }

    /* Pass 3b: one box per expression, in place of the nodes it became.
     *
     * Created after the controls because a leaf may be an `@name' and the
     * wire from it needs the control's box; before the edges because the arg
     * this feeds is an ARG_POINTER at a node that is not being drawn, and
     * pass 4 would find nothing to attach it to. */

    /* Which box a leaf's wire comes from, or -1 when the file gives it none:
       a chanarg that declares no widget is not drawn as a control, and a
       `node->arg' naming a node that does not exist is the .dsp's bug. Asked
       twice -- once to decide whether the leaf gets a port and once to draw
       the wire into it -- so it is one answer rather than two tests that
       could come apart. */
    auto leafSource = [&](const thExprLeaf &leaf) -> int
    {
        if (leaf.isChan)
        {
            map<string, int>::const_iterator c = controlOf.find(leaf.node);

            return c == controlOf.end() ? -1 : c->second;
        }

        map<string, int>::const_iterator src = sourceOfIo.find(leaf.node);

        if (src != sourceOfIo.end())
            return src->second;

        map<string, int>::const_iterator f = byName_.find(leaf.node);

        return f == byName_.end() ? -1 : f->second;
    };

    map<string, int> exprOf;

    /* An expression on a node a use made is inside the use; one on an arg
       that reads a use's port is drawn from the record, as written. */
    const auto drawnElsewhere = [&](const thExprBox &x) {
        return madeByUse.count(x.node) > 0 || readArgs.count(x.node + "\n" + x.arg) > 0;
    };

    for (size_t i = 0; i < tree->exprBoxes().size(); i++)
    {
        const thExprBox &x = tree->exprBoxes()[i];

        if (drawnElsewhere(x))
            continue;

        Box b;

        b.isExpr = true;
        b.name = x.node + "." + x.arg;
        b.plugin = "expression";
        b.exprText = x.text;
        b.exprNode = x.node;
        b.exprArg = x.arg;

        if (!x.made.empty())
            b.exprOutNode = x.made[x.made.size() - 1];

        /* An input per distinct leaf the file gives a source for, named the
           way the file names it, so the box says which wire is which without
           the text having to be read.

           Only the ones with a source. A chanarg declaring no widget is not
           drawn as a control (the `name'/`author'/`description' metadata is
           stored as chanargs too), and a `node->arg' naming a node that does
           not exist is the .dsp's bug -- a leaf like either gets no wire, and
           a port with no wire on it is a hole in the box rather than
           information. A plain `freq = @c' does the same thing: the param
           lists the chanarg and no edge lands. */
        for (size_t k = 0; k < x.leaves.size(); k++)
        {
            if (leafSource(x.leaves[k]) < 0)
                continue;

            Port port;

            port.name = x.leaves[k].isChan
                            ? "@" + x.leaves[k].node
                            : x.leaves[k].node + "->" + x.leaves[k].arg;
            port.isInput = true;
            port.x = port.y = 0;

            b.ports.push_back(port);
        }

        Port out;

        out.name = "out";
        out.isInput = false;
        out.x = out.y = 0;

        b.ports.push_back(out);

        boxes_.push_back(b);
        exprOf[b.name] = (int)boxes_.size() - 1;
    }

    for (size_t i = 0; i < tree->exprBoxes().size(); i++)
    {
        const thExprBox &x = tree->exprBoxes()[i];

        if (drawnElsewhere(x))
            continue;

        const int eb = exprOf[x.node + "." + x.arg];

        /* The box's input ports are the leaves that had a source, in leaf
           order, so this counts them the same way rather than indexing by
           leaf -- a skipped leaf would put every wire after it on the wrong
           port. */
        int toPort = 0;

        for (size_t k = 0; k < x.leaves.size(); k++)
        {
            const thExprLeaf &leaf = x.leaves[k];
            const int from = leafSource(leaf);

            if (from < 0)
                continue;       /* and it got no port either */

            Edge e;

            e.toBox = eb;
            e.toPort = toPort++;
            e.fromBox = from;

            if (leaf.isChan)
                e.fromPort = 0;
            else
            {
                Box &fb = boxes_[e.fromBox];

                e.fromPort = findPort(fb, leaf.arg, false);

                if (e.fromPort < 0)
                {
                    Port port;

                    port.name = leaf.arg;
                    port.isInput = false;
                    port.x = port.y = 0;

                    fb.ports.push_back(port);
                    e.fromPort = (int)fb.ports.size() - 1;
                }
            }

            edges_.push_back(e);
        }

        /* And the one wire out, into the arg the expression was written on. */
        map<string, int>::iterator dst = byName_.find(x.node);

        if (dst == byName_.end())
            continue;

        Edge e;

        e.fromBox = eb;
        e.fromPort = (int)boxes_[eb].ports.size() - 1;
        e.toBox = dst->second;

        Box &tb = boxes_[e.toBox];

        e.toPort = findPort(tb, x.arg, true);

        if (e.toPort < 0)
        {
            Port port;

            port.name = x.arg;
            port.isInput = true;
            port.x = port.y = 0;

            tb.ports.push_back(port);
            e.toPort = (int)tb.ports.size() - 1;
        }

        /* The param panel shows the arithmetic rather than the pointer at a
           node nobody can see. */
        for (size_t q = 0; q < tb.params.size(); q++)
            if (tb.params[q].name == x.arg)
            {
                tb.params[q].isExpr = true;
                tb.params[q].source = x.text;
                tb.params[q].hasValue = false;
            }

        edges_.push_back(e);
    }

    /* Pass 4: edges. An ARG_POINTER arg is a wire from another node's arg;
       an ARG_CHANNEL arg is a wire from a control. */
    for (thSynthTree::NodeMap::const_iterator i = nodes.begin();
         i != nodes.end(); ++i)
    {
        thNode *n = i->second;

        if (n == NULL)
            continue;

        if (madeBy.count(n->name()))
            continue;       /* drawn as part of its expression box */

        map<string, int>::iterator dst = byName_.find(n->name());

        if (dst == byName_.end())
            continue;

        const thArgMap &args = n->args();

        for (thArgMap::const_iterator a = args.begin(); a != args.end(); ++a)
        {
            thArg *arg = a->second;

            if (arg == NULL || readArgs.count(n->name() + "\n" + a->first))
                continue;

            /* `in1 = @blim' is a connection from the @blim control, and
               drawing it as one is the whole point of having controls be
               nodes. */
            if (arg->type() == thArg::ARG_CHANNEL)
            {
                map<string, int>::iterator c =
                    controlOf.find(arg->argPtrName());

                if (c == controlOf.end())
                    continue;       /* reads a chanarg the file never declared */

                Edge ce;

                ce.fromBox = c->second;
                ce.fromPort = 0;
                ce.toBox = dst->second;

                Box &cb = boxes_[ce.toBox];

                ce.toPort = findPort(cb, a->first, true);

                if (ce.toPort < 0)
                {
                    Port port;

                    port.name = a->first;
                    port.isInput = true;
                    port.x = port.y = 0;

                    cb.ports.push_back(port);
                    ce.toPort = (int)cb.ports.size() - 1;
                }

                edges_.push_back(ce);
                continue;
            }

            if (arg->type() != thArg::ARG_POINTER)
                continue;

            /* An arg whose source is a node the desugar made already has
               its wire, drawn from the expression box in pass 3b. */
            if (madeBy.count(arg->nodePtrName()))
                continue;

            map<string, int>::iterator srcIt = byName_.find(arg->nodePtrName());

            if (srcIt == byName_.end())
                continue;       /* dangling reference; the parser warns */

            int fromBox = srcIt->second;

            /* Reading from the io node means reading its *source* half. */
            map<string, int>::iterator ios = sourceOfIo.find(arg->nodePtrName());

            if (ios != sourceOfIo.end())
                fromBox = ios->second;

            Edge e;

            e.fromBox = fromBox;
            e.toBox = dst->second;

            /* Find, or failing that create, the ports at each end. */
            thSynthTree::NodeMap::const_iterator srcNode =
                nodes.find(arg->nodePtrName());

            /* A reference to something the plugin calls internal state is a
               mistake in the .dsp, not an undeclared port. Inventing a port
               for it would put a delay line's ring buffer on the canvas as
               something wireable. */
            if (isStateArg(n, a->first) ||
                (srcNode != nodes.end() &&
                 isStateArg(srcNode->second, arg->argPtrName())))
            {
                fprintf(stderr, "%s.%s: refers to plugin-internal state; "
                        "not drawing it\n", n->name().c_str(),
                        a->first.c_str());
                continue;
            }

            Box &fb = boxes_[e.fromBox];

            e.fromPort = findPort(fb, arg->argPtrName(), false);

            /* An output the plugin never registered still exists as far as the
               .dsp is concerned, and dropping the wire would be worse than
               showing a port that no registration backs. Three plugins create
               their outputs by string lookup in the callback -- moog's out_low
               among them -- and this is what keeps those wires drawn. The io
               source half discovers every one of its outputs this way too. */
            if (e.fromPort < 0)
            {
                Port port;

                port.name = arg->argPtrName();
                port.isInput = false;
                port.x = port.y = 0;

                fb.ports.push_back(port);
                e.fromPort = (int)fb.ports.size() - 1;
            }

            Box &tb = boxes_[e.toBox];

            e.toPort = findPort(tb, a->first, true);

            /* An arg bound in the .dsp that the plugin never registered still
               deserves a port -- better to show the wiring than hide it. */
            if (e.toPort < 0)
            {
                Port port;

                port.name = a->first;
                port.isInput = true;
                port.x = port.y = 0;

                tb.ports.push_back(port);
                e.toPort = (int)tb.ports.size() - 1;
            }

            /* An io node arg that something reads -- note, velocity, trigger
               -- is an output of the MIDI source, whatever the io node's own
               (nonexistent) plugin would say. Without this the panel would
               cheerfully offer to set `ionode.note' to a number, which is not
               a thing that can be done to incoming MIDI. */
            if (ios != sourceOfIo.end())
            {
                Box &io = boxes_[srcIt->second];

                for (size_t q = 0; q < io.params.size(); q++)
                    if (io.params[q].name == arg->argPtrName())
                        io.params[q].isOutput = true;
            }

            if (e.fromPort >= 0 && e.toPort >= 0)
                edges_.push_back(e);
        }
    }

    /* Pass 4b: the wires a use's bindings and the reads of its ports make,
     * as the file spells them -- `jet.pressure = wind->pressure * 2' a wire
     * from wind's port into an expression box, not the port's text written
     * out with its leaves wired past the use. */
    const Resolve resolve = [&](const thUseLeaf &l, string &port) {
        thExprLeaf leaf;

        leaf.isChan = l.isChan;
        leaf.node = l.node;
        leaf.arg = l.arg;
        port = l.isChan ? "" : l.arg;
        return leafSource(leaf);
    };
    const auto wire = [&](const thUseLeaf &l, int toBox, int toPort) {
        return wireLeaf(l, toBox, toPort, resolve);
    };
    const auto feed = [&](const string &name, const thUseText &t, int toBox,
                          const string &arg) {
        feedText(tree, name, t, toBox, arg, resolve);
    };

    for (const thUseBox &u : record.uses)
    {
        const auto ub = byName_.find(u.name);

        if (!u.parent.empty() || ub == byName_.end())
            continue;
        for (const thUseParam &q : u.params)
            if (q.isString)
                continue;
            else if (q.bound)
                feed(u.name + "." + q.name, q.binding, ub->second, q.name);
            else
            {
                thUseLeaf knob;

                knob.isChan = true;
                knob.node = q.knob;
                wire(knob, ub->second, findPort(boxes_[ub->second], q.name, true));
            }
    }

    for (const thPortRead &r : record.reads)
    {
        const auto dst = byName_.find(r.node);

        if (dst == byName_.end())
            continue;
        feed(r.node + "." + r.arg, r.reads, dst->second, r.arg);
        for (Param &prm : boxes_[dst->second].params)
            if (prm.name == r.arg)
            {
                prm.source = r.reads.text;
                prm.isExpr = !(r.reads.leaves.size() == 1 &&
                               r.reads.text == spelled(r.reads.leaves[0]));
                prm.hasValue = false;
            }
    }

    /* Pass 5: give the io node's parameters to whichever half owns them.
     *
     * Pass 1 hung all of them on the sink, because at that point the sink is
     * simply the box named after the io node. That put `note', `velocity' and
     * the author's patch constants in the panel for a box labelled "audio
     * out", which is the same mistake the ports had: the split is not just a
     * layout trick, the two halves genuinely face opposite directions.
     *
     * Split on the same rule, so a param sits beside its port when it has one
     * and the two views cannot disagree. Args with no port either way -- a
     * constant nothing reads, of which the corpus has a dozen, mostly typos
     * like `inwav' for `inwave' -- go to the source half, which is where a
     * value the io node offers belongs even when nothing takes it up.
     *
     * Done after the edges rather than in pass 2 because the loop above marks
     * isOutput on the sink's copy, and moving them first would strand it. */
    if (ionode)
    {
        map<string, int>::iterator sinkIt = byName_.find(ionode->name());
        map<string, int>::iterator srcIt = sourceOfIo.find(ionode->name());

        if (sinkIt != byName_.end() && srcIt != sourceOfIo.end())
        {
            Box &sink = boxes_[sinkIt->second];
            Box &src = boxes_[srcIt->second];

            vector<Param> keep;

            for (size_t q = 0; q < sink.params.size(); q++)
                if (findPort(sink, sink.params[q].name, true) >= 0)
                    keep.push_back(sink.params[q]);
                else
                    src.params.push_back(sink.params[q]);

            sink.params.swap(keep);
        }
    }

    return true;
}

/* Longest-path layering, with a depth-first pass first to spot back edges.
 *
 * Most shipped DSPs are acyclic once the io node is split. The rest are real
 * feedback loops; their back edges are marked and then ignored for layering,
 * which is the standard way to keep a layered drawing readable without
 * pretending the cycle is not there. A back edge closing a loop only through
 * boxes, not ports, is left out of the ranking all the same, but not drawn
 * as feedback. */
void NodeGraph::assignLayers (void)
{
    const int n = (int)boxes_.size();

    vector< vector<int> > out(n);       /* box -> outgoing edge indices */

    for (size_t e = 0; e < edges_.size(); e++)
    {
        out[edges_[e].fromBox].push_back((int)e);
        edges_[e].back = false;
    }

    /* colour: 0 unvisited, 1 on the stack, 2 done */
    vector<int> colour(n, 0);
    vector<int> stack;

    for (int start = 0; start < n; start++)
    {
        if (colour[start] != 0)
            continue;

        /* iterative DFS: the largest graph is 56 nodes, but recursion here
           would still be a needless stack risk */
        vector< pair<int, size_t> > work;

        work.push_back(make_pair(start, (size_t)0));
        colour[start] = 1;

        while (!work.empty())
        {
            int u = work.back().first;
            size_t &k = work.back().second;

            if (k < out[u].size())
            {
                Edge &e = edges_[out[u][k]];

                k++;

                if (colour[e.toBox] == 1)
                    e.back = true;
                else if (colour[e.toBox] == 0)
                {
                    colour[e.toBox] = 1;
                    work.push_back(make_pair(e.toBox, (size_t)0));
                }
            }
            else
            {
                colour[u] = 2;
                work.pop_back();
            }
        }
    }

    /* Every loop the signal goes round has a back edge in it, so asking
       each one whether the signal into it comes back to it finds them all. */
    const auto loops = [&](int b) {
        set< pair<int, int> > seen;
        vector< pair<int, int> > work(1, make_pair(edges_[b].toBox, edges_[b].toPort));

        while (!work.empty())
        {
            const Box &x = boxes_[work.back().first];
            const int box = work.back().first, in = work.back().second;

            work.pop_back();
            if (!seen.insert(make_pair(box, in)).second)
                continue;
            for (int k : out[box])
            {
                const vector<string> &r = x.ports[edges_[k].fromPort].reads;

                if (x.isUse && find(r.begin(), r.end(), x.ports[in].name) == r.end())
                    continue;
                if (k == b)
                    return true;
                work.push_back(make_pair(edges_[k].toBox, edges_[k].toPort));
            }
        }

        return false;
    };

    for (size_t e = 0; e < edges_.size(); e++)
        edges_[e].feedback = edges_[e].back && loops((int)e);

    /* longest path over the acyclic remainder */
    vector<int> indeg(n, 0);

    for (size_t e = 0; e < edges_.size(); e++)
        if (!edges_[e].back)
            indeg[edges_[e].toBox]++;

    vector<int> queue;

    for (int i = 0; i < n; i++)
    {
        boxes_[i].layer = 0;

        if (indeg[i] == 0)
            queue.push_back(i);
    }

    for (size_t q = 0; q < queue.size(); q++)
    {
        int u = queue[q];

        for (size_t k = 0; k < out[u].size(); k++)
        {
            Edge &e = edges_[out[u][k]];

            if (e.back)
                continue;

            if (boxes_[e.toBox].layer < boxes_[u].layer + 1)
                boxes_[e.toBox].layer = boxes_[u].layer + 1;

            if (--indeg[e.toBox] == 0)
                queue.push_back(e.toBox);
        }
    }

    layers_ = 0;

    for (int i = 0; i < n; i++)
        layers_ = max(layers_, boxes_[i].layer + 1);
}

/* Orders boxes within each layer to reduce crossings.
 *
 * A couple of sweeps of the barycentre heuristic -- put each box at the
 * average position of what it connects to. Not optimal, nowhere near, but it
 * is the difference between "readable" and "spaghetti" and costs almost
 * nothing at these sizes. */
void NodeGraph::orderWithinLayers (void)
{
    const int n = (int)boxes_.size();

    vector< vector<int> > inLayer(layers_);

    for (int i = 0; i < n; i++)
        inLayer[boxes_[i].layer].push_back(i);

    for (int l = 0; l < layers_; l++)
        for (size_t k = 0; k < inLayer[l].size(); k++)
            boxes_[inLayer[l][k]].order = (int)k;

    for (int sweep = 0; sweep < 4; sweep++)
    {
        bool forward = (sweep % 2) == 0;

        for (int li = 0; li < layers_; li++)
        {
            int l = forward ? li : layers_ - 1 - li;

            vector< pair<double, int> > key;

            for (size_t k = 0; k < inLayer[l].size(); k++)
            {
                int b = inLayer[l][k];
                double sum = 0;
                int cnt = 0;

                for (size_t e = 0; e < edges_.size(); e++)
                {
                    if (edges_[e].back)
                        continue;

                    if (forward && edges_[e].toBox == b)
                    {
                        sum += boxes_[edges_[e].fromBox].order;
                        cnt++;
                    }
                    else if (!forward && edges_[e].fromBox == b)
                    {
                        sum += boxes_[edges_[e].toBox].order;
                        cnt++;
                    }
                }

                key.push_back(make_pair(cnt ? sum / cnt : (double)boxes_[b].order,
                                        b));
            }

            sort(key.begin(), key.end());

            for (size_t k = 0; k < key.size(); k++)
            {
                inLayer[l][k] = key[k].second;
                boxes_[key[k].second].order = (int)k;
            }
        }
    }
}

void NodeGraph::placePorts (Box &b)
{
    int ins = 0, outs = 0;

    for (size_t k = 0; k < b.ports.size(); k++)
        if (b.ports[k].isInput) ins++; else outs++;

    b.w = BOX_W;
    b.h = BOX_HEAD + BOX_PAD * 2 + PORT_PITCH * max(max(ins, outs), 1);

    /* A control needs room under the title for its slider and readout. Its one
       port then sits beside the slider row rather than above it. */
    if (b.isControl)
        b.h = BOX_HEAD + BOX_PAD * 2 + CTL_ROW;

    /* An expression's content is a line of text, so its width is set by the
       text rather than by the port count, and it gets a row of its own above
       the ports -- drawn over them, the arithmetic and the leaf names sit on
       top of each other and neither is readable.

       No font here: this file is free of cairo as well as of gtk, and a
       layout that could only be computed with a drawing context could not be
       checked headlessly. 5.4 px per character is the monospace 9pt the
       canvas draws it in, measured; the clip in drawBox is what makes a wrong
       guess cost a truncated line rather than text outside the box. */
    if (b.isExpr)
    {
        const double wanted = 12.0 + 5.4 * (double)b.exprText.size();

        if (wanted > b.w)
            b.w = wanted;

        b.h += EXPR_ROW;
    }

    /* An attached one is a strip instead: no title bar, no ports drawn, so
       it only needs the height of a slider row. layout() sets its position;
       the size has to be right before that, because the row heights it
       stacks are computed from it. */
    if (b.isControl && b.attachedTo >= 0)
    {
        b.w = ATTACH_W;
        b.h = ATTACH_H;
        b.attachH = ATTACH_H;

        /* The port sits on the bottom edge, near the left, because the host
           is directly below and its inputs are down the left-hand side. The
           default placement puts it under a title bar this box does not have,
           which left it outside its own bounds. */
        for (size_t k = 0; k < b.ports.size(); k++)
        {
            b.ports[k].x = 10.0;
            b.ports[k].y = b.h;
        }

        return;
    }

    int i = 0, o = 0;

    const double top = BOX_HEAD + BOX_PAD + (b.isExpr ? EXPR_ROW : 0.0);

    for (size_t k = 0; k < b.ports.size(); k++)
    {
        Port &p = b.ports[k];

        if (p.isInput)
        {
            p.x = 0;
            p.y = top + PORT_PITCH * i + PORT_PITCH / 2;
            i++;
        }
        else
        {
            p.x = b.w;
            p.y = top + PORT_PITCH * o + PORT_PITCH / 2;
            o++;
        }
    }
}

double NodeGraph::exprTextRow (void)
{
    return EXPR_ROW;
}

/* Works out which controls hang off which box.
 *
 * A control with exactly one consumer belongs to that consumer and is drawn
 * against it. One with several is shared and stays a node; one with none is
 * not yet wired to anything and has nowhere to hang. */
void NodeGraph::assignAttachments (void)
{
    for (size_t b = 0; b < boxes_.size(); b++)
    {
        /* A probe knows its host from the moment it is armed -- there is
           nothing to work out, unlike a control, whose host is whichever node
           turns out to be its only consumer. Clearing it here would detach
           every panel on the next layout. */
        if (boxes_[b].isProbe)
            continue;

        boxes_[b].attachedTo = -1;
        boxes_[b].attachSlot = 0;
    }

    for (size_t b = 0; b < boxes_.size(); b++)
    {
        if (!boxes_[b].isControl)
            continue;

        int consumers = 0;
        int host = -1;

        for (size_t e = 0; e < edges_.size(); e++)
            if (edges_[e].fromBox == (int)b)
            {
                consumers++;
                host = edges_[e].toBox;
            }

        /* Not itself, and not another control -- neither would give it
           anywhere sensible to sit. */
        if (consumers == 1 && host >= 0 && host != (int)b &&
            !boxes_[host].isControl)
            boxes_[b].attachedTo = host;
    }

    /* Slots. Grouped controls are kept together and in the order the file
       declares them, so an ADSR reads A, D, S, R rather than being scattered
       through whatever else the node reads. Ungrouped ones follow. */
    for (size_t h = 0; h < boxes_.size(); h++)
    {
        vector<int> mine;

        for (size_t b = 0; b < boxes_.size(); b++)
            if (boxes_[b].attachedTo == (int)h)
                mine.push_back((int)b);

        if (mine.empty())
            continue;

        vector<int> ordered;
        vector<string> seen;

        /* Groups first, each run contiguous, in order of first appearance. */
        for (size_t i = 0; i < mine.size(); i++)
        {
            const string &g = boxes_[mine[i]].ctlGroup;

            if (g.empty())
                continue;

            bool already = false;

            for (size_t s = 0; s < seen.size(); s++)
                if (seen[s] == g)
                { already = true; break; }

            if (already)
                continue;

            seen.push_back(g);

            /* Only worth a heading if this host actually shows more than one
               of the group. A group can span several nodes -- ts1's "Filter"
               is a cutoff on one, a resonance on another -- and titling each
               single slider "Filter" three times is noise where the label
               already says what it is. */
            int here = 0;

            for (size_t j = 0; j < mine.size(); j++)
                if (boxes_[mine[j]].ctlGroup == g)
                    here++;

            for (size_t j = 0; j < mine.size(); j++)
                if (boxes_[mine[j]].ctlGroup == g)
                {
                    boxes_[mine[j]].groupHead =
                        here > 1 && (ordered.empty() ||
                                     boxes_[ordered.back()].ctlGroup != g);

                    ordered.push_back(mine[j]);
                }
        }

        for (size_t i = 0; i < mine.size(); i++)
            if (boxes_[mine[i]].ctlGroup.empty() && !boxes_[mine[i]].isProbe)
                ordered.push_back(mine[i]);

        /* Probes topmost, above every control.
         *
         * Slot 0 is the top of the stack, so this puts them furthest from the
         * host. They read as a separate thing from the knobs, which they are:
         * a control is something you turn and a probe is something you watch.
         * Interleaving them by declaration order would put a scope between two
         * sliders of the same envelope, which control groups went to some trouble to keep
         * together. */
        vector<int> withProbes;

        for (size_t i = 0; i < mine.size(); i++)
            if (boxes_[mine[i]].isProbe)
                withProbes.push_back(mine[i]);

        for (size_t i = 0; i < ordered.size(); i++)
            withProbes.push_back(ordered[i]);

        for (size_t i = 0; i < withProbes.size(); i++)
            boxes_[withProbes[i]].attachSlot = (int)i;
    }
}

/* The strip height for a host: its attached controls stacked, plus a slim
   heading for each group among them. */
static double stripHeight (const vector<NodeGraph::Box> &boxes, int host)
{
    int n = 0;
    double total = 0;

    /* Summed rather than counted and multiplied by ATTACH_H, because a probe
       panel is as tall as its visual module asked for -- 24 for a meter, 96
       for a spectrogram -- and a stack that assumed one height would draw them
       on top of each other. */
    for (size_t b = 0; b < boxes.size(); b++)
        if (boxes[b].attachedTo == host)
        {
            n++;
            total += boxes[b].attachH;

            if (boxes[b].groupHead)
                total += GROUP_HEAD;
        }

    if (n == 0)
        return 0;

    return total + (n - 1) * ATTACH_GAP;
}

void NodeGraph::layout (void)
{
    if (boxes_.empty())
    {
        width_ = height_ = 0;
        layers_ = 0;
        return;
    }

    assignAttachments();
    assignLayers();

    /* A control that several nodes share cannot attach to any one of them, so
     * it stays a box -- but longest-path layering puts it in layer 0, because
     * it has no inputs, which is as far from its consumers as the canvas
     * goes. @waveform in organ0.dsp drives four nodes in the middle of the
     * patch and was being drawn at the far left with four long wires crossing
     * everything.
     *
     * Moved to just before its earliest consumer. Nothing points at it, so
     * nothing can be made to point backwards by moving it right. */
    for (size_t b = 0; b < boxes_.size(); b++)
    {
        if (!boxes_[b].isControl || boxes_[b].attachedTo >= 0)
            continue;

        int earliest = -1;

        for (size_t e = 0; e < edges_.size(); e++)
            if (edges_[e].fromBox == (int)b)
            {
                const int l = boxes_[edges_[e].toBox].layer;

                if (earliest < 0 || l < earliest)
                    earliest = l;
            }

        if (earliest > 0)
            boxes_[b].layer = earliest - 1;
    }

    for (size_t i = 0; i < boxes_.size(); i++)
        placePorts(boxes_[i]);

    orderWithinLayers();

    /* Columns are as wide as their widest box; rows stack by height.
     *
     * An attached control is not a column member -- it rides along with its
     * host and is positioned afterwards. Leaving it in was what put thirteen
     * of them in a column down the left edge of ts1.dsp, taller than the
     * signal path they belonged to. */
    vector< vector<int> > inLayer(layers_);

    for (size_t i = 0; i < boxes_.size(); i++)
        if (boxes_[i].attachedTo < 0)
            inLayer[boxes_[i].layer].push_back((int)i);

    for (int l = 0; l < layers_; l++)
        sort(inLayer[l].begin(), inLayer[l].end(), ByOrder(boxes_));

    /* tallest column first, so the rest can be centred against it */
    double tallest = 0;

    for (int l = 0; l < layers_; l++)
    {
        double h = 0;

        for (size_t k = 0; k < inLayer[l].size(); k++)
        {
            const double sh = stripHeight(boxes_, inLayer[l][k]);

            h += boxes_[inLayer[l][k]].h +
                 (sh > 0 ? sh + ATTACH_PAD : 0) + ROW_GAP;
        }

        tallest = max(tallest, h - ROW_GAP);
    }

    /* How many layers go in a band.
     *
     * Everything is the same width, so this is arithmetic rather than a
     * packing problem: work out how many columns fit, then divide the layers
     * evenly between that many bands so the last one is not a stub. */
    bandSize_ = layers_;
    bands_ = 1;

    if (wrapWidth_ > 0)
    {
        const double perLayer = BOX_W + LAYER_GAP;
        const double avail = wrapWidth_ - MARGIN * 2 + LAYER_GAP;

        int fit = (int)(avail / perLayer);

        if (fit < 1)
            fit = 1;

        if (fit < layers_)
        {
            bands_ = (layers_ + fit - 1) / fit;
            bandSize_ = (layers_ + bands_ - 1) / bands_;
        }
    }

    /* Each band is as tall as its tallest column, and they stack. */
    vector<double> bandTop(bands_, 0.0);
    vector<double> bandHigh(bands_, 0.0);

    for (int l = 0; l < layers_; l++)
    {
        double h = 0;

        for (size_t k = 0; k < inLayer[l].size(); k++)
        {
            const double sh = stripHeight(boxes_, inLayer[l][k]);

            h += boxes_[inLayer[l][k]].h +
                 (sh > 0 ? sh + ATTACH_PAD : 0) + ROW_GAP;
        }

        h -= ROW_GAP;

        const int band = l / bandSize_;

        bandHigh[band] = max(bandHigh[band], h);
    }

    {
        double top = MARGIN;

        for (int i = 0; i < bands_; i++)
        {
            bandTop[i] = top;
            top += bandHigh[i] + BAND_GAP;
        }
    }

    double x = MARGIN;
    double widest_ = 0;
    int lastBand = 0;

    for (int l = 0; l < layers_; l++)
    {
        const int band = l / bandSize_;

        /* A new band starts back at the left margin, below the last. */
        if (band != lastBand)
        {
            widest_ = max(widest_, x - LAYER_GAP + MARGIN);
            x = MARGIN;
            lastBand = band;
        }

        double h = 0;

        for (size_t k = 0; k < inLayer[l].size(); k++)
        {
            const double sh = stripHeight(boxes_, inLayer[l][k]);

            h += boxes_[inLayer[l][k]].h +
                 (sh > 0 ? sh + ATTACH_PAD : 0) + ROW_GAP;
        }

        h -= ROW_GAP;

        /* Centring keeps a one-box column beside the middle of a six-box one,
           which shortens the wires and stops the drawing looking top-heavy.
           Within its own band, when wrapped. */
        double y = bandTop[band] + (bandHigh[band] - h) / 2.0;
        double widest = 0;

        for (size_t k = 0; k < inLayer[l].size(); k++)
        {
            Box &b = boxes_[inLayer[l][k]];

            const double sh = stripHeight(boxes_, inLayer[l][k]);
            const double rowH = b.h + (sh > 0 ? sh + ATTACH_PAD : 0);

            b.x = x;

            /* The strips occupy the top of the row; the host sits under
               them. */
            b.y = y + (sh > 0 ? sh + ATTACH_PAD : 0);

            y += rowH + ROW_GAP;
            widest = max(widest, b.w);
        }

        x += widest + LAYER_GAP;
    }

    /* Now the strips, stacked directly above the host they belong to. */
    for (size_t b = 0; b < boxes_.size(); b++)
    {
        Box &c = boxes_[b];

        if (c.attachedTo < 0)
            continue;

        const Box &host = boxes_[c.attachedTo];
        const double sh = stripHeight(boxes_, c.attachedTo);

        c.w = ATTACH_W;
        c.h = c.attachH;
        c.x = host.x;

        /* Walk the stack rather than multiplying: a group heading pushes
           everything below it down by its own height, and since probe panels
           joined the stack the rows are no longer all one height either. */
        double dy = 0;

        for (int slot = 0; slot < c.attachSlot; slot++)
            for (size_t k = 0; k < boxes_.size(); k++)
                if (boxes_[k].attachedTo == c.attachedTo &&
                    boxes_[k].attachSlot == slot)
                {
                    if (boxes_[k].groupHead)
                        dy += GROUP_HEAD;

                    dy += boxes_[k].attachH + ATTACH_GAP;
                }

        if (c.groupHead)
            dy += GROUP_HEAD;

        c.y = host.y - ATTACH_PAD - sh + dy;
    }

    width_ = max(widest_, x - LAYER_GAP + MARGIN);

    if (bands_ > 1)
    {
        height_ = bandTop[bands_ - 1] + bandHigh[bands_ - 1] + MARGIN;
    }
    else
        height_ = tallest + MARGIN * 2;
}

int NodeGraph::feedbackCount (void) const
{
    int n = 0;

    for (size_t e = 0; e < edges_.size(); e++)
        if (edges_[e].feedback)
            n++;

    return n;
}

/* Moves a box, and brings its attached controls with it.
 *
 * A strip's position is not its own: layout() stacks it directly above the box
 * it belongs to, and being there is most of what says which box that is. But
 * strips are stored as ordinary boxes, so anything that moved a host on its
 * own -- dragging it, or NodeLayout::apply restoring a saved position -- left
 * its strips behind, floating over whatever was underneath.
 *
 * Done here rather than in the drag handler so it covers every caller,
 * including the ones added later. */
void NodeGraph::moveSelection (const vector<int> &sel, double dx, double dy)
{
    bool first = true;
    double minX = 0, minY = 0;

    for (size_t i = 0; i < sel.size(); i++)
    {
        if (sel[i] < 0 || sel[i] >= (int)boxes_.size())
            continue;

        const Box &b = boxes_[sel[i]];

        if (first || b.x < minX) minX = b.x;
        if (first || b.y < minY) minY = b.y;

        first = false;
    }

    if (first)
        return;             /* nothing selectable in the list */

    if (minX + dx < 0) dx = -minX;
    if (minY + dy < 0) dy = -minY;

    for (size_t i = 0; i < sel.size(); i++)
    {
        if (sel[i] < 0 || sel[i] >= (int)boxes_.size())
            continue;

        const Box &b = boxes_[sel[i]];

        moveBox(sel[i], b.x + dx, b.y + dy);
    }
}

void NodeGraph::boxesIn (double x0, double y0, double x1, double y1,
                         vector<int> &out) const
{
    out.clear();

    /* Dragged in any direction, so normalise rather than trusting the order
       the two corners arrived in. */
    if (x1 < x0) { const double t = x0; x0 = x1; x1 = t; }
    if (y1 < y0) { const double t = y0; y0 = y1; y1 = t; }

    for (size_t b = 0; b < boxes_.size(); b++)
    {
        const Box &bx = boxes_[b];

        if (bx.attachedTo >= 0)
            continue;

        if (bx.x + bx.w < x0 || bx.x > x1 ||
            bx.y + bx.h < y0 || bx.y > y1)
            continue;

        out.push_back((int)b);
    }
}

/* ------------------------------------------------------------------------
 * Probes. See the Box comment in NodeGraph.h for why these are boxes.
 * ------------------------------------------------------------------------ */

int NodeGraph::probeAt (int host, const string &arg) const
{
    for (size_t b = 0; b < boxes_.size(); b++)
        if (boxes_[b].isProbe && boxes_[b].attachedTo == host &&
            boxes_[b].probeArg == arg)
            return (int)b;

    return -1;
}

int NodeGraph::addProbe (int host, const string &arg, const string &visual,
                         double height)
{
    if (host < 0 || host >= (int)boxes_.size())
        return -1;

    /* Not on a control and not on another probe: neither has an output worth
       watching, and a panel on a panel has nowhere to sit. */
    if (boxes_[host].isControl || boxes_[host].isProbe)
        return -1;

    /* The port has to exist and has to be an output. Probing an input would
       show whatever is arriving rather than what this node produces, which is
       the neighbouring node's business and is where its own panel would go. */
    bool found = false;

    for (size_t p = 0; p < boxes_[host].ports.size() && !found; p++)
        if (!boxes_[host].ports[p].isInput && boxes_[host].ports[p].name == arg)
            found = true;

    if (!found)
        return -1;

    /* Idempotent, like thSynth::armProbe reusing a slot. Arming the same point
       twice from a menu is an easy thing to do and two panels showing the same
       signal is never what was meant. */
    /* One height rule, applied on both paths. Re-arming with a different
       module used to take its height straight, so a caller that got the
       arithmetic wrong produced a panel nothing could see -- and it left
       `plugin' and `h' describing the module that had just been replaced,
       which the canvas draws from. */
    const double panelH = height > 0 ? height : ATTACH_H;

    const int existing = probeAt(host, arg);

    if (existing >= 0)
    {
        boxes_[existing].plugin = visual;
        boxes_[existing].probeVisual = visual;
        boxes_[existing].attachH = panelH;
        boxes_[existing].h = panelH;

        return existing;
    }

    Box p;

    p.name = boxes_[host].name;
    p.plugin = visual;
    p.isProbe = true;
    p.probeArg = arg;
    p.probeVisual = visual;
    p.attachedTo = host;
    p.attachH = panelH;
    p.w = ATTACH_W;
    p.h = panelH;

    boxes_.push_back(p);

    return (int)boxes_.size() - 1;
}

void NodeGraph::removeProbe (int box)
{
    if (box < 0 || box >= (int)boxes_.size() || !boxes_[box].isProbe)
        return;

    boxes_.erase(boxes_.begin() + box);

    /* Every box index above the hole moved down, and edges and attachments
       hold indices. A probe has no edges of its own, but the boxes after it
       certainly do. */
    for (size_t e = 0; e < edges_.size(); e++)
    {
        if (edges_[e].fromBox > box) edges_[e].fromBox--;
        if (edges_[e].toBox > box)   edges_[e].toBox--;
    }

    for (size_t b = 0; b < boxes_.size(); b++)
        if (boxes_[b].attachedTo > box)
            boxes_[b].attachedTo--;
}

void NodeGraph::placeNear (int index, double cx, double cy)
{
    if (index < 0 || index >= (int)boxes_.size())
        return;

    double x = std::max(0.0, cx - boxes_[index].w / 2);
    double y = std::max(0.0, cy - boxes_[index].h / 2);

    for (bool clear = false; !clear; )
    {
        clear = true;

        for (int b = 0; b < (int)boxes_.size(); b++)
            if (b != index && boxes_[b].attachedTo < 0 &&
                std::fabs(boxes_[b].x - x) < 12 &&
                std::fabs(boxes_[b].y - y) < 12)
            {
                x += 24;
                y += 24;
                clear = false;
            }
    }

    moveBox(index, x, y);
    refreshExtent();
}

void NodeGraph::moveBox (int index, double x, double y)
{
    if (index < 0 || index >= (int)boxes_.size())
        return;

    /* A strip has no position of its own to set: it is wherever its host is.
       Accepting the move would be the same bug seen from the other side. */
    if (boxes_[index].attachedTo >= 0)
        return;

    const double dx = x - boxes_[index].x;
    const double dy = y - boxes_[index].y;

    boxes_[index].x = x;
    boxes_[index].y = y;

    for (size_t b = 0; b < boxes_.size(); b++)
        if (boxes_[b].attachedTo == index)
        {
            boxes_[b].x += dx;
            boxes_[b].y += dy;
        }
}

void NodeGraph::refreshExtent (void)
{
    double w = 0, h = 0;

    for (size_t i = 0; i < boxes_.size(); i++)
    {
        w = max(w, boxes_[i].x + boxes_[i].w);
        h = max(h, boxes_[i].y + boxes_[i].h);
    }

    width_ = w + MARGIN;
    height_ = h + MARGIN;
}

int NodeGraph::boxAt (double x, double y) const
{
    /* Backwards: the canvas draws in order, so the last box drawn is the one
       on top and should be the one picked. */
    for (int i = (int)boxes_.size() - 1; i >= 0; i--)
    {
        const Box &b = boxes_[i];

        if (x >= b.x && x <= b.x + b.w && y >= b.y && y <= b.y + b.h)
            return i;
    }

    return -1;
}

bool NodeGraph::tapAt (int box, int port, string &node, string &arg) const
{
    if (box < 0 || box >= (int)boxes_.size())
        return false;

    const Box &b = boxes_[box];

    if (port < 0 || port >= (int)b.ports.size() || b.isControl ||
        b.isProbe || (b.isExpr && b.ports[port].isInput))
        return false;

    /* No one point in the graph carries it: a use's input is its binding,
       written in wherever its template reads it; a port of one that is
       arithmetic, and a binding's arithmetic, are written out at every
       read. */
    if ((b.isUse && (b.ports[port].isInput || b.ports[port].tapNode.empty())) ||
        (b.isExpr && b.exprOutNode.empty()))
        return false;

    node = b.name;
    arg = b.ports[port].name;

    return true;
}

void NodeGraph::portPos (int box, int port, double &x, double &y) const
{
    x = y = 0;

    if (box < 0 || box >= (int)boxes_.size())
        return;

    const Box &b = boxes_[box];

    if (port < 0 || port >= (int)b.ports.size())
        return;

    x = b.x + b.ports[port].x;
    y = b.y + b.ports[port].y;
}

bool NodeGraph::portAt (double x, double y, int &box, int &port,
                        double slack) const
{
    double best = slack * slack;
    bool found = false;

    for (int i = (int)boxes_.size() - 1; i >= 0; i--)
    {
        const Box &b = boxes_[i];

        /* A strip has no port *handle* to grab -- the wire it owns is still
           drawn, but there is nowhere on the strip to start a new one.

           It is one row tall and almost all of that row is the slider, so a
           handle would sit underneath it and steal the click. Dragging on a
           strip means moving the slider, which is the only thing anyone wants
           to do there; a control that needs rewiring is rewired at the other
           end, on the node whose input it drives. */
        if (b.attachedTo >= 0)
            continue;

        /* A port handle sits on the box edge, so the search area has to
           straddle it rather than being clipped to the box. */
        if (x < b.x - slack || x > b.x + b.w + slack ||
            y < b.y - slack || y > b.y + b.h + slack)
            continue;

        for (size_t k = 0; k < b.ports.size(); k++)
        {
            const double dx = x - (b.x + b.ports[k].x);
            const double dy = y - (b.y + b.ports[k].y);
            const double d2 = dx * dx + dy * dy;

            if (d2 <= best)
            {
                best = d2;
                box = i;
                port = (int)k;
                found = true;
            }
        }
    }

    return found;
}

int NodeGraph::boxByName (const string &name) const
{
    map<string, int>::const_iterator f = byName_.find(name);

    return (f == byName_.end()) ? -1 : f->second;
}

bool NodeGraph::canConnect (int fromBox, int fromPort, int toBox, int toPort,
                            string &why) const
{
    why.clear();

    if (fromBox < 0 || fromBox >= (int)boxes_.size() ||
        toBox < 0 || toBox >= (int)boxes_.size())
    { why = "no such node"; return false; }

    const Box &fb = boxes_[fromBox];
    const Box &tb = boxes_[toBox];

    if (fromPort < 0 || fromPort >= (int)fb.ports.size() ||
        toPort < 0 || toPort >= (int)tb.ports.size())
    { why = "no such port"; return false; }

    if (fb.ports[fromPort].isInput)
    { why = "wires start at an output"; return false; }

    if (!tb.ports[toPort].isInput)
    { why = "wires end at an input"; return false; }

    /* Box, not node: the io node's two halves share a name, and connecting
       the MIDI source into the audio sink is exactly what a DSP does. The
       message says "box" for the same reason -- phrased as a rule about nodes
       it would read as forbidding something three shipped DSPs do. */
    if (fromBox == toBox)
    { why = "a box cannot feed itself"; return false; }

    /* An expression is read-only until its text can be edited in place.
     *
     * Neither end of one is a node in the file: its inputs are leaves of the
     * arithmetic and its output is the arg the arithmetic was written on.
     * There is no line for a writer to rewrite that would not amount to
     * re-emitting the author's expression with a wire in place of a term.
     * Removing the whole thing is a different gesture and still works --
     * disconnect rewrites the arg to `= 0'. */
    if (fb.isExpr)
    { why = "an expression's output is the arg it is written on"; return false; }

    if (tb.isExpr)
    { why = "an expression's inputs are its text"; return false; }

    for (size_t k = 0; k < tb.params.size(); k++)
        if (tb.params[k].isExpr && tb.params[k].name == tb.ports[toPort].name)
        { why = "that parameter is an expression"; return false; }

    return true;
}

/* Horizontal-tangent cubic: wires leave an output rightwards and enter an
   input from the left, which reads as flow even where one doubles back. The
   control offset grows with distance so long wires bow more. */
void NodeGraph::edgeCurve (int edge, double *xs, double *ys) const
{
    for (int i = 0; i < 4; i++)
        xs[i] = ys[i] = 0;

    if (edge < 0 || edge >= (int)edges_.size())
        return;

    const Edge &e = edges_[edge];

    double x1, y1, x2, y2;

    portPos(e.fromBox, e.fromPort, x1, y1);
    portPos(e.toBox, e.toPort, x2, y2);

    /* A strip drops to the port it drives on the box below it. Vertical
       tangents, not horizontal: this wire goes down, and the standard curve
       would swing it out sideways to no purpose.
    
       It matters that this is drawn at all. Sitting a strip on a node says it
       belongs to that node, but a node has several inputs and adjacency does
       not say which one -- that is exactly what the wire is for. */
    if (boxes_[e.fromBox].attachedTo == e.toBox)
    {
        const double reach = max(12.0, (y2 - y1) * 0.6);

        xs[0] = x1;  ys[0] = y1;
        xs[1] = x1;  ys[1] = y1 + reach;
        xs[2] = x2 - reach;  ys[2] = y2;
        xs[3] = x2;  ys[3] = y2;

        return;
    }

    double reach = (x2 - x1) * 0.5;

    if (reach < 30.0)
        reach = 30.0 + (x1 - x2) * 0.25;    /* a back edge needs a wider bow */

    xs[0] = x1;          ys[0] = y1;
    xs[1] = x1 + reach;  ys[1] = y1;
    xs[2] = x2 - reach;  ys[2] = y2;
    xs[3] = x2;          ys[3] = y2;
}

int NodeGraph::edgeAt (double x, double y, double slack) const
{
    int best = -1;
    double bestD = slack * slack;

    for (size_t e = 0; e < edges_.size(); e++)
    {
        double xs[4], ys[4];

        edgeCurve((int)e, xs, ys);

        /* A cubic stays inside the convex hull of its control points, so the
           bounding box of those four -- grown by the slack -- is a sound
           rejection test and costs four comparisons instead of 33 distance
           calculations. This runs on every pointer motion over a graph with
           up to 3094 wires, which is where it matters. */
        double bx0 = xs[0], bx1 = xs[0], by0 = ys[0], by1 = ys[0];

        for (int i = 1; i < 4; i++)
        {
            if (xs[i] < bx0) bx0 = xs[i];
            if (xs[i] > bx1) bx1 = xs[i];
            if (ys[i] < by0) by0 = ys[i];
            if (ys[i] > by1) by1 = ys[i];
        }

        if (x < bx0 - slack || x > bx1 + slack ||
            y < by0 - slack || y > by1 + slack)
            continue;

        /* Sampled rather than solved. Thirty-two points on a wire that is at
           most a few hundred pixels long puts them within a few pixels of each
           other, which is finer than the slack being tested against. */
        for (int i = 0; i <= 32; i++)
        {
            const double t = i / 32.0;
            const double u = 1.0 - t;

            const double bx = u*u*u*xs[0] + 3*u*u*t*xs[1] +
                              3*u*t*t*xs[2] + t*t*t*xs[3];
            const double by = u*u*u*ys[0] + 3*u*u*t*ys[1] +
                              3*u*t*t*ys[2] + t*t*t*ys[3];

            const double dx = bx - x, dy = by - y;
            const double d = dx * dx + dy * dy;

            if (d < bestD)
            {
                bestD = d;
                best = (int)e;
            }
        }
    }

    return best;
}

bool NodeGraph::connect (int fromBox, int fromPort, int toBox, int toPort,
                         string &why)
{
    if (!canConnect(fromBox, fromPort, toBox, toPort, why))
        return false;

    /* One right-hand side per arg: a second wire into the same input is not
       something the grammar can express, so this replaces rather than adds. */
    for (size_t e = 0; e < edges_.size(); e++)
        if (edges_[e].toBox == toBox && edges_[e].toPort == toPort)
        {
            edges_.erase(edges_.begin() + e);
            break;
        }

    Edge e;

    e.fromBox = fromBox;
    e.fromPort = fromPort;
    e.toBox = toBox;
    e.toPort = toPort;

    edges_.push_back(e);

    /* Keep the parameter snapshot honest, so the panel agrees with the canvas
       without waiting for a save and a reparse. */
    Box &tb = boxes_[toBox];

    const string src = boxes_[fromBox].name + "->" +
                       boxes_[fromBox].ports[fromPort].name;

    for (size_t k = 0; k < tb.params.size(); k++)
        if (tb.params[k].name == tb.ports[toPort].name)
        {
            tb.params[k].kind = Param::POINTER;
            tb.params[k].source = src;
            tb.params[k].hasValue = false;
            return true;
        }

    /* Wiring into an io arg that was, until this moment, a constant other
       nodes read: build() gave its param to the source half, and the wire has
       just made it an input on the sink. Move it rather than letting the push
       below make a second copy -- the panel would show the arg twice, once as
       a value and once as a wire, until the next save and reparse. */
    if (tb.isIoSink)
        for (size_t b = 0; b < boxes_.size(); b++)
        {
            if (!boxes_[b].isIoSource || boxes_[b].name != tb.name)
                continue;

            Box &other = boxes_[b];

            for (size_t k = 0; k < other.params.size(); k++)
                if (other.params[k].name == tb.ports[toPort].name)
                {
                    Param moved = other.params[k];

                    moved.kind = Param::POINTER;
                    moved.source = src;
                    moved.hasValue = false;
                    moved.isPort = true;

                    other.params.erase(other.params.begin() + k);
                    tb.params.push_back(moved);

                    return true;
                }

            break;
        }

    Param p;

    p.name = tb.ports[toPort].name;
    p.kind = Param::POINTER;
    p.source = src;
    p.isPort = true;

    tb.params.push_back(p);

    return true;
}

void NodeGraph::removeEdge (int edge)
{
    if (edge < 0 || edge >= (int)edges_.size())
        return;

    const Edge e = edges_[edge];

    edges_.erase(edges_.begin() + edge);

    Box &tb = boxes_[e.toBox];

    for (size_t k = 0; k < tb.params.size(); k++)
        if (tb.params[k].name == tb.ports[e.toPort].name)
        {
            tb.params[k].kind = Param::VALUE;
            tb.params[k].source.clear();
            tb.params[k].value = 0;
            tb.params[k].hasValue = true;
            break;
        }
}

bool NodeGraph::sliderGeometry (int box, double &x0, double &x1, double &y,
                                double &handleX) const
{
    x0 = x1 = y = handleX = 0;

    if (box < 0 || box >= (int)boxes_.size())
        return false;

    const Box &b = boxes_[box];

    if (!b.isControl)
        return false;

    if (b.attachedTo >= 0)
    {
        /* The strip is label, track, number on one line. The track takes the
           middle, leaving room either side for the two pieces of text; the
           number is five or six characters (NodeCanvas.cpp, compactValue). */
        x0 = b.x + ATTACH_W * stripLabelShare();
        x1 = b.x + ATTACH_W - 34.0;
        y = b.y + ATTACH_H * 0.5;
    }
    else
    {
        x0 = b.x + CTL_INSET;
        x1 = b.x + b.w - CTL_INSET;
        y = b.y + BOX_HEAD + BOX_PAD + CTL_ROW * 0.5;
    }

    const double lo = b.ctlDrawMin(), hi = b.ctlDrawMax();

    const double span = (hi > lo) ? (hi - lo) : 1.0;

    double t = ((double)b.ctlValue - lo) / span;

    if (t < 0) t = 0;
    if (t > 1) t = 1;

    handleX = x0 + t * (x1 - x0);

    return true;
}

int NodeGraph::sliderAt (double x, double y) const
{
    for (int i = (int)boxes_.size() - 1; i >= 0; i--)
    {
        if (!boxes_[i].isControl)
            continue;

        double x0, x1, ty, hx;

        if (!sliderGeometry(i, x0, x1, ty, hx))
            continue;

        /* The whole slider row is the target, not just the handle. Clicking
           anywhere on the track should jump the value there -- hunting for a
           five-pixel handle is unpleasant at any zoom. */
        const double reach = (boxes_[i].attachedTo >= 0)
                             ? ATTACH_H * 0.5 : CTL_ROW * 0.5;

        if (x >= x0 - CTL_HANDLE && x <= x1 + CTL_HANDLE &&
            y >= ty - reach && y <= ty + reach)
            return i;
    }

    return -1;
}

float NodeGraph::sliderValueAt (int box, double x) const
{
    double x0, x1, y, hx;

    if (!sliderGeometry(box, x0, x1, y, hx))
        return 0;

    const Box &b = boxes_[box];

    if (x1 <= x0)
        return b.ctlDrawMin();

    double t = (x - x0) / (x1 - x0);

    if (t < 0) t = 0;
    if (t > 1) t = 1;

    const double lo = b.ctlDrawMin(), hi = b.ctlDrawMax();

    return (float)(lo + t * (hi - lo));
}

/* The name of the value a control is currently on.
 *
 * Out of line and returning a reference to a static empty string rather than by
 * value: this is asked once per control per frame while a visualizer redraws
 * the canvas, and docs/NODE_EDITOR.md's whole argument for redrawing everything
 * rests on that frame costing 0.8 ms. */
const string &NodeGraph::Box::ctlValueName (void) const
{
    static const string none;

    if (ctlValueNames.empty())
        return none;

    /* Truncating, because that is what the plugin does: `switch ((int)x)'
       cannot tell 3.4 from 3, so neither should the label above it. */
    const int i = (int)ctlValue;

    if (i < 0 || i >= (int)ctlValueNames.size())
        return none;

    return ctlValueNames[i];
}

/* The range a control is drawn over, which is not always the one it declares.
 *
 * A list of names carries its own range. Not 0..size-1, though: 0..*the named
 * ones*. osc::window declares six waveform indices and implements 0, 2 and 3,
 * so its list names three and leaves holes at 1, 4 and 5 -- and a track running
 * to 5 would spend its last two fifths on values the plugin's switch has no
 * case for. The ends of the track are the first and last value that mean
 * something.
 *
 * A loop rather than two more members, because the alternative is state that
 * can disagree with the list beside it, and six emptiness tests per box per
 * frame is nothing against the 0.8 ms docs/NODE_EDITOR.md measures a whole canvas
 * repaint at. */
float NodeGraph::Box::ctlDrawMin (void) const
{
    for (size_t i = 0; i < ctlValueNames.size(); i++)
        if (!ctlValueNames[i].empty())
            return (float)i;

    return ctlMin;
}

float NodeGraph::Box::ctlDrawMax (void) const
{
    for (size_t i = ctlValueNames.size(); i > 0; i--)
        if (!ctlValueNames[i - 1].empty())
            return (float)(i - 1);

    return ctlMax;
}

float NodeGraph::Box::ctlSnap (float value) const
{
    /* Named values: the nearest one that has a name. Ties go to the lower,
       which is arbitrary but has to be decided somewhere. */
    if (!ctlValueNames.empty())
    {
        int best = -1;
        double bestDist = 0;

        for (size_t i = 0; i < ctlValueNames.size(); i++)
        {
            if (ctlValueNames[i].empty())
                continue;

            const double d = fabs((double)value - (double)i);

            if (best < 0 || d < bestDist)
            {
                best = (int)i;
                bestDist = d;
            }
        }

        if (best >= 0)
            return (float)best;

        /* A list of nothing but holes describes no values at all. Falling
           through leaves the value alone, which beats inventing one. */
    }

    const double lo = ctlDrawMin(), hi = ctlDrawMax();

    /* A multiple of the step, measured from zero rather than from the bottom of
     * the range.
     *
     * Deliberate, and the reason is what a step means here: the plugin reads
     * the arg `(int)x', so the values it can tell apart are the whole numbers,
     * and whole numbers are counted from zero. Measuring the grid from a range
     * that begins at 0.5 would give 0.5, 1.5, 2.5 -- every one of which the
     * plugin truncates to the same integer as its neighbour, so the control
     * would have twice as many positions as it has effects.
     *
     * The clamping is part of the same sum rather than a separate pass
     * afterwards. Rounding and then clamping lets the clamp put the value back
     * off the grid whenever a bound is not itself a multiple: a range of
     * 0.3..8 with a step of 1 would round 0.4 down to 0 and then clamp it up to
     * 0.3, which is neither a step nor what anybody asked for. So a bound
     * pushes *inwards to the next multiple*. */
    if (ctlStep > 0)
    {
        const double step = ctlStep;

        double snapped = floor((double)value / step + 0.5) * step;

        if (snapped < lo)
            snapped = ceil(lo / step) * step;

        if (snapped > hi)
            snapped = floor(hi / step) * step;

        /* A range too narrow to contain a single multiple. Nothing legal
           exists, so the range wins and the step gives way -- a value outside
           the declared bounds would be worse than one off the grid. */
        if (snapped < lo || snapped > hi)
            return (float)((value < lo) ? lo : (value > hi ? hi : value));

        return (float)snapped;
    }

    if (value < lo) return (float)lo;
    if (value > hi) return (float)hi;

    return value;
}

void NodeGraph::setParamValue (int box, const string &arg, float value)
{
    if (box < 0 || box >= (int)boxes_.size())
        return;

    for (Param &p : boxes_[box].params)
        if (p.name == arg && p.hasValue)
            p.value = value;
}

void NodeGraph::setControlValue (int box, float value)
{
    if (box < 0 || box >= (int)boxes_.size() || !boxes_[box].isControl)
        return;

    Box &b = boxes_[box];

    /* ctlSnap does the clamping too -- see there for why the two cannot be
       separate passes.
     *
     * Here rather than in sliderValueAt(), because a drag is not the only way a
     * value arrives -- the parameter panel and a reload both come through this
     * -- and a control that snaps when dragged and not when typed into is worse
     * than one that never snaps. */
    value = b.ctlSnap(value);

    b.ctlValue = value;

    /* Everything reading this control shows the new number straight away.
     *
     * The name is built once. Inside the loop it was a fresh allocation per
     * parameter inspected, on every motion event of a slider drag. */
    const string source = "@" + b.ctlArg;

    for (size_t i = 0; i < boxes_.size(); i++)
        for (size_t k = 0; k < boxes_[i].params.size(); k++)
            if (boxes_[i].params[k].kind == Param::CHANARG &&
                boxes_[i].params[k].source == source)
            {
                boxes_[i].params[k].value = value;
                boxes_[i].params[k].hasValue = true;
            }
}

bool NodeGraph::buildInside (thSynthTree *tree, const string &path)
{
    boxes_.clear();
    edges_.clear();
    byName_.clear();
    inside_ = true;

    if (tree == NULL)
        return false;

    const thUseBox *u = NULL;

    for (const thUseBox &x : tree->templateRecord().uses)
        if (x.name == path)
            u = &x;
    if (u == NULL)
        return false;

    Box in, out;

    in.name = "parameters";
    out.name = "ports";
    for (const thUseParam &q : u->params)
    {
        Param prm;

        prm.name = q.name;
        prm.kind = Param::TEXT;
        prm.source = q.bound ? q.binding.text : q.knob.empty() ? "" : "@" + q.knob;
        in.params.push_back(prm);
        if (q.isString)
            continue;

        Port port;

        port.name = q.name;
        port.isInput = false;
        port.x = port.y = 0;
        in.ports.push_back(port);
    }
    boxes_.push_back(in);
    boxes_.push_back(out);
    byName_[in.name] = 0;
    byName_[out.name] = 1;

    for (const thUseNode &n : u->nodes)
    {
        const auto t = tree->nodes().find(n.name);

        if (t == tree->nodes().end() || t->second == NULL)
            continue;
        boxes_.push_back(nodeBox(tree, t->second));
        byName_[n.name] = (int)boxes_.size() - 1;
    }
    for (const thUseBox &x : tree->templateRecord().uses)
        if (x.parent == path)
        {
            boxes_.push_back(useBox(tree, x));
            byName_[x.name] = (int)boxes_.size() - 1;
        }

    /* A leaf as the template writes it: `@p' its parameter, `n->port' its
       node or inner use, named here as written out. */
    const Resolve resolve = [&](const thUseLeaf &l, string &port) {
        port = l.isChan ? l.node : l.arg;
        if (l.isChan)
            return findPort(boxes_[0], l.node, false) < 0 ? -1 : 0;

        const auto f = byName_.find(path + "." + l.node);

        return f == byName_.end() ? -1 : f->second;
    };

    for (const thUseNode &n : u->nodes)
    {
        const auto b = byName_.find(n.name);

        if (b == byName_.end())
            continue;
        for (const auto &a : n.args)
        {
            /* A string parameter has no port: its name is shown. */
            string unused;
            bool wired = false;

            for (const thUseLeaf &l : a.second.leaves)
                wired = wired || resolve(l, unused) >= 0;
            if (!wired)
                continue;
            feedText(tree, n.name + "." + a.first, a.second, b->second, a.first, resolve);
            for (Param &prm : boxes_[b->second].params)
                if (prm.name == a.first)
                {
                    prm.kind = Param::POINTER;
                    prm.source = a.second.text;
                    prm.isExpr = !(a.second.leaves.size() == 1 &&
                                   a.second.text == spelled(a.second.leaves[0]));
                    prm.hasValue = false;
                }
        }
    }
    for (const thUseBox &x : tree->templateRecord().uses)
    {
        const auto b = byName_.find(x.name);

        if (x.parent != path || b == byName_.end())
            continue;
        for (const thUseParam &q : x.params)
            if (q.bound && !q.isString)
                feedText(tree, x.name + "." + q.name, q.binding, b->second, q.name, resolve);
            else if (!q.isString)
            {
                thUseLeaf knob;

                knob.isChan = true;
                knob.node = q.knob;
                wireLeaf(knob, b->second, findPort(boxes_[b->second], q.name, true), resolve);
            }
    }
    for (const thUsePort &p : u->ports)
        feedText(tree, "ports." + p.name, p.reads, 1, p.name, resolve);

    return true;
}
