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

#ifndef NODE_EDITOR_H
#define NODE_EDITOR_H 1

#include <functional>

#include "../NodeEdit.h"
#include "../NodeGraph.h"
#include "../NodeHistory.h"
#include "../NodeLayout.h"
#include "../thVisual.h"
#include "NodeCanvasWidget.h"
#include "NodeParamsView.h"
#include "NodePalette.h"

class thSynth;

/*
 * The node editor: opens a .dsp, shows its signal flow, remembers where the
 * boxes were put.
 *
 * A widget rather than a window. It was a window, opened from the menu and
 * living beside the main one, so the graph and the parameter sliders for the
 * same patch could never be looked at together, and the two could disagree
 * about what was unsaved. It is packed into the patch page now, on a tab
 * beside the overview.
 *
 * Being a widget costs it two things a window had for free: a title bar to
 * put the filename and the dirty marker in, and a `this' that dialogs could
 * be parented on. The first is a label in the toolbar now, the second a walk
 * up to whatever window it has been packed into.
 *
 * The tree it parses is its own -- see thSynth::parseTree -- so nothing here
 * can disturb a channel that is playing. Read-only as far as the audio engine
 * is concerned: what this window writes, it writes to the .dsp on disk, and
 * only when asked.
 */
struct thUseBox;

class NodeEditor : public Gtk::Box
{
public:
    NodeEditor (thSynth *synth);
    ~NodeEditor (void);

    /* Parses and displays a .dsp. Safe to call again to switch files.
     *
     * `chan' is the channel the file is loaded on, or -1. When it is a real
     * channel playing this same .dsp, edits are applied to the live graph as
     * well as recorded for the save, so they can be heard.
     *
     * The file itself is not edited. Its text is read into text_, and that
     * is what everything here edits until Save. */
    bool open (const string &filename, int chan = -1);

    /* Puts an inline graph -- `dsp { ... }' inside a piece -- where its
       text goes: `body' in, the new text out on Save, and the name the
       graph will be loaded under back. False, with `why', for a save the
       piece refused. */
    typedef std::function<bool (const string &body, string &name,
                                string &why)> InlineSave;

    /* open() for a graph written inside a piece: `name' is the one it is
       loaded under (thcGenLoader::inlineGraphName), `body' its text. Save
       goes through `save' rather than to a file, and Save As writes a file
       and leaves the piece alone from then on. */
    bool openInline (const string &name, const string &body, int chan,
                     const InlineSave &save);

    /* The .dsp this editor is showing: where it was opened from and where
       Save will put it back. Not the file being written to as you work. */
    const string &filename (void) const { return source_; }

    /* Puts a line in the editor's own status bar. For the container to say
       why it did not open anything -- the message belongs on the tab that is
       empty, not in a dialog over a window the user was not looking at. */
    void setStatusPublic (const string &text) { setStatus(text); }

    /* `names' marked as what growth or a search added to the graph the
       piece declares, and the status line saying so. */
    void markGrown (const std::set<string> &names);

    /* True if text_ is not what the source says. */
    bool dirty (void) const;

    bool hasHistory (void) const
    {
        return history_.canUndo() || history_.canRedo();
    }

protected:
    string status (void) const { return status_.get_text(); }
    void onArrange (void);
    void onSave (void);
    void onRevert (void);
    void onUndo (void);
    void onRedo (void);
    void onZoomIn (void);
    void onZoomOut (void);
    void onZoomReset (void);
    void onZoomFit (void);
    void onBoxMoved (int box);
    void onNudged (int box);

    /* What Delete can take: not the io node, which a .dsp cannot load
       without, and not an expression, which is an arg's text. */
    static bool deletable (const NodeGraph::Box &b);

    /* What a pointer at `x', `y' on the canvas, in its own pixels, is
       told: empty for nothing. */
    string tipAt (double x, double y) const;

    NodeParamsView::Header header (void) const;
    void onHeaderEdited (string field, string value);

    /* Renames the node or control `box' is, carrying what is kept by name
       -- its place, the selection, its probes -- to the new one. False,
       with the status saying why, if it was refused. */
    bool rename (int box, const string &to);
    void onRenamed (int box, string to) { rename(box, to); }

    /* Arithmetic typed over `node'.`arg''s, in the box's panel or the
       arg's row: spliced in and the graph parsed again from it. */
    void onExpressionEdited (string node, string arg, string text);
    void onBound (string node, string arg, bool here, double value);

    /* Inside a use, read-only: `inside_' its path, "" at the patch. */
    void showInside (const string &path);
    void onUseOpened (int box);
    void goBack (void);
    void fillPathBar (void);
    const thUseBox *useRecord (const string &path) const;
    string useTemplate (const string &path) const;
    bool looking (void) const { return !inside_.empty(); }
    const NodeGraph &shown (void) const { return looking() ? insideGraph_ : graph_; }
    void onSelected (int box);

    /* A rubber band gathered several boxes; `n' of them. */
    void onSelectionChanged (int n);
    void onParamEdited (int box, string name, double value);
    void onConnect (int fromBox, int fromPort, int toBox, int toPort);
    void onDisconnect (int edge);
    void onRefused (string why);
    void onControlChanged (int box, double value, bool commit);
    void onPaletteAdd (string spelling);
    void onPaletteDrop (const string &spelling, double x, double y);
    void addNodeAt (const string &spelling, double cx, double cy);
    void onPaletteAddControl (void);

    void onTogglePalette (void);
    void onToggleParams (void);

    /* The two side panels, as their toggles show and set them. */
    void showPanels (bool palette, bool params);
    bool paletteShown (void) const;
    bool paramsShown (void) const;

    /* Places the canvas/parameters split the first time it has a real width.
       See the comment on the definition. */
    void onSplitAllocate (void);

    /* The width of the right-hand child of split_, and how to ask for one.
       GtkPaned measures from the left, so this is the paned's own width less
       the position and the handle. Worth going through rather than storing a
       position: a collapse and a window resize can happen in either order,
       and it is the panel's width that should survive both. */
    int paramsWidth (void) const;
    void setParamsWidth (int width);

    /* The control form, alive between the asking and the answer.
       Gtk::Dialog::run() used to keep these on the stack.

       `value' is NULL when the form is retyping a control that already exists:
       a control's value is what the slider on its own box is for, and offering
       a second way to set it in a dialog about its range would be two controls
       for one number. */
    struct ControlForm {
        Gtk::Dialog *dlg;
        Gtk::Entry *name;
        Gtk::Entry *label;
        Gtk::Entry *group;
        Gtk::SpinButton *min;
        Gtk::SpinButton *max;
        Gtk::SpinButton *value;
        string was;     /* the name it opened with */
        sigc::slot<void (ControlForm *)> done;
    };

    /* What the form starts out holding.
     *
     * A struct rather than a longer argument list because adding a control and
     * retyping one disagree about most of these and agree about the validation,
     * and the validation is the part worth having in one place -- a name the
     * lexer will not read back, a label with a quote in it and an inverted
     * range are refusals whichever operation asked. */
    struct ControlFormSetup {
        string title;       /* the dialog's title                          */
        string okText;      /* what the accepting button says              */
        string name;
        bool askValue;      /* adding: nothing else has said what it is    */
        double value, min, max;
        string label, group;
    };

    /* Asks for a control's name, range, label and group, and calls `done' with
       the form once the answer is one the .dsp grammar can hold. */
    void askControl (const ControlFormSetup &setup,
                     const sigc::slot<void (ControlForm *)> &done);
    void onAskControlResponse (int response, ControlForm *form);
    void addControlFromForm (ControlForm *form);

    /* Right-click on a control box: rename it, or retype its range, label
       and group. */
    void onEditControl (int box);
    void editControlFromForm (ControlForm *form);
    void onNewFile (void);
    void onNewFileResponse (int response, Gtk::FileChooserDialog *dlg);
    void onDeleteNode (void);
    void onSaveAs (void);

    /* Writes `text' over the file at `path', whole. */
    static bool writeFile (const string &path, const string &text);

    /* Reparses text_ and rebuilds the display from it. What a structural
       edit calls: add and delete splice text_ and then need the ports a
       parse gives them.

       open() is this plus reading the source again first, which is why
       Revert can be open() and a structural edit cannot. */
    bool reload (const NodeLayout::PosMap *carry = NULL);

    /* Asks where to put it, saves there, adopts it as the source, and then
       runs `done'. Asynchronous: a GTK4 chooser is answered after this has
       returned, so the rest of a save cannot be written below the call.
       `ifRefused' is the status line for a cancel or a failed write, or empty
       for none. */
    void saveAsDialog (const sigc::slot<void ()> &done,
                       const string &ifRefused);
    void onSaveAsResponse (int response, Gtk::FileChooserDialog *dlg,
                           sigc::slot<void ()> done, string ifRefused);

    /* Past the overwrite confirmation, which a GTK4 chooser does not do for
       us. One per path that writes to a file the user picked. */
    void saveAsConfirmed (string path, sigc::slot<void ()> done,
                          string ifRefused);
    void createFileAt (string path);

    /* What follows a save that reached a file: reparse, restore the
       selection, say what happened. One per route, because they say
       different things. */
    void finishSave (void);
    void finishSaveAs (void);

    bool reloadKeepingSelection (const NodeLayout::PosMap *carry = NULL);

    /* reload() after a structural edit, putting text_ back to `was' if the
       edit made something that will not parse. `keep' is false for an edit
       that chooses what is selected after it. */
    bool reloadAfter (const string &was, bool keep = true);

    /* A wire made or cut: `edit' spliced into text_ and the graph parsed
       again from it, every box staying where it was. False, with the status
       bar saying why, if the text would not take it. */
    bool rewire (const std::function<NodeEdit::Result (string &, string &)>
                     &edit,
                 const string &done);

    /* onConnect, saying whether the wire went in. */
    bool connectPorts (int fromBox, int fromPort, int toBox, int toPort);

    /* True if the file this was opened from can be written. A .dsp installed
       with the package is typically not, and that must not stop anyone
       editing it -- it only decides whether Save can put it back. */
    bool sourceWritable (void) const;

    /* The text every edit goes to before a save puts it back. Protected so
       scripts/editorcheck can drive the same save path the button does. */
    const string &text (void) const { return text_; }

    /* Every node name the file uses, so a new one can avoid them. */
    vector<string> takenNames (void) const;

    /* Pushes an edit into the running synth, if this window is attached to a
       channel playing this file. Returns what happened, for the status bar. */
    const char *applyControlLive (const string &name, double value);
    const char *applyValueLive (const string &node, const string &arg,
                                double value);

    /* True if channel_ is playing the file this window is showing. */
    bool attached (void) const;

    /* The window this has been packed into, for parenting a dialog on. NULL
       before it is realised, which every caller has to allow for. */
    Gtk::Window *topLevel (void);

    void setStatus (const string &text);

    /* The selection count, which the selection owns and clears again. Kept
       apart from setStatus so deselecting cannot wipe a real message. */
    void setSelectionStatus (const string &text);
    void clearSelectionStatus (void);
    void updateTitle (void);
    void updateDirty (void);

    /* ---- probes ----
     *
     * A probe is three things at once and this is what holds them together: a
     * panel on the canvas (a Box in graph_), a tap in the engine (a slot in
     * thSynth), and an instance of a visual module that turns the samples into
     * pixels. Only this class sees all three.
     *
     * Keyed by node and arg name rather than by box index or by slot, because
     * both of those are reassigned by things the user does -- a reload
     * renumbers the boxes, and disarming compacts nothing but does free a
     * slot. The names are what the .dsp says and the only thing that survives
     * a reparse. */
    struct Probe {
        string node;        /* the host node in the .dsp   */
        string arg;         /* the output port being read  */
        string visual;      /* the module's name           */

        thVisual *module;   /* borrowed from visuals_, never owned */
        void *inst;         /* the module's instance; ours to close */

        int slot;           /* thSynth's probe slot, or -1 if not armed
                               in the engine -- which is the ordinary state
                               for an editor that is not attached to a
                               channel. The panel still draws. */
    };

    /* Loads every module in <plugins>/visual once. Called from the
       constructor; the modules outlive every probe. */
    void scanVisuals (void);

    /* Arms `visual' on `node.arg': adds the panel, opens an instance, and asks
       the engine for a tap if there is a channel to tap. Returns false with a
       reason in the status bar. */
    bool armProbe (const string &node, const string &arg, const string &visual);

    /* Closes the instance and gives back the engine's slot, without touching
       probes_. What both disarm paths go through. */
    void releaseProbe (Probe &p);

    void disarmProbe (size_t index);
    void disarmAllProbes (void);

    /* Puts the panels back after the graph has been rebuilt, and re-asks the
       engine for taps. A reload renumbers every box and, if the patch was
       reloaded onto the channel, invalidates every tap -- so both have to be
       redone from the names, which is the whole reason Probe is keyed on
       them. */
    void reapplyProbes (void);

    /* Index into probes_ for the panel at box `box', or -1. The painter gets a
       box index and has to get back to the instance; going through the box's
       own node and arg names rather than caching indices is what makes it
       survive a reload. */
    int probeForBox (int box) const;

    void onContextRequested (int box, int port, double x, double y);
    void onWireSelected (int edge);
    void say (const string &text);
    void holdQuietly (const NodeCanvas::Held &kept);
    int quiet_ = 0;
    void onWireContext (int edge, double x, double y);
    void popMenu (Gtk::Widget *menu, double x, double y);
    string wireName (int edge) const;

    /* ---- the enlarged view ----
     *
     * A panel is 128 pixels wide because a node box is, and a spectrogram at
     * that size is a thumbnail. Double-clicking one opens a resizable window
     * drawing the SAME instance, larger.
     *
     * The same instance, emphatically, and not a second one opened on the same
     * point. Two instances would each need feeding and would then diverge --
     * different histories, different trigger points, a scope in the window
     * showing a different cycle from the scope on the canvas. One instance
     * drawn twice is both cheaper and the only version that can be trusted to
     * agree with the panel it came from. */
    struct Enlarged {
        string node, arg;       /* which probe, by the same key as everything */

        Gtk::Window *win;
        Gtk::DrawingArea *area;
    };

    void onProbeActivated (int box);

    /* Draws the probe on `node.arg' into an enlarged window's area.
     *
     * By name rather than by an index into enlarged_, so that closing one
     * window does not renumber the others' draw functions. An index would have
     * to be rebound across the whole list on every close, which is a loop that
     * exists only to keep a number correct -- and the name is what everything
     * else about a probe is keyed on anyway. */
    void paintEnlarged (const Cairo::RefPtr<Cairo::Context> &cr, int w, int h,
                        string node, string arg);

    /* Closes the windows whose probes have gone, and redraws the rest. Called
       from the frame tick, so a disarm or a reload cannot leave a window
       drawing an instance that has been closed. */
    void syncEnlarged (void);

    void closeAllEnlarged (void);

    std::vector<Enlarged> enlarged_;

    /* Drains every tap, feeds the modules, and redraws once. */
    bool onProbeTick (void);

    /* Runs the tick only while there is something to animate. */
    void updateProbeTick (void);

    void paintProbe (int box, const Cairo::RefPtr<Cairo::Context> &cr,
                     int w, int h);

    /* Protected rather than private, and grouped here rather than with the
       rest of the state, because scripts/editorcheck reaches them: a probe is
       three things at once and this class is the only place they meet, so the
       one thing worth testing about it cannot be tested from outside. A
       subclass is the access level that already means "and anything that is a
       NodeEditor", which the harness is. */

    /* The visual modules, loaded once and shared by every probe that names
       them. Owned here and destroyed last, after every instance is closed. */
    std::map<std::string, thVisual *> visuals_;

    std::vector<Probe> probes_;

    /* Where scanVisuals looked, so an empty menu can say so rather than
       leaving it to be guessed. */
    string visualRoot_;

    /* Read-only, for the same reason as above. */
    const NodeGraph &graph (void) const { return graph_; }

    /* The frame tick, connected only while at least one probe is armed. An
       editor with no probes should cost exactly what it did before them. */
    sigc::connection probeTick_;

    /* Scratch for the drain, sized once. Reused every frame so the tick does
       not allocate thirty times a second. */
    std::vector<float> probeDrain_;

    /* The right-click menu, kept alive between the click and the choice. A
       Gtk::Popover destroyed while it is up takes the pointer grab with it. */
    Gtk::Popover ctxPopover_;

    /* Writes where every box is, and the probes, into text_: what a drag,
       an arrange, a probe and a save change. */
    void writeLayout (void);

    /* Parses text_ again, every box but the strips put back where it was. */
    bool reparse (void);

    /* The graph as a list, under the canvas (refreshOutline): every box to
       choose, and the chosen one's wires to cut, make and watch, and the
       box to delete -- for a keyboard and a screen reader, which the canvas
       has no way in for. */
    Gtk::ToggleButton listBtn_;
    Gtk::Button undoBtn_;
    Gtk::Button redoBtn_;

    /* One gesture's step in the history. The outermost of these takes the
       state from before the gesture and, when it goes, records it if the
       text changed; one made inside it -- a probe moved to another visual
       is a disarm and an arm -- is part of the same step. */
    class Gesture {
    public:
        Gesture (NodeEditor &ed, const string &what,
                 const string &join = string());
        ~Gesture (void);

    private:
        NodeEditor &ed_;
        bool outer_;
        NodeHistory::Snapshot was_;
        string what_, join_;
    };

    friend class Gesture;
    Gtk::Paned graphSplit_{Gtk::Orientation::VERTICAL};   /* canvas | list */
    Gtk::ScrolledWindow outlineScroll_;
    Gtk::Box outline_{Gtk::Orientation::VERTICAL};
    Gtk::ListBox boxList_;
    Gtk::Box wiring_{Gtk::Orientation::VERTICAL};
    std::vector<int> listed_;           /* the box on each row */
    std::vector<std::string> listedRows_;   /* and what each one says */

    void refreshOutline (void);
    void showWiring (int box);

    /* The focus back on the chosen box's row, after an action has made
       the wiring again under it. */
    void outlineHome (void);

private:
    thSynth *synth_;
    thSynthTree *tree_;     /* owned by this window */

    NodeGraph graph_;
    string inside_;
    NodeGraph insideGraph_;

    /* Where this .dsp came from, and where Save writes it back to. Read on
       open and written on save; never edited in place. */
    string source_;

    /* The patch's text, which every edit goes to.
     *
     * A new node's ports exist only after a parse, so adding one means writing
     * it out and reparsing -- there is no way to show it otherwise. That used
     * to be done to the user's own file, which had two consequences: a .dsp
     * you cannot write could not be edited at all, and an add could not be
     * undone, because Revert reloads the file the add had already gone into.
     * Both were the same mistake, which was editing the original.
     *
     * So the original is read here on open and everything edits this. Save
     * writes it back; Revert reads the source again; and a read-only source
     * is just a source that Save has to send somewhere else. */
    string text_;

    /* An inline graph's text and where Save sends it; inlineSave_ is empty
       for a file. inlineName_ is the source_ they belong to, so opening
       anything else leaves inline mode and Revert, which reopens source_,
       does not. */
    string inlineName_;
    string inlineBody_;
    InlineSave inlineSave_;

    int channel_;           /* channel this file is loaded on, or -1 */

    /* The text as the source has it: read on open, written on save. */
    string saved_;

    /* True while the status bar is showing the selection count rather than
       something that happened. */
    bool selStatus_;

    /* The steps Undo and Redo go through, and how many Gestures are open
       now. */
    NodeHistory history_;
    int gestures_;

    /* text_ and where every box is. */
    NodeHistory::Snapshot snapshot (void) const;

    /* Where every box was when the last gesture, open, save or restore
       finished. A drag is told of only once the box has moved, so this --
       not where the boxes are when its Gesture is made -- is where they
       were before it. */
    NodeLayout::PosMap settled_;
    void settle (void) { settled_ = snapshot().positions; }

    /* Shows `s': its text parsed, its boxes where it says, the probes its
       text has, and the running synth told what changed. False, with
       nothing changed, if the text will not parse. */
    bool restore (const NodeHistory::Snapshot &s, const string &done);

    /* Tells the running synth every control and value that differs between
       `before' and the graph now; how many, and whether that was all. */
    int putBackLive (const NodeGraph &before, bool &complete);

    /* Tells it every control and value the graph has, differing or not:
       what Revert needs, when what was pushed live since the file was read
       may have been on a node deleted since. */
    void putBackAll (void);


    /* Each control's value as text_ has it, by chanarg name: where a slider
       goes back to when the text will not take what it was moved to. */
    std::map<std::string, double> ctlText_;


    /* Nodes added and removed. Adding a node means asking the plugin what
       ports it has, which means loading it, which is exactly what reparsing
       the file does anyway -- and a half-added node that exists on the
       canvas but not in the text is a state with no honest way to draw it.
       So the text is the record, and Revert is what undoes it. */
    Gtk::Button newBtn_;
    Gtk::Button deleteBtn_;
    Gtk::MenuButton fileBtn_;
    Gtk::Popover filePopover_;

    void nameDelete (const string &what);

    Gtk::Label titleLbl_;   /* what the window title used to say */
    Gtk::Box toolbar_{Gtk::Orientation::HORIZONTAL};

    /* The toolbar scrolls sideways rather than setting the editor's
       minimum width: the editor is a pane as narrow as somebody drags it,
       and the buttons are the one row that cannot wrap. */
    Gtk::ScrolledWindow toolbarScroll_;
    Gtk::Paned outer_{Gtk::Orientation::HORIZONTAL};  /* palette | the rest   */
    Gtk::Paned split_{Gtk::Orientation::HORIZONTAL};  /* canvas  | parameters */
    Gtk::Box canvasBox_{Gtk::Orientation::VERTICAL};
    Gtk::Box pathBar_{Gtk::Orientation::HORIZONTAL};
    Gtk::ScrolledWindow scroller_;
    NodeCanvasWidget canvas_;

    /* The parameter panel scrolls, and the pane holds the scroller rather
       than the panel: a node with fifteen parameters in a one-column pane is
       taller than a short window, and what is past the bottom is otherwise
       unreachable. NodeParams carried its own; PanelView is a plain box and
       draws what it is given, so the scrolling belongs to whoever puts it on
       a screen. */
    Gtk::ScrolledWindow paramScroll_;
    NodeParamsView params_;
    NodePalette palette_;
    Gtk::Label status_;

    Gtk::Button arrangeBtn_;
    Gtk::Button saveBtn_;
    Gtk::Button saveAsBtn_;
    Gtk::Button revertBtn_;
    Gtk::Button zoomInBtn_;
    Gtk::Button zoomOutBtn_;
    Gtk::Button zoomResetBtn_;
    Gtk::Button zoomFitBtn_;

    /* Both panels are worth having and neither is worth having all the time:
       the palette matters while you are building and not while you are
       reading, and the parameter panel is the other way round. Collapsed,
       their space goes to the canvas, which is the thing that always wants
       more of it. */
    Gtk::ToggleButton paletteBtn_;
    Gtk::ToggleButton paramsBtn_;

    /* Widths to come back to, remembered as each panel is collapsed. */
    int paletteWidth_;
    int paramsWidth_;

    /* A width the parameter panel is owed, applied on the next allocation.
     *
     * Nothing can ask for a width directly, because the position that
     * expresses one is measured against the paned's own width and that is
     * stale for as long as a resize is outstanding -- which it always is at
     * the moment a panel is shown or hidden. So the request is recorded and
     * onSplitAllocate spends it, where the width is known to be current.
     *
     * -1 means "whatever it asks for", which is what it starts with; 0 means
     * nothing is owed. */
    int pendingParams_;
};

#endif /* NODE_EDITOR_H */
