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
 * composercheck -- can you press the buttons?
 *
 * gencheck covers the loader, the scheduler, the editor's splices and
 * the replay contract, and covers them well. What it cannot cover is the
 * window, because the window is widgets: gencheck links the composer
 * host and no toolkit at all.
 *
 * That gap had a crash in it. `rebuildEditor' nulls the pointers to the
 * widgets it is about to destroy, and someone had added one that lived in
 * the *transport*, which rebuildEditor never touches. So opening the Edit
 * panel left a live, still-connected button behind a null pointer, and
 * the next click on it went into a null dereference. Every part of that
 * is ordinary; what made it survive is that nothing ever pressed the
 * buttons.
 *
 * So this presses them. Build the composer, bring its settings into view
 * and out again, pump the main loop between each so the handlers
 * actually run. It asserts almost nothing about what the
 * widgets *say* -- that is what a screenshot would be for. What it
 * asserts is that the program is still alive afterwards, which for this
 * class of bug is the whole of the question.
 *
 * NEEDS A DISPLAY, like editorcheck and for the same reason. It skips
 * itself loudly without one.
 *
 *   xvfb-run -a ./build/scripts/composercheck -p build/plugins/ \
 *       gen/airports.gen
 */

#include "config.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>

#include <gtkmm.h>

#include "think.h"

#include "thUtil.h"

#include "thcPlugin.h"
#include "thcScheduler.h"
#include "gthPatchfile.h"
#include "gthSignal.h"
#include "gui/ComposerCanvasWidget.h"
#include "gui/Composer.h"
#include "thcGenFile.h"
#include "gthMidiOut.h"
#include "thcMidiFile.h"
#include "gui/ItemBrowser.h"
#include "gui/PianoRoll.h"
#include "gui/RingsView.h"

/* The five application-wide signals gthSignal.h declares, defined here
 * because main.cpp defines them there and this harness is not main.cpp.
 * Empty and never emitted: what is under test is the window's own
 * wiring. */
sigNoteOn    m_sigNoteOn;
sigNoteOff   m_sigNoteOff;
sigNoteClear m_sigNoteClear;
sigNoteOn    m_sigKbdNoteOn;
sigNoteOff   m_sigKbdNoteOff;

/* A subclass, for the same reason editorcheck has one: which widgets the
 * composer keeps are its own business, and there is no call to widen them
 * for a test. `protected' is the access level that means "and for
 * anything that is a Composer", which this is.
 *
 * And a window around it, standing in for the main window's panes: the
 * canvas, the roll, the settings and the selection stacked, with the
 * transport over them and the composer's actions on the window. Started
 * as it is built, as the main window starts it when one of its panes is
 * first looked at, and with the canvas counted as in view. */
class TestComposer : public Composer {
public:
    TestComposer (thSynth *synth, bool startNow = true) : Composer(synth)
    {
        Gtk::Box *box = Gtk::manage(new Gtk::Box(Gtk::Orientation::VERTICAL));

        box->append(transport());
        box->append(status());
        canvasView().set_vexpand(true);
        box->append(canvasView());
        box->append(rollView());
        box->append(settingsView());
        box->append(selectionView());
        box->append(sessionView());

        host_ = new Gtk::Window;
        host_->set_default_size(1060, 640);
        host_->set_child(*box);
        host_->insert_action_group("composer", actions());

        signal_show_selection().connect([this] { selectionShown_++; });

        setCanvasShown(true);

        if (startNow)
            start();
    }

    /* The window first: it lets go of the widgets that are the
       composer's, and the composer goes after. */
    ~TestComposer (void)
    {
        delete host_;
    }

    void set_visible (bool on) { host_->set_visible(on); }

    void activate_action (const Glib::ustring &name)
    {
        host_->activate_action(name);
    }

    Gtk::Window *host_;

    /* What an edit's warning asked, and the answer it gets. */
    std::string editAsked_;
    bool editAnswer_ = false;
    sigc::slot<void ()> editHeld_;

    void askEdit (const std::string &what, sigc::slot<void ()> edit) override
    {
        editAsked_ = what;

        editHeld_ = edit;

        if (editAnswer_)
            edit();
    }

    /* How many times the Selection pane has been asked for. */
    int selectionShown_ = 0;

    using Composer::canvas_;
    using Composer::canvasScroll_;
    using Composer::doc_;
    using Composer::paramPop_;
    using Composer::structuralReload;
    using Composer::reloadPending_;
    using Composer::scheduleReload;
    using Composer::workPath_;
    using Composer::status_;
    using Composer::acts_;
    using Composer::saveAct_;
    using Composer::roll_;
    using Composer::rings_;
    using Composer::sched_;
    using Composer::selBox_;
    using Composer::growthViews_;
    using Composer::evolve_;
    using Composer::editorBox_;
    using Composer::seq_;
    using Composer::dirty_;
    using Composer::genPath_;
    using Composer::exportMidi;
    using Composer::exportOptions;
};

/* Same arrangement, for the browser dialog: what it keeps is its own
 * business, and a test is a subclass rather than a wider header. */
class TestBrowser : public ItemBrowser {
public:
    TestBrowser (Gtk::Window &parent, const Provider &provider,
                 const std::string &current)
        : ItemBrowser(parent, "browsercheck", provider, "", current) { }

    using ItemBrowser::filter_;
    using ItemBrowser::openBtn_;
    using ItemBrowser::treeModel_;
    using ItemBrowser::selection_;
    using ItemBrowser::selectedFile;
};

static int checks = 0;
static int failures = 0;

static void
ok (const char *what)
{
    printf("ok    %s\n", what);
    checks++;
}

static void
fail (const char *what)
{
    printf("FAIL  %s\n", what);
    checks++;
    failures++;
}

/* Let the toolkit act on what was just asked of it.
 *
 * A toggle's handler runs from the main loop, not from set_active(), so
 * a test that set three things and then looked would be looking at a
 * window that had not caught up. Bounded rather than "until idle":
 * a window with a running frame clock in it never is. */
static void
pump (int rounds)
{
    Glib::RefPtr<Glib::MainContext> ctx = Glib::MainContext::get_default();

    for (int i = 0; i < rounds; i++)
        while (ctx->pending())
            ctx->iteration(false);
}

static std::string
readFile (const std::string &path)
{
    std::ifstream in(path.c_str(), std::ios::binary);

    if (!in)
        return std::string();

    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

/* Every widget of one kind under `w', in the order they are laid out.
 *
 * The params popover is a StageParamsView now -- a PanelView over
 * src/StagePanel.cpp -- and which widget a row is drawn as is the view's
 * business, so this asks the tree rather than the class. Re-collected after
 * every edit, because an edit re-describes the panel and the widgets that
 * reported it are gone by the time it returns. */
template <class T>
static void collect (Gtk::Widget *w, std::vector<T *> &out)
{
    if (w == NULL)
        return;

    T *found = dynamic_cast<T *>(w);

    if (found != NULL)
        out.push_back(found);

    for (Gtk::Widget *c = w->get_first_child(); c != NULL;
         c = c->get_next_sibling())
        collect(c, out);
}

/* The work copy, as text: what a splice is asserted against. */
static std::string readAll (const std::string &path)
{
    std::ifstream in(path.c_str());

    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

/* Put a piece where the window will look for it.
 *
 * THINK_GEN_PATH names a *directory* -- findDataFile joins it with the
 * file name it is after -- and this harness used to set it to a file.
 * The join therefore never matched, the search fell through to the
 * cwd-relative "gen/airports.gen", and what got loaded depended on where
 * the harness was run from: from the source tree, the real piece; under
 * ctest, which runs in the build tree, nothing at all. Every check here
 * that did not look at the piece passed either way, which is why it
 * survived four rounds of additions -- and the refused-piece section,
 * whose entire subject is a bad file, was looking at a blank window.
 *
 * So: a scratch directory with the piece in it under the name the window
 * asks for, which is what the variable was always for. Returns the
 * directory, for the caller to remove. */
static std::string
stagePiece (const std::string &content)
{
    if (content.empty())
        return "";

    std::string dir = thUtil::tempFile("composercheck-gen-");

    if (dir.empty())
        return "";

    /* tempFile makes a file; what is wanted is a directory of that name,
       so the name is claimed and then re-used. */
    std::error_code ec;

    std::filesystem::remove(dir, ec);

    if (!std::filesystem::create_directory(dir, ec) || ec)
        return "";

    std::ofstream out((dir + "/airports.gen").c_str(), std::ios::trunc);

    out << content;
    out.close();

    if (!out)
    {
        /* The directory exists whether or not the piece got into it, and
           a harness that leaves one behind per failed run is a harness
           that fills /tmp on a machine where something is already
           wrong. */
        std::filesystem::remove_all(dir, ec);
        return "";
    }

    Glib::setenv("THINK_GEN_PATH", dir);

    return dir;
}

static int
run (const std::string &pluginPath, const char *genFile)
{
    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    /* The window opens whatever piece it finds under THINK_GEN_PATH,
       which is how the ctest entry points it at the shipped piece
       without this having to know where a source tree is.
     *
       Glib::setenv, not setenv: the POSIX one does not exist on MinGW's
       UCRT, and glibmm is a hard dependency of this harness anyway.
       pathcheck spells the same thing with an `#ifdef _WIN32' and
       _putenv_s because it deliberately links nothing but libthink and
       cannot assume glibmm -- so the rule for the tree is glibmm where
       it is already linked, and the ifdef only where it is not. */
    std::string staged;

    if (genFile != NULL)
    {
        staged = stagePiece(readFile(genFile));

        if (staged.empty())
        {
            fail("could not stage the piece under test");
            return failures;
        }
    }

    /* Before start(): no scheduler ticking for a piece nobody opened, and
       nothing to save. */
    {
        TestComposer *idle = new TestComposer(&synth, false);

        pump(2);

        if (idle->sched_ != NULL || idle->started())
            fail("the composer started a scheduler before it was started");
        else if (idle->saveAct_->get_enabled())
            fail("Save was offered before there was a piece");
        else
            ok("a composer not yet started has no scheduler and nothing "
               "to save");

        delete idle;
        pump(2);
    }

    TestComposer *win = new TestComposer(&synth);

    win->set_visible(true);
    pump(4);

    ok("the composer window builds and shows");

    /* With the piece in it.
     *
       This is the check whose absence let the THINK_GEN_PATH bug live:
       everything below asks about widgets, and widgets come up whether
       or not there is a piece behind them, so a window showing nothing
       passed the lot. Anything that reads the piece has to say so
       first. */
    if (win->doc_.chains.empty())
    {
        fail("the piece under test did not load");
        delete win;
        return failures;
    }

    ok("...with the piece in it");

    /* And with its instrument on a channel.
     *
     * A piece carries the instrument it is played on now, and bringing
     * one up is the half of that the scheduler deliberately does not do
     * itself: it goes through gthPatchManager, so an instrument is also
     * a patch tab with a filename on it. Nothing else in this file
     * would notice if that hook stopped being installed -- the piece
     * would load, the canvas would draw it, and every sink would
     * deliver into a channel with nothing on it. */
    if (win->sched_->instruments().empty())
        fail("the piece under test carries no instrument to check");
    else
    {
        const thcInstrument &inst = win->sched_->instruments()[0];

        if (gthPatchManager::instance()->getPatch(inst.channel) == NULL)
            fail("the instrument never reached the patch manager");
        else if (synth.getChanArg(inst.channel, "fmin") == NULL)
            fail("the instrument's graph never reached its channel");
        else
            ok("...and its instrument loaded onto a channel");
    }

    /* Save, before anything has been done to the piece. Asked here
       rather than next to the other menu checks because by then the
       knob section has already dirtied the file, and "it is enabled"
       would have been true either way. */
    if (!win->saveAct_)
        fail("there is no save action to ask about");
    else if (win->saveAct_->get_enabled())
        fail("Save was offered on a piece nobody had edited");
    else
        ok("Save starts greyed out");

    /* The piece's settings and the selection coming into view and going
       out of it, which is what builds and clears them and nulls the
       pointers. Twice, because the second build is the one that runs
       after rebuildEditor has already cleared everything once. */
    for (int round = 0; round < 2; round++)
    {
        win->setEditing(true);
        pump(4);
        win->setEditing(false);
        pump(4);
    }

    ok("the edit panel opens and closes twice");

    /* Its width: a knob is a block of rows rather than one wide row, so
       the settings fit a pane beside the canvas without scrolling
       sideways. One row of all five was some 640 pixels. */
    {
        win->setEditing(true);
        pump(4);

        int min = 0, nat = 0, a = 0, b = 0;

        win->editorBox_.measure(Gtk::Orientation::HORIZONTAL, -1,
                                min, nat, a, b);

        if (win->doc_.knobs.empty())
            fail("the piece under test has a knob to lay out");
        else if (min <= 0 || min > 440)
            fail("the piece's settings fit a pane 440 pixels wide");
        else
            ok("the piece's settings fit a pane 440 pixels wide");

        win->setEditing(false);
        pump(4);
    }

    /* The zoom the canvas inherited from GraphCanvas. What is asserted
       is the arithmetic, not the picture: a zoom that clamps, a fit that
       never magnifies, and a canvas that still answers gestures
       afterwards -- the last one because every handler now converts
       widget pixels to laid-out coordinates on the way in, and a missed
       conversion is a click that lands somewhere else. */
    {
        const double before = win->canvas_->zoom();

        win->canvas_->setZoom(100.0);
        pump(2);

        if (win->canvas_->zoom() > 3.001)
            fail("the zoom did not clamp at the top");

        win->canvas_->setZoom(0.0001);
        pump(2);

        if (win->canvas_->zoom() < 0.249)
            fail("the zoom did not clamp at the bottom");

        win->canvas_->zoomToFit();
        pump(2);

        if (win->canvas_->zoom() > 1.001)
            fail("zoomToFit magnified a drawing that already fitted");

        win->canvas_->setZoom(before);
        pump(2);

        ok("the canvas zooms, and clamps at both ends");
    }

    /* The enlarged view, which is a canvas mode and therefore a place
       to get stuck. Entered, left by Escape, entered again, left by a
       click on the surround -- a mode with one way in and no way out is
       the failure this is here for, not anything about how it looks. */
    {
        ComposerCanvas::Selection sel;

        sel.kind = ComposerCanvas::Selection::STAGE;
        sel.chain = 0;
        sel.index = 0;

        win->canvas_->setEnlarged(sel);
        pump(4);

        if (win->canvas_->enlarged().kind ==
            ComposerCanvas::Selection::NONE)
            fail("a stage did not fill the canvas when asked to");
        else
            ok("a stage fills the canvas when asked to");

        /* And it follows the view rather than the drawing.
         *
           The canvas is sized to the whole piece and lives in a
           scroller, so its own width and height are the size of
           everything -- eight chains tall for an eight-chain piece.
           Laying the enlarged stage out in *that* puts it at the top of
           the content: fine while scrolled to the origin, and gone the
           moment anybody scrolls, with a plugin handed a rectangle far
           bigger than anything on screen. So: scroll, and check the
           picture came along. */
        {
            double ex, ey, ew, eh;

            Glib::RefPtr<Gtk::Adjustment> va =
                win->canvasScroll_.get_vadjustment();

            /* Skipped rather than failed with no piece loaded, which
               is this harness's own state until the next commit fixes
               it: THINK_GEN_PATH is being pointed at a file when
               findDataFile wants a directory, so under ctest there is
               nothing on the canvas to enlarge and nothing to scroll.
               This check therefore says "skip" here and does its job
               from the next commit onward -- which is where it was
               verified by breaking enlargedRect. */
            if (!win->canvas_->enlargedArea(ex, ey, ew, eh) ||
                !va || va->get_upper() - va->get_page_size() < 60)
                printf("skip  nothing large enough here to scroll (area=%d up=%g page=%g)\n", (int)win->canvas_->enlargedArea(ex, ey, ew, eh), va?va->get_upper():-1.0, va?va->get_page_size():-1.0);
            else
            {
                const double was = ey;

                va->set_value(va->get_value() + 60);
                pump(4);

                if (!win->canvas_->enlargedArea(ex, ey, ew, eh))
                    fail("the enlarged stage lost its rectangle");
                else if (ey <= was + 1)
                    fail("the enlarged stage stayed behind when the "
                         "canvas scrolled");
                else
                    ok("the enlarged stage follows the view");

                va->set_value(0);
                pump(4);
            }
        }

        win->canvas_->setEnlarged(ComposerCanvas::Selection());
        pump(4);

        if (win->canvas_->enlarged().kind !=
            ComposerCanvas::Selection::NONE)
            fail("the enlarged view would not go away");
        else
            ok("the enlarged view can be left again");
    }

    /* A chain's M and S, pressed at half zoom for the reason the params
       handle below is: a missed conversion lands on another box. The
       buttons set the live flags and leave the selection alone, and a
       structural reload of the same piece keeps them. */
    if (win->sched_->chainCount() >= 2)
    {
        double mx, my, sx, sy;

        win->canvas_->setZoom(0.5);
        pump(2);

        const ComposerCanvas::Selection was = win->canvas_->selection();

        if (!win->canvas_->chainChip(0, 0, mx, my) ||
            !win->canvas_->chainChip(0, 1, sx, sy))
            fail("the first chain has no mute or solo button");
        else
        {
            win->canvas_->pressAt(mx, my, 1, 1);
            pump(2);

            if (win->sched_->chain(0)->muted &&
                !win->sched_->chain(1)->muted)
                ok("a chain's M mutes that chain");
            else
                fail("a chain's M mutes that chain");

            if (win->canvas_->selection() == was)
                ok("...and leaves the selection where it was");
            else
                fail("...and leaves the selection where it was");

            win->canvas_->pressAt(mx, my, 1, 1);
            pump(2);

            if (!win->sched_->chain(0)->muted)
                ok("...and a second press unmutes it");
            else
                fail("...and a second press unmutes it");

            win->canvas_->pressAt(sx, sy, 1, 1);
            pump(2);

            if (win->sched_->chain(0)->soloed &&
                win->sched_->audible(*win->sched_->chain(0)) &&
                !win->sched_->audible(*win->sched_->chain(1)))
                ok("a chain's S silences every other chain");
            else
                fail("a chain's S silences every other chain");

            win->structuralReload();
            pump(6);

            if (win->sched_->chainCount() >= 2 &&
                win->sched_->chain(0)->soloed &&
                !win->sched_->audible(*win->sched_->chain(1)))
                ok("...and the solo survives a reload of the same piece");
            else
                fail("...and the solo survives a reload of the same piece");

            if (win->canvas_->chainChip(0, 1, sx, sy))
                win->canvas_->pressAt(sx, sy, 1, 1);

            pump(2);

            if (win->sched_->chainCount() >= 2 &&
                !win->sched_->chain(0)->soloed &&
                win->sched_->audible(*win->sched_->chain(1)))
                ok("...and pressing it again brings the others back");
            else
                fail("...and pressing it again brings the others back");

            /* The enlarged view hides the rows, and the buttons with
               them: a press where one was is not a mute. */
            ComposerCanvas::Selection big;

            big.kind = ComposerCanvas::Selection::STAGE;
            big.chain = 0;
            big.index = 0;
            win->canvas_->setEnlarged(big);
            pump(2);

            if (win->canvas_->enlarged().kind ==
                ComposerCanvas::Selection::NONE)
                fail("the first stage would not enlarge");
            else if (win->canvas_->chainChip(0, 0, mx, my))
            {
                win->canvas_->pressAt(mx, my, 1, 1);
                pump(2);

                if (!win->sched_->chain(0)->muted)
                    ok("a press where M was, in the enlarged view, is "
                       "not a mute");
                else
                {
                    fail("a press where M was, in the enlarged view, is "
                         "not a mute");
                    win->sched_->setMuted(0, false);
                }

                win->canvas_->setEnlarged(ComposerCanvas::Selection());
                pump(2);
            }
        }
    }
    else
        fail("the piece here has fewer than two chains to mute between");

    /* A chain's disclosure triangle collapses it to a short row and back,
       and a reload of the same piece keeps it collapsed. */
    {
        double dx, dy;
        CanvasRect open, small;

        win->canvas_->setZoom(0.5);
        pump(2);

        if (!win->canvas_->discloseAt(0, dx, dy) ||
            !win->canvas_->stageRect(0, 0, open))
            fail("the first chain has no disclosure triangle");
        else
        {
            win->canvas_->pressAt(dx, dy, 1, 1);
            pump(2);

            if (win->canvas_->chainCollapsed(0) &&
                win->canvas_->stageRect(0, 0, small) && small.h < open.h)
                ok("a chain's triangle collapses it to a short row");
            else
                fail("a chain's triangle collapses it to a short row");

            /* M sits beside the name on a collapsed row. */
            double mx, my;

            if (win->canvas_->chainChip(0, 0, mx, my))
            {
                win->canvas_->pressAt(mx, my, 1, 1);
                pump(2);

                const bool muted = win->sched_->chain(0)->muted;

                win->canvas_->pressAt(mx, my, 1, 1);
                pump(2);

                if (muted && !win->sched_->chain(0)->muted)
                    ok("...where M still mutes and unmutes the chain");
                else
                    fail("...where M still mutes and unmutes the chain");
            }

            win->structuralReload();
            pump(6);

            if (win->canvas_->chainCollapsed(0))
                ok("...which a reload of the same piece keeps");
            else
                fail("...which a reload of the same piece keeps");

            if (win->canvas_->discloseAt(0, dx, dy))
                win->canvas_->pressAt(dx, dy, 1, 1);

            pump(2);

            if (!win->canvas_->chainCollapsed(0) &&
                win->canvas_->stageRect(0, 0, small) &&
                std::abs(small.h - open.h) <= 1)
                ok("...and the triangle opens it again");
            else
                fail("...and the triangle opens it again");

            win->acts_->activate_action("collapse-chains");
            pump(2);

            bool all = true;

            for (size_t ci = 0; ci < win->doc_.chains.size(); ci++)
                all = all && win->canvas_->chainCollapsed(ci);

            win->acts_->activate_action("expand-chains");
            pump(2);

            if (all && !win->canvas_->chainCollapsed(0))
                ok("Collapse Chains and Expand Chains do every chain");
            else
                fail("Collapse Chains and Expand Chains do every chain");
        }
    }

    /* F on a chain that has not played is refused, and says so, rather
       than writing an empty grid. */
    {
        double fx, fy;
        const size_t chains = win->doc_.chains.size();

        win->sched_->reset();
        pump(2);

        if (!win->canvas_->chainChip(0, 2, fx, fy))
            fail("the first chain has no F");
        else
        {
            win->canvas_->pressAt(fx, fy, 1, 1);
            pump(6);

            if (win->doc_.chains.size() == chains &&
                win->status_->get_text().find("has not played") !=
                    Glib::ustring::npos)
                ok("F on a chain that has not played says so and adds "
                   "nothing");
            else
                fail(("F on a chain that has not played says so and adds "
                       "nothing: " +
                       std::string(win->status_->get_text())).c_str());
        }
    }

    /* A probe: pressing the arrow out of a stage puts one on it, pressing
       it again takes it off, and Escape does too. */
    {
        double px, py;

        if (!win->canvas_->probeArrow(0, 0, px, py))
            fail("the first stage has no arrow out of it");
        else
        {
            win->canvas_->pressAt(px, py, 1, 1);
            pump(2);

            const ComposerCanvas::Selection on = win->canvas_->probe();

            win->canvas_->pressAt(px, py, 1, 1);
            pump(2);

            const bool offAgain = win->canvas_->probe().kind ==
                                  ComposerCanvas::Selection::NONE;

            win->canvas_->pressAt(px, py, 1, 1);
            win->canvas_->keyPressed(CanvasContent::KEY_ESCAPE);
            pump(2);

            if (on.kind == ComposerCanvas::Selection::STAGE &&
                on.chain == 0 && on.index == 0 && offAgain &&
                win->canvas_->probe().kind == ComposerCanvas::Selection::NONE)
                ok("an arrow's probe goes on and off with a press, and off "
                   "with Escape");
            else
                fail("an arrow's probe goes on and off with a press, and off "
                     "with Escape");
        }
    }

    /* Color Notes by Chain: the roll by chain, and the canvas's chain
       names striped to match, together and back. */
    {
        win->acts_->activate_action("roll-by-chain");
        pump(2);

        if (win->roll_ != NULL && win->roll_->colorByChain() &&
            win->canvas_->chainHues())
            ok("Color Notes by Chain colors the roll and stripes the "
               "canvas");
        else
            fail("Color Notes by Chain colors the roll and stripes the "
                 "canvas");

        win->acts_->activate_action("roll-by-chain");
        pump(2);

        if (win->roll_ != NULL && !win->roll_->colorByChain() &&
            !win->canvas_->chainHues())
            ok("...and turns both off again");
        else
            fail("...and turns both off again");
    }

    /* The params handle on a stage box, pressed rather than read.
     *
       This is the section the coordinate conversions were missing. Every
       gesture handler divides widget pixels by the zoom on the way in,
       and a handler that forgot would still look right at 1:1 -- which
       is the zoom a person opens the window at and the zoom a reviewer
       reads the code at. So the whole section runs at 0.5, where a
       missed division is off by a factor of two and lands on a different
       box or misses every box there is.

       What is asserted is that pressing the handle brings up the params
       and selects the stage, that the box does not change size doing it
       -- the first version of this grew the box in place, and a chain of
       grown boxes is what made a popover the answer -- and that the
       popover goes away again. */
    {
        double hx, hy;
        CanvasRect before, after;

        win->canvas_->setZoom(0.5);
        pump(2);

        /* The zoom each rectangle was measured at, because stageRect
           answers in shell pixels and the two readings below straddle a
           pump.
         *
           A canvas asked to fit before its widget had a size defers the
           fit to the next allocation (CanvasContent::zoomToFit), and
           whether that allocation lands inside the pump above or the one
           after the press is the main loop's business, not this test's.
           It landed between the two readings about one run in eight, and
           the box that had not changed at all was reported as having
           changed size. Dividing each reading by the zoom it was taken at
           asks the question this check means: the box, in the coordinates
           it is laid out in. */
        const double zoomBefore = win->canvas_->zoom();

        if (win->paramPop_ != NULL)
            fail("a params popover was up before anything was pressed");

        if (!win->canvas_->stageRect(0, 0, before) ||
            !win->canvas_->paramsHandle(0, 0, hx, hy))
            fail("the first stage has no params handle");
        else
        {
            win->canvas_->pressAt(hx, hy, 1, 1);
            pump(4);

            if (win->paramPop_ == NULL)
                fail("pressing the params handle brought up nothing");
            else if (!win->paramPop_->get_visible())
                fail("the params popover was built but never shown");
            else
                ok("a stage's params come up on its handle");

            const ComposerCanvas::Selection &sel =
                win->canvas_->selection();

            if (sel.kind != ComposerCanvas::Selection::STAGE ||
                sel.chain != 0 || sel.index != 0)
                fail("opening a stage's params did not select the stage");
            else
                ok("...and the panel is looking at the same stage");

            const double zoomAfter = win->canvas_->zoom();

            if (!win->canvas_->stageRect(0, 0, after))
                fail("the stage box went missing");
            /* Two content units of slack, because each reading is a whole
               number of shell pixels and dividing by a zoom of a half
               turns half a pixel of rounding into one unit at each end.
               The growth this is here to catch was the box getting a
               column of parameter rows taller, which is tens. */
            else if (fabs(after.w / zoomAfter - before.w / zoomBefore) > 2.0 ||
                     fabs(after.h / zoomAfter - before.h / zoomBefore) > 2.0)
            {
                char said[160];

                snprintf(said, sizeof(said),
                         "the stage box changed size to show its params: "
                         "%dx%d at zoom %.3f became %dx%d at %.3f",
                         before.w, before.h, zoomBefore,
                         after.w, after.h, zoomAfter);
                fail(said);
            }
            else
                ok("...without the box changing size");

            /* The rows are controls, and pressing one reaches the file.
             *
               This is the half of a parameter panel no headless harness
               can ask about. What the rows *say* -- which unit a duration
               was written in, which knobs a value may be read through,
               what a typed note set is allowed to be -- is
               scripts/panelcheck's, and it says it with no toolkit
               anywhere. What is left here is that a thPanel became real
               widgets and that moving one splices the piece.

               Everything is re-collected between edits: an edit
               re-describes the panel, so the widget that reported it has
               been destroyed by the time set_value returns. */
            if (win->paramPop_ != NULL)
            {
                std::vector<Gtk::SpinButton *> spins;
                std::vector<Gtk::DropDown *> menus;

                collect(win->paramPop_, spins);
                collect(win->paramPop_, menus);

                if (spins.empty())
                    fail("the params popover has nothing to type into");
                else
                {
                    const std::string before = readAll(win->workPath_);
                    const double want = spins[0]->get_value() + 1.0;

                    spins[0]->set_value(want);
                    pump(4);

                    if (readAll(win->workPath_) == before)
                        fail("typing a number into the popover changed "
                             "nothing in the piece");
                    else
                        ok("...and typing in one splices the piece");
                }

                /* A menu beside a value rather than being one: the unit a
                   duration is written in, or the knob it is read through.
                   Either is an edit of the same line, and neither existed
                   as a rule anything but the window could see before. */
                menus.clear();
                collect(win->paramPop_, menus);

                if (menus.empty())
                    fail("the params popover offers no unit or binding");
                else
                {
                    const std::string before = readAll(win->workPath_);
                    const guint was = menus[0]->get_selected();

                    menus[0]->set_selected(was == 0 ? 1 : 0);
                    pump(4);

                    if (readAll(win->workPath_) == before)
                        fail("picking from a row's menu changed nothing "
                             "in the piece");
                    else
                        ok("...and a row's menu is an edit of the same "
                           "line");
                }
            }

            /* And it puts itself away, so the popover is not a mode
               either. Guarded, because the branch above can have found
               nothing to put away -- a harness that segfaults instead of
               failing tells you something is wrong and nothing about
               what, which is the one thing a check must not do. */
            if (win->paramPop_ != NULL)
                win->paramPop_->popdown();

            pump(4);

            if (win->paramPop_ != NULL && win->paramPop_->get_visible())
                fail("the params popover would not go away");
            else
                ok("the params popover closes again");
        }

        win->canvas_->setZoom(1.0);
        pump(2);
    }

    /* The knob nodes: a control and a source, both on the canvas.
     *
       Still at zoom 0.5, and for the same reason -- a knob node's track
       and its port are two small targets a few pixels apart, and a
       handler that forgot to convert would hit the wrong one or neither.

       airports is the piece for this too: one knob, @density, bound into
       every one of its seven chains, which is the case the wire drawing
       exists to survive. */
    {
        double x0, x1, ky, px, py;

        win->canvas_->setZoom(0.5);
        pump(2);

        if (!win->canvas_->knobTrack("density", x0, x1, ky) ||
            !win->canvas_->knobPort("density", px, py))
            fail("@density has no node on the canvas");
        else
        {
            thArg *arg = win->sched_->knob("density");

            if (arg == NULL)
                fail("the piece has no live @density to drive");
            else
            {
                const std::string before = readFile(win->workPath_);
                const double was = (*arg)[0];

                /* Left end, then right end: whichever the knob started
                   at, one of the two is a change, and the far end is
                   its declared maximum. */
                const double toX = was > (arg->min() + arg->max()) / 2
                    ? x0 : x1;

                win->canvas_->pressAt((x0 + x1) / 2, ky, 1, 1);
                pump(1);
                win->canvas_->motionTo(toX, ky);
                pump(1);
                win->canvas_->releaseAt(toX, ky, 1);
                pump(4);

                if ((*arg)[0] == was)
                    fail("dragging the knob node changed nothing");
                else
                    ok("a knob node drives the live piece");

                if (readFile(win->workPath_) == before)
                    fail("the knob drag never reached the file");
                else
                    ok("...and the working copy remembers where it ended");
            }

            /* A wire, pulled from the port onto a stage box. What is
               asserted is that the drop asks -- the canvas deliberately
               does not choose a param for you, because a stage with six
               of them is six honest answers. */
            CanvasRect at;

            if (!win->canvas_->stageRect(0, 0, at))
                fail("the first stage has no box to drop a wire on");
            else
            {
                const double dx = at.x + at.w / 2;
                const double dy = at.y + at.h / 2;

                win->canvas_->pressAt(px, py, 1, 1);
                pump(1);
                win->canvas_->motionTo(dx, dy);
                pump(1);
                win->canvas_->releaseAt(dx, dy, 1);
                pump(4);

                if (win->paramPop_ == NULL ||
                    !win->paramPop_->get_visible())
                    fail("dropping a wire on a stage asked nothing");
                else
                    ok("a wire dropped on a stage asks which param");

                if (win->paramPop_ != NULL)
                    win->paramPop_->popdown();

                pump(4);
            }

            /* The port's lower half, which is outside the box.
             *
               The port is centred on the knob box's bottom edge, so half
               of it hangs below -- and hit() stops at the edge, so a
               press down there used to find no box and start no wire.
               The target described as generous was half a small circle,
               and which half depended on nothing anyone could see. */
            if (win->canvas_->stageRect(0, 0, at))
            {
                const double dx = at.x + at.w / 2;
                const double dy = at.y + at.h / 2;

                win->canvas_->pressAt(px, py + 4, 1, 1);
                pump(1);
                win->canvas_->motionTo(dx, dy);
                pump(1);
                win->canvas_->releaseAt(dx, dy, 1);
                pump(4);

                if (win->paramPop_ == NULL ||
                    !win->paramPop_->get_visible())
                    fail("the underside of a knob's port started no wire");
                else
                    ok("...from either side of the port");

                if (win->paramPop_ != NULL)
                    win->paramPop_->popdown();

                pump(4);
            }

            /* And dropped on nothing, it is nothing: a wire the user
               thought better of has to be abandonable, or the only way
               out of starting one is to bind something. */
            win->canvas_->pressAt(px, py, 1, 1);
            pump(1);
            win->canvas_->motionTo(px + 400, py + 400);
            pump(1);
            win->canvas_->releaseAt(px + 400, py + 400, 1);
            pump(4);

            if (win->paramPop_ != NULL && win->paramPop_->get_visible())
                fail("a wire dropped on empty canvas bound something");
            else
                ok("...and a wire dropped on nothing is nothing");
        }

        win->canvas_->setZoom(1.0);
        pump(2);
    }

    /* A splice that cannot be written says so.
     *
       Every edit in the window reports through editOk, which puts the
       reason on the status line; the knob's commit tested for OK and
       otherwise did nothing, so a knob dragged against a working copy it
       could not write moved on screen, moved the piece, and left the
       file behind in silence. That is the failure where silence costs
       most, because everything visible looked like it had worked.

       Forced by moving the working copy out from under the window. The
       first attempt at this took write permission off the file instead,
       and it did not bite: thcGenEdit writes a temp file and renames it
       over the target, and a rename is governed by the directory. The
       splice succeeded, the status line went on showing the piece's
       name, and the check passed with the fix removed -- which is how it
       was caught.

       Compared against what the line said before rather than against
       empty, for the same reason: a successful edit rewrites it with the
       piece's name, so "not empty" is true either way. */
    {
        double kx0, kx1, kyy;

        if (win->canvas_->knobTrack("density", kx0, kx1, kyy) &&
            !win->workPath_.empty())
        {
            const std::string aside = win->workPath_ + ".away";

            /* Glib::ustring, not std::string. get_text() returns the
               former, and comparing the two only works on glibmm builds
               where ustring's templated operator== is available -- 2.88
               here takes it, the runner's does not, and the error is a
               page of candidate lists rather than "these are different
               types". Kept in the toolkit's own type so there is nothing
               to convert on either. */
            const Glib::ustring before = win->status_->get_text();

            std::error_code ec;

            std::filesystem::rename(win->workPath_, aside, ec);

            if (ec)
                printf("skip  could not move the working copy aside\n");
            else
            {
                win->canvas_->pressAt((kx0 + kx1) / 2, kyy, 1, 1);
                pump(1);
                win->canvas_->releaseAt(kx1, kyy, 1);
                pump(4);

                if (win->status_->get_text() == before)
                    fail("a knob splice failed and said nothing");
                else
                    ok("a splice that cannot be written says so");

                std::filesystem::rename(aside, win->workPath_, ec);
            }
        }
    }

    /* The composer's own furniture: the menu that replaced the file row.
     *
       New and Open used to be buttons inside the Edit panel, which meant
       the two things you do before there is anything to edit were behind
       a toggle for editing. They are actions now, and an action that is
       not in the group is not in the menu either -- so what is checked
       is that the group has them, by name, which is the same list the
       menu model refers to. */
    {
        static const char *want[] = { "new", "open", "save", "saveas",
                                      "revert" };
        int missing = 0;

        for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++)
        {
            if (!win->acts_ || !win->acts_->has_action(want[i]))
            {
                printf("      no action `composer.%s'\n", want[i]);
                missing++;
            }
        }

        if (missing > 0)
            fail("the file menu's actions are all there");
        else
            ok("the file menu's actions are all there");
    }

    /* And Save after an edit. It was a button's sensitivity and is an
       action's enabled flag; the menu reads the latter, and nothing else
       does, so this is the only thing left that greys the item out. */
    if (win->saveAct_ && !win->saveAct_->get_enabled())
        fail("Save stayed greyed out after the piece was edited");
    else
        ok("...and wakes up once the piece has been edited");

    /* Clicking the canvas asks for Selection. Without this the pane is a
       worse version of the column it replaced: the settings would go on
       showing the piece's name while the thing just clicked sat behind a
       tab nobody was told about. */
    {
        win->setEditing(true);
        pump(4);

        const int before = win->selectionShown_;

        ComposerCanvas::Selection sel;

        sel.kind = ComposerCanvas::Selection::STAGE;
        sel.chain = 0;
        sel.index = 0;

        win->canvas_->select(sel);
        pump(4);

        if (win->selectionShown_ != before + 1)
            fail("selecting a stage did not ask for the Selection pane");
        else
            ok("clicking the canvas asks for Selection");

        /* But deselecting does not: being thrown into an empty pane reads
           as the window losing its place. */
        win->canvas_->select(ComposerCanvas::Selection());
        pump(4);

        if (win->selectionShown_ != before + 1)
            fail("deselecting asked for an empty Selection pane");
        else
            ok("...and deselecting leaves the panes where they were");

        /* And a selection while neither the settings nor the selection is
           in view asks too -- nothing else says where a stage is edited --
           and what it selected is there when Selection comes into view. */
        win->setEditing(false);
        pump(4);
        win->canvas_->select(sel);
        pump(4);

        if (win->selectionShown_ != before + 2)
            fail("a selection with nobody editing did not ask for Selection");
        else
            ok("...and asks while nobody is editing, too");

        win->setEditing(true);
        pump(4);

        if (win->selBox_ == NULL || win->selBox_->get_first_child() == NULL)
            fail("Selection came into view without the stage in it");
        else
            ok("...which is in it when it comes into view");

        /* Out of view and back, with nothing changed: the same widgets,
           not a rebuild that loses what was open and scrolled. */
        Gtk::Widget *kept = win->selBox_->get_first_child();

        win->setEditing(false);
        pump(4);
        win->setEditing(true);
        pump(4);

        if (win->selBox_ == NULL || win->selBox_->get_first_child() != kept)
            fail("Selection was rebuilt for being looked away from");
        else
            ok("...and is kept as it was while looked away from");
    }

    delete win;
    pump(2);

    if (!staged.empty())
    {
        /* The error_code overload, as pathcheck uses for its fixtures.
           The throwing one turns a locked or unreadable scratch
           directory into an exception out of the tail of a run that has
           already finished -- so the process dies after the checks have
           passed and the report they wrote never reaches anyone. A
           cleanup that fails should be a leaked directory, not a lost
           result. */
        std::error_code ec;

        std::filesystem::remove_all(staged, ec);
    }

    ok("the window closes without taking anything with it");

    return failures;
}

/* A composer destroyed with its idle still queued.
 *
 * Every structural reload is scheduled at idle, and an idle capturing
 * `this' is held by the main loop, not by the composer. So one destroyed
 * before the loop comes round again used to leave a callback pointing at
 * freed memory, which then reloaded the piece through a deleted
 * scheduler.
 *
 * Built, shown, given just enough of the loop to map and queue, deleted,
 * and then the loop is run properly. Nothing is asserted: on a plain
 * build the freed memory usually still reads as what it was and the run
 * carries on regardless. Under -DTHINK_SANITIZE=address, which is what
 * this is for, it is a heap-use-after-free and the process says so.
 *
 * The reload is queued from inside the handler, after the pump, so it is
 * reliably still there when the composer goes. */
static void
closeWithIdlesPending (const std::string &pluginPath)
{
    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    TestComposer *win = new TestComposer(&synth);

    win->set_visible(true);
    pump(1);

    /* The settings built, and a structural reload queued as late as
       possible. */
    win->setEditing(true);
    win->structuralReload();

    delete win;
    pump(8);

    ok("a window closed with idles queued takes them with it");
}

/* The browser's filter box, which rebuilds the list under the cursor.
 *
 * Two things went wrong there and neither is visible without pressing
 * keys. A rebuild that cannot find the row to put the cursor back on
 * used to return with the Open button still sensitive and the detail
 * line still describing a row from the model it had just thrown away --
 * so Open was pressable over nothing, and pressing it did nothing at
 * all, silently. And a rebuild that could find a row went back to the
 * file already loaded rather than to the row the user was reading, so
 * every keystroke dragged the cursor away from what was being typed
 * towards.
 *
 * The provider is a stub because what is under test is the widget, not
 * a corpus: DspCatalog::matches and GenCatalog::matches are the real
 * rules and they are checked where they live, with no display near
 * them. */
static std::vector<BrowserGroup>
stubRows (const std::string &needle)
{
    BrowserGroup keys;
    BrowserGroup drums;

    keys.name = "Keys";
    drums.name = "Drums";

    const BrowserItem all[] = {
        { "rhodes.dsp", "Rhodes",  "an electric piano", "rhodes.dsp"  },
        { "wurli.dsp",  "Wurli",   "the other one",     "wurli.dsp"   },
        { "kick.dsp",   "Kick",    "a kick drum",       "kick.dsp"    },
    };

    for (size_t i = 0; i < 3; i++)
    {
        if (!needle.empty() &&
            all[i].name.find(needle) == std::string::npos)
            continue;

        if (i < 2)
            keys.items.push_back(all[i]);
        else
            drums.items.push_back(all[i]);
    }

    std::vector<BrowserGroup> groups;

    groups.push_back(keys);
    groups.push_back(drums);

    return groups;
}

/* Select a leaf by name, however the tree happens to be flattened just
   now. Returns false when no such row is showing. */
static bool
selectRow (TestBrowser *b, const std::string &file)
{
    for (guint i = 0; i < b->treeModel_->get_n_items(); i++)
    {
        Glib::RefPtr<Gtk::TreeListRow> treeRow = b->treeModel_->get_row(i);
        Glib::RefPtr<BrowserRow> row =
            treeRow ? std::dynamic_pointer_cast<BrowserRow>(treeRow->get_item())
                    : Glib::RefPtr<BrowserRow>();

        if (row && row->file() == file)
        {
            b->selection_->set_selected(i);
            pump(1);

            return true;
        }
    }

    return false;
}

static void
browserFilter (void)
{
    Gtk::Window parent;
    TestBrowser *b = new TestBrowser(parent, sigc::ptr_fun(&stubRows),
                                     "wurli.dsp");

    pump(1);

    if (b->selectedFile() == "wurli.dsp" && b->openBtn_->get_sensitive())
        ok("the browser opens on the file in use");
    else
        fail("the browser opens on the file in use");

    /* A filter the remembered row is not in. Nothing can be selected,
       so nothing may be openable. */
    b->filter_.set_text("Kick");
    pump(1);

    if (b->selectedFile().empty() && !b->openBtn_->get_sensitive())
        ok("a filter that drops the selection drops the Open button");
    else
        fail("a filter that drops the selection drops the Open button");

    b->filter_.set_text("");
    pump(1);

    if (b->selectedFile() == "wurli.dsp")
        ok("clearing the filter finds the remembered row again");
    else
        fail("clearing the filter finds the remembered row again");

    /* Read a different row, then narrow the filter around it. The
       cursor belongs to the reader now, not to whatever is loaded. */
    b->filter_.set_text("o");
    pump(1);

    if (!selectRow(b, "rhodes.dsp"))
        fail("Rhodes is in a filter it matches");
    else
    {
        ok("Rhodes is in a filter it matches");

        b->filter_.set_text("od");
        pump(1);

        if (b->selectedFile() == "rhodes.dsp")
            ok("typing does not drag the cursor back to the file in use");
        else
            fail("typing does not drag the cursor back to the file in use");
    }

    delete b;
    pump(2);
}

/* A piece the loader refuses, drawn anyway.
 *
 * parseWork deliberately keeps the window up after a failed load: the
 * error has to be readable and the piece has to be editable, so the
 * canvas goes on drawing what `describe' read -- and describe reports a
 * file as written, not as validated. Everything downstream of it is
 * therefore looking at numbers no loader ever approved.
 *
 * `channel = 0' is the sharpest case, because it is the one spelling the
 * 1-16 renumbering made invalid, so it is exactly what an older file
 * hands over. The canvas subtracts one to reach the engine's colour
 * numbering and used to accept anything non-negative, which turned that
 * into channel -1.
 *
 * What is asserted is only that the window builds, draws and closes.
 * A wrong hue is not something a test can see; a window that will not
 * come up is. */
static int
runRefused (const std::string &pluginPath)
{
    const std::string tmp = stagePiece(
            "name \"refused\";\n"
            "chain c {\n"
            "    stage s gen::eno_line { notes = \"C4\"; };\n"
            "    sink { channel = 0; };\n"     /* the old numbering       */
            "};\n"
            "chain d {\n"
            "    stage s gen::eno_line { notes = \"E4\"; };\n"
            "    sink { channel = 99; };\n"    /* and something absurd    */
            "};\n");

    if (tmp.empty())
    {
        fail("could not make a scratch piece");
        return failures;
    }

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    TestComposer *win = new TestComposer(&synth);

    win->set_visible(true);
    pump(6);

    /* Drawn twice, with the edit panel in between, because the canvas is
       rebuilt on the way through and a box built from a rejected file
       has to survive both passes. */
    win->setEditing(true);
    pump(6);
    win->setEditing(false);
    pump(6);

    /* And this one is the refused piece's version of it: the section is
       about a file the loader rejected, so a file that never arrived
       would be the wrong subject entirely -- describe reports a file as
       written, which is why there are chains here at all. */
    if (win->doc_.chains.size() != 2)
        fail("the refused piece did not reach the window");
    else
        ok("a piece the loader refused still draws");

    delete win;
    pump(2);

    {
        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }

    ok("...and closes again");

    return failures;
}

/* More instruments than MIDI has channels: each of twenty reaches the
 * patch manager and the synth, on the channel the loader gave it, the
 * last of them past the sixteenth. Earlier sections' patches are still
 * up, so which channels those are is the loader's to say. */
static int
runManyInstruments (const std::string &pluginPath)
{
    const int count = 20;
    std::string piece = "name \"twenty\";\n";

    for (int i = 0; i < count; i++)
        piece += "instrument i" + std::to_string(i + 1) +
                 " { dsp \"organ0.dsp\"; };\n";

    piece += "chain c {\n"
             "    stage s gen::eno_line { notes = \"C4\"; };\n"
             "    sink { instrument = i" + std::to_string(count) + "; };\n"
             "};\n";

    const std::string tmp = stagePiece(piece);

    if (tmp.empty())
    {
        fail("could not make a scratch piece");
        return failures;
    }

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    TestComposer *win = new TestComposer(&synth);

    win->set_visible(true);
    pump(6);

    int on = 0, last = -1;

    for (const thcInstrument &inst : win->sched_->instruments())
    {
        if (gthPatchManager::instance()->getPatch(inst.channel) != NULL &&
            synth.getChannel(inst.channel) != NULL)
            on++;

        last = inst.channel;
    }

    if (on != count || last < TH_MIDI_CHANNELS)
        fail((std::to_string(on) + " of " + std::to_string(count) +
              " instruments loaded onto their channels, the last on " +
              std::to_string(last + 1)).c_str());
    else
        ok("a piece of twenty instruments loads every one onto a channel");

    /* Given back, so the sections after this allocate where they did. */
    std::vector<int> channels;

    for (const thcInstrument &inst : win->sched_->instruments())
        channels.push_back(inst.channel);

    delete win;
    pump(2);

    for (int c : channels)
        gthPatchManager::instance()->unloadPatch(c);

    {
        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }

    return failures;
}

/* A piece's `midiin' lines are live input's piece layer while it is the
 * piece: what the window hands its host on each parse, into a route
 * table as main.cpp puts it into the MIDI player's; and nothing once the
 * piece no longer says so. */
static int
runMidiIn (const std::string &pluginPath)
{
    const std::string tmp = stagePiece(
            "name \"routed\";\n"
            "instrument pad { dsp \"organ0.dsp\"; midiin = 3; };\n"
            "chain c {\n"
            "    stage s gen::eno_line { notes = \"C4\"; };\n"
            "    sink { instrument = pad; };\n"
            "};\n");

    if (tmp.empty())
    {
        fail("could not make a scratch piece");
        return failures;
    }

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
    TestComposer *win = new TestComposer(&synth);
    thMidiRoutes routes;
    std::vector<int> to;

    win->signal_midi_routes().connect(
        [&routes](std::vector<thMidiRoute> r)
        { routes.set(thMidiRoutes::PIECE, r); });
    win->set_visible(true);
    win->structuralReload();
    pump(6);

    const int pad = win->sched_->instruments().empty()
                        ? -1 : win->sched_->instruments()[0].channel;

    routes.resolve(2, 60, to);

    const bool routed = pad >= 0 && to == std::vector<int>({ pad });

    {
        std::ofstream out(win->workPath_.c_str(), std::ios::trunc);

        out << "name \"plain\";\n"
               "instrument pad { dsp \"organ0.dsp\"; };\n"
               "chain c {\n"
               "    stage s gen::eno_line { notes = \"C4\"; };\n"
               "    sink { instrument = pad; };\n"
               "};\n";
    }

    win->structuralReload();
    pump(6);
    routes.resolve(2, 60, to);

    if (routed && to == std::vector<int>({ 2 }))
        ok("a piece's midiin routes live input while it is the piece");
    else
        fail("a piece's midiin did not route live input, or outlived it");

    std::vector<int> channels;

    for (const thcInstrument &inst : win->sched_->instruments())
        channels.push_back(inst.channel);

    delete win;
    pump(2);

    /* Given back, so the sections after this allocate where they did. */
    for (int c : channels)
        gthPatchManager::instance()->unloadPatch(c);

    {
        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }

    return failures;
}

/* A grid on its second pattern, chosen by a knob: the pane says, clicks and
   keeps that one, and an instrument change reshapes every written one. */
static void
runSequencerPattern (const std::string &pluginPath)
{
    const std::string tmp = stagePiece(
            "name \"patterns\";\n"
            "@pattern = 2;\n"
            "instrument bass { dsp \"ebass.dsp\"; };\n"
            "chain line {\n"
            "    stage seq gen::grid { steps = 4; rows = 2; "
            "cells = \"..../x...\"; cells2 = \"..../.x..\"; "
            "cells3 = \"..x.\"; pattern = @pattern; };\n"
            "    sink { instrument = bass; };\n"
            "};\n");

    if (tmp.empty())
    {
        fail("could not make a scratch piece");
        return;
    }

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    TestComposer *win = new TestComposer(&synth);
    Gtk::Window *host = new Gtk::Window;

    host->set_default_size(800, 500);
    host->set_child(win->sequencerView());
    host->set_visible(true);
    win->setSequencerShown(true);
    pump(10);

    SeqView &seq = win->seq_;
    Gtk::DrawingArea *line = seq.trackArea(0);

    if (line != NULL && line->get_width() > 0 &&
        seq.trackCells(0) == "..../.x..")
    {
        /* The third step of the bottom row. */
        const double x = line->get_width() * 2.5 / 4;
        const double y = line->get_height() * 0.75;

        seq.input(0, THC_IN_PRESS, x, y, 1);
        seq.input(0, THC_IN_RELEASE, x, y, 1);
        seq.signal_edited().emit(0, 0);
        pump(2);

        /* And the keys: the cursor starts on the top left. */
        seq.key(0, GDK_KEY_Return, Gdk::ModifierType(0));
        pump(2);

        const std::string text = readAll(win->workPath_);

        if (seq.trackCells(0) == "x.../.xx." &&
            seq.trackSaid(0).find("step 1: note") != std::string::npos &&
            text.find("cells2 = \"x.../.xx.\"") != std::string::npos &&
            text.find("cells = \"..../x...\"") != std::string::npos)
            ok("the sequencer shows, clicks, keys and keeps the pattern "
               "playing");
        else
        {
            printf("%s\n%s\n", seq.trackCells(0).c_str(), text.c_str());
            fail("the sequencer shows, clicks, keys and keeps the pattern "
                 "playing");
        }
    }
    else
        fail("the sequencer does not show the pattern playing");

    /* A note on the bottom row of the unwritten fourth, there in the grid
       alone. */
    const auto turnTo = [win] (float n)
    {
        thArg *knob = win->sched_->knob("pattern");

        knob->setValue(n);
        win->sched_->knobMoved(knob, false);
        pump(2);
    };

    turnTo(4);
    seq.input(0, THC_IN_PRESS, line->get_width() * 0.9,
              line->get_height() * 0.75, 1);
    seq.input(0, THC_IN_RELEASE, line->get_width() * 0.9,
              line->get_height() * 0.75, 1);
    turnTo(2);

    if (win->setTrackInstrument(0, 0, "rhodes.dsp", true))
    {
        pump(6);

        if (readAll(win->workPath_).find("cells4 = \"..../x..x\"") !=
            std::string::npos)
            ok("notes not yet written survive a change of instrument");
        else
        {
            printf("%s\n", readAll(win->workPath_).c_str());
            fail("notes not yet written survive a change of instrument");
        }
    }
    else
        fail("the pattern track's instrument could not be changed");

    if (win->setTrackInstrument(0, 0, "kick909.dsp", false))
    {
        pump(6);

        const std::string text = readAll(win->workPath_);

        /* The third's one line is its top row: its root row is empty. */
        if (text.find("rows = 1;") != std::string::npos &&
            text.find("cells = \"x...\"") != std::string::npos &&
            text.find("cells2 = \".xx.\"") != std::string::npos &&
            text.find("cells3 = \"....\"") != std::string::npos &&
            text.find("cells4 = \"x..x\"") != std::string::npos)
            ok("every pattern written or drawn on keeps its root row, one "
               "row tall");
        else
        {
            printf("%s\n", text.c_str());
            fail("every pattern written or drawn on keeps its root row, one "
                 "row tall");
        }
    }
    else
        fail("the pattern track's instrument could not be changed");

    host->unset_child();
    delete host;
    delete win;
    pump(2);

    std::error_code ec;

    std::filesystem::remove_all(tmp, ec);
}

/* A pitched track made a drum: the file's patterns before and after, with
   sizes the grid holds in range and patterns nobody wrote. */
static void
runDrumPatterns (const std::string &pluginPath)
{
    const struct { const char *what, *grid, *has, *hasNot; } cases[] = {
        { "a height of 0 is one row",
          "rows = 0; steps = 4; cells = \"x...\"; pattern = 2;",
          "cells = \"x...\"", "cells2" },
        { "an unwritten pattern playing stays unwritten",
          "rows = 2; steps = 4; cells = \"x.../.x..\"; pattern = 2;",
          "cells = \".x..\"", "cells2" },
        { "a row filled in is no longer than the grid plays",
          "rows = 2; steps = 100; cells = \"/x\"; cells3 = \"x\";",
          "cells3 = \"................................"
          "................................\"", "cells2" },
    };

    for (const auto &c : cases)
    {
        const std::string tmp = stagePiece(
            std::string("name \"drum\";\n"
                        "instrument bass { dsp \"ebass.dsp\"; };\n"
                        "chain line {\n    stage seq gen::grid { ") +
            c.grid + " };\n    sink { instrument = bass; };\n};\n");

        if (tmp.empty())
        {
            fail("could not make a scratch piece");
            return;
        }

        thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH,
                      TH_DEFAULT_SAMPLES);
        TestComposer *win = new TestComposer(&synth);
        bool changed = false;

        pump(4);

        try
        {
            changed = win->setTrackInstrument(0, 0, "kick909.dsp", false);
        }
        catch (const std::exception &e)
        {
            printf("%s\n", e.what());
        }

        pump(4);

        const std::string text = readAll(win->workPath_);

        if (changed && text.find("kick909") != std::string::npos &&
            text.find(c.has) != std::string::npos &&
            text.find(c.hasNot) == std::string::npos)
            ok((std::string("made a drum: ") + c.what).c_str());
        else
        {
            printf("%s\n", text.c_str());
            fail((std::string("made a drum: ") + c.what).c_str());
        }

        delete win;
        pump(2);

        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }
}

/* The sequencer pane: one track per `gen::grid', as tall as its grid has
 * rows, and a gesture on one written into the work file when it ends --
 * which is what makes Save keep a pattern drawn there.
 *
 * Its own piece and its own window, beside the composer's rather than in
 * it: the pane is packed by the main window, and the sections above lay
 * the canvas out without it. */
static int
runSequencer (const std::string &pluginPath)
{
    const std::string tmp = stagePiece(
            "name \"tracks\";\n"
            "instrument bass { dsp \"ebass.dsp\"; };\n"
            "chain drum {\n"
            "    stage seq gen::grid { steps = 4; rows = 1; "
            "cells = \"x...\"; };\n"
            "    sink { channel = 1; };\n"
            "};\n"
            "chain line {\n"
            "    stage seq gen::grid { steps = 4; rows = 6; "
            "cells = \"..../..../..../..../..../x...\"; };\n"
            "    sink { instrument = bass; };\n"
            "};\n"
            "chain other {\n"
            "    stage s gen::eno_line { notes = \"C4\"; };\n"
            "    sink { channel = 3; };\n"
            "};\n");

    if (tmp.empty())
    {
        fail("could not make a scratch piece");
        return failures;
    }

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    TestComposer *win = new TestComposer(&synth);
    Gtk::Window *host = new Gtk::Window;

    host->set_default_size(800, 500);
    host->set_child(win->sequencerView());
    host->set_visible(true);
    win->setSequencerShown(true);
    pump(10);

    SeqView &seq = win->seq_;

    if (seq.trackCount() == 2)
        ok("the sequencer has a track for each grid, and none for the "
           "chain without one");
    else
    {
        printf("      %zu tracks\n", seq.trackCount());
        fail("the sequencer has a track for each grid, and none for the "
             "chain without one");
    }

    Gtk::DrawingArea *drum = seq.trackArea(0);
    Gtk::DrawingArea *line = seq.trackArea(1);

    if (drum != NULL && line != NULL &&
        drum->get_content_height() == 26 && line->get_content_height() == 144)
        ok("a one-row grid is a strip and a six-row one is six rows tall");
    else
        fail("a one-row grid is a strip and a six-row one is six rows tall");

    /* A gesture that changed nothing -- off the end of the grid -- is
       not an edit. */
    if (drum != NULL && drum->get_width() > 0)
    {
        const double past = drum->get_width() + 10;

        seq.input(0, THC_IN_PRESS, past, 5, 1);
        seq.input(0, THC_IN_RELEASE, past, 5, 1);
        seq.signal_edited().emit(0, 0);
        pump(2);

        if (!win->saveAct_->get_enabled())
            ok("a gesture that changes nothing does not mark the piece "
               "changed");
        else
            fail("a gesture that changes nothing does not mark the piece "
                 "changed");
    }

    /* A press and a release on the drum's third step, where there is
       nothing: a note. */
    if (drum != NULL && drum->get_width() > 0)
    {
        const double x = drum->get_width() * 2.5 / 4;
        const double y = drum->get_height() / 2.0;

        seq.input(0, THC_IN_PRESS, x, y, 1);
        seq.input(0, THC_IN_RELEASE, x, y, 1);
        seq.signal_edited().emit(0, 0);
        pump(2);

        if (readAll(win->workPath_).find("\"x.x.\"") != std::string::npos)
            ok("a note drawn on a track is written into the piece");
        else
            fail("a note drawn on a track is written into the piece");

        if (win->saveAct_->get_enabled())
            ok("...and the piece has something to save");
        else
            fail("...and the piece has something to save");
    }
    else
        fail("the drum track was never laid out");

    /* `rows' moved under the pane -- a knob, the Selection, the page's
       fitting in a room -- and the track follows it on the next frame. */
    thcChain *chain = win->sched_->chain(1);
    thcStage *stage = chain != NULL && !chain->stages.empty()
        ? chain->stages[0].get() : NULL;

    if (stage != NULL && line != NULL)
    {
        stage->params.set(stage->plugin->paramIndex("rows"), 3);
        seq.tick();

        if (line->get_content_height() == 72)
            ok("a track follows its grid's rows as they change");
        else
            fail("a track follows its grid's rows as they change");
    }
    else
        fail("the six-row grid has no live stage");

    /* A reload rebuilds the tracks over the new scheduler stages. */
    win->structuralReload();
    pump(6);

    if (seq.trackCount() == 2 && seq.trackArea(0) != NULL)
        ok("the tracks come back after a reload");
    else
        fail("the tracks come back after a reload");

    /* The six-row line's instrument made a drum: its `dsp' line and a grid
       one row tall, which keeps the bottom row -- the root the line is on
       -- rather than the empty top one a reload would read. */
    if (win->setTrackInstrument(1, 0, "kick909.dsp", false))
    {
        pump(6);

        const std::string text = readAll(win->workPath_);

        if (text.find("dsp \"kick909.dsp\"") != std::string::npos &&
            text.find("rows = 1;") != std::string::npos &&
            text.find("cells = \"x...\"") != std::string::npos)
            ok("a track's instrument made a drum keeps its root row, one "
               "row tall");
        else
        {
            printf("%s\n", text.c_str());
            fail("a track's instrument made a drum keeps its root row, one "
                 "row tall");
        }

        if (seq.trackDsp(1) == "kick909.dsp" && seq.trackArea(1) != NULL &&
            seq.trackArea(1)->get_content_height() == 26)
            ok("...and the track is a strip after the reload");
        else
            fail("...and the track is a strip after the reload");
    }
    else
        fail("a track playing an instrument could not have it changed");

    if (!win->setTrackInstrument(0, 0, "kick909.dsp", false))
        ok("a track playing a channel has no instrument to change");
    else
        fail("a track playing a channel has no instrument to change");

    /* The pane lets go of the composer's widget before the composer
       goes, as the main window's panes do. */
    host->unset_child();
    delete host;
    delete win;
    pump(2);

    {
        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }

    runSequencerPattern(pluginPath);
    runDrumPatterns(pluginPath);

    return failures;
}

/* The text of one chain's block in `text', from `chain NAME' to the next
   chain or the end: what an edit to that chain is looked for in. */
static std::string
chainText (const std::string &text, const std::string &name)
{
    const size_t at = text.find("chain " + name + " ");

    if (at == std::string::npos)
        return std::string();

    const size_t next = text.find("\nchain ", at + 1);

    return text.substr(at, next == std::string::npos ? std::string::npos
                                                     : next - at);
}

/* A widget made by a reload is not laid out until a frame has gone by,
   and a gesture on one with no width is dropped by the plugin. Bounded. */
static bool
laidOut (Gtk::Widget *w)
{
    for (int i = 0; i < 200 && w != NULL && w->get_width() <= 0; i++)
    {
        pump(1);
        g_usleep(5000);
    }

    return w != NULL && w->get_width() > 0;
}

static void
check (bool cond, const char *what)
{
    if (cond)
        ok(what);
    else
        fail(what);
}

/* Export MIDI: the window's piece, composed offline into a file.
 *
 * A piece whose arrangement ends goes to its end: a format 1 SMF named for
 * the piece, with a track per chain that played, named for it. A piece
 * that does not end goes for the length asked, and with the window's seed
 * and mutes is the file of what the window plays -- byte for byte against
 * the window's own scheduler stepped from the top -- while the window's
 * transport, running, is not moved. */
static std::string
readBytes (const std::string &path)
{
    std::ifstream in(path.c_str(), std::ios::binary);

    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

/* A ring that has drifted, kept: by the Selection's button and by nothing
 * else, and what plays on is what was kept -- of a ring whose next bar has
 * already left, too. */
static int
runKeepDrift (const std::string &pluginPath)
{
    const std::string tmp = stagePiece(
        "name \"eddy\";\nseed 5;\ntempo 120;\n"
        "instrument org { dsp \"organ0.dsp\"; };\n"
        "chain c {\n"
        "    stage ring gen::euclid { steps = 16; fills = 6; "
        "notes = \"C3 E3 G3 A3\"; period = 0.5 beats; drift = 1; "
        "ahead = 1; };\n"
        "    sink { instrument = org; };\n"
        "};\n");

    if (tmp.empty())
    {
        fail("could not make a scratch piece");
        return failures;
    }

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
    TestComposer *win = new TestComposer(&synth);

    pump(10);
    win->sched_->start();

    for (int i = 0; i < 500; i++)
        win->sched_->stepTransport(0.05);

    /* The window's own clock would drift it on while the window is pumped. */
    win->sched_->stop();

    ComposerCanvas::Selection sel;

    sel.kind = ComposerCanvas::Selection::STAGE;
    sel.chain = 0;
    sel.index = 0;
    win->setEditing(true);
    win->canvas_->select(sel);
    pump(4);

    thcStage *ring = win->sched_->chain(0)->stages[0].get();
    const int changes = ring->plugin->paramIndex("changes");
    std::string drifted, after;

    const bool any = ring->plugin->keep(ring->state, changes, drifted);

    win->canvas_->sigGestureEnd.emit(0, 0);
    pump(4);

    check(any && readAll(win->workPath_).find("changes") == std::string::npos,
          "a gesture's end does not write down where a ring has drifted");

    std::vector<Gtk::Button *> all;

    collect(static_cast<Gtk::Widget *>(win->selBox_), all);

    for (Gtk::Button *b : all)
        if (b->get_label() == "_Keep")
            g_signal_emit_by_name(b->gobj(), "clicked");

    /* Past the 200 ms an edit is left to settle before its chain is
       composed again. */
    for (int i = 0; i < 30; i++)
    {
        pump(1);
        g_usleep(10000);
    }

    win->sched_->start();
    for (int i = 0; i < 10; i++)
        win->sched_->stepTransport(0.05);

    ring = win->sched_->chain(0)->stages[0].get();
    ring->plugin->keep(ring->state, changes, after);

    check(readAll(win->workPath_).find("changes = \"" + drifted + "\"") !=
              std::string::npos && after == drifted,
          "Keep writes a ring's drift, and it plays on as kept");

    if (after != drifted)
        printf("      \"%s\" kept, \"%s\" playing\n", drifted.c_str(),
               after.c_str());

    delete win;
    std::filesystem::remove_all(tmp);

    return failures;
}

/* One part is picked at a time, whichever view it is picked in: Rings, the
 * canvas, Session or its channel. And a ring that has changed says so on the
 * canvas, with a Keep there. */
static int
runRings (const std::string &pluginPath)
{
    const std::string tmp = stagePiece(
        "name \"rings\";\nseed 5;\ntempo 120;\n"
        "instrument a { dsp \"organ0.dsp\"; };\n"
        "instrument b { dsp \"organ0.dsp\"; };\n"
        "instrument c { dsp \"organ0.dsp\"; };\n"
        "instrument d { dsp \"organ0.dsp\"; };\n"
        "instrument e { dsp \"organ0.dsp\"; };\n"
        "section one 2 bars { };\nsection two 2 bars { };\n"
        "chain still {\n"
        "    stage ring gen::euclid { steps = 8; fills = 3; "
        "notes = \"C3\"; period = 0.25 beats; };\n"
        "    sink { instrument = a; };\n"
        "};\n"
        "chain loose {\n"
        "    stage wave math::mul { in0 = 0.5; in1 = 0.5; };\n"
        "    stage ring gen::euclid { steps = 16; fills = 5; "
        "notes = \"C4 E4 G4\"; period = 0.02 s; drift = 1; };\n"
        "    sink { instrument = b; };\n"
        "};\n"
        "chain twin {\n"
        "    stage low gen::euclid { steps = 8; fills = 2; "
        "notes = \"C2\"; };\n"
        "    stage high gen::euclid { steps = 8; fills = 2; "
        "notes = \"C5\"; };\n"
        "    sink { instrument = c; };\n"
        "    sink { instrument = d; };\n"
        "};\n"
        "chain pass { input midi; sink { instrument = e; }; };\n"
        "chain tape { stage ring gen::eno_line { notes = \"C5\"; "
        "period = 2 s; }; sink { instrument = e; }; };\n"
        "chain grid { stage ring gen::grid { notes = \"C2 D2\"; rows = 2; "
        "steps = 4; cells = \"x.../x.x.\"; listen = 0; }; "
        "sink { instrument = e; }; };\n");

    if (tmp.empty())
    {
        fail("could not make a scratch piece");
        return failures;
    }

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
    TestComposer *win = new TestComposer(&synth);
    Gtk::Window around;

    around.set_default_size(400, 400);
    around.set_child(win->ringsView());
    win->setSessionShown(true);
    win->setEditing(true);
    pump(10);

    int channel = -1;

    win->signal_channel_picked().connect([&](int c) { channel = c; });

    auto picked = [&](size_t chain)
    {
        const ComposerCanvas::Selection &sel = win->canvas_->selection();
        SessionView &session = win->sessionView();

        return sel.kind == ComposerCanvas::Selection::STAGE &&
               sel.chain == chain &&
               win->doc_.chains[chain].stages[sel.index].name == "ring" &&
               session.cell((int)chain + 1, 0)->has_css_class("part") &&
               !session.cell(2 - (int)chain, 0)->has_css_class("part");
    };
    auto rotate = [&](size_t chain)
    {
        for (const thcGenEdit::Stage &s : win->doc_.chains[chain].stages)
            for (const thcGenEdit::Param &p : s.params)
                if (p.name == "rotate")
                    return p.valueText;

        return std::string();
    };
    auto at = [&](int chain, int step, double &x, double &y)
    {
        win->rings_->draw(Cairo::Context::create(Cairo::ImageSurface::create(
            Cairo::Surface::Format::ARGB32, 400, 400)), 400, 400);

        return win->rings_->stepAt(chain, 0, step, x, y);
    };
    double x = 0, y = 0;

    if (win->doc_.chains.size() != 6 || win->rings_->rings().size() != 6)
    {
        fail("the scratch piece has not six rings");
        delete win;
        return failures;
    }

    int shown = win->selectionShown_;

    at(1, 0, x, y);
    win->rings_->pressAt(x, y, 1);
    win->rings_->releaseAt(x, y, 1);
    pump(4);
    check(picked(1) && win->selectionShown_ > shown &&
          channel == win->sched_->instrument("b")->channel &&
          rotate(1).empty(),
          "a ring pressed is the part picked on the canvas and in Session, "
          "and its channel, and is written nowhere");

    at(0, 0, x, y);
    win->rings_->pressAt(x, y, 1);
    at(0, 1, x, y);
    win->rings_->motionTo(x, y);
    at(0, 2, x, y);
    win->rings_->motionTo(x, y);
    win->rings_->releaseAt(x, y, 1);
    pump(4);
    check(picked(0) && rotate(0) == "6" && rotate(1).empty() &&
          readAll(win->workPath_).find("rotate = 6") != std::string::npos,
          "a ring dragged round by two steps is turned by two in the piece");

    ComposerCanvas::Selection sel;

    sel.kind = ComposerCanvas::Selection::STAGE;
    sel.chain = 1;
    sel.index = win->doc_.chains[1].stages.size() - 1;
    win->canvas_->select(sel);
    win->rings_->key(GDK_KEY_Right, Gdk::ModifierType());
    pump(4);
    check(picked(1) && rotate(1) == "15" && rotate(0) == "6",
          "a stage picked on the canvas is the ring the arrows turn");

    channel = -1;
    win->sessionView().press(1, 0, false);
    win->rings_->key(GDK_KEY_Right, Gdk::ModifierType());
    pump(4);
    check(picked(0) && rotate(0) == "5" && rotate(1) == "15" &&
          channel == win->sched_->instrument("a")->channel,
          "a chain's name in Session picks its ring, and its channel");

    win->rings_->key(GDK_KEY_Down, Gdk::ModifierType());
    pump(4);
    check(picked(1) && channel == win->sched_->instrument("b")->channel,
          "Down picks the next ring in");

    shown = win->selectionShown_;
    win->followChannel(win->sched_->instrument("a")->channel);
    pump(4);
    check(picked(0) && win->selectionShown_ == shown,
          "a channel picked elsewhere picks the part on it, and brings "
          "nothing up");

    win->sessionView().press(1, 0, false);
    check(picked(0) && win->selectionShown_ == shown + 1,
          "picked again in Session, it brings Selection up");

    at(0, 0, x, y);
    win->rings_->pressAt(x, y, 1);
    win->rings_->releaseAt(x, y, 1);
    check(picked(0) && win->selectionShown_ == shown + 2,
          "and again in Rings");

    /* A chain on two channels, with two rings in it. */
    const ComposerCanvas::Selection &now = win->canvas_->selection();

    win->followChannel(win->sched_->instrument("d")->channel);
    check(now.chain == 2 && now.index == 0,
          "the second channel a part plays on picks it");

    win->rings_->key(GDK_KEY_Down, Gdk::ModifierType());
    win->rings_->key(GDK_KEY_Right, Gdk::ModifierType());

    const std::string high = win->rings_->said();

    win->rings_->key(GDK_KEY_Up, Gdk::ModifierType());
    win->rings_->key(GDK_KEY_Right, Gdk::ModifierType());
    check(high == "twin high: 8 steps, hits on 2, 6" &&
          win->rings_->said() == "twin low: 8 steps, hits on 2, 6",
          "two rings of one chain are told apart in words");

    if (high != "twin high: 8 steps, hits on 2, 6")
        printf("      \"%s\", \"%s\"\n", high.c_str(),
               win->rings_->said().c_str());

    /* A hit on the last of eight steps, held for two: lit into the next
       turn, and not before the first has reached it. */
    thcRing eight = {};

    eight.steps = 8;
    eight.period = 0.25;

    const thcRingHit held = { 7, 7, 60, 60, 2, 0 },
                     point = { 7, 7, 60, 60, 0, 0 };
    const struct { double at, now, start; bool held, point; } moments[] = {
        { 0, 0.1, 0, false, false },  { 0, 1.7, 0, false, false },
        { 0, 1.8, 0, true, true },    { 2, 2.1, 0, true, false },
        { 2, 2.3, 0, false, false },  { 2, 2.1, 2, false, false },
    };

    for (const auto &m : moments)
    {
        eight.at = m.at;

        const bool right =
            RingsCanvas::sounds(eight, held, m.now, m.start) == m.held &&
            RingsCanvas::sounds(eight, point, m.now, m.start) == m.point;

        check(right, ("a held hit is lit while it sounds, at " +
                      std::to_string(m.now) + " of a chain begun at " +
                      std::to_string(m.start)).c_str());
    }

    /* A tape loop and a grid: picked, and not turned or drawn on. */
    for (int chain : { 4, 5 })
    {
        const std::string was = readAll(win->workPath_);

        at(0, 0, x, y);
        win->rings_->pressAt(x, y, 1);
        win->rings_->releaseAt(x, y, 1);
        at(chain, 0, x, y);
        win->rings_->pressAt(x, y, 1);
        win->rings_->motionTo(400 - x, 400 - y);
        win->rings_->releaseAt(400 - x, 400 - y, 1);
        win->rings_->key(GDK_KEY_Right, Gdk::ModifierType());
        pump(4);

        const std::string said = win->rings_->said();

        check(now.chain == (size_t)chain &&
              readAll(win->workPath_) == was &&
              said == (chain == 4 ? "tape: at most one note each time round"
                                  : "grid: 4 steps, hits on 1, 3"),
              chain == 4 ? "a tape loop's ring picks it, and a drag writes "
                           "nothing"
                         : "a grid's ring picks it, and a drag writes nothing");

        if (now.chain != (size_t)chain || readAll(win->workPath_) != was)
            printf("      chain %zu, \"%s\"\n", now.chain, said.c_str());
    }

    win->sessionView().press(4, 0, false);
    check(now.kind == ComposerCanvas::Selection::CHAIN && now.chain == 3 &&
          win->sessionView().cell(4, 0)->has_css_class("part"),
          "a chain with no stage is picked itself");

    win->sessionView().press(1, 0, false);

    /* Drifted, and kept from its box. */
    check(!win->canvas_->keepAt(1, sel.index, x, y),
          "a ring as written has no Keep on the canvas");

    win->sched_->start();
    for (int i = 0; i < 200; i++)
        win->sched_->stepTransport(0.05);
    win->sched_->stop();

    int count = 0;
    bool kept = true;

    win->canvas_->changes(1, sel.index, count, kept);

    const bool drifted = count > 0 && !kept &&
                         win->canvas_->keepAt(1, sel.index, x, y);

    if (drifted)
    {
        win->canvas_->pressAt(x, y, 1, 1);
        win->canvas_->releaseAt(x, y, 1);
    }

    pump(4);

    int after = 0;

    win->canvas_->changes(1, sel.index, after, kept);
    check(drifted && kept && after == count && picked(0) &&
          !win->canvas_->keepAt(1, sel.index, x, y) &&
          readAll(win->workPath_).find("changes = \"") != std::string::npos,
          "one that has changed has, which writes it down and goes");

    win->canvas_->select(sel);
    pump(4);

    std::vector<Gtk::Button *> all;

    collect(static_cast<Gtk::Widget *>(win->selBox_), all);

    for (Gtk::Button *b : all)
        if (b->get_label() == "_As written")
            g_signal_emit_by_name(b->gobj(), "clicked");

    pump(4);
    win->canvas_->changes(1, sel.index, after, kept);
    check(after == 0 && kept &&
          readAll(win->workPath_).find("changes = \"\"") !=
              std::string::npos,
          "As written takes back what was kept");

    /* A knob for the rings that do not drift, and the keyboard to it. */
    SessionView &session = win->sessionView();
    Gtk::Button *add = NULL;

    all.clear();
    collect(static_cast<Gtk::Widget *>(&session), all);

    for (Gtk::Button *b : all)
        if (b->get_label() == "Add D_rift")
            add = b;

    const bool offered = add != NULL && add->get_visible();
    const int rows = session.rows();

    if (offered)
        g_signal_emit_by_name(add->gobj(), "clicked");

    pump(6);

    const std::string text = readAll(win->workPath_);
    size_t bound = 0;

    for (size_t i = text.find("drift = @drift;"); i != std::string::npos;
         i = text.find("drift = @drift;", i + 1))
        bound++;

    check(offered && bound == 3 && !add->get_visible() &&
          text.find("drift = 1;") != std::string::npos &&
          win->sched_->knob("drift") != NULL && session.rows() == rows + 1 &&
          session.cell(rows + 1, 0)->get_text() == "@drift" &&
          session.cell(rows + 1, 1)->get_focusable(),
          "Add Drift in Session gives the rings that do not drift a knob, "
          "and goes to its row");

    around.unset_child();
    delete win;
    std::filesystem::remove_all(tmp);

    return failures;
}

static int
runExportMidi (const std::string &pluginPath)
{
    {
        const std::string tmp = stagePiece(
                "name \"exported\";\n"
                "tempo 120;\n"
                "section a 2 s { };\n"
                "section end;\n"
                "instrument org { dsp \"organ0.dsp\"; };\n"
                "chain melody {\n"
                "    stage seq gen::grid { steps = 4; rows = 1; "
                "cells = \"x.x.\"; };\n"
                "    sink { instrument = org; };\n"
                "};\n");

        thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH,
                      TH_DEFAULT_SAMPLES);
        TestComposer *win = new TestComposer(&synth);

        pump(10);

        const std::string out = tmp + "/exported.mid";
        thcMidiExport::Options options = win->exportOptions();
        std::string why;
        double length = 0;

        options.seconds = 600;

        const bool ok = win->exportMidi(out, options, why, &length);
        const std::string bytes = readBytes(out);

        check(ok && bytes.compare(0, 4, "MThd") == 0 && bytes.size() > 22 &&
              (unsigned char)bytes[9] == 1 && (unsigned char)bytes[11] == 2,
              "Export MIDI writes a format 1 file, a conductor and a chain");
        check(bytes.find("melody") != std::string::npos &&
              bytes.find("exported") != std::string::npos &&
              bytes.find("thinksynth-gen") == std::string::npos,
              "named for the piece and its chain, not the working file");
        check(ok && length > 1.99 && length < 2.01,
              "a piece whose arrangement ends is exported to its end");

        if (!ok)
            printf("      %s\n", why.c_str());

        delete win;

        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }

    {
        /* A graph written inside the piece, found from the name its channel
           plays under and saved back as the node editor saves it: the
           piece reloads, and the channel plays the new text under its new
           name. */
        std::ifstream in(thUtil::findDataFile("amb01.dsp", "dsp",
                                              "THINK_DSP_PATH", DSP_PATH)
                             .c_str(), std::ios::binary);
        const std::string amb01((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
        const std::string tmp = stagePiece(
                "name \"inline\";\n"
                "tempo 120;\n"
                "instrument pad {\n    dsp {\n" + amb01 + "\n    };\n};\n"
                "chain melody {\n"
                "    stage seq gen::grid { steps = 4; rows = 1; "
                "cells = \"x.x.\"; };\n"
                "    sink { instrument = pad; };\n"
                "};\n");

        thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH,
                      TH_DEFAULT_SAMPLES);
        TestComposer *win = new TestComposer(&synth);

        pump(10);

        const thcInstrument *pad = win->sched_->instrument("pad");
        std::string instrument, body, name, why;

        check(pad != NULL && win->inlineGraph(pad->dsp, instrument, body) &&
              instrument == "pad" && body.find("node") != std::string::npos,
              "the Composer finds the instrument an inline graph is played "
              "under, and its text");

        /* What the channel's pages do when the reload rebuilds them:
           ask, from inside that rebuild, for the graph the channel plays
           now. */
        bool foundDuring = false;
        const int padChannel = pad != NULL ? pad->channel : -1;
        sigc::connection asking =
            gthPatchManager::instance()->signal_patches_changed().connect(
                [&]
                {
                    gthPatchManager::PatchFile *p =
                        gthPatchManager::instance()->getPatch(padChannel);
                    std::string i, b;

                    if (p != NULL && win->inlineGraph(p->doc.dsp, i, b))
                        foundDuring = true;
                });

        const bool saved =
            win->setInlineGraph("pad", body + "# edited\n", name, why);

        pump(10);
        asking.disconnect();

        check(foundDuring, "...and the graph is found from the channel's "
              "new name while the reload is still putting it there");

        pad = win->sched_->instrument("pad");

        gthPatchManager::PatchFile *patch =
            pad != NULL ? gthPatchManager::instance()->getPatch(pad->channel)
                        : NULL;

        check(saved && pad != NULL && pad->dsp == name && patch != NULL &&
              patch->doc.dsp == name &&
              readAll(win->workPath_).find("# edited") != std::string::npos,
              "...and a graph saved back reloads the piece onto the new "
              "text");

        if (!saved)
            printf("      %s\n", why.c_str());

        /* A graph the piece would refuse is refused before it is the
           piece's. */
        const std::string before = readAll(win->workPath_);
        std::string refused;

        check(!win->setInlineGraph("pad", body + "node x no::such { };\n",
                                   name, refused) &&
              readAll(win->workPath_) == before &&
              refused.find(win->workPath_) == std::string::npos &&
              !refused.empty(),
              "...and a graph the piece would not load is refused, with the "
              "file left as it was");

        delete win;

        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }

    {
        /* A swap puts a tuned instrument onto an untuned one's channel,
           the same graph under both; a reload of the unchanged piece puts
           the declared instrument back, untuned. */
        const std::string tmp = stagePiece(
                "name \"tuned swap\";\n"
                "tuning just { scale = \"9/8 5/4 4/3 3/2 5/3 15/8 2/1\"; };\n"
                "instrument pad { dsp \"bass.dsp\"; };\n"
                "instrument low { dsp \"bass.dsp\"; tuning = just; };\n"
                "chain melody {\n"
                "    stage s gen::eno_line { notes = \"A2 C3\"; "
                "period = 0.5 s; prob = 1; };\n"
                "    sink { instrument = pad; };\n"
                "};\n"
                "chain bass {\n"
                "    stage s gen::eno_line { notes = \"A2\"; "
                "period = 0.5 s; prob = 1; };\n"
                "    sink { instrument = low; };\n"
                "};\n");

        thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH,
                      TH_DEFAULT_SAMPLES);
        TestComposer *win = new TestComposer(&synth);
        std::string why;

        pump(10);

        const thcInstrument *low = win->sched_->instrument("low");
        gthPatchManager::PatchFile *lowPatch = low != NULL
            ? gthPatchManager::instance()->getPatch(low->channel) : NULL;

        check(low != NULL && win->tuningIsPieces(low->channel),
              "a piece's channel has its tuning set by the piece");

        check(lowPatch != NULL && lowPatch->doc.tuningName == "just" &&
              lowPatch->doc.tuningScale == "9/8 5/4 4/3 3/2 5/3 15/8 2/1" &&
              lowPatch->doc.tuningKeymap.empty(),
              "a tuned instrument's patch records its tuning, to show and "
              "to save");

        const thcInstrument *pad = win->sched_->instrument("pad");
        const int ch = pad != NULL ? pad->channel : -1;
        const bool swapped = pad != NULL &&
            win->sched_->swapInstrument(ch, "low", why) &&
            synth.getChannel(ch) != NULL && synth.getChannel(ch)->tuning() != NULL;

        win->structuralReload();
        pump(10);

        check(swapped && synth.getChannel(ch) != NULL &&
              synth.getChannel(ch)->tuning() == NULL,
              "a reload after a swap puts back the declared instrument's "
              "tuning");

        if (!swapped)
            printf("      swap: %s\n", why.c_str());

        /* The tuning renamed, its pitches the same: the instrument is kept,
           and its patch takes the new name and is changed, so a Save writes
           it. Reloaded as it was, a saved patch stays clean. */
        if (low != NULL)
        {
            gthPatchManager *pm = gthPatchManager::instance();
            const int lch = low->channel;

            pm->savePatch(tmp + "/low.patch", lch);
            win->structuralReload();
            pump(10);

            const bool clean = !pm->isDirty(lch);
            std::string text = readFile(win->workPath_);

            for (const char *from : { "tuning just", "tuning = just" })
            {
                const std::string f = from;
                const size_t at = text.find(f);

                if (at != std::string::npos)
                    text.replace(at, f.size(), f.substr(0, f.size() - 4) +
                                                   "lower");
            }

            {
                std::ofstream out(win->workPath_.c_str(), std::ios::trunc);

                out << text;
            }

            win->structuralReload();
            pump(10);

            gthPatchManager::PatchFile *after = pm->getPatch(lch);

            check(clean && after != NULL &&
                  after->doc.tuningName == "lower" && pm->isDirty(lch),
                  "a tuning renamed in the piece renames it in the patch, "
                  "changed; one reloaded as it was stays saved");
        }

        delete win;

        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }

    {
        /* Keep: a growing piece stepped past a growth, and what grew
           written into it as the instrument's dsp { }; reloaded, the
           instrument plays the graph it was written as. */
        const std::string tmp = stagePiece(
                "name \"growing\";\n"
                "seed 11;\n"
                "instrument pad { dsp \"bass.dsp\"; };\n"
                "instrument low { dsp \"bass.dsp\"; };\n"
                "chain melody {\n"
                "    stage s gen::eno_line { notes = \"A2 C3\"; "
                "period = 0.5 s; prob = 1; };\n"
                "    sink { instrument = pad; };\n"
                "};\n"
                "chain shape {\n"
                "    stage g gen::grow { every = 1 s; depth = 2; "
                "shrink = 0; };\n"
                "    sink { instrument = pad; };\n"
                "    sink { instrument = low; chanarg = \"glide\"; };\n"
                "};\n");

        thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH,
                      TH_DEFAULT_SAMPLES);
        TestComposer *win = new TestComposer(&synth);
        std::string why;

        pump(10);

        check(!win->keepGrown(1, why),
              "Keep refuses an instrument that has not grown");

        win->sched_->start();

        for (int i = 0; i < 30; i++)
            win->sched_->stepTransport(0.05);

        /* Held while the window is pumped, or its own clock -- seconds of
           it under the sanitizers -- grows the graph on past what is
           checked. */
        win->sched_->stop();

        /* The grow stage, selected, lists what grew in each instrument
           its chain reaches, a chanarg sink's too; a first row puts that
           one's declared graph back. */
        ComposerCanvas::Selection sel;

        sel.kind = ComposerCanvas::Selection::STAGE;
        sel.chain = 1;
        sel.index = 0;
        win->setEditing(true);
        win->canvas_->select(sel);
        pump(4);

        GrowthView *view = win->growthViews_.empty() ? NULL
                                                     : win->growthViews_[0];
        const thcInstrument *grew = win->sched_->instrument("pad");
        std::string text;

        check(win->growthViews_.size() == 2 &&
              win->growthViews_[1]->rows().size() == 2 &&
              view->rows().size() == 2 && !view->rows()[1].empty(),
              "a gen::grow stage's view lists the edit that grew, in words, "
              "in each instrument its chain reaches");

        /* The node editor's question about the channel's graph: whose it
           is, and what growth added to it. */
        std::string grownBody, owner, shown, declared;
        std::set<std::string> added;

        const bool found = grew != NULL &&
            win->sched_->grownText(grew->channel, grownBody) &&
            win->sched_->declaredText(grew->channel, declared) &&
            win->grownGraph(thcGenLoader::inlineGraphName("pad", grownBody),
                            owner, shown, added);
        bool addedOnly = !added.empty();

        for (const std::string &n : added)
            addedOnly = addedOnly &&
                        grownBody.find("node " + n + " ") != std::string::npos &&
                        declared.find("node " + n + " ") == std::string::npos;

        check(found && owner == "pad" && shown == grownBody && addedOnly,
              "...and the node editor is told whose grown graph it is and "
              "which nodes growth added");

        if (view != NULL)
            view->choose(0);

        check(view != NULL && grew != NULL &&
              !win->sched_->grownText(grew->channel, text) &&
              view->rows().size() == 1,
              "...and its first row puts the declared graph back");

        win->sched_->start();

        for (int i = 0; i < 20; i++)
            win->sched_->stepTransport(0.05);

        const bool kept = win->keepGrown(1, why);

        pump(10);

        const thcInstrument *pad = win->sched_->instrument("pad");

        const thcInstrument *low = win->sched_->instrument("low");

        check(kept && readAll(win->workPath_).find("dsp {") !=
                          std::string::npos &&
              pad != NULL && pad->dsp.find('#') != std::string::npos &&
              low != NULL && low->dsp.find('#') != std::string::npos,
              "...and keeps what grew as the instrument's dsp { }, which "
              "the piece then plays");

        if (!kept)
            printf("      %s\n", why.c_str());

        /* Swapped onto another instrument's channel and grown there, the
           graph is that instrument's to show and to save into. */
        bool swappedGrown = false;

        if (pad != NULL && win->sched_->swapInstrument(pad->channel, "low",
                                                       why) &&
            win->sched_->growInstrument(pad->channel, 7, false, "", "", 0, 0,
                                        why))
        {
            std::string body, owner, shown;
            std::set<std::string> added;

            swappedGrown = win->sched_->grownText(pad->channel, body) &&
                win->grownGraph(thcGenLoader::inlineGraphName("low", body),
                                owner, shown, added) &&
                owner == "low";
        }

        check(swappedGrown, "...and a graph grown after a swap is the "
                            "swapped-in instrument's");

        delete win;

        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }

    {
        /* Evolve toward: one instrument tuned toward another's sound on a
           thread of its own, the result heard on its channel, and kept.
           The two are the same enveloped sine with a different sustain,
           which a tune can find in seconds -- and the target's is its
           instrument's value, so it is heard only if values are. */
        auto graphWith = [] (const char *sustain)
        {
            return std::string(
                "node ionode { channels = 1; out0 = vca->out; "
                "play = env->play; };\n"
                "io ionode;\n"
                "node freq misc::midi2freq { note = ionode->note; };\n"
                "node osc osc::simple { freq = freq->out; "
                "amp = ionode->velocity; };\n"
                "node env env::adsr { a = 5 ms; d = 200 ms; s = ") +
                sustain + "; r = 100 ms; trigger = ionode->trigger; };\n"
                "node vca mixer::mul { in0 = osc->out; in1 = env->out; };\n";
        };
        const std::string tmp = stagePiece(
                "name \"evolving\";\n"
                "instrument pad {\n    dsp {\n" + graphWith("0.05") +
                "    };\n};\n"
                "instrument ref {\n    dsp {\n"
                "@sus = 0.05;\n@sus.min = 0;\n@sus.max = 1;\n" +
                graphWith("@sus") + "    };\n    sus = 0.7;\n};\n"
                "chain melody {\n"
                "    stage s gen::eno_line { notes = \"A3\"; "
                "period = 1 s; prob = 1; };\n"
                "    sink { instrument = pad; };\n"
                "};\n");

        thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH,
                      TH_DEFAULT_SAMPLES);
        TestComposer *win = new TestComposer(&synth);
        std::string why, before, after;

        pump(10);
        win->activate_action("composer.evolve");
        pump(5);

        const thcInstrument *pad = win->sched_->instrument("pad");

        if (pad != NULL)
            win->sched_->graphText(pad->channel, before);

        const bool started = win->startEvolve("pad", "ref", "", false, why);

        /* Seconds on a desktop; minutes under the sanitizers. The nearest
           so far is listened to once, as the window's Listen does. */
        int listened = 0;

        for (int i = 0; started && i < 6000 && !win->evolveDone(); i++)
        {
            pump(1);
            g_usleep(50000);

            std::string ignored;

            listened += win->listenNearest(ignored);
        }

        const bool heard = started && win->evolveResult(why);

        if (pad != NULL)
            win->sched_->graphText(pad->channel, after);

        check(heard && after != before && !after.empty(),
              "Evolve toward tunes one instrument toward another and puts "
              "the result on its channel");

        if (!heard)
            printf("      %s\n", why.c_str());

        std::vector<std::string> stack;
        std::vector<thcScheduler::GrowthStep> log;

        check(listened > 0 && pad != NULL &&
              win->sched_->growth(pad->channel, stack, log) &&
              stack.size() == 2,
              "...and what was listened to on the way is replaced by it, "
              "not stacked under it");

        const auto trail = win->evolve_->trail();

        check(trail.size() > 1 && trail.back().second < trail[0].second,
              "...and its trail comes nearer than where it started");

        const bool kept = win->keepInstrument("pad", why);

        pump(10);

        const std::string text = readAll(win->workPath_);

        check(kept && text.find("s = 0.05; r") == std::string::npos &&
              win->sched_->instrument("pad") != NULL,
              "...and Keep writes it into the piece, which loads");

        delete win;

        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }

    {
        /* Two chains drawing from the seed, one of them muted. */
        const std::string tmp = stagePiece(
                "name \"wander\";\n"
                "tempo 120;\n"
                "instrument org { dsp \"organ0.dsp\"; };\n"
                "chain high { stage s gen::eno_line { period = 0.1 s;"
                " jitter = 0.05 s; hold = 0.05 s; };"
                " sink { instrument = org; }; };\n"
                "chain low { stage s gen::eno_line { period = 0.1 s; };"
                " sink { instrument = org; }; };\n");

        thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH,
                      TH_DEFAULT_SAMPLES);
        TestComposer *win = new TestComposer(&synth);

        pump(10);
        win->sched_->setMuted(1, true);

        /* What the window plays, from the top, into a file of its own. */
        thcMidiFile played(win->sched_->tempo(), win->sched_->meter());

        thcMidiExport::describe(played, *win->sched_, synth, "wander");

        sigc::connection conn = win->sched_->sigDelivered.connect(
            [&](const thcEvent &ev)
            { played.add(ev, win->sched_->deliveringChain()); });

        win->sched_->start();

        while (win->sched_->now() < 4)
            win->sched_->stepTransport(std::min(0.02,
                                                4 - win->sched_->now()));

        conn.disconnect();
        played.end(win->sched_->now());

        const double nowBefore = win->sched_->now();
        thcMidiExport::Options options = win->exportOptions();
        std::string why;
        double length = 0;

        options.seconds = 4;

        const std::string out = tmp + "/wander.mid";
        const bool ok = win->exportMidi(out, options, why, &length);
        const std::vector<uint8_t> want = played.bytes();
        const std::string got = readBytes(out);

        check(ok && length > 3.99 && length < 4.01,
              "a piece that does not end is exported for the length asked");
        check(ok && got == std::string(want.begin(), want.end()),
              "with the window's seed and mutes, it is what the window "
              "plays");
        check(win->sched_->running() && win->sched_->now() == nowBefore,
              "and the window's transport, running, is not moved");

        options.seed = options.seed + 1;
        win->exportMidi(out, options, why);
        check(readBytes(out) != got, "another seed is another piece");

        win->sched_->stop();
        delete win;

        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }

    return failures;
}

/* A piece whose instrument names a MIDI port, in a window given an output
 * whose one port answers to it: the instrument plays on the device, the
 * editor has a MIDI out section, and choosing "This synth" there puts the
 * instrument's dsp on and keeps the choice as a route. The output's port
 * counts what it is sent instead of sending it, so nothing sounds. */
class NullPort : public gthMidiOut::Port
{
public:
    void send (const uint8_t *, size_t) override { sent++; }
    static int sent;
};

int NullPort::sent = 0;

template <typename W>
static W *
findWidget (Gtk::Widget *root)
{
    if (root == NULL)
        return NULL;

    if (W *w = dynamic_cast<W *>(root))
        return w;

    for (Gtk::Widget *c = root->get_first_child(); c != NULL;
         c = c->get_next_sibling())
        if (W *w = findWidget<W>(c))
            return w;

    return NULL;
}

static Gtk::DropDown *
midiPick (TestComposer *win)
{
    for (Gtk::Widget *c = win->editorBox_.get_first_child(); c != NULL;
         c = c->get_next_sibling())
        if (Gtk::Expander *e = dynamic_cast<Gtk::Expander *>(c))
            if (e->get_label() == "MIDI out")
                return findWidget<Gtk::DropDown>(e);

    return NULL;
}

static int
runMidiOut (const std::string &pluginPath)
{
    const std::string tmp = stagePiece(
            "name \"device\";\n"
            "tempo 120;\n"
            "instrument ext { midi \"Surge\"; midichannel = 2;"
            " dsp \"organ0.dsp\"; };\n"
            "chain line {\n"
            "    stage seq gen::grid { steps = 4; rows = 1; "
            "cells = \"x.x.\"; };\n"
            "    sink { instrument = ext; };\n"
            "};\n"
            "instrument a { dsp \"organ0.dsp\"; };\n"
            "instrument b { dsp \"organ0.dsp\"; };\n"
            "chain fan {\n"
            "    stage seq gen::grid { steps = 4; rows = 1; "
            "cells = \"x...\"; };\n"
            "    sink { instrument = a; };\n"
            "    sink { instrument = b; };\n"
            "};\n");

    if (tmp.empty())
    {
        fail("could not make a scratch piece");
        return failures;
    }

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
    gthMidiOut out([] { return std::vector<std::string>(
                            { "Surge XT:Surge XT MIDI In 128:0" }); },
                   [](const std::string &, std::string &) -> gthMidiOut::Port *
                   { return new NullPort; });

    TestComposer *win = new TestComposer(&synth, false);

    win->setMidiOut(&out);
    win->start();
    win->set_visible(true);
    pump(10);

    int ch = -1;

    for (const thcInstrument &inst : win->sched_->instruments())
        if (inst.name == "ext")
            ch = inst.channel;

    if (ch >= 0 && win->sched_->playsOverMidi(ch) &&
        synth.getChannel(ch) == NULL)
        ok("an instrument whose port answers plays on the device");
    else
        fail("an instrument whose port answers plays on the device");

    /* What picking each part of the piece makes the current channel: none
       for a chain the engine does not sound, and a fan-out's own sink. */
    {
        std::vector<int> picked;
        int chA = -1, chB = -1;
        ComposerCanvas::Selection sel;

        for (const thcInstrument &inst : win->sched_->instruments())
            if (inst.name == "a")
                chA = inst.channel;
            else if (inst.name == "b")
                chB = inst.channel;

        sigc::connection c = win->signal_channel_picked().connect(
            [&picked](int chan) { picked.push_back(chan); });

        /* Pressed where a person presses: the top of each chain's first
           stage box, clear of its picture and its handle. Twice on the
           second chain, the second time on what is already selected. */
        auto pressStage = [win](size_t chain)
        {
            CanvasRect r;

            if (!win->canvas().stageRect(chain, 0, r))
                return;

            win->canvas().pressAt(r.x + r.w / 2.0, r.y + 4, 1, 1);
            win->canvas().releaseAt(r.x + r.w / 2.0, r.y + 4, 1);
        };

        pressStage(0);
        pressStage(1);
        pressStage(1);
        c.disconnect();

        sel.kind = ComposerCanvas::Selection::SINK;
        sel.chain = 1;
        sel.index = 1;

        const int bySink = ComposerCanvas::channelOf(win->sched_, sel);

        if (chA >= 0 && chB >= 0 && chA != chB && bySink == chB &&
            picked == std::vector<int>({ chA, chA }))
            ok("a press picks its chain's first notes channel, again when "
               "pressed again; a sink picks its own; a chain on a device none");
        else
            fail("a press picks its chain's first notes channel, again when "
                 "pressed again; a sink picks its own; a chain on a device none");
    }

    win->setEditing(true);
    pump(10);

    Gtk::DropDown *pick = midiPick(win);

    if (pick != NULL)
        ok("the editor has a MIDI out section with the instrument in it");
    else
        fail("the editor has a MIDI out section with the instrument in it");

    if (pick != NULL)
    {
        pick->set_selected(pick->get_model()->get_n_items() - 1);
        pump(10);

        if (ch >= 0 && !win->sched_->playsOverMidi(ch) &&
            synth.getChannel(ch) != NULL &&
            out.route("Surge") == gthMidiOut::PLAY_ON_SYNTH)
            ok("choosing this synth puts the dsp on and keeps the route");
        else
            fail("choosing this synth puts the dsp on and keeps the route");

        /* A clock check per port: ticked, the output sends clock there. */
        Gtk::CheckButton *clock = NULL;

        for (Gtk::Widget *c = win->editorBox_.get_first_child(); c != NULL;
             c = c->get_next_sibling())
            if (Gtk::Expander *e = dynamic_cast<Gtk::Expander *>(c))
                if (e->get_label() == "MIDI out")
                    clock = findWidget<Gtk::CheckButton>(e);

        if (clock != NULL)
        {
            clock->set_active(true);
            pump(5);
        }

        if (clock != NULL && out.wantsClock() &&
            out.clockPorts() == std::vector<std::string>(
                                    { "Surge XT:Surge XT MIDI In" }))
            ok("a clock check sends MIDI clock to that port");
        else
            fail("a clock check sends MIDI clock to that port");

        if (clock != NULL)
        {
            clock->set_active(false);
            pump(5);
        }

        /* And the status line says so, and where to change it. */
        const std::string status = win->status_->get_text();

        if (status.find("ext: set to play on this synth (Piece Settings, "
                        "MIDI out)") != std::string::npos)
            ok("the status line names an instrument off its device");
        else
        {
            printf("      %s\n", status.c_str());
            fail("the status line names an instrument off its device");
        }

        /* And back to the pattern's own match, from the section as it
           was rebuilt. */
        Gtk::DropDown *again = midiPick(win);

        if (again != NULL)
        {
            again->set_selected(0);
            pump(10);
        }

        if (again != NULL && ch >= 0 && win->sched_->playsOverMidi(ch) &&
            synth.getChannel(ch) == NULL && out.route("Surge").empty())
            ok("and matching the pattern again puts it back on the device, "
               "with the dsp off");
        else
            fail("and matching the pattern again puts it back on the device, "
                 "with the dsp off");
    }

    win->set_visible(false);
    delete win;

    std::error_code ec;

    std::filesystem::remove_all(tmp, ec);

    return failures;
}

/* The piece and the sequence: two documents, each kept while the other is
 * up, and a track's graph changed in the sequence.
 *
 * A staged gen/ with both in it -- a piece as airports.gen, which the
 * composer opens, and a sequence as scratch.gen. The sequence has what the
 * instrument change has to be right about: a drum pattern written with bar
 * lines, which the grid hands back without; a one-row pitched track on an
 * instrument it shares with a six-row one; and a grid with no `rows' line
 * at all, which is the plugin's eight.
 */
static int
runDocuments (const std::string &pluginPath)
{
    const std::string scratch =
        "name \"seq\";\n"
        "instrument bass { dsp \"ebass.dsp\"; };\n"
        "instrument lead { dsp \"ebass.dsp\"; };\n"
        "chain drum {\n"
        "    stage seq gen::grid { steps = 4; rows = 1; "
        "cells = \"x.|..\"; };\n"
        "    sink { channel = 1; };\n"
        "};\n"
        "chain line {\n"
        "    stage seq gen::grid { steps = 4; rows = 1; cells = \"x...\"; };\n"
        "    sink { instrument = bass; };\n"
        "};\n"
        "chain twin {\n"
        "    stage seq gen::grid { steps = 4; rows = 6; "
        "cells = \"..../..../..../..../..../.x..\"; };\n"
        "    sink { instrument = bass; };\n"
        "};\n"
        "chain tall {\n"
        "    stage seq gen::grid { steps = 4; cells = \"x...\"; };\n"
        "    sink { instrument = lead; };\n"
        "};\n";

    const std::string tmp = stagePiece(
            "name \"piece\";\n"
            "chain c {\n"
            "    stage s gen::eno_line { notes = \"C4\"; };\n"
            "    sink { channel = 3; };\n"
            "};\n");

    if (tmp.empty())
    {
        fail("could not make a scratch piece");
        return failures;
    }

    {
        std::ofstream out((tmp + "/scratch.gen").c_str(), std::ios::trunc);

        out << scratch;
    }

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    TestComposer *win = new TestComposer(&synth);
    Gtk::Window *host = new Gtk::Window;

    host->set_default_size(800, 700);
    host->set_child(win->sequencerView());
    host->set_visible(true);
    win->set_visible(true);
    win->setSequencerShown(true);
    pump(8);

    const std::string piecePath = win->genPath_;
    SeqView &seq = win->seq_;

    win->useDocument(Composer::SEQUENCE);
    pump(8);

    check(win->document() == Composer::SEQUENCE &&
          win->genPath_.empty() && seq.trackCount() == 4 &&
          readAll(win->workPath_) == scratch,
          "the sequence opens as a copy of scratch.gen with no file of its "
          "own");

    check(win->saveAct_->get_enabled() && !win->dirty_,
          "...so Save is offered, and goes to Save As");

    /* A tuning set on a sequence's channel from the strip stays when its
       instrument's values are edited, the graph the same. The text is put
       back after, for what follows. */
    {
        const thcInstrument *lead = win->sched_->instrument("lead");
        const int ch = lead != NULL ? lead->channel : -1;
        const std::string was = readAll(win->workPath_);
        const std::string from = "instrument lead { dsp \"ebass.dsp\"; };";
        std::string text = was;
        std::string err;

        gthPatchManager::instance()->setTuning(
            ch, { "seqtest", "150.0 1200.0", "" }, err);

        const size_t at = text.find(from);

        if (at != std::string::npos)
            text.replace(at, from.size(),
                         "instrument lead { dsp \"ebass.dsp\"; amp = 50; };");

        auto write = [win] (const std::string &t)
        {
            std::ofstream out(win->workPath_.c_str(), std::ios::trunc);

            out << t;
        };

        write(text);
        win->structuralReload();
        pump(8);

        const thMidiChan *mc = ch >= 0 ? synth.getChannel(ch) : NULL;
        gthPatchManager::PatchFile *p = gthPatchManager::instance()->getPatch(ch);

        check(at != std::string::npos && err.empty() && mc != NULL &&
              mc->tuning() != NULL &&
              std::fabs(mc->tuning()->pitch(61) - 61.5) < 1e-9 &&
              p != NULL && p->doc.tuningName == "seqtest",
              "a sequence instrument rebuilt over its graph keeps the tuning "
              "set on its channel");

        write(was);
        win->structuralReload();
        gthPatchManager::instance()->setTuning(ch, thTuningText(), err);
        pump(8);
        win->dirty_ = false;
    }

    /* A gesture off the end of the drum's grid, whose file spells its
       pattern with a bar line the grid does not hand back. */
    if (Gtk::DrawingArea *drum = seq.trackArea(0))
    {
        const double past = drum->get_width() + 10;

        seq.input(0, THC_IN_PRESS, past, 5, 1);
        seq.input(0, THC_IN_RELEASE, past, 5, 1);
        seq.signal_edited().emit(0, 0);
        pump(2);
    }

    check(!win->dirty_ && readAll(win->workPath_) == scratch,
          "a gesture that changes nothing on a pattern with bar lines "
          "writes nothing");

    /* A graph the name of which cannot be written: refused before any
       track is reshaped. */
    check(!win->setTrackInstrument(1, 0, "a\"b.dsp", true) &&
          readAll(win->workPath_) == scratch,
          "a graph whose name cannot be written leaves the file as it was");

    /* The one-row line made pitched: a ladder of six, grown upward, its
       note kept on the bottom row. Its twin plays the same instrument and
       is six rows already, so it keeps them. */
    check(win->setTrackInstrument(1, 0, "ebass.dsp", true),
          "a pitched graph can be chosen for a one-row track");
    pump(8);

    {
        const std::string text = readAll(win->workPath_);
        const std::string line = chainText(text, "line");
        const std::string twin = chainText(text, "twin");

        check(line.find("rows = 6;") != std::string::npos &&
              line.find("\"..../..../..../..../..../x...\"") !=
                  std::string::npos &&
              twin.find("rows = 6;") != std::string::npos,
              "...and the track grows to six rows over its root, and the "
              "one sharing its instrument keeps its six");
    }

    /* And a drum for the same instrument: both tracks on it go to a strip,
       each keeping its own bottom row. */
    check(win->setTrackInstrument(1, 0, "kick909.dsp", false),
          "a drum can be chosen for a track");
    pump(8);

    {
        const std::string text = readAll(win->workPath_);
        const std::string line = chainText(text, "line");
        const std::string twin = chainText(text, "twin");

        check(text.find("dsp \"kick909.dsp\"") != std::string::npos &&
              line.find("rows = 1;") != std::string::npos &&
              line.find("\"x...\"") != std::string::npos &&
              twin.find("rows = 1;") != std::string::npos &&
              twin.find("\".x..\"") != std::string::npos,
              "...and every track playing that instrument becomes a strip "
              "over its own root row");
    }

    /* The grid with no `rows' line is eight rows, the plugin's own; a
       pitched graph keeps them, and writes no line. */
    check(win->setTrackInstrument(3, 0, "ebass.dsp", true),
          "a pitched graph can be chosen for a grid with no rows line");
    pump(8);

    check(chainText(readAll(win->workPath_), "tall").find("rows") ==
              std::string::npos &&
          seq.trackArea(3) != NULL &&
          seq.trackArea(3)->get_content_height() == 8 * 24,
          "...and it keeps the eight rows it has");

    /* A note drawn on the drum, never written down, and the document put
       away: it goes into the sequence's text rather than with the
       scheduler. */
    if (Gtk::DrawingArea *drum = seq.trackArea(0); laidOut(drum))
    {
        const double x = drum->get_width() * 3.5 / 4;
        const double y = drum->get_height() / 2.0;

        seq.input(0, THC_IN_PRESS, x, y, 1);
        seq.input(0, THC_IN_RELEASE, x, y, 1);
    }

    win->useDocument(Composer::PIECE);
    pump(8);

    check(win->document() == Composer::PIECE &&
          win->genPath_ == piecePath && !win->dirty_ &&
          win->doc_.name == "piece",
          "piece mode's document comes back as it was left");

    win->useDocument(Composer::SEQUENCE);
    pump(8);

    check(chainText(readAll(win->workPath_), "drum").find("\"x..x\"") !=
              std::string::npos && win->dirty_,
          "...and the sequence with the note drawn before the switch, and "
          "its unsaved edits");

    /* A change of graph and the document put away before its reload has
       run: the reload is the sequence's, and so is the edit it marks. */
    win->setTrackInstrument(3, 0, "kick909.dsp", false);
    win->useDocument(Composer::PIECE);

    check(!win->dirty_ && win->doc_.name == "piece",
          "a switch with a reload still queued leaves the piece clean");

    pump(8);
    win->useDocument(Composer::SEQUENCE);
    pump(8);

    check(win->dirty_ &&
          chainText(readAll(win->workPath_), "tall").find("rows = 1;") !=
              std::string::npos,
          "...and the sequence keeps the edit, marked unsaved");

    /* Revert: the sequence has no file, so it goes back to what it
       started from. */
    win->activate_action("composer.revert");
    pump(8);

    check(readAll(win->workPath_) == scratch && !win->dirty_ &&
          win->genPath_.empty(),
          "Revert takes the sequence back to scratch.gen, still with no "
          "file of its own");

    host->unset_child();
    delete host;
    delete win;
    pump(2);

    {
        std::error_code ec;

        std::filesystem::remove_all(tmp, ec);
    }

    return failures;
}

/* The session: the piece's sections as a grid, driven through its cells,
 * its keys and its form. What each act writes is read back from the file,
 * and a refused one leaves it as it was.
 */
static const char *const SESSION_CHAINS =
    "instrument a { dsp \"organ0.dsp\"; };\n"
    "chain lead {\n"
    "    input midi;\n"
    "    stage seq gen::grid { notes = \"C3 E3\"; period = 1 beats; "
    "steps = 8; rows = 1; cells = \"........\"; listen = 1; };\n"
    "    sink { instrument = a; };\n"
    "};\n"
    "chain hand {\n"
    "    stage src gen::euclid { steps = 4; fills = 1; rotate = 0; "
    "notes = \"C2\"; period = 1 beats; hold = 0.2 beats; vel = 100; };\n"
    "    sink { knob = @act; };\n"
    "};\n";

static int
runSession (const std::string &pluginPath)
{
    const std::string head = "name \"s\";\ntempo 120;\n@act = 1;\n";
    const std::string form =
        "section intro 2 bars { lead = 0.75; };\n"
        "section verse 2 bars { @act = 2; };\n"
        "section out 1 bars { };\n";
    const std::string tmp = stagePiece(head + form + SESSION_CHAINS);

    if (tmp.empty())
    {
        fail("could not make a scratch piece");
        return failures;
    }

    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);
    TestComposer *win = new TestComposer(&synth);
    SessionView &view = win->sessionView();
    std::vector<int> picked;

    win->signal_channel_picked().connect(
        [&picked] (int c) { picked.push_back(c); });
    win->setSessionShown(true);
    win->set_visible(true);
    pump(10);

    auto text = [win] { return readAll(win->workPath_); };
    auto has = [&text] (const char *what)
    { return text().find(what) != std::string::npos; };

    /* The sections in order, as the grid shows them. */
    auto names = [&view]
    {
        std::string out;

        for (int c = 1; c <= view.columns(); c++)
        {
            const std::string said = view.spoken(0, c);

            out += (c > 1 ? " " : "") + said.substr(0, said.find(','));
        }

        return out;
    };

    /* The grid's sections the scheduler's, and one Tab stop. */
    auto sound = [win, &view, &names]
    {
        std::string live;
        int stops = 0;

        for (const thcSection &s : win->sched_->sections())
            live += (live.empty() ? "" : " ") + s.name;

        for (int r = 0; r <= view.rows(); r++)
            for (int c = 0; c <= view.columns(); c++)
                if (view.cell(r, c) != NULL && view.cell(r, c)->get_focusable())
                    stops++;

        if (live != names() || stops != 1)
            printf("      grid \"%s\", playing \"%s\", %d Tab stops\n",
                   names().c_str(), live.c_str(), stops);

        return live == names() && stops == 1;
    };
    auto button = [&view] (const char *label) -> Gtk::Button *
    {
        std::vector<Gtk::Button *> all;

        collect(static_cast<Gtk::Widget *>(&view), all);

        for (Gtk::Button *b : all)
            if (b->get_label() == label)
                return b;

        return NULL;
    };
    auto click = [&button] (const char *label)
    {
        Gtk::Button *b = button(label);

        if (b == NULL || !b->is_sensitive())
        {
            printf("      no button %s to press\n", label);
            return;
        }

        g_signal_emit_by_name(b->gobj(), "clicked");
        pump(6);
    };
    std::vector<Gtk::Entry *> fields;

    collect(static_cast<Gtk::Widget *>(&view), fields);

    auto enter = [] (Gtk::Entry *e, const char *what)
    {
        e->set_text(what);
        g_signal_emit_by_name(e->gobj(), "activate");
        pump(6);
    };
    auto key = [&view] (guint k, Gdk::ModifierType m = Gdk::ModifierType())
    {
        const bool took = view.key(k, m);

        pump(3);
        return took;
    };
    /* The composer's own draw timer, gone round. */
    auto drawn = []
    {
        for (int i = 0; i < 12; i++)
        {
            g_usleep(10000);
            pump(1);
        }
    };

    /* A value typed in the cell the keyboard is on. */
    auto type = [&] (const char *what)
    {
        key(GDK_KEY_Return);

        std::vector<Gtk::Entry *> now;

        collect(static_cast<Gtk::Widget *>(&view), now);

        for (Gtk::Entry *e : now)
            if (std::find(fields.begin(), fields.end(), e) == fields.end())
            {
                if (what != NULL)
                    e->set_text(what);

                g_signal_emit_by_name(e->gobj(), "activate");
                pump(6);
                return;
            }

        printf("      no entry to type %s into\n", what);
    };

    check(view.rows() == 3 && view.columns() == 3 && sound() &&
          view.spoken(1, 1) == "lead in intro: 0.75" &&
          view.spoken(1, 2) == "lead in verse: 1, not written" &&
          view.spoken(3, 1) == "@act in intro: not set" &&
          view.spoken(3, 2) == "@act in verse: 2",
          "the session has a column per section and a row per chain and "
          "knob, each cell saying what is written there");

    /* The canvas's lane shows the levels, and sends a press here. */
    {
        const std::string was = text();
        const bool dirty = win->dirty_;
        int shown = 0;
        double x, y;
        sigc::connection asked = win->signal_show_session().connect(
            [&shown] { shown++; });

        win->dirty_ = false;

        if (!win->canvas_->sectionCell(1, 0, x, y))
            fail("the canvas has no cell for lead in verse");
        else
        {
            win->canvas_->pressAt(x, y, 1, 1);
            pump(3);
            check(shown == 1 && view.cell(1, 2)->is_focus() &&
                  text() == was && !win->dirty_ &&
                  win->sched_->sectionLevelOf(1, "lead") == 1,
                  "a level pressed on the canvas asks for the session, at "
                  "that cell, and changes nothing");
        }

        win->dirty_ = dirty;
        asked.disconnect();
    }

    /* Levels and values, with the piece playing on. */
    win->sched_->start();
    win->sched_->stepTransport(0.5);

    const double before = win->sched_->now();

    view.press(1, 1, false);
    pump(6);
    check(has("lead = 0;") && win->sched_->sectionLevelOf(0, "lead") == 0 &&
          view.spoken(1, 1) == "lead in intro: 0, off" && win->dirty_,
          "a click turns a chain off in a section, in the file and live, "
          "and the piece has something to save");
    view.press(1, 1, false);
    pump(6);
    check(has("lead = 0.75;") && win->sched_->sectionLevelOf(0, "lead") == 0.75,
          "...and the next puts back the level it had");
    type("1.2");
    check(has("lead = 1.2;") && win->sched_->sectionLevelOf(0, "lead") == 1.2 &&
          view.cell(1, 1)->is_focus(),
          "Enter types a level, which may pass 1, and the keyboard stays");

    {
        const std::string was = text();

        type("loud");
        check(text() == was && view.said() == "loud is not a number",
              "what is not a number is refused, and says so");
        type("-1");
        check(text() == was && view.said() == "a level is 0 or more",
              "...and so is a level below 0");
        key(GDK_KEY_Return);
        key(GDK_KEY_Escape);
        check(text() == was && view.cell(1, 1)->get_visible() && sound(),
              "Escape leaves the cell as it was");
        key(GDK_KEY_Return);
        button("_Add")->grab_focus();
        pump(6);
        check(text() == was && view.cell(1, 1)->get_visible() &&
              button("_Add")->is_focus() && sound(),
              "...and so does going elsewhere, which keeps the focus");
        view.press(1, 0, false);
        key(GDK_KEY_Right);
        key(GDK_KEY_Return);
        view.press(3, 1, false);
        pump(6);
        check(view.cell(1, 1)->get_visible() &&
              !view.cell(3, 1)->get_visible(),
              "a click on a knob's cell while typing in another types there");
        key(GDK_KEY_Escape);
        check(text() == was && view.cell(3, 1)->is_focus() && sound(),
              "...and leaves both as they were");
        picked.clear();
    }

    key(GDK_KEY_End, Gdk::ModifierType::CONTROL_MASK);
    key(GDK_KEY_Left);
    check(view.cell(3, 2)->is_focus() && sound(),
          "the arrows, Home and End move the keyboard in the grid");
    type("-3");
    check(has("@act = -3;") && win->sched_->sections()[1].knobs.size() == 1 &&
          win->sched_->sections()[1].knobs[0].second == -3,
          "a knob's value is typed, in the file and live");
    type("0.12345");
    win->dirty_ = false;
    {
        const std::string was = text();

        type(NULL);
        check(has("@act = 0.12345;") && text() == was && !win->dirty_,
              "Enter on a value not typed over keeps every digit, and is no "
              "edit");
    }
    win->dirty_ = true;
    view.press(3, 1, false);
    type("0.5");
    win->sched_->stepTransport(0.01);
    check((*win->sched_->knob("act"))[0] == 0.5f,
          "a knob's value in the section playing is heard at once");
    view.press(3, 1, false);
    key(GDK_KEY_Escape);
    key(GDK_KEY_Delete);
    key(GDK_KEY_Right);
    key(GDK_KEY_Delete);
    check(!has("@act = 0.12345;") && win->sched_->sections()[1].knobs.empty() &&
          view.spoken(3, 2) == "@act in verse: not set",
          "...and Delete takes it out of the section");
    check(win->sched_->running() && win->sched_->now() >= before,
          "none of which stopped or rewound the piece");

    /* Cues. */
    view.press(0, 3, false);
    check(win->sched_->cuedSection() == 2 &&
          view.said() == "out cued for the end of this section",
          "a heading cues its section for the end of the one playing");
    view.press(0, 2, true);
    check(win->sched_->cuedSection() == 1 &&
          view.said() == "verse cued for the next bar",
          "...and with Shift for the next bar, in place of the last cue");
    drawn();
    check(view.spoken(0, 2).find(", cued") != std::string::npos,
          "...and is marked");
    win->sched_->stepTransport(2);
    drawn();
    check(win->sched_->sectionAt(win->sched_->now()) == 1 &&
          view.said() == "verse starts" &&
          view.spoken(0, 2) == "verse, 2 bars, playing",
          "a cued section is said as it starts");
    win->sched_->halt();
    view.press(0, 3, false);
    check(win->sched_->sectionAt(win->sched_->now()) == 2 &&
          win->sched_->cuedSection() == -1,
          "stopped, a heading goes to its section");

    /* A row's name. */
    view.press(1, 0, false);

    const int lead = win->sched_->instruments().at(0).channel;

    view.press(2, 0, false);
    check(picked == std::vector<int>({ lead }) &&
          view.said() == "hand plays no channel",
          "a chain's name picks its channel, and one with none says so");
    view.setCurrentChannel(lead);
    check(view.cell(1, 0)->get_text() == "\xe2\x96\xb8 lead" &&
          view.cell(2, 0)->get_text() == "hand",
          "the chain on the current channel is marked");

    /* The form, each made to the section the keyboard is in, which it
       stays with. Every one rewinds. */
    view.press(1, 2, false);

    struct Act
    {
        const char *what;
        std::function<void ()> act;
        const char *names, *chosen, *line;
    };
    std::vector<Gtk::CheckButton *> holds;
    std::vector<Gtk::DropDown *> ends;

    collect(static_cast<Gtk::Widget *>(&view), holds);
    collect(static_cast<Gtk::Widget *>(&view), ends);

    const Act acts[] = {
        { "Add", [&] { click("_Add"); }, "intro verse part out", "part",
          "section part 1 bars" },
        { "a new name", [&] { enter(fields[0], "bridge"); },
          "intro verse bridge out", "bridge", "section bridge 1 bars" },
        { "a new length", [&] { enter(fields[1], "8 beats"); },
          "intro verse bridge out", "bridge", "section bridge 8 beats" },
        { "Hold", [&] { holds.at(0)->set_active(true); pump(6); },
          "intro verse bridge out", "bridge", "section bridge 8 beats hold" },
        { "Duplicate", [&] { click("_Duplicate"); },
          "intro verse bridge bridge2 out", "bridge2",
          "section bridge2 8 beats hold" },
        { "Earlier", [&] { click("_Earlier"); },
          "intro verse bridge2 bridge out", "bridge2", "section bridge2" },
        { "Later", [&] { click("_Later"); },
          "intro verse bridge bridge2 out", "bridge2", "section bridge2" },
        { "an ending", [&] { ends.at(0)->set_selected(1); pump(6); },
          "intro verse bridge bridge2 out", "bridge2", "section end;" },
        { "a loop", [&] { ends.at(0)->set_selected(3); pump(6); },
          "intro verse bridge bridge2 out", "bridge2",
          "section loop verse;" },
        { "Remove", [&] { click("Re_move"); }, "intro verse bridge out",
          "out", "section loop verse;" },
    };

    for (const Act &a : acts)
    {
        win->sched_->start();
        win->sched_->stepTransport(3);
        win->sched_->halt();

        const std::string was = text();

        a.act();

        const bool made = text() != was && names() == a.names && sound() &&
                          has(a.line) && fields[0]->get_text() == a.chosen;

        if (!made)
            printf("      sections \"%s\", chosen \"%s\", said \"%s\"\n%s",
                   names().c_str(), fields[0]->get_text().c_str(),
                   view.said().c_str(), text().c_str());

        check(made && win->sched_->now() == 0,
              (std::string("the session's form: ") + a.what +
               " is written, played from the top, and keeps the section "
               "it was made to").c_str());
    }

    /* Another piece while a field is being typed in, and one read while the
       pane is hidden. */
    {
        const std::string was = text();
        const std::string other =
            head + "section solo 3 bars { };\n" + SESSION_CHAINS;

        for (const bool hidden : { false, true })
        {
            if (hidden)
                win->setSessionShown(false);

            fields[0]->grab_focus();
            fields[0]->set_text("half");
            std::ofstream(win->workPath_.c_str(), std::ios::trunc) << other;
            win->structuralReload();
            pump(8);

            if (hidden)
            {
                check(names() != "solo", "a hidden session is not read");
                win->setSessionShown(true);
            }

            check(names() == "solo" && fields[0]->get_text() == "solo" &&
                  fields[1]->get_text() == "3 bars" && sound(),
                  hidden ? "...and is as it comes up"
                         : "another piece's section replaces what was being "
                           "typed about the last one's");
            std::ofstream(win->workPath_.c_str(), std::ios::trunc) << was;
            win->structuralReload();
            pump(8);
        }
    }

    /* An edit made before a waiting reload has run. */
    win->scheduleReload(false);
    view.press(1, 1, false);
    pump(8);
    check(win->dirty_, "an edit made while a reload waits is still unsaved");
    view.press(0, view.columns(), false);
    win->sched_->reset();

    /* What a grid recorded is written down before the reload that would
       lose it. */
    win->sched_->start();
    win->sched_->stepTransport(0.1);
    win->keyOn(lead, 48, 90);
    win->sched_->halt();

    const bool empty = has("cells = \"........\"");

    /* The grid's chain gone from the file, so its notes have nowhere to
       be written. */
    {
        const std::string was = text();
        std::string without = was;

        without.replace(without.find("chain lead"), 10, "chain gone");
        std::ofstream(win->workPath_.c_str(), std::ios::trunc) << without;
        view.say("");
        click("_Duplicate");
        check(text() == without && !win->reloadPending_ &&
              view.said().find("could not be written") != std::string::npos,
              "notes that cannot be written down refuse the edit, which "
              "says why");
        std::ofstream(win->workPath_.c_str(), std::ios::trunc) << was;
    }

    click("_Duplicate");
    check(empty && !has("cells = \"........\"") &&
          names().find("out2") != std::string::npos,
          "a new section keeps what a grid recorded");

    /* A cue knob names sections by number: nothing is reordered. */
    std::ofstream(win->workPath_.c_str(), std::ios::trunc)
        << head + form + SESSION_CHAINS + "cue @act 1 bars;\n";
    win->structuralReload();
    pump(8);
    view.press(0, 2, false);
    win->sched_->reset();
    win->dirty_ = false;

    const std::string was = text();

    for (const char *b : { "_Add", "_Duplicate", "Re_move", "_Earlier",
                           "_Later" })
    {
        view.say("");
        click(b);
        check(text() == was && !win->dirty_ && sound() &&
              view.said().find("@act picks this piece's sections by number")
                  == 0,
              (std::string("under a cue knob ") + (b[0] == '_' ? b + 1 : b) +
               " is refused, changes nothing and says why").c_str());
    }

    view.press(2, 1, false);
    pump(6);
    check(text() == was && !win->dirty_ &&
          win->editAsked_.find("muting hand in intro") == 0,
          "muting the chain that drives the cue asks first, and No changes "
          "nothing");
    {
        std::ofstream(win->workPath_.c_str(), std::ios::app) << "@late = 1;\n";

        const std::string changed = text();

        win->editHeld_();
        pump(6);
        check(text() == changed && !win->dirty_,
              "...and Yes to a piece that has changed since changes nothing");
        std::ofstream(win->workPath_.c_str(), std::ios::trunc) << was;
    }
    win->editAnswer_ = true;
    view.press(2, 1, false);
    pump(6);
    check(has("hand = 0;"), "...and Yes mutes it");

    /* None, then the first. */
    std::ofstream(win->workPath_.c_str(), std::ios::trunc)
        << head + SESSION_CHAINS;
    win->structuralReload();
    pump(8);

    const bool bare = view.columns() == 0 && view.cell(0, 1) == NULL;

    click("_Add");
    check(bare && names() == "part" && sound(),
          "Add makes the first section of a piece with none");
    click("Re_move");
    check(view.columns() == 0 && !has("section "),
          "...and Remove takes the last out");

    win->set_visible(false);
    delete win;

    std::error_code ec;

    std::filesystem::remove_all(tmp, ec);

    return failures;
}

int
main (int argc, char **argv)
{
    std::string pluginPath = PLUGIN_PATH;
    const char *genFile = NULL;

    for (int i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "-p"))
        {
            if (++i >= argc)
                return 2;

            pluginPath = argv[i];
        }
        else
            genFile = argv[i];
    }

    if (pluginPath.empty() || pluginPath[pluginPath.size() - 1] != '/')
        pluginPath += '/';

    /* Skipped rather than failed where there is no display, and checked
       before Gtk::Application::create because GTK's answer to no display
       is to abort -- which reads as a crash rather than as a machine
       without a screen. Same reasoning as editorcheck's, which is where
       this was copied from on purpose: two harnesses skipping in two
       different ways would be one more thing to keep straight. */
    if (getenv("DISPLAY") == NULL && getenv("WAYLAND_DISPLAY") == NULL)
    {
        printf("skipped: no display (run under xvfb-run to exercise this)\n");
        return 0;
    }

    Glib::RefPtr<Gtk::Application> app =
        Gtk::Application::create("org.metaphonic.thinksynth.composercheck",
                                 Gio::Application::Flags::NON_UNIQUE);

    int rc = 0;

    app->signal_activate().connect(
        [&]()
        {
            rc = run(pluginPath, genFile);

            if (rc == 0)
                rc = runRefused(pluginPath);

            if (rc == 0)
                rc = runManyInstruments(pluginPath);

            if (rc == 0)
                rc = runMidiIn(pluginPath);

            if (rc == 0)
                rc = runSequencer(pluginPath);

            if (rc == 0)
                rc = runDocuments(pluginPath);

            if (rc == 0)
                rc = runSession(pluginPath);

            if (rc == 0)
                rc = runKeepDrift(pluginPath);

            if (rc == 0)
                rc = runRings(pluginPath);

            if (rc == 0)
                rc = runExportMidi(pluginPath);

            if (rc == 0)
                rc = runMidiOut(pluginPath);

            if (rc == 0)
                closeWithIdlesPending(pluginPath);

            if (rc == 0)
                browserFilter();
        });

    app->run();

    printf("\n%d checks, %d failed\n", checks, failures);

    return rc;
}
