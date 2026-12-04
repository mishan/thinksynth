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

#ifndef TH_SYNTH_TREE_H
#define TH_SYNTH_TREE_H 1

#include <atomic>
#include <vector>

#include "thExport.h"

#include "thExpr.h"
#include "thTemplates.h"
#include "thNode.h"

class thSynth;

/* A value the file wrote with a unit, parked until the fold can be done
 * honestly.
 *
 * `5 ms' used to become 220.5 inside the grammar action that read it,
 * using the compile-time TH_SAMPLE. That is wrong the moment the synth
 * runs at any other rate: `thinksynth -r 48000' opens the device at 48k
 * and then plays every envelope in every patch 8.8% short, because the
 * durations were converted by a parser with no idea what rate it was
 * parsing for. It is wrong in principle even at 44100 -- a parse should
 * say what the file says, and folding engine semantics into it is the
 * parser answering a question that belongs to the synth.
 *
 * So the grammar records the literal and its unit and moves on, and
 * thSynthTree::foldUnits does the arithmetic once, at load, with the rate
 * the synth was actually built with. One record per *value site* rather
 * than one per arg, because a file may write `@decay = 500 ms' and then
 * `@decay.max = 88200': the same arg, one site in milliseconds and one
 * already in samples, and only the site knows which it is. */
struct thUnitFold
{
    enum Field { VALUE, MIN, MAX, STEP };

    thArg  *arg;
    thNode *node;      /* the arg's node; NULL for a chanarg */
    Field   field;
    float   literal;
    string  units;
};

/* A value written in `beats', kept after the fold so it can follow the
 * tempo. By name rather than by pointer: an arg may be replaced after the
 * load, and a name finds whatever holds it now. */
struct thBeatFold
{
    string             node;   /* empty for a chanarg */
    string             arg;
    thUnitFold::Field  field;
};

/* A node's value written in a unit, kept after the fold: a patch compiled
 * at one rate folds a time again at the rate it runs at
 * (scripts/dspcompile). By name, for thBeatFold's reason; in the order
 * folded, so of an arg written twice, in whatever units, the last is what
 * it holds. */
struct thNodeFold
{
    string node;
    string arg;
    float  literal;
    string units;
};

/* An arithmetic expression over signals, parked until it can become nodes.
 *
 * Parked against the thNode rather than its name because the grammar reads a
 * node's args before it reads the node's name -- `node osc osc::simple { ... }'
 * reduces the body first, and `ctx->node' is nameless until the outer rule
 * runs. The pointer is stable: the same object is handed to newNode().
 *
 * Between the parse and thSynthTree::desugarExprs, which runs once from
 * finishParse and empties the list. Nothing else in the tree's life ever sees
 * one, which is why the copy constructor does not carry them. */
struct thPendingExpr
{
    thNode     *node;
    string      arg;
    thExprNode *expr;
};

/* What an expression was, kept after it has become nodes.
 *
 * The desugar is lossy on purpose -- the graph is the truth and the tree is
 * gone -- but an editor drawing `osc2.freq#1', `osc2.freq#2' and
 * `osc2.freq#3' as three anonymous math boxes would be showing the compiler's
 * working rather than the patch. So the text and the leaves survive, and
 * NodeGraph collapses the lot back into one read-only box.
 *
 * Not carried by the copy constructor: a copy is a voice, and a voice has no
 * editor. */
struct thExprBox
{
    string node;                /* the node whose arg it feeds           */
    string arg;
    string text;               /* as a .dsp would write it              */
    vector<thExprLeaf> leaves;
    vector<string> made;       /* the synthesised node names            */
};

class THINK_API thSynthTree {
public:
    thSynthTree(const string &name, thSynth *synth);
    thSynthTree(const thSynthTree &oldtree);  /* Copy constructor */
    ~thSynthTree();

    typedef map<string, thNode*> NodeMap;

    thNode *findNode(string name) const
    {
        const NodeMap::const_iterator i = nodes_.find(name);
        if (i != nodes_.end()) return i->second;
        return NULL;
    }

    thArg *getArg (const string &nodename, const string &argname);
    thArg *getArg (thNode *node, const string &argname);
    thArg *getArg (thNode *node, int index);
    thArg *getArg (const string &argname) { return getArg(ionode_, argname); }

    void newNode(thNode *node, bool set_id);

    void setIONode(const string &name);
    void printIONode(void);
    thNode *IONode(void) const { return ionode_; }

    /* What the parse loaded but doubts: an arg written or read that
       nothing defines, which plays as 0. One line each, as printed. */
    const std::vector<string> &warnings (void) const { return warnings_; }
    void addWarning (const string &line) { warnings_.push_back(line); }

    /* Bounds-checked lookup into nodeindex_; NULL if id is out of range or the
       index has not been built yet. */
    thNode *nodeAt(int id) const;

    const string &name(void) const { return name_; }
    void setName(const string &name) { name_ = name; }

    const string &desc(void) const { return desc_; }
    void setDesc(const string &desc) { desc_ = desc; }

    /* Where a chooser files this graph -- `category "Drums";' -- or empty.
     *
     * Free text: a .dsp of somebody's own may say whatever it likes and
     * lands in its own group, and one that says nothing is filed by its
     * directory and then under Uncategorized. The shipped corpus is held to
     * a documented list by scripts/dspcheck, which is a rule about this tree
     * and not about the format. Nothing in the engine reads it. */
    const string &category(void) const { return category_; }
    void setCategory(const string &category) { category_ = category; }

    /* The patch's `controller' blocks for a device, as the text of a
     * controller profile (docs/HID.md): `device' for each `controller', on
     * the lines the file had them on, so a mistake is reported at the
     * patch's own line. Each device's are kept apart, so a patch may carry
     * blocks for controllers a host has never heard of.
     * Nothing in the engine reads it; a host hands it to the controller
     * code, which plays it over the player's own profile. */
    const string &controller (const string &device) const
    {
        static const string none;
        const std::map<string, string>::const_iterator i = controller_.find(device);

        return i == controller_.end() ? none : i->second;
    }
    void addController (const string &device, const string &text)
    {
        controller_[device] += text;
    }

    int nodeCount (void) const { return nodecount_; }

    const thArgMap &chanArgs (void) const { return chanargs_; }

    /* NB: deliberately not chanargs_[argName] -- map::operator[] inserts a NULL
       entry on every miss, so a lookup for an undeclared chanarg both polluted
       the map and handed the caller a NULL it then dereferenced. */
    thArg *getChanArg (const string &argName) const {
        const thArgMap::const_iterator i = chanargs_.find(argName);
        if (i != chanargs_.end()) return i->second;
        return NULL;
    }
    void setChanArg (thArg *arg);

    const NodeMap &nodes (void) const { return nodes_; }

    /* Parked by the grammar, applied by foldUnits. See thUnitFold. */
    void deferUnitFold (thArg *arg, thUnitFold::Field field,
                        float literal, const string &units,
                        thNode *node = NULL);

    /* Parked by the grammar, applied by desugarExprs. See thPendingExpr.
       Takes ownership of `expr'; a second expression on one arg replaces the
       first, as a second assignment to it would. */
    void deferExpr (thNode *node, const string &arg, thExprNode *expr);

    /* Drops anything parked against `node'.`arg'. What a plain assignment
       after an expression one means: the last line wins, whichever kind it
       is. */
    void dropExpr (thNode *node, const string &arg);

    /* Turns every parked expression into the math:: nodes it stands for and
       points its arg at the last of them, then forgets them. False if a
       plugin would not load, which fails the parse -- an arg silently left
       reading zero is the one outcome worse than not loading the file.

       Run once, from thSynth::finishParse, before buildArgMap: the nodes this
       creates have args of their own to index. */
    bool desugarExprs (void);

    /* One per expression the desugar rewrote, empty before it runs. See
       thExprBox. */
    const vector<thExprBox> &exprBoxes (void) const { return exprBoxes_; }

    /* What each use of a template was, and each read of a use's port,
       kept for an editor to draw the use as one box (thTemplateRecord).
       Not carried by the copy constructor, as exprBoxes are not. */
    const thTemplateRecord &templateRecord (void) const { return templateRecord_; }
    void setTemplateRecord (const thTemplateRecord &r) { templateRecord_ = r; }

    /* The use a node was written out for, the innermost, or NULL. */
    const thUseBox *useMaking (const string &name) const;

    /* The record whose synthesised nodes include `name', or NULL. */
    const thExprBox *exprBoxMaking (const string &name) const;

    /* Turns every `5 ms' and `90%' the file wrote into what the engine
       works in, at `sampleRate' samples per second, and forgets them --
       so calling it twice cannot fold twice. Run once, from
       thSynth::finishParse, before anything reads a value. `beats' fold
       at `bpm' and are remembered for retempo(), and node values for
       nodeFolds(). */
    void foldUnits (long sampleRate, double bpm);
    const std::vector<thNodeFold> &nodeFolds (void) const { return nodeFolds_; }

    /* The graph as parsed, as text: each node, its plugin and its args,
       with times as the file wrote them and less the io args the engine
       writes as it plays. Taken by thSynth::finishParse before a channel or
       an effect adds io args of its own, so a file gives the same text
       however it is loaded and at any rate. What picks a compiled graph
       (thCompiled.h). */
    void takeFingerprint (void);
    const string &fingerprint (void) const { return fingerprint_; }

    /* GUI thread, on a tree its channel or effect has finished: the
       compiled graph for its fingerprint, where one was added and binds,
       `channels' wide for an effect and 0 for an instrument. A voice's copy
       clones its prototype's. */
    void takeCompiled (int channels);
    bool compiled (void) const { return compiled_ != NULL && !compiledDropped_; }

    /* Its compiled graph, if it has one, as a new voice's; see
       thCompiled::reset. */
    void resetCompiled (void);

    /* GUI thread: a node's value was changed in place, which a compiled
       graph, made from the graph as parsed, can't follow, or a probe reads
       one, which it doesn't write. The tree and the voices copied from it
       after this run on their nodes. */
    void edited (void) { compiledDropped_ = true; }

    /* Windows rendered so far on this thread, compiled or on the nodes. */
    static unsigned long windowsRun (bool compiled);

    /* Tests only: off, a loop follows every arg's pointers at every
       sample, as a render to hold runLoop's resolved args to. */
    static void setResolveLoopArgs (bool on);

    /* Every value written in `beats' scaled from the tempo it was at to
       `bpm', so a knob moved since the load keeps its place in beats.
       Chanargs are looked up in `chanargs', the copy the channel or effect
       plays from. GUI thread, from thSynth::setTempo. A voice already
       sounding keeps its node args from its start and reads chanargs as
       they are now. */
    void retempo (double bpm, const thArgMap &chanargs);

    /* Every node's thPlugin::prepare, on the thread that built the tree.
       thSynth calls it on each tree it builds, and on every tree it holds
       when data files change; thMidiChan on each voice it starts, and
       thSynth on each effect it loads, with `voice' set. */
    void prepare (bool voice = false);

    /* Every plugin output and state arg, and every smoothing ramp, room for
       a window of `windowlen': they grow to it on the tree's first window,
       which done here is a memset on the audio thread. For a voice as it is
       built, and an effect as it is loaded. */
    void reserveWindow (unsigned int windowlen);

    /* A chanarg a piece wrote in `beats' (or stopped writing in them),
       so it follows the tempo whatever the .dsp declared it in. */
    void followTempo (const string &chanarg, bool beats);

    void process (unsigned int windowlen);

    /* True if the graph has a cycle in it: a node that reads, by some
       path, its own output. Found by buildSynthTree. The nodes on a loop
       run a sample at a time, so the back edge reads the sample before --
       a delay of one sample at any window length, as in any feedback loop
       on paper, rather than of one window. */
    bool feedback (void) const { return !loops_.empty(); }
    /* The nodes of the loop `node' is on, or NULL off every loop. */
    const std::vector<thNode *> *feedbackComponent (const thNode *node) const {
        const int index = loopOf(node);
        return index < 0 ? NULL : &loops_[index].nodes;
    }
    void setActiveNodes(void);

    /* Every node runs this window, whether or not anything in the graph
     * declared itself ACTIVE.
     *
     * setActiveNodes() walks up from the plugins that produce without being
     * asked -- an oscillator, an envelope -- and marks them and everything
     * downstream, which is the optimization that makes a hundred voices
     * affordable. It assumes such a plugin exists, and for a patch it always
     * does, because a patch that generates no sound is not a patch.
     *
     * For a graph whose input comes from *outside* -- the composer's
     * control-rate host, a channel effect -- that assumption is false. An
     * effect may be nothing but a dist::clip, and arithmetic is PASSIVE to a
     * module. Such a graph fires once on whatever recalc flags
     * buildSynthTree left behind and then freezes. There is nothing to
     * optimize in either case: the graph runs once per window rather than
     * once per voice. */
    void markAllNodes (void);

    /* The io node's arg at `index', with a chanarg dereferenced.
     *
     * thSynthTree::getArg(node, int) dereferences an ARG_CHANNEL before its
     * pointer chase rather than after, so a chase that ends on one comes back
     * undereferenced; the by-name overload does it at the end. Both callers
     * -- thMidiChan reading a voice's out<N>, thChanEffect reading an
     * effect's -- want the arg that holds the samples.
     *
     * Deliberately not folded into getArg(node, int) itself: every plugin's
     * `mod->getArg(node, args[OUT_ARG])' goes through that overload and then
     * *writes* to what comes back, so teaching it to follow a chanarg pointer
     * would let a plugin write into a chanarg. Here the result is only
     * read. */
    thArg *resolveIOArg (int index);

    /* True if this graph is a channel effect rather than an instrument: its
     * io node declares in0, which is the arg the engine writes a channel's
     * summed voices into.
     *
     * The two are the same file format and are not interchangeable -- an
     * effect has no envelope and never ends a note, an instrument has no
     * input -- so the loaders and the note-playing harnesses ask this rather
     * than going by which directory a file was found in. */
    bool takesInput (void) const;
    void buildArgMap (void);
    void setPointers (void);
    void buildNodeIndex (void);

    /* Carries what a plugin says about one of its args -- that it means a whole
       number, and what its values are called -- to the control that drives it.
       See the definition for why a control can only be typed by agreement. */
    void typeChanArgs (void);

    void buildSynthTree (void);

    /* GUI thread. On a tree copy-constructed from `proto' and built: every
     * node's args back to what the copy constructor gave them, and every
     * node due for its first window, which is where buildSynthTree() leaves
     * a fresh copy. What stays is the structure -- the nodes, their links,
     * the active list -- and the buffers, which is the point: a voice
     * started over this way costs no allocation and no string copies, and
     * renders sample for sample as a new copy would.
     *
     * False if the two no longer match; the caller then copies afresh. */
    bool restore (const thSynthTree &proto);

    void listNodes(void);

    /* The synth this tree belongs to. Carried by the copy constructor, so a
     * voice's copy of a channel's prototype names the same one.
     *
     * Public since a channel effect asks it for the live input (thChanEffect,
     * LIVEPREFIX in think.h). It was protected for no reason anybody wrote
     * down and nothing outside the class had ever wanted it; a plain inline
     * accessor moving between sections changes no layout and no symbol that
     * anything links, so this is not the soname question that
     * plugins/osc/sampleslot.h declined to open. */
    thSynth *synth (void) const { return synth_; }

    /* thSynth::seed and seedGeneration, or 0 for a tree no synth holds. */
    uint32_t seed (void) const;
    uint32_t seedGeneration (void) const;

private:
    void processHelper (unsigned int windowlen, thNode *node);
    void smoothArgs (thNode *node, unsigned int windowlen);
    int feedOf (thNode *owner, const thArg *a,
                std::map<thNode *, int> &seen);
    void setActiveNodesHelper (thNode *node);
    void copyHelper (thNode *parentnode);

    /* Where one operand of a desugared expression is read from: a number,
       a node's output, or a control -- the three things an arg can already
       be. Defined in thSynthTree.cpp; nothing outside the desugar needs its
       shape. */
    struct ExprRef;

    static void applyRef (thNode *target, const string &arg,
                          const ExprRef &r);
    bool emitExpr (const thExprNode *e, const string &base, int &serial,
                   ExprRef &out);

    /* Where emitExpr records the node names it creates, or NULL outside a
       desugar. A member rather than another parameter threaded through the
       recursion, which already carries three. */
    vector<string> *made_;

    int buildSynthTreeHelper (thNode *parent, int nodeid);
    void buildSynthTreeHelper2 (const thArgMap &argtree,
                                thNode *currentnode);

    thSynth *synth_;
    NodeMap nodes_;
    thNodeList activelist_;
    thNode *ionode_;
    thArgMap chanargs_;    /* midi chan args */

    /* Empty except between the parse and foldUnits(). Not copied by the
       copy constructor for the same reason: a tree is only ever copied
       after it has been finished, and a copy that carried these would
       fold a second time if anyone ever called foldUnits on it. */
    std::vector<thUnitFold> unitFolds_;
    std::vector<string> warnings_;

    /* Not copied either: a voice takes its values from the prototype at
       its start, and only the prototype follows the tempo. */
    std::vector<thBeatFold> beatFolds_;   /* GUI thread */
    std::vector<thNodeFold> nodeFolds_;
    double                  beatsAt_;

    /* See feedback(). A loop's nodes, what it reads from outside it and
       what its nodes write, and the scratch runLoop keeps them in. */
    struct Loop {
        std::vector<thNode *> nodes;
        std::vector<thArg *>  ins, outs;
        std::vector<char>     filled, handed;
        std::vector<float>    inData, outData;
        std::vector<thArg *>  resolved;   /* see runLoop */
    };

    std::vector<Loop> loops_;
    std::vector<int>  loopOf_;    /* by node id; -1 off every loop */
    bool              inLoop_;

    int loopOf (const thNode *node) const {
        const int id = node->id();
        return id >= 0 && id < (int)loopOf_.size() ? loopOf_[id] : -1;
    }
    thNode *pointerEnd (const thArg *a, int *index);
    void readsOf (thNode *node, std::vector<thNode *> &out);
    void findLoops (thNode *node, std::map<thNode *, int> &order,
                    std::map<thNode *, int> &low,
                    std::vector<thNode *> &stack, int &counter);
    void prepareLoop (Loop &loop);
    void runLoop (Loop &loop, thNode *entry, unsigned int windowlen);
    thArg *resolveArg (thNode *node, int index);

    /* Empty except between the parse and desugarExprs(), and not copied, for
       the reasons above. */
    std::vector<thPendingExpr> pendingExprs_;

    /* What desugarExprs() left behind, for the editor. Not copied either. */
    std::vector<thExprBox> exprBoxes_;
    thTemplateRecord templateRecord_;

    string name_, desc_, category_;
    std::map<string, string> controller_;     /* by device */
    int nodecount_;      /* counter of thNodes in the thSynthTree, used as the 
                            id for the node index */
    thNode **nodeindex_; /* index of all the nodes */

    string fingerprint_;
    class thCompiled *compiled_;
    std::atomic<bool> compiledDropped_;
};

#endif /* TH_SYNTH_TREE_H */
