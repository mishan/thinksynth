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
 * thinknode -- the node editor's model, in the page's own instance of the
 * module.
 *
 * NodeGraph, NodeEdit, NodeLayout and NodeCatalog are 4.8k lines that took
 * a corpus to get right -- the io node as two boxes, feedback arcs,
 * attached controls, splices that keep every comment -- and they include
 * only libthink, so they compile here unchanged. What is in this file is
 * the way in: build a graph from a patch's text, read what is in it, edit
 * it, and hand the new text back.
 *
 * Everything here takes and returns TEXT. In a room the document is the
 * patch: the text comes out of a CRDT and the new text goes back in as a
 * splice, and there is no file anywhere in it. That is what
 * NodeEdit::Text and NodeLayout::Text are for, and this is their caller.
 *
 * Its own translation unit, and its own synth, because it shares nothing
 * with the scheduler in thinkweb.cpp: the page's instance of the module
 * never plays anything. The synth here exists to parse a .dsp -- the
 * parser is a method on it -- and to hold the plugin manager the catalogue
 * asks for ports, and it is silent, so nothing it is handed is ever built
 * into a note.
 */

#include "config.h"

#include <stdio.h>

#include <map>
#include <string>
#include <vector>

#include <emscripten.h>

#include "think.h"

#include "thDynLib.h"
#include "thPluginManager.h"
#include "thSynth.h"

#include "cairo2d.h"
#include "cairomm/context.h"

#include "NodePanel.h"
#include "twnode.h"

#include "twdraw.h"

#include "thVisual.h"

#include "NodeCanvas.h"
#include "NodeCatalog.h"
#include "NodeEdit.h"
#include "NodeGraph.h"
#include "NodeLayout.h"
#include "thTemplates.h"

/* Where a patch handed over as text is written, so the parser can open it
   like any other file. The module's own MEMFS; nothing leaves the page. */
#define TN_FILE "/node.dsp"

namespace {

thSynth        *synth_ = NULL;
NodeGraph       graph_;
NodeCatalog     catalog_;
NodeCatalog::Entry described_;

/* What the last edit produced: the new text, the sentence a refusal came
   with, and the count of references an edit rewrote on the way. They live
   until the next edit, which is what the page reads them between. */
std::string     text_;
std::string     why_;
int             removed_ = 0;

/* The text the graph was last built from and what its header says, which
   the node panel offers (twnode.h). */
std::string     built_;
NodePanel::Header header_;

/* Each control's label as the file declares it, by name. */
std::map<std::string, std::string> labels_;

/* Each use in the last text built, by path (`player.wind'). */
struct Use
{
    std::string templ, parent;
};

std::map<std::string, Use> uses_;

/* The use being looked inside, read-only, and its view; "" at the patch.
   The patch's graph stays graph_, which every layout write and placement
   is of, so a write while looking keeps the patch's positions. */
std::string     inside_;
NodeGraph       insideGraph_;

NodeGraph &shown (void)
{
    return inside_.empty() ? graph_ : insideGraph_;
}

/* A rename this page made, by layout key, and the text it made, for the
   build of that text to carry the selection across: the build holds it by
   name, and the name is the thing that changed. */
std::string     renamedFrom_, renamedTo_, renamedText_;

/* The synth exists to parse and to load plugins. Silent, since nothing
   here plays: a note handed to it would be a note nobody asked for
   (thSynth::setSilent). */
thSynth *synth (void)
{
    if (synth_ == NULL)
    {
        synth_ = new thSynth("", TH_DEFAULT_WINDOW_LENGTH,
                             TH_DEFAULT_SAMPLES);
        synth_->setSilent(true);
    }

    return synth_;
}

bool writeFile (const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");

    if (f == NULL)
        return false;

    fputs(text, f);

    return fclose(f) == 0;
}

const NodeGraph::Box *boxAt (int b)
{
    if (b < 0 || (size_t)b >= shown().boxes().size())
        return NULL;

    return &shown().boxes()[(size_t)b];
}

/* Every edit has the same shape from the page's side: it is handed the
   patch and answers with a Result, a new text and a sentence. */
int answer (NodeEdit::Result r)
{
    return (int)r;
}

/* ---- the canvas ----
 *
 * The desktop's NodeCanvas, with the same four answers a shell owes a
 * CanvasContent -- the composer canvas's shell in thinkweb.cpp is the same
 * class of thing, and the page's half of both is one file, canvasview.js.
 */
class WebNodeCanvas : public NodeCanvas
{
public:
    WebNodeCanvas (void)
        : dirty_(true), width_(0), height_(0),
          viewX_(0), viewY_(0), viewW_(0), viewH_(0) {}

    bool takeDirty (void)
    {
        const bool was = dirty_;

        dirty_ = false;
        return was;
    }

    int width (void) const { return width_; }
    int height (void) const { return height_; }

    void setViewport (double x, double y, double w, double h)
    {
        viewX_ = x;
        viewY_ = y;
        viewW_ = w;
        viewH_ = h;

        shellResized();
        dirty_ = true;
    }

protected:
    void requestRedraw (void) override { dirty_ = true; }

    /* The page's scroller is the shell's, so a scroll is asked of it: the
       selection an arrow moved to, kept in view. */
    void scrollShellTo (double x, double y) override;

    void resizeShell (int w, int h) override
    {
        width_ = w;
        height_ = h;
        dirty_ = true;
    }

    bool shellViewport (double &x, double &y, double &w,
                        double &h) const override
    {
        if (viewW_ <= 0.0 || viewH_ <= 0.0)
            return false;

        x = viewX_;
        y = viewY_;
        w = viewW_;
        h = viewH_;

        return true;
    }

private:
    bool dirty_;
    int width_, height_;
    double viewX_, viewY_, viewW_, viewH_;
};

WebNodeCanvas *canvas_ = NULL;
Cairo::RefPtr<Cairo::Context> canvasContext_;

/* ---- the probe displays ----
 *
 * A probe is three things at once: a Box in the graph, a slot in the
 * engine, and an instance of a visual module. The first is the canvas's,
 * the second is the worklet's (thinkweb.cpp), and the third is here --
 * the page's instance holds the modules and feeds them the samples the
 * worklet posts over.
 *
 * The canvas knows where a panel is and not what goes in one, so it asks
 * for the body to be painted through a slot it is given; what fills that
 * slot on the desktop is NodeEditor, and here it is the lambda below.
 */
struct Display
{
    std::string   visual;       /* "scope"                              */
    std::string   node, arg;    /* what it is watching                  */
    thVisual     *module;
    void         *inst;
    int           box;          /* the panel in the graph, or -1        */

    Display (void) : module(NULL), inst(NULL), box(-1) {}
};

std::vector<Display> displays_;
std::map<std::string, thVisual *> visuals_;

/* One module per kind, opened once and kept: a scope and a spectrum are
   two modules, and two scopes are two instances of one. */
thVisual *visualModule (const std::string &name)
{
    std::map<std::string, thVisual *>::iterator i = visuals_.find(name);

    if (i != visuals_.end())
        return i->second;

    thVisual *v = new thVisual("visual/" + name);

    if (v->state() != thVisual::LOADED)
    {
        delete v;
        v = NULL;
    }

    visuals_[name] = v;

    return v;
}

/* What the canvas has decided since the page last asked. The desktop's
   NodeEditor answers these signals with an edit, a rebuild or a line in
   the status bar; the page does the same, and this is how they reach
   it.
 *
 * A queue rather than a callback per signal because a message to a page is
 * not a function call: what the shell does with each is its own business,
 * and it does it after the gesture that produced them has been fully
 * applied here. */
struct Signal
{
    int         kind;
    int         a, b, c, d;
    double      x, y, value;
    std::string text;

    Signal (int k) : kind(k), a(-1), b(-1), c(-1), d(-1),
                     x(0), y(0), value(0) {}
};

std::vector<Signal> signals_;

/* The kinds, which the page switches on. */
enum {
    SIG_BOX_MOVED = 0,
    SIG_SELECTED,
    SIG_SELECTION,
    SIG_CONNECT,
    SIG_DISCONNECT,
    SIG_REFUSED,
    SIG_CONTROL,
    SIG_CONTEXT,
    SIG_PROBE,
    SIG_NUDGED,
    SIG_DELETE,
    SIG_WIRE_SELECTED,
    SIG_WIRE_CONTEXT,
    SIG_SCROLL,
    SIG_USE_OPENED
};

void WebNodeCanvas::scrollShellTo (double x, double y)
{
    Signal s(SIG_SCROLL);

    s.x = x;
    s.y = y;
    signals_.push_back(s);
}

const Signal *signalAt (int i)
{
    if (i < 0 || (size_t)i >= signals_.size())
        return NULL;

    return &signals_[(size_t)i];
}

WebNodeCanvas *canvas (void)
{
    if (canvas_ != NULL)
        return canvas_;

    canvas_ = new WebNodeCanvas();

    canvas_->signal_box_moved().connect([](int box)
        {
            Signal s(SIG_BOX_MOVED);

            s.a = box;
            signals_.push_back(s);
        });

    canvas_->signal_selected().connect([](int box)
        {
            Signal s(SIG_SELECTED);

            s.a = box;
            signals_.push_back(s);
        });

    canvas_->signal_selection().connect([](int many)
        {
            Signal s(SIG_SELECTION);

            s.a = many;
            signals_.push_back(s);
        });

    canvas_->signal_connect_requested().connect(
        [](int fromBox, int fromPort, int toBox, int toPort)
        {
            Signal s(SIG_CONNECT);

            s.a = fromBox;
            s.b = fromPort;
            s.c = toBox;
            s.d = toPort;
            signals_.push_back(s);
        });

    canvas_->signal_disconnect_requested().connect([](int edge)
        {
            Signal s(SIG_DISCONNECT);

            s.a = edge;
            signals_.push_back(s);
        });

    canvas_->signal_refused().connect([](std::string why)
        {
            Signal s(SIG_REFUSED);

            s.text = why;
            signals_.push_back(s);
        });

    canvas_->signal_control_changed().connect(
        [](int box, double value, bool committing)
        {
            Signal s(SIG_CONTROL);

            s.a = box;
            s.b = committing ? 1 : 0;
            s.value = value;
            signals_.push_back(s);
        });

    canvas_->signal_context_requested().connect(
        [](int box, int port, double x, double y)
        {
            Signal s(SIG_CONTEXT);

            s.a = box;
            s.b = port;
            s.x = x;
            s.y = y;
            signals_.push_back(s);
        });

    canvas_->signal_probe_activated().connect([](int box)
        {
            Signal s(SIG_PROBE);

            s.a = box;
            signals_.push_back(s);
        });

    canvas_->signal_nudged().connect([](int box)
        {
            Signal s(SIG_NUDGED);

            s.a = box;
            signals_.push_back(s);
        });

    canvas_->signal_delete_requested().connect([]()
        {
            signals_.push_back(Signal(SIG_DELETE));
        });

    canvas_->signal_wire_selected().connect([](int edge)
        {
            Signal s(SIG_WIRE_SELECTED);

            s.a = edge;
            signals_.push_back(s);
        });

    canvas_->signal_wire_context_requested().connect(
        [](int edge, double x, double y)
        {
            Signal s(SIG_WIRE_CONTEXT);

            s.a = edge;
            s.x = x;
            s.y = y;
            signals_.push_back(s);
        });

    canvas_->signal_use_opened().connect([](int box)
        {
            Signal s(SIG_USE_OPENED);

            s.a = box;
            signals_.push_back(s);
        });

    /* What goes inside a probe panel. The canvas has already clipped to
       the body and translated to its origin; what is drawn there is the
       module's business and not the canvas's. */
    canvas_->setProbePainter(
        [](int box, const Cairo::RefPtr<Cairo::Context> &cr, int w, int h)
        {
            for (size_t i = 0; i < displays_.size(); i++)
                if (displays_[i].box == box &&
                    displays_[i].module != NULL &&
                    displays_[i].inst != NULL)
                {
                    displays_[i].module->draw(displays_[i].inst, cr->cobj(),
                                              w, h);
                    return;
                }
        });

    canvas_->setGraph(&graph_);

    return canvas_;
}

} /* namespace */

/* See twnode.h: the panel family lives in thinkweb.cpp and one of the four
   panels is over a box of this graph. */
const NodeGraph *twGraph (void)
{
    return &shown();
}

/* Inside a use there is no text or header to edit: the panel offers
   nothing, as the desktop's does. */
const std::string *twGraphText (void)
{
    return inside_.empty() ? &built_ : NULL;
}

const NodePanel::Header *twGraphHeader (void)
{
    return inside_.empty() ? &header_ : NULL;
}

extern "C" {

/* ---- the graph ---------------------------------------------------------
 *
 * Built from the text, laid out, and then read box by box. The canvas
 * draws it from the same graph in the same heap; these exports are for the
 * page's forms -- the params panel and the palette -- which are HTML for
 * the same reason they are gtkmm on the desktop.
 */

/* Whether `text' builds a graph, leaving the one on screen as it is. */
EMSCRIPTEN_KEEPALIVE int tw_graph_parses (const char *text)
{
    if (text == NULL)
        return 0;

    thSynthTree *tree = synth()->parseTreeText(TN_FILE, text);

    if (tree == NULL)
        return 0;

    NodeGraph g;
    const bool ok = g.build(tree);

    delete tree;

    return ok ? 1 : 0;
}

/* Parses the patch and lays it out. The number of boxes, or -1 if it did
   not parse. */
EMSCRIPTEN_KEEPALIVE int tw_graph_build (const char *text)
{
    if (text == NULL || !writeFile(TN_FILE, text))
        return -1;

    thSynthTree *tree = synth()->parseTree(TN_FILE);

    if (tree == NULL)
        return -1;

    /* Into a graph of its own and swapped in only once it has worked,
       the way NodeEditor::openFile does it: a build that fails leaves
       the boxes that are on screen on screen, rather than half of the
       next patch's. */
    NodeGraph g;

    const bool ok = g.build(tree);
    const NodePanel::Header header = NodePanel::headerOf(tree);
    std::map<std::string, std::string> labels;

    for (const NodeGraph::Box &b : g.boxes())
        if (b.isControl && tree->getChanArg(b.ctlArg) != NULL)
            labels[b.ctlArg] = tree->getChanArg(b.ctlArg)->label();

    std::map<std::string, Use> uses;

    for (const thUseBox &u : tree->templateRecord().uses)
        uses[u.name] = Use { u.templ, u.parent };

    /* The view looked at, built again from the new text, or the patch if
       the path names no use now. */
    NodeGraph in;

    if (ok && !inside_.empty() && in.buildInside(tree, inside_))
        in.layout();
    else
        in = NodeGraph();

    delete tree;

    if (!ok)
        return -1;

    /* Built is not laid out: build() makes the boxes and the wires,
       layout() gives them their columns and their positions. The saved
       ones in the file go over the top of that (tw_graph_apply_layout),
       which is why this order and not the other. */
    g.layout();

    /* By name, before the boxes it names are gone: a peer's edit that adds
       a box earlier in the file would otherwise leave the selection on
       the box after the one chosen, one key from Delete. */
    NodeCanvas::Held kept =
        canvas_ != NULL ? canvas_->held() : NodeCanvas::Held();

    if (!renamedFrom_.empty() && renamedText_ == text)
    {
        for (std::string &k : kept.keys)
            k = NodeLayout::renamedKey(k, renamedFrom_, renamedTo_);

        kept.shown = NodeLayout::renamedKey(kept.shown, renamedFrom_,
                                            renamedTo_);
    }

    renamedFrom_.clear();

    graph_ = g;
    built_ = text;
    header_ = header;
    labels_ = labels;
    uses_ = uses;
    insideGraph_ = in;
    if (!insideGraph_.inside())
        inside_.clear();

    /* setGraph and not just a redraw, because every index the canvas was
       holding is an index into the boxes that were here a moment ago: the
       box being dragged, the port a wire is being pulled from, the
       selection. A peer's delete arriving mid-gesture used to leave
       wireBox_ pointing past the end of the new list, and the next mouse
       move read it. */
    if (canvas_ != NULL)
    {
        canvas_->setReadOnly(!inside_.empty());
        canvas_->setGraph(&shown());
        canvas_->hold(kept);
    }

    return (int)graph_.boxes().size();
}

/* Looking inside the use `path', read-only, or at the patch for "". False,
   and nothing changed, if the last text built has no such use. */
EMSCRIPTEN_KEEPALIVE int tw_graph_enter (const char *path)
{
    const std::string to = path != NULL ? path : "";

    if (!to.empty())
    {
        thSynthTree *tree = synth()->parseTreeText(TN_FILE, built_);
        NodeGraph in;
        const bool ok = tree != NULL && in.buildInside(tree, to);

        delete tree;

        if (!ok)
            return 0;

        in.layout();
        insideGraph_ = in;
    }

    inside_ = to;
    canvas()->setReadOnly(!inside_.empty());
    canvas()->setGraph(&shown());

    return 1;
}

/* The use looked inside, "" at the patch. */
EMSCRIPTEN_KEEPALIVE const char *tw_graph_inside (void)
{
    return inside_.c_str();
}

/* What the use `path' is a use of, and the use it is inside ("" for the
   patch's own); "" for no such use. */
EMSCRIPTEN_KEEPALIVE const char *tw_graph_use_template (const char *path)
{
    const auto u = uses_.find(path != NULL ? path : "");

    return u != uses_.end() ? u->second.templ.c_str() : "";
}

EMSCRIPTEN_KEEPALIVE const char *tw_graph_use_parent (const char *path)
{
    const auto u = uses_.find(path != NULL ? path : "");

    return u != uses_.end() ? u->second.parent.c_str() : "";
}

/* The node `name' just added, put in the middle of what the canvas shows
   and selected, as the desktop's palette puts one. False if there is no
   such box. The page writes the layout block after. */
EMSCRIPTEN_KEEPALIVE int tw_graph_place (const char *name)
{
    const int box = graph_.boxByName(name != NULL ? name : "");

    if (box < 0)
        return 0;

    double x, y, w, h;

    canvas()->visibleRect(x, y, w, h);
    graph_.placeNear(box, x + w / 2, y + h / 2);
    if (!inside_.empty())
        return 1;

    canvas()->setGraph(&graph_);
    canvas()->setSelected(box);

    return 1;
}

/* Every box where the layout puts it, hand placement discarded, the
   selection kept. The page writes the layout block after. */
EMSCRIPTEN_KEEPALIVE void tw_graph_arrange (void)
{
    const NodeCanvas::Held kept =
        canvas_ != NULL ? canvas_->held() : NodeCanvas::Held();

    graph_.layout();

    if (canvas_ != NULL && inside_.empty())
    {
        canvas_->setGraph(&graph_);
        canvas_->hold(kept);
    }
}

/* The saved positions in the text, applied over the computed layout. How
   many boxes were moved. */
EMSCRIPTEN_KEEPALIVE int tw_graph_apply_layout (const char *text)
{
    NodeLayout::PosMap pos;

    if (text == NULL || !NodeLayout::Text::read(text, pos))
        return 0;

    return NodeLayout::apply(graph_, pos, graph_);
}

/* The text with its layout block rewritten from the graph as it stands --
   what a drag has to be followed by. Read back with tw_edit_text(). */
EMSCRIPTEN_KEEPALIVE int tw_layout_write (const char *text)
{
    if (text == NULL)
        return 0;

    text_ = text;

    return NodeLayout::Text::write(text_, graph_) ? 1 : 0;
}

/* The probes saved in the text: how many, and then each in turn, valid
   until the next count. The file is where a probe is kept, so a peer's
   editor and the desktop's show the ones this one armed. */
static std::vector<NodeLayout::ProbeRef> probesRead_;

EMSCRIPTEN_KEEPALIVE int tw_layout_probe_count (const char *text)
{
    probesRead_.clear();

    if (text != NULL)
        NodeLayout::Text::readProbes(text, probesRead_);

    return (int)probesRead_.size();
}

static const NodeLayout::ProbeRef *probeRead (int i)
{
    return i >= 0 && (size_t)i < probesRead_.size() ? &probesRead_[(size_t)i]
                                                    : NULL;
}

EMSCRIPTEN_KEEPALIVE const char *tw_layout_probe_node (int i)
{
    return probeRead(i) != NULL ? probeRead(i)->node.c_str() : "";
}

EMSCRIPTEN_KEEPALIVE const char *tw_layout_probe_arg (int i)
{
    return probeRead(i) != NULL ? probeRead(i)->arg.c_str() : "";
}

EMSCRIPTEN_KEEPALIVE const char *tw_layout_probe_visual (int i)
{
    return probeRead(i) != NULL ? probeRead(i)->visual.c_str() : "";
}

EMSCRIPTEN_KEEPALIVE int tw_graph_box_count (void)
{
    return (int)shown().boxes().size();
}

/* Whether the patch has a box named `name', looked inside a use or not:
   a probe watches the patch's. */
EMSCRIPTEN_KEEPALIVE int tw_graph_patch_has (const char *name)
{
    return graph_.boxByName(name != NULL ? name : "") >= 0 ? 1 : 0;
}

/* Whether the box is a use of a template, which opens. */
EMSCRIPTEN_KEEPALIVE int tw_graph_box_is_use (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    return box != NULL && box->isUse ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE const char *tw_graph_box_name (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    return box != NULL ? box->name.c_str() : "";
}

/* What kind of box it is, which is what nodeview.js and the harnesses still
   switch on: 0 a node, 1 a control, 2 the io node's source half, 3 its sink
   half, 4 a probe panel. */
EMSCRIPTEN_KEEPALIVE int tw_graph_box_kind (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    if (box == NULL)
        return -1;

    if (box->isProbe)
        return 4;

    if (box->isIoSource)
        return 2;

    if (box->isIoSink)
        return 3;

    if (box->isControl)
        return 1;

    return 0;
}

EMSCRIPTEN_KEEPALIVE double tw_graph_box_x (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    return box != NULL ? box->x : 0.0;
}

EMSCRIPTEN_KEEPALIVE double tw_graph_box_y (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    return box != NULL ? box->y : 0.0;
}

/* A control's own numbers, for the strip the page draws it as. */
EMSCRIPTEN_KEEPALIVE const char *tw_graph_box_control (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    return box != NULL ? box->ctlArg.c_str() : "";
}

EMSCRIPTEN_KEEPALIVE double tw_graph_box_control_value (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    return box != NULL ? box->ctlValue : 0.0;
}

EMSCRIPTEN_KEEPALIVE double tw_graph_box_control_min (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    return box != NULL ? box->ctlMin : 0.0;
}

EMSCRIPTEN_KEEPALIVE double tw_graph_box_control_max (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    return box != NULL ? box->ctlMax : 0.0;
}

/* The label the file declares, "" for none. Not the box's, which falls
   back to the control's name: a form handed that and accepted untouched
   would label every unlabelled control with its own name. */
EMSCRIPTEN_KEEPALIVE const char *tw_graph_box_control_label (int b)
{
    const NodeGraph::Box *box = boxAt(b);
    const auto at = box != NULL ? labels_.find(box->ctlArg) : labels_.end();

    return at != labels_.end() ? at->second.c_str() : "";
}

EMSCRIPTEN_KEEPALIVE const char *tw_graph_box_control_group (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    return box != NULL ? box->ctlGroup.c_str() : "";
}

/* ---- a box's ports, which is what a wire names ---- */

EMSCRIPTEN_KEEPALIVE int tw_graph_port_count (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    return box != NULL ? (int)box->ports.size() : 0;
}

EMSCRIPTEN_KEEPALIVE const char *tw_graph_port_name (int b, int p)
{
    const NodeGraph::Box *box = boxAt(b);

    if (box == NULL || p < 0 || (size_t)p >= box->ports.size())
        return "";

    return box->ports[(size_t)p].name.c_str();
}

/* Where a port sits, as an offset from its box's top-left in the content's
   own coordinates: what a shell has to know to put a pointer on one. */
EMSCRIPTEN_KEEPALIVE double tw_graph_port_x (int b, int p)
{
    const NodeGraph::Box *box = boxAt(b);

    if (box == NULL || p < 0 || (size_t)p >= box->ports.size())
        return 0.0;

    return box->ports[(size_t)p].x;
}

EMSCRIPTEN_KEEPALIVE double tw_graph_port_y (int b, int p)
{
    const NodeGraph::Box *box = boxAt(b);

    if (box == NULL || p < 0 || (size_t)p >= box->ports.size())
        return 0.0;

    return box->ports[(size_t)p].y;
}

EMSCRIPTEN_KEEPALIVE int tw_graph_port_is_input (int b, int p)
{
    const NodeGraph::Box *box = boxAt(b);

    if (box == NULL || p < 0 || (size_t)p >= box->ports.size())
        return 0;

    return box->ports[(size_t)p].isInput ? 1 : 0;
}

/* ---- the wires ----
 *
 * An edge is what the canvas hands back when somebody asks for one to be
 * cut: the cut itself is an edit to the patch, and what the file needs is
 * the name of the input the wire arrives at (NodeEditor::onDisconnect does
 * the same lookup on the desktop).
 */

EMSCRIPTEN_KEEPALIVE int tw_graph_edge_count (void)
{
    return (int)shown().edges().size();
}

#define TW_EDGE_FIELD(name, member)                                        \
    EMSCRIPTEN_KEEPALIVE int tw_graph_edge_##name (int e)                  \
    {                                                                      \
        if (e < 0 || (size_t)e >= shown().edges().size())                  \
            return -1;                                                     \
                                                                           \
        return shown().edges()[(size_t)e].member;                          \
    }

TW_EDGE_FIELD(from_box,  fromBox)
TW_EDGE_FIELD(from_port, fromPort)
TW_EDGE_FIELD(to_box,    toBox)
TW_EDGE_FIELD(to_port,   toPort)

#undef TW_EDGE_FIELD

/* What a box is an instance of ("osc::simple"; the io halves say "midi
   in" and "audio out"), for anything naming a box to a person who cannot
   see the canvas. */
EMSCRIPTEN_KEEPALIVE const char *tw_graph_box_plugin (int b)
{
    const NodeGraph::Box *box = boxAt(b);

    return box != NULL ? box->plugin.c_str() : "";
}

/* Whether a wire from (fromBox, fromPort) to (toBox, toPort) is one the
   canvas would make, by the graph's own rule (NodeGraph::canConnect), and
   why not when it is not, in tw_graph_why. For a path to a wire that is
   not a drag, which would otherwise have to guess the rule. */
static std::string graphWhy_;

EMSCRIPTEN_KEEPALIVE int tw_graph_can_connect (int fromBox, int fromPort,
                                               int toBox, int toPort)
{
    graphWhy_.clear();

    return shown().canConnect(fromBox, fromPort, toBox, toPort, graphWhy_)
        ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE const char *tw_graph_why (void)
{
    return graphWhy_.c_str();
}

/* ---- what a box has on it ---- */

/* Whether anything on this box is a plain number somebody could type into.
 *
 * What a parameter is -- offered or only shown, a number or a list, and what
 * a wired one says instead of a value -- is a panel now (src/NodePanel.cpp),
 * read through tw_panel_open(NODE_VALUE, box) like any other. Seven
 * accessors went with it; this one stayed, because it is the question asked
 * *without* opening a panel: the page's node view decides whether a box is
 * worth drawing one for, and a harness decides whether it is worth clicking
 * on, and neither may disturb the panel the page has open. Answered by
 * NodePanel all the same, so the three cannot come to disagree. */
EMSCRIPTEN_KEEPALIVE int tw_graph_box_settable (int b)
{
    return NodePanel::settable(&shown(), b) ? 1 : 0;
}

/* ---- the edits ---------------------------------------------------------
 *
 * Each takes the patch as it stands and answers with a NodeEdit::Result;
 * the new text and the sentence a refusal came with are read back with
 * tw_edit_text() and tw_edit_why(). The page then splices the difference
 * into the document, which is what makes it everybody's edit.
 *
 * The text is handed in every time rather than kept here, because the
 * document moves under this: between one edit and the next, somebody else
 * may have typed in the same file. The new text is computed against what
 * the page had at the moment it asked, and the splice is computed inside
 * the transaction.
 */

EMSCRIPTEN_KEEPALIVE const char *tw_edit_text (void)
{
    return text_.c_str();
}

EMSCRIPTEN_KEEPALIVE const char *tw_edit_why (void)
{
    return why_.c_str();
}

/* How many references an edit rewrote on the way -- the part of a delete
   nobody asked for, which is worth telling them about. */
EMSCRIPTEN_KEEPALIVE int tw_edit_removed (void)
{
    return removed_;
}

EMSCRIPTEN_KEEPALIVE int tw_edit_set_value (const char *text,
                                            const char *node,
                                            const char *arg, double value)
{
    text_ = text != NULL ? text : "";

    return answer(NodeEdit::Text::setValue(text_, node, arg, value, why_));
}

EMSCRIPTEN_KEEPALIVE int tw_edit_connect (const char *text, const char *node,
                                          const char *arg,
                                          const char *srcNode,
                                          const char *srcPort)
{
    text_ = text != NULL ? text : "";

    return answer(NodeEdit::Text::connect(text_, node, arg, srcNode, srcPort,
                                          why_));
}

EMSCRIPTEN_KEEPALIVE int tw_edit_connect_control (const char *text,
                                                  const char *node,
                                                  const char *arg,
                                                  const char *control)
{
    text_ = text != NULL ? text : "";

    return answer(NodeEdit::Text::connectControl(text_, node, arg, control,
                                                 why_));
}

EMSCRIPTEN_KEEPALIVE int tw_edit_disconnect (const char *text,
                                             const char *node,
                                             const char *arg, double value)
{
    text_ = text != NULL ? text : "";

    return answer(NodeEdit::Text::disconnect(text_, node, arg, value, why_));
}

EMSCRIPTEN_KEEPALIVE int tw_edit_set_bound (const char *text,
                                            const char *node,
                                            const char *arg, int here,
                                            double value)
{
    text_ = text != NULL ? text : "";

    return answer(NodeEdit::Text::setBound(text_, node, arg, here != 0, value,
                                           why_));
}

EMSCRIPTEN_KEEPALIVE int tw_edit_set_chanarg (const char *text,
                                              const char *name, double value)
{
    text_ = text != NULL ? text : "";

    return answer(NodeEdit::Text::setChanArg(text_, name, value, why_));
}

EMSCRIPTEN_KEEPALIVE int tw_edit_add_node (const char *text,
                                           const char *node,
                                           const char *plugin)
{
    text_ = text != NULL ? text : "";

    /* The defaults the plugin declares for its own args, so a node the
       editor adds says what it does rather than leaving `amp = 0' for the
       reader to interpret. The catalogue is where they come from. */
    NodeCatalog::Entry e;
    std::vector<std::pair<std::string, double> > initial;

    if (catalog_.describe(plugin, synth()->getPluginManager(), e))
        for (size_t i = 0; i < e.defaults.size(); i++)
            initial.push_back(std::make_pair(e.defaults[i].name,
                                             e.defaults[i].value));

    return answer(NodeEdit::Text::addNode(text_, node, plugin, initial,
                                          why_));
}

EMSCRIPTEN_KEEPALIVE int tw_edit_remove_node (const char *text,
                                              const char *node)
{
    text_ = text != NULL ? text : "";
    removed_ = 0;

    return answer(NodeEdit::Text::removeNode(text_, node, removed_, why_));
}

EMSCRIPTEN_KEEPALIVE int tw_edit_add_control (const char *text,
                                              const char *name, double value,
                                              double min, double max,
                                              const char *label,
                                              const char *group)
{
    text_ = text != NULL ? text : "";

    return answer(NodeEdit::Text::addControl(text_, name, value, min, max,
                                             label, group, why_));
}

EMSCRIPTEN_KEEPALIVE int tw_edit_set_control_meta (const char *text,
                                                   const char *name,
                                                   double min, double max,
                                                   const char *label,
                                                   const char *group)
{
    text_ = text != NULL ? text : "";

    return answer(NodeEdit::Text::setControlMeta(text_, name, min, max, label,
                                                 group, why_));
}

EMSCRIPTEN_KEEPALIVE int tw_edit_remove_control (const char *text,
                                                 const char *name)
{
    text_ = text != NULL ? text : "";
    removed_ = 0;

    return answer(NodeEdit::Text::removeControl(text_, name, removed_, why_));
}

/* A header field: `name', `author', `description' or `category'. */
EMSCRIPTEN_KEEPALIVE int tw_edit_set_info (const char *text,
                                           const char *field,
                                           const char *value)
{
    text_ = text != NULL ? text : "";

    return answer(NodeEdit::Text::setInfo(text_, field, value, why_));
}

/* A node, or with `control' a control, called `to' from now on: every
   reference to it, its layout and its probes. */
EMSCRIPTEN_KEEPALIVE int tw_edit_rename (const char *text, int control,
                                         const char *from, const char *to)
{
    text_ = text != NULL ? text : "";

    const NodeEdit::Result r =
        control ? NodeEdit::Text::renameControl(text_, from, to, why_)
                : NodeEdit::Text::renameNode(text_, from, to, why_);

    if (r == NodeEdit::OK)
    {
        const std::string at = control ? "@" : "";

        renamedFrom_ = at + from;
        renamedTo_ = at + to;
        NodeLayout::Text::rename(text_, renamedFrom_, renamedTo_);
        renamedText_ = text_;
    }

    return answer(r);
}

/* Arithmetic typed over `node'.`arg''s. Refused if the patch would not
   parse, so a room is never handed one that does not. */
EMSCRIPTEN_KEEPALIVE int tw_edit_set_expression (const char *text,
                                                 const char *node,
                                                 const char *arg,
                                                 const char *expr)
{
    text_ = text != NULL ? text : "";

    NodeEdit::Result r =
        NodeEdit::Text::setExpression(text_, node, arg, expr, why_);

    if (r == NodeEdit::OK)
    {
        thSynthTree *tree = synth()->parseTreeText(TN_FILE, text_);

        if (tree == NULL)
        {
            why_ = "that does not parse";
            r = NodeEdit::REFUSED;
        }

        delete tree;
    }

    return answer(r);
}

/* A new patch: the smallest .dsp that loads. */
EMSCRIPTEN_KEEPALIVE int tw_edit_create (const char *name, const char *author)
{
    text_.clear();

    return answer(NodeEdit::Text::createFile(text_, name, author, why_));
}

/* What a Result means, in a sentence a person can read. */
EMSCRIPTEN_KEEPALIVE const char *tw_edit_result_text (int r)
{
    return NodeEdit::resultText((NodeEdit::Result)r);
}

/* ---- the canvas --------------------------------------------------------
 *
 * The same shape as the composer canvas's exports in thinkweb.cpp, and the
 * page drives both through the same shell (canvasview.js). They are
 * separate sets rather than one with a selector because the two canvases
 * have nothing else in common: one is enlarged and painted on, the other
 * is wired up.
 */

/* Draw at w x h. The list is read back with tw_draw_ops() and friends, as
   every drawing in this module is. */
EMSCRIPTEN_KEEPALIVE int tw_node_canvas_draw (int w, int h)
{
    cairo_t *cr = twDrawingBegin();

    if (!canvasContext_)
        canvasContext_ = Cairo::Context::create(cr);

    canvas()->draw(canvasContext_, w, h);

    return cairo2d_op_words(cr);
}

/* The right button is its own entry point here, as it is on the desktop:
   it asks what can be done rather than starting a wire. */
/* `mods' is CanvasContent::Mod bits. */
EMSCRIPTEN_KEEPALIVE void tw_node_canvas_press (double x, double y,
                                                int button, int nPress,
                                                int mods)
{
    if (button == 3)
        canvas()->onRightPressed(nPress, x, y);
    else
        canvas()->onPressed(nPress, x, y, (unsigned)mods);
}

EMSCRIPTEN_KEEPALIVE void tw_node_canvas_motion (double x, double y)
{
    canvas()->onMotion(x, y);
}

EMSCRIPTEN_KEEPALIVE void tw_node_canvas_release (double x, double y,
                                                  int button)
{
    (void)button;
    canvas()->onReleased(1, x, y);
}

EMSCRIPTEN_KEEPALIVE int tw_node_canvas_key (int key, int mods)
{
    return canvas()->keyPressed((CanvasContent::Key)key, (unsigned)mods)
           ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE void tw_node_canvas_viewport (double x, double y,
                                                   double w, double h)
{
    canvas()->setViewport(x, y, w, h);
}

/* Whether a press at `x', `y' in the shell's pixels would land on a box,
   a port or a wire. What a finger on nothing does is the page's: it
   pans. */
EMSCRIPTEN_KEEPALIVE int tw_node_canvas_hit (double x, double y)
{
    double gx, gy;
    int box, port;

    canvas()->toContent(x, y, gx, gy);

    return shown().boxAt(gx, gy) >= 0 || shown().portAt(gx, gy, box, port) ||
           shown().edgeAt(gx, gy) >= 0;
}

/* What the strip under `x', `y' has no room for, as the desktop's tooltip
   says it; "" anywhere else. Valid until the next call. */
EMSCRIPTEN_KEEPALIVE const char *tw_node_canvas_tip (double x, double y)
{
    static std::string tip;

    tip = canvas()->tipAt(x, y);
    return tip.c_str();
}

EMSCRIPTEN_KEEPALIVE double tw_node_canvas_zoom (void)
{
    return canvas()->zoom();
}

EMSCRIPTEN_KEEPALIVE void tw_node_canvas_set_zoom (double z)
{
    canvas()->setZoom(z);
}

EMSCRIPTEN_KEEPALIVE void tw_node_canvas_zoom_to_fit (void)
{
    canvas()->zoomToFit();
}

EMSCRIPTEN_KEEPALIVE int tw_node_canvas_width (void)
{
    return canvas()->width();
}

EMSCRIPTEN_KEEPALIVE int tw_node_canvas_height (void)
{
    return canvas()->height();
}

EMSCRIPTEN_KEEPALIVE int tw_node_canvas_dirty (void)
{
    return canvas()->takeDirty() ? 1 : 0;
}

/* The box the params panel is showing, or -1. */
EMSCRIPTEN_KEEPALIVE int tw_node_canvas_selected (void)
{
    return canvas()->selected();
}

EMSCRIPTEN_KEEPALIVE void tw_node_canvas_select (int box)
{
    canvas()->setSelected(box);
}

/* A press, a drag, a wire or a band under way. */
EMSCRIPTEN_KEEPALIVE int tw_node_canvas_busy (void)
{
    return canvas()->busy() ? 1 : 0;
}

/* Every selected box, the one the panel shows among them. */
EMSCRIPTEN_KEEPALIVE int tw_node_canvas_selection_count (void)
{
    return (int)canvas()->selection().size();
}

EMSCRIPTEN_KEEPALIVE int tw_node_canvas_selection_at (int i)
{
    const std::vector<int> &sel = canvas()->selection();

    return i >= 0 && (size_t)i < sel.size() ? sel[(size_t)i] : -1;
}

/* ---- what the canvas decided ---- */

EMSCRIPTEN_KEEPALIVE int tw_node_signal_count (void)
{
    return (int)signals_.size();
}

EMSCRIPTEN_KEEPALIVE void tw_node_signals_clear (void)
{
    signals_.clear();
}

#define TW_SIGNAL_FIELD(name, type, member, empty)                         \
    EMSCRIPTEN_KEEPALIVE type tw_node_signal_##name (int i)                \
    {                                                                      \
        const Signal *s = signalAt(i);                                     \
                                                                           \
        return s != NULL ? s->member : empty;                              \
    }

TW_SIGNAL_FIELD(kind,  int,    kind,  -1)
TW_SIGNAL_FIELD(a,     int,    a,     -1)
TW_SIGNAL_FIELD(b,     int,    b,     -1)
TW_SIGNAL_FIELD(c,     int,    c,     -1)
TW_SIGNAL_FIELD(d,     int,    d,     -1)
TW_SIGNAL_FIELD(x,     double, x,    0.0)
TW_SIGNAL_FIELD(y,     double, y,    0.0)
TW_SIGNAL_FIELD(value, double, value, 0.0)

#undef TW_SIGNAL_FIELD

EMSCRIPTEN_KEEPALIVE const char *tw_node_signal_text (int i)
{
    const Signal *s = signalAt(i);

    return s != NULL ? s->text.c_str() : "";
}

/* ---- the probe displays ------------------------------------------------
 *
 * The page arms a probe in the worklet and opens its display here. What
 * crosses between them is samples: the worklet drains the tap after every
 * render and posts them with the tape batch, and they are fed in here.
 */

/* Every visual module this build has, for the menu a right-click offers. */
EMSCRIPTEN_KEEPALIVE int tw_visual_count (void)
{
#ifdef THINK_STATIC_PLUGINS
    return (int)thStaticVisualCount;
#else
    return 0;
#endif
}

EMSCRIPTEN_KEEPALIVE const char *tw_visual_name (int i)
{
#ifdef THINK_STATIC_PLUGINS
    static std::string name;

    if (i < 0 || (size_t)i >= thStaticVisualCount)
        return "";

    /* "visual/scope" is how the table names it; "scope" is what a `#
       @probe' line and a menu say. */
    name = thStaticVisuals[i];

    const std::string::size_type slash = name.find('/');

    if (slash != std::string::npos)
        name = name.substr(slash + 1);

    return name.c_str();
#else
    (void)i;
    return "";
#endif
}

/* Open a display on a node's arg, with the panel the graph gave it. The
   display's index, or -1 if the module will not load. */
EMSCRIPTEN_KEEPALIVE int tw_probe_open (const char *visual, const char *node,
                                        const char *arg, int box,
                                        int sampleRate)
{
    if (visual == NULL || node == NULL || arg == NULL)
        return -1;

    Display d;

    d.visual = visual;
    d.node = node;
    d.arg = arg;
    d.box = box;
    d.module = visualModule(d.visual);

    if (d.module == NULL)
        return -1;

    d.inst = d.module->open(sampleRate > 0 ? (unsigned)sampleRate : 48000);

    if (d.inst == NULL)
        return -1;

    displays_.push_back(d);

    return (int)displays_.size() - 1;
}

/* Samples from the worklet's tap, into the display. The pointer is into
   this module's own heap: the page copies them in first (a Float32Array
   set on HEAPF32 at the address tw_probe_buffer answers with). */
EMSCRIPTEN_KEEPALIVE int tw_probe_feed (int display, const float *samples,
                                        int count)
{
    if (display < 0 || (size_t)display >= displays_.size() ||
        samples == NULL || count <= 0)
        return 0;

    Display &d = displays_[(size_t)display];

    if (d.module == NULL || d.inst == NULL)
        return 0;

    return d.module->feed(d.inst, samples, (unsigned)count);
}

/* Where to put samples before feeding them: one window's worth, which is
   what a tape batch can carry per probe. */
#define TW_PROBE_BUFFER 4096

EMSCRIPTEN_KEEPALIVE float *tw_probe_buffer (void)
{
    static float buffer[TW_PROBE_BUFFER];

    return buffer;
}

EMSCRIPTEN_KEEPALIVE int tw_probe_buffer_size (void)
{
    return TW_PROBE_BUFFER;
}

EMSCRIPTEN_KEEPALIVE void tw_probe_close (int display)
{
    if (display < 0 || (size_t)display >= displays_.size())
        return;

    Display &d = displays_[(size_t)display];

    if (d.module != NULL && d.inst != NULL)
        d.module->close(d.inst);

    d.inst = NULL;
    d.module = NULL;
    d.box = -1;
}

/* A panel on a node's output, and the display that fills it. Returns the
   panel's box index, or -1 -- and the graph is laid out again, since a
   panel makes its host taller.
 *
 * The .dsp does not have these in it: a probe is a display and not part of
 * the patch, so build() does not make one and the page adds them back
 * after every rebuild, exactly as the desktop's editor does. What travels
 * with the patch is a `# @probe' comment (NodeLayout). */
EMSCRIPTEN_KEEPALIVE int tw_probe_panel (const char *node, const char *arg,
                                         const char *visual, int height)
{
    if (node == NULL || arg == NULL || visual == NULL)
        return -1;

    /* By the output as well as the name: the io node is two boxes of one
       name, and only one of them has the port. */
    int host = -1;

    for (size_t i = 0; i < graph_.boxes().size() && host < 0; i++)
        if (graph_.boxes()[i].name == node && !graph_.boxes()[i].isProbe)
            for (const NodeGraph::Port &p : graph_.boxes()[i].ports)
                if (p.name == arg && !p.isInput)
                    host = (int)i;

    if (host < 0)
        return -1;

    const int box = graph_.addProbe(host, arg, visual, height);

    if (box >= 0)
        NodeLayout::attachKeeping(graph_);

    return box;
}

/* The probe panel `box' taken off the graph, so the layout block written
   next has no line for it. The display is the page's to close. */
EMSCRIPTEN_KEEPALIVE void tw_probe_unpanel (int box)
{
    graph_.removeProbe(box);
    NodeLayout::attachKeeping(graph_);
}

/* Draw one display on its own, at a size -- the panel drawn large, which
   is what a double-click on one asks for. Into the module's recorder, like
   every other drawing here. */
EMSCRIPTEN_KEEPALIVE int tw_probe_draw (int display, int w, int h)
{
    if (display < 0 || (size_t)display >= displays_.size())
        return -1;

    Display &d = displays_[(size_t)display];

    if (d.module == NULL || d.inst == NULL)
        return -1;

    cairo_t *cr = twDrawingBegin();

    d.module->draw(d.inst, cr, w, h);

    return cairo2d_op_words(cr);
}

/* Which panel a display is drawn in, after a rebuild gave the graph new
   boxes. */
EMSCRIPTEN_KEEPALIVE void tw_probe_box (int display, int box)
{
    if (display >= 0 && (size_t)display < displays_.size())
        displays_[(size_t)display].box = box;
}

/* ---- the palette -------------------------------------------------------
 *
 * Every plugin this module was built with, by category. There is no
 * directory to walk -- they are compiled in and found through a table
 * (wasm/web/CMakeLists.txt) -- so the catalogue is handed the table's
 * names instead (NodeCatalog::take).
 */

EMSCRIPTEN_KEEPALIVE int tw_catalog_take (void)
{
    std::vector<std::string> spellings;

#ifdef THINK_STATIC_PLUGINS
    for (size_t i = 0; i < thStaticPluginCount; i++)
    {
        std::string name = thStaticPlugins[i].name;
        const std::string::size_type slash = name.find('/');

        if (slash == std::string::npos)
            continue;

        /* The composers and the visual modules are in the same table and
           are neither of them nodes: a .dsp has nowhere to put one. They
           are found by name instead -- a .gen names a composer, and a `#
           @probe' line names a visual. */
        if (name.compare(0, slash, "composer") == 0 ||
            name.compare(0, slash, "visual") == 0)
            continue;

        spellings.push_back(name.substr(0, slash) + "::" +
                            name.substr(slash + 1));
    }
#endif

    return catalog_.take(spellings);
}

EMSCRIPTEN_KEEPALIVE int tw_catalog_count (void)
{
    return catalog_.count();
}

EMSCRIPTEN_KEEPALIVE int tw_catalog_category_count (void)
{
    return (int)catalog_.categories().size();
}

EMSCRIPTEN_KEEPALIVE const char *tw_catalog_category (int c)
{
    if (c < 0 || (size_t)c >= catalog_.categories().size())
        return "";

    return catalog_.categories()[(size_t)c].c_str();
}

EMSCRIPTEN_KEEPALIVE int tw_catalog_in_category (const char *category)
{
    return category != NULL
        ? (int)catalog_.inCategory(category).size() : 0;
}

EMSCRIPTEN_KEEPALIVE const char *tw_catalog_spelling (const char *category,
                                                      int i)
{
    if (category == NULL)
        return "";

    const std::vector<NodeCatalog::Entry> &list =
        catalog_.inCategory(category);

    if (i < 0 || (size_t)i >= list.size())
        return "";

    return list[(size_t)i].spelling.c_str();
}

EMSCRIPTEN_KEEPALIVE const char *tw_catalog_name (const char *category, int i)
{
    if (category == NULL)
        return "";

    const std::vector<NodeCatalog::Entry> &list =
        catalog_.inCategory(category);

    if (i < 0 || (size_t)i >= list.size())
        return "";

    return list[(size_t)i].name.c_str();
}

/* Loads the plugin and reads what it says about itself. Nonzero if it
   loaded; what it said is the four calls below, until the next describe. */
EMSCRIPTEN_KEEPALIVE int tw_catalog_describe (const char *spelling)
{
    described_ = NodeCatalog::Entry();

    if (spelling == NULL)
        return 0;

    return catalog_.describe(spelling, synth()->getPluginManager(),
                             described_) ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE const char *tw_catalog_desc (void)
{
    return described_.desc.c_str();
}

EMSCRIPTEN_KEEPALIVE int tw_catalog_port_count (void)
{
    return (int)described_.ports.size();
}

EMSCRIPTEN_KEEPALIVE const char *tw_catalog_port_name (int k)
{
    if (k < 0 || (size_t)k >= described_.ports.size())
        return "";

    return described_.ports[(size_t)k].name.c_str();
}

EMSCRIPTEN_KEEPALIVE int tw_catalog_port_is_input (int k)
{
    if (k < 0 || (size_t)k >= described_.ports.size())
        return 0;

    return described_.ports[(size_t)k].isInput ? 1 : 0;
}

/* A name for a new node that nothing in the graph collides with. */
EMSCRIPTEN_KEEPALIVE const char *tw_catalog_suggest (const char *plugin)
{
    static std::string suggested;
    std::vector<std::string> taken;

    for (size_t i = 0; i < graph_.boxes().size(); i++)
        taken.push_back(graph_.boxes()[i].name);

    suggested = NodeCatalog::suggestName(plugin != NULL ? plugin : "", taken);

    return suggested.c_str();
}

} /* extern "C" */
