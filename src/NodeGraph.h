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

#ifndef NODE_GRAPH_H
#define NODE_GRAPH_H 1

/*
 * A display graph built from a parsed thSynthTree: boxes, ports and wires,
 * with positions.
 *
 * Deliberately free of any GTK dependency so it can be exercised headlessly
 * over the whole .dsp corpus -- see scripts/dspgraph.cpp. Layout quality is a
 * matter of taste and cannot be unit-tested, but "every node placed, nothing
 * overlapping, every edge attached at both ends" can be, and that is most of
 * what goes wrong.
 */

#include <functional>
#include <string>
#include <vector>
#include <map>
#include <utility>      /* std::pair; <map> is not required to provide it */

/* Named explicitly rather than relying on think.h's `using namespace std'
   having been pulled in first. This header is meant to be includable from a
   translation unit that knows nothing about libthink -- that is the whole
   point of keeping it free of engine types -- and it was not. */
using std::string;
using std::vector;
using std::map;
using std::pair;

class thSynthTree;
class thNode;
struct thUseLeaf;
struct thUseText;
struct thUseBox;

class NodeGraph {
public:
    NodeGraph (void);

    struct Port {
        string name;
        bool isInput;
        /* A use's output: the node and port it is written out as, where it
           is a wire -- what a probe on it taps. Empty for one that is
           arithmetic, written out at every read: shown, not tapped. */
        string tapNode, tapPort;
        /* A use's output: the inputs its template body carries into it. A
           use is one box, but its envelope is no loop back into its signal
           input, and a wire round from one to the other is no feedback. */
        vector<string> reads;
        /* Offset from the box's top-left, filled in by layout(). */
        double x, y;
    };

    /* One settable thing on a node: what the .dsp calls an arg.
     *
     * A snapshot, not a live pointer. That keeps this header free of libthink
     * as well as of GTK, and means the graph stays valid and checkable after
     * the tree it was built from is gone. Anything that wants to *change* a
     * value goes through the .dsp text, not through here. */
    struct Param {
        /* Where the value comes from. Mirrors thArg::ArgType; kept separate so
           this header needs nothing from libthink. TEXT is last for the
           reason thArg::ARG_TEXT is: a value inserted among the four
           would renumber what every caller was written against. */
        enum Kind { VALUE = 0, POINTER, CHANARG, NOTE, TEXT };

        string name;
        string label;       /* human name from the .dsp, or empty */
        string units;       /* "ms", "%" -- display only          */
        string comment;

        Kind kind;
        float value;        /* meaningful when kind == VALUE      */
        float min, max;     /* both 0 if the .dsp gave no range   */

        /* What the plugin says this arg is: 0 for a continuous number, 1 for
           one it reads as a whole number, and the names of its values where it
           has any. Read straight off the plugin rather than off the thArg --
           unlike a control, a node's own arg is the plugin's arg, so there is
           no wire to follow and no other consumer to disagree. */
        float step;
        vector<string> valueNames;

        /* What the arg is for, in the plugin author's words, or empty. An
           empty tooltip is a better answer than one this tree invented. */
        string desc;

        /* The span the plugin says its callback is defined over, which is not
           `min' and `max' above: those are a control's travel, declared by the
           .dsp, and a node arg no control drives has none. Both together are
           what tells filt::moog's cutoff (0..1, a fraction of the rate) from
           filt::res2pole2's (hertz). */
        bool hasRange;
        float rangeMin, rangeMax;

        /* For POINTER, "env->out"; for CHANARG, "@cutoff"; for TEXT, the
           quoted name with its quotes on, since that is what the file
           says and there is nothing else to show; for an arg the file
           wrote as arithmetic, the expression. Empty otherwise. */
        string source;

        /* True when `source' is an expression rather than a single wire.
           What it costs a caller: the arg cannot be rewired or retyped in
           place, because the value in the file is a graph. */
        bool isExpr;

        /* True if the plugin registers this as an input port -- one of the
           things a wire can land on. An arg the .dsp binds that the plugin
           never registered is still listed, just not a port. */
        bool isPort;

        /* True if the plugin declares this an output.

           An output is an arg like any other: it is in the node's arg map and
           it has a value. But the plugin writes it, so offering a spin button
           for it would invite an edit that gets overwritten on the next
           window. Shown, not offered -- hiding it outright would be worse,
           since seeing what a node produces is half of reading a patch. */
        bool isOutput;

        /* True if `value' means anything. A wired parameter has no number of
           its own; a chanarg has the channel's, which is worth showing. */
        bool hasValue;

        /* A use's parameter it leaves unbound: the knob `source' names, set
           as a knob is and never wired or bound from here. */
        bool knob;

        /* A use's parameter its template has a default for, so it may be
           given back to it. */
        bool defaulted;

        Param (void) : kind(VALUE), value(0), min(0), max(0), step(0),
                       hasRange(false), rangeMin(0), rangeMax(0),
                       isExpr(false),
                       isPort(false), isOutput(false), hasValue(false),
                       knob(false), defaulted(false) { }
    };

    struct Box {
        string name;        /* the node's name in the .dsp   */

        string plugin;      /* "osc::simple"; the io halves get
                               "midi in" and "audio out"     */
        vector<Port> ports;
        vector<Param> params;

        double x, y, w, h;

        int layer;          /* left-to-right rank                       */
        int order;          /* position within the layer                */

        /* The io node appears twice: once as the MIDI source that supplies
           note/velocity/trigger, once as the audio sink that consumes
           out0/out1/play. Drawing it as one box puts it in a cycle in 89 of
           the 92 shipped DSPs, which is an artefact of collapsing two
           unrelated port groups into one vertex. */
        bool isIoSource;
        bool isIoSink;

        /* A control: one of the .dsp's top-level `@name' blocks, drawn as a
           box with a slider and one output.
           
           These are where a DSP keeps the settings meant to be played with --
           all 206 in the corpus declare .widget = 1, .min and .max, and 173
           give a .label. Showing them as text on whatever node happens to read
           them buried the interesting part of the patch; showing them as nodes
           puts the knobs on the canvas and turns `in1 = @blim' into a wire
           like any other. */
        bool isControl;

        string ctlArg;      /* the chanarg's name, without the @ */
        string ctlLabel;    /* .label, or the name again         */

        /* `.group' from the .dsp: "Envelope" for an ADSR's four sliders.
        
           An envelope's attack, decay, falloff and release are one control
           in the way anyone thinks about a patch, and four in the way the
           file stores them. Saying so lets the strips be drawn as one titled
           block rather than four unrelated rows against the same node. Empty
           for an ungrouped control, which is most of them. */
        string ctlGroup;

        float ctlValue;
        float ctlMin, ctlMax;

        /* 0 for a continuous control, 1 for one that means a whole number; and
           the names of its values, when they have any.
         *
         * Neither is worked out here. thSynthTree::typeChanArgs carries what a
         * plugin says about its own arg to the control wired to it, or the .dsp
         * declares it outright -- so both arrive on the thArg already decided
         * and the graph only carries them. What they buy the canvas is a track
         * a drag cannot land between two values of, and a strip that reads
         * "Triangle" rather than "3".
         *
         * A name may be empty where a value exists in the range and means
         * nothing: osc::window implements waveforms 0, 2 and 3 and not 1. */
        float ctlStep;
        vector<string> ctlValueNames;

        /* The name of the value this control currently holds, or "" -- for a
           control with no names, and for one whose value is not among them,
           which nothing prevents a .dsp from storing. */
        const string &ctlValueName (void) const;

        /* The range to *draw* over, which is not always the range the file
           declares.
         *
         * A list of value names carries its own range: from its first named
         * entry to its last. Not the file's, which for eight shipped patches
         * said `.max = 5.1' or `5.5' over six waveforms -- padding, because a
         * continuous slider could not reliably land on exactly 5, so the top
         * was pushed past it and left to truncate. And not 0..count-1 either:
         * osc::window declares six indices and names three, so a track to 5
         * would spend its last two fifths on cases its switch does not have.
         *
         * Deliberately *not* done by overwriting ctlMin and ctlMax when the box
         * is built. NodeEdit::setControlMeta writes those numbers back to the
         * file, so a derived range there means opening a patch and saving it
         * silently rewrites `.max = 5.1' to `5' -- an edit nobody asked for, to
         * a line nobody touched. dspwrite fails on exactly that, which is how
         * this came to be two members and two accessors rather than one. */
        float ctlDrawMin (void) const;
        float ctlDrawMax (void) const;

        /* The nearest value this control is allowed to be on.
         *
         * For a list of names that is the nearest *named* index, which is not
         * the nearest index: osc::window declares six waveforms and implements
         * 0, 2 and 3, so 1, 4 and 5 are holes, and a drag that stopped on one
         * would select a case its switch does not have and whose output buffer
         * is therefore left unwritten. For a plain step it is the nearest
         * multiple. For neither, the value unchanged. */
        float ctlSnap (float value) const;

        /* True if this strip is the first of its group on its host, so it is
           the one that draws the group's heading. */
        bool groupHead;

        /* For a control with exactly one consumer: the box it feeds. It is
           drawn as a strip stacked above that box instead of as a node of its
           own.

           The wire is still drawn, short and dropping straight down. Leaving
           it out was the first attempt, on the reasoning that two things
           touching need no line between them -- but a node has several inputs,
           and adjacency only says which *node* a control belongs to. Which
           parameter it drives is exactly what the wire says, and nothing else
           on the canvas does.

           197 of the 206 controls in the corpus have exactly one consumer, so
           this is the ordinary case, not an optimisation. The other 9 stay
           free-standing boxes with visible wires, which turns out to be the
           useful reading: a control drawn as a box is one that several things
           share. -1 when free-standing. */
        int attachedTo;
        int attachSlot;     /* its row in the host's strip */

        /* How tall this box is when attached. The control strips are all one
           height; a probe panel is whatever its visual module asked for. The
           stack is walked by summing these rather than by multiplying, because
           a spectrogram is not the height of a meter and neither is the height
           of a slider. */
        double attachH;

        /* A probe: a live display of one of the host node's outputs, drawn as
           a panel stacked above it.
         *
         * A Box rather than a structure of its own, so that it inherits the
         * stacking, the overlap invariants and the hit-testing that dspgraph
         * already asserts over every box. It differs from a control strip in
         * which way it faces: a control feeds one of the host's *inputs*, a
         * probe reads one of its outputs.
         *
         * Deliberately NOT joined to its host by an Edge. docs/NODE_EDITOR.md
         * argues under "Controls" that a control needs its wire drawn because
         * adjacency cannot say which of several inputs it drives -- but an
         * Edge here would appear in edges(), which every consumer reads as "a
         * connection in the .dsp" and which NodeEdit would try to write. A
         * probe is not in the file at all. The panel says which output it
         * reads in its own text instead, which a slider strip could not do
         * because its text is already the label and the value. */
        bool isProbe;

        string probeArg;    /* the host's output port being read */
        string probeVisual; /* "meter"; the visual module's name */

        /* An arithmetic expression, drawn as one read-only box.
         *
         * `freq->out * exp2(@cents / 1200)' is three math:: nodes by the time
         * the graph is built -- thSynthTree::desugarExprs made them, and the
         * audio path knows nothing else. Drawing those three would be showing
         * the desugar's working rather than the patch, so the record it left
         * behind (thExprBox) is collapsed back into one box: the text, an
         * input port per signal leaf, and one output wired to the arg.
         *
         * Read-only, and canConnect() says so. The value in the file is a
         * graph; rewiring one of its leaves means editing the text, which is
         * a later step. Removing the whole thing is what disconnect already
         * does -- it rewrites the arg to `= 0'. */
        bool isExpr;

        string exprText;    /* "freq->out * exp2(@cents / 1200)"  */
        string exprNode;    /* the node whose arg it feeds        */
        string exprArg;

        /* A use of a template, drawn as one box (thUseBox, the expander's
           record of it). Its inputs are the template's numeric parameters
           and its outputs its ports; the nodes written out for it are not
           drawn, and a wire into or out of one is drawn to or from this
           box, as the file spells it. Its params are its bindings: a
           number, a wire, a control, arithmetic, or, left unbound, the
           knob it is. */
        bool isUse;
        string useTempl;

        /* The synthesised node whose `out' this box's output really is --
           the last of the chain the desugar built. The box name is the
           stable one and is what a `# @probe' line holds; this is what the
           engine knows. thSynth::armProbe resolves one to the other, so a
           caller with only a name does not need this; a caller holding the
           graph can skip the lookup. */
        string exprOutNode;

        Box (void) : x(0), y(0), w(0), h(0), layer(0), order(0),
                     isIoSource(false), isIoSink(false), isControl(false),
                     ctlValue(0), ctlMin(0), ctlMax(1), ctlStep(0),
                     groupHead(false),
                     attachedTo(-1), attachSlot(0), attachH(0),
                     isProbe(false), isExpr(false), isUse(false) { }
    };

    struct Edge {
        int fromBox, toBox;     /* indices into boxes_          */
        int fromPort, toPort;   /* indices into that box's ports */

        /* True if layering found this to be a back edge and left it out of
           the ranking. Nothing is reversed -- the edge is drawn from and to
           the same ports as any other. */
        bool back;

        /* A back edge on a loop the signal goes round, port to port, drawn
           dashed. Some shipped DSPs are genuine feedback loops (reverb01,
           dfb, smoothie and friends); these want drawing differently rather
           than being treated as an error. A loop only through boxes, as
           through a use whose output does not read the input it is wired
           back into, is not one. */
        bool feedback;

        Edge (void) : fromBox(-1), toBox(-1), fromPort(-1), toPort(-1),
                      back(false), feedback(false) { }
    };

    /* Builds boxes and edges from a parsed tree. Ports come from the node's
       plugin, so plugin-internal state (thPlugin::ARG_STATE) is left out --
       a delay line's ring buffer is not something anyone should be wiring. */
    bool build (thSynthTree *tree);

    /* The view inside the use `path' (`player', `player.wind'): its
       template's own nodes, real and named as written out; its inner uses
       folded, as a patch's are; its parameters the outputs of a box named
       `parameters', each labeled with what this use binds it to; its ports
       the inputs of one named `ports'. Wired as the template writes it.
       False if `path' names no use. */
    bool buildInside (thSynthTree *tree, const string &path);

    /* True for a view inside a use, which no edit may be made through. */
    bool inside (void) const { return inside_; }

    /* Assigns layers, orders within layers, and pixel positions. */
    void layout (void);

    /* ---- probes ----
     *
     * A live display of one node output, drawn as a panel above the node.
     * These are not in the .dsp and build() does not create them; the editor
     * adds them after building and re-adds them after a reload, because it is
     * the thing that knows which are armed.
     *
     * addProbe returns the new box index, or -1 if `host' is not a node box or
     * has no output port called `arg'.
     *
     * `height' is the height of the WHOLE PANEL, title row included -- not the
     * module's preferred height. A caller works it out as probeHeadHeight()
     * plus whatever the module asked for; passing the module's figure alone
     * gives a panel a dozen pixels short and a body a dozen pixels short of
     * that. Zero or negative falls back to one control strip's height.
     *
     * Arming the same point twice returns the existing panel rather than
     * stacking two, which is also what thSynth::armProbe does with slots. A
     * second arm with a different module retargets that panel.
     *
     * The caller lays out again afterwards. */
    int addProbe (int host, const string &arg, const string &visual,
                  double height);

    /* Removes a probe panel and every index above it shifts down, so any box
       index the caller was holding is stale afterwards -- the same contract
       as removing a node. Does nothing if `box' is not a probe. */
    void removeProbe (int box);

    /* The panel on `host' reading `arg', or -1. */
    int probeAt (int host, const string &arg) const;

    /* The title row at the top of a probe panel, above the area the visual
       module draws in.
     *
       Public because the two ends have to agree: the editor sizes a panel as
       the module's preferred height plus this, and the canvas splits it back
       apart to decide where the module's box starts. If they disagreed the
       plugin would draw outside the panel or leave a gap in it, and neither is
       visible in a screenshot until you go looking. */
    static double probeHeadHeight (void) { return 12.0; }

    /* The row an expression box keeps for its text, between the title bar and
       the first port. Public for the same reason as probeHeadHeight: the
       layout reserves the space here and the canvas draws the baseline, and
       if the two disagreed the arithmetic would land on a port name. */
    static double exprTextRow (void);

    /* A control strip's label, as a share of the strip's width: the track
       starts here and the label is cut to fit before it. Public for the
       same reason again: the hit test and the drawing both split the strip
       at this point. */
    static double stripLabelShare (void) { return 0.48; }

    /* Wrap the layer sequence into stacked bands once the drawing would be
       wider than this. 0 leaves it in one row, which is the default.
    
       Not an alternative layering: the layering is already optimal. Longest
       path puts every node at its critical-path depth, and that depth is the
       least number of columns any left-to-right drawing can have -- 80 of the
       81 shipped graphs are already at that minimum. Nothing reorders them
       into fewer columns without sending some wire backwards.
    
       So the only way to narrow a deep patch is to stop drawing it in one
       row. This cuts the column sequence into bands and stacks them, the way
       a long circuit is drawn on several rows of a schematic. The cost is
       real: the wire from the end of one band to the start of the next is a
       long way round, and the eye has to make the jump. */
    void setWrapWidth (double w) { wrapWidth_ = w; }
    double wrapWidth (void) const { return wrapWidth_; }

    /* How many bands the last layout used. 1 unless it wrapped. */
    int bandCount (void) const { return bands_; }

    /* True if this edge jumps from one band to the next -- the wire that has
       to be drawn as a return rather than a hop. */
    bool edgeWraps (int edge) const;

    const vector<Box> &boxes (void) const { return boxes_; }
    const vector<Edge> &edges (void) const { return edges_; }

    /* Overall extent after layout(), for sizing a canvas. */
    double width (void) const { return width_; }
    double height (void) const { return height_; }

    int layerCount (void) const { return layers_; }
    int feedbackCount (void) const;

    /* Moves a box, for dragging. Does not re-layer, and does not extend the
       canvas extent -- call refreshExtent() if the box may have gone past the
       previous bounds. */
    void moveBox (int index, double x, double y);

    /* Puts a box just added centered on `cx', `cy', stepped down and along
       off any box already there, so adds one after another do not stack.
       Extends the canvas to it. */
    void placeNear (int index, double cx, double cy);

    /* Recomputes width()/height() from where the boxes actually are, after
       dragging has moved them off the laid-out grid. */
    void refreshExtent (void);

    /* Hit-testing, in graph coordinates. Deliberately here rather than in the
       canvas so it can be exercised headlessly -- "clicking a port's centre
       finds that port" is exactly the sort of thing that silently goes wrong
       and is tedious to notice by hand.

       boxAt returns the topmost box containing the point, or -1. Later boxes
       win, matching the draw order. */
    int boxAt (double x, double y) const;

    /* portAt finds a port whose handle contains the point, within `slack'
       pixels. Returns true and fills box/port on a hit. */
    bool portAt (double x, double y, int &box, int &port,
                 double slack = 6.0) const;

    /* Absolute position of a port's handle. */
    void portPos (int box, int port, double &x, double &y) const;

    /* What a hover on a port reads, as thSynth::armHover names it. False
       where no node has that arg: a control, a probe's panel, and an
       expression's inputs, which are leaves of its text. */
    bool tapAt (int box, int port, string &node, string &arg) const;

    /* Whether a wire from one port to another is allowed, with a sentence
       saying why not.

       Here rather than in NodeEdit because it needs the graph: the io node is
       one node in the .dsp but two boxes on screen, and three shipped DSPs
       genuinely read ionode->velocity into an ionode arg. A rule phrased over
       node names would have to forbid that. */
    bool canConnect (int fromBox, int fromPort, int toBox, int toPort,
                     string &why) const;

    /* The cubic a wire is drawn along: its two endpoints and two control
       points, in graph coordinates.

       Here rather than in the canvas so that drawing and hit-testing cannot
       drift apart -- "clicking a wire selects a different wire" is precisely
       the bug that happens when the same curve is described twice. */
    void edgeCurve (int edge, double *xs, double *ys) const;

    /* The wire nearest the point, within `slack', or -1. */
    int edgeAt (double x, double y, double slack = 5.0) const;

    /* Adds a wire, replacing whatever fed that input -- the grammar has one
       right-hand side per arg, so two wires into one input cannot be spelled.
       Updates the target's parameter snapshot to match. False, with a reason,
       if canConnect says no. */
    bool connect (int fromBox, int fromPort, int toBox, int toPort,
                  string &why);

    /* Removes a wire and puts the target parameter back to a plain value. */
    void removeEdge (int edge);

    /* The slider geometry of a control box, in graph coordinates: the track
       from x0 to x1 at height y, and where the handle sits along it.

       In the model rather than the canvas for the same reason edgeCurve is:
       the thing you drag and the thing you see have to be one shape. */
    bool sliderGeometry (int box, double &x0, double &x1, double &y,
                         double &handleX) const;

    /* The control box whose slider contains the point, or -1. */
    int sliderAt (double x, double y) const;

    /* The value a slider would take if its handle were dragged to `x'.
       Clamped to the control's declared range. */
    float sliderValueAt (int box, double x) const;

    /* Sets a control's value, for dragging. Does not touch the file. */
    void setControlValue (int box, float value);

    /* Sets the value a node's arg shows, once the text has taken it. Does not
       touch the file. */
    void setParamValue (int box, const string &arg, float value);

    /* Moves a set of boxes together by (dx, dy), as one rigid thing.
     *
     * The clamp that keeps boxes out of negative space is applied once, to
     * the group's own left and top edge, not to each box in turn. Per-box
     * clamping looks equivalent and is not: the boxes nearest the edge stop
     * while the rest keep going, so the arrangement closes up, and which
     * boxes stick depends on which one the pointer had hold of.
     *
     * Here rather than in the canvas so it can be checked without a display,
     * the same reason boxAt and boxesIn are here. Attached strips are carried
     * along by moveBox as usual. */
    void moveSelection (const vector<int> &sel, double dx, double dy);

    /* Every box the rectangle touches, in box order.
     *
     * Touching, not enclosing. A patch is wider than the window and a box is
     * 128 pixels of it, so requiring a box to fit entirely inside the
     * rectangle would mean scrolling out to catch anything near the edge.
     * Touching is also the forgiving reading of a roughly dragged band.
     *
     * Attached controls are left out: a strip belongs to its host, moves with
     * it and is deleted with it, so gathering one on its own would offer an
     * independence it does not have.
     *
     * Here rather than in the canvas because it is geometry, and geometry is
     * the part that can be checked without a display -- the same reason
     * boxAt and portAt live here. */
    void boxesIn (double x0, double y0, double x1, double y1,
                  vector<int> &out) const;

    /* Index of a box by node name, or -1. For the io node this is the sink
       half; its args are split across both halves, so a caller after a
       particular arg should search the params of both. */
    int boxByName (const string &name) const;

    /* True if `name' is an arg the engine reads off the io node, and so an
       input of the audio-out half rather than something the io node offers.
       Public because it is the rule that decides which half an arg belongs
       to, and the corpus check asserts against it rather than restating it. */
    static bool isIoEngineInput (const string &name);

private:
    static int findPort (const Box &b, const string &name, bool wantInput);

    /* Where a leaf's wire starts: a box, and its port by name ("" for the
       first), or -1. */
    typedef std::function<int (const thUseLeaf &, string &)> Resolve;

    Box nodeBox (thSynthTree *tree, thNode *n);
    Box useBox (thSynthTree *tree, const thUseBox &u);
    bool wireLeaf (const thUseLeaf &l, int toBox, int toPort,
                   const Resolve &resolve);
    void feedText (thSynthTree *tree, const string &name, const thUseText &t,
                   int toBox, const string &arg, const Resolve &resolve);

    /* Decides which controls attach to which box. Called by layout(). */
    void assignAttachments (void);
    void collectParams (thSynthTree *tree, thNode *n, Box &b);
    void assignLayers (void);
    void orderWithinLayers (void);
    void placePorts (Box &b);

    vector<Box> boxes_;
    vector<Edge> edges_;
    map<string, int> byName_;   /* node name -> box index (the sink, for io) */
    bool inside_ = false;

    double width_, height_;
    int layers_;
    double wrapWidth_;
    int bands_;
    int bandSize_;      /* layers per band */
};

#endif /* NODE_GRAPH_H */
