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
#include <string.h>
#include <unistd.h>   /* access -- can the source be written back? */

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <fstream>
#include <sstream>

#include <gtkmm.h>

#include "think.h"

#include "../NodeGraph.h"
#include "../NodeLayout.h"
#include "../NodeEdit.h"
#include "NodeCanvasWidget.h"
#include "NodeParamsView.h"
#include "NodePalette.h"
#include "../NodeCatalog.h"
#include "NodeEditor.h"
#include "thTemplates.h"

#include "thUtil.h"
#include "Dialogs.h"
#include "Access.h"


NodeEditor::NodeEditor (thSynth *synth)
    : Gtk::Box(Gtk::Orientation::VERTICAL),
      synth_(synth), tree_(NULL), channel_(-1), selStatus_(false),
      newBtn_("New..."),
      saveBtn_("Save graph"), saveAsBtn_("Save As..."),
      revertBtn_("Revert graph"),
      paletteWidth_(210), paramsWidth_(240), pendingParams_(-1),
      gestures_(0)
{
    toolbar_.set_spacing(4);
    toolbar_.set_margin_start(4);
    toolbar_.set_margin_end(4);
    toolbar_.set_margin_top(4);
    toolbar_.set_margin_bottom(4);
    /* Where the window title used to be. A widget has no title bar, and the
       filename and the dirty marker still have to be somewhere -- they say
       which file every edit is to. At the start of the status line, which
       has the pane's width: the toolbar has none to spare. */
    titleLbl_.set_xalign(0.0);
    titleLbl_.set_ellipsize(Pango::EllipsizeMode::START);
    titleLbl_.set_width_chars(6);
    titleLbl_.set_max_width_chars(40);
    titleLbl_.set_margin_start(6);

    /* A box packs in one direction now -- there is no pack_end -- so the
       right-hand group is reached by appending everything in the order it is
       read and putting an expanding nothing between the two halves. That is
       the widget GTK4 leaves you for the job, and it is at least honest about
       what pack_end was doing. */
    /* The three panels' toggles first, where the toolbar starts: it
       scrolls sideways in a pane narrower than all of it, and the far end
       is what goes out of sight. Then the file and what is done to it, the
       graph, and the view -- icons where a word would not fit, each named
       for a screen reader and a tooltip. New, Save As and Revert go in a
       menu: they are asked for far less often than Save. */
    toolbar_.append(paletteBtn_);
    toolbar_.append(paramsBtn_);
    toolbar_.append(listBtn_);
    toolbar_.append(*manage(new Gtk::Separator(Gtk::Orientation::VERTICAL)));

    {
        Gtk::Box *menu = manage(new Gtk::Box(Gtk::Orientation::VERTICAL, 2));

        for (Gtk::Button *b : { &newBtn_, &saveAsBtn_, &revertBtn_ })
        {
            b->set_has_frame(false);
            b->signal_clicked().connect([this] { filePopover_.popdown(); });
            menu->append(*b);
        }

        filePopover_.set_child(*menu);
        fileBtn_.set_label("File");
        fileBtn_.set_popover(filePopover_);
        fileBtn_.set_tooltip_text("New, Save As and Revert");
        toolbar_.append(fileBtn_);
    }

    toolbar_.append(saveBtn_);
    toolbar_.append(undoBtn_);
    toolbar_.append(redoBtn_);
    toolbar_.append(*manage(new Gtk::Separator(Gtk::Orientation::VERTICAL)));
    toolbar_.append(deleteBtn_);
    toolbar_.append(arrangeBtn_);

    {
        Gtk::Box *gap = manage(new Gtk::Box(Gtk::Orientation::HORIZONTAL));

        gap->set_hexpand(true);
        toolbar_.append(*gap);
    }

    toolbar_.append(zoomOutBtn_);
    toolbar_.append(zoomResetBtn_);
    toolbar_.append(zoomInBtn_);
    toolbar_.append(zoomFitBtn_);

    for (auto [b, icon, name] :
         { std::tuple<Gtk::Button *, const char *, const char *>(
               &deleteBtn_, "edit-delete-symbolic", "Delete node"),
           std::tuple<Gtk::Button *, const char *, const char *>(
               &arrangeBtn_, "view-grid-symbolic", "Auto-arrange"),
           std::tuple<Gtk::Button *, const char *, const char *>(
               &zoomOutBtn_, "zoom-out-symbolic", "Zoom out"),
           std::tuple<Gtk::Button *, const char *, const char *>(
               &zoomResetBtn_, "zoom-original-symbolic", "Actual size"),
           std::tuple<Gtk::Button *, const char *, const char *>(
               &zoomInBtn_, "zoom-in-symbolic", "Zoom in"),
           std::tuple<Gtk::Button *, const char *, const char *>(
               &zoomFitBtn_, "zoom-fit-best-symbolic", "Fit the graph"),
           std::tuple<Gtk::Button *, const char *, const char *>(
               &paletteBtn_, "sidebar-show-symbolic", "Palette"),
           std::tuple<Gtk::Button *, const char *, const char *>(
               &paramsBtn_, "sidebar-show-right-symbolic", "Parameters"),
           std::tuple<Gtk::Button *, const char *, const char *>(
               &listBtn_, "view-list-bullet-symbolic", "List") })
    {
        b->set_icon_name(icon);
        nameAs(*b, name);
        b->set_tooltip_text(name);
    }

    /* Both panels start collapsed, so the graph has the pane: the editor
       is one pane of a window now, not a window of its own, and the graph
       is what it is opened to look at. Set before the toggles' handlers
       are connected, below, so this is the state and not a change to
       it. */
    paletteBtn_.set_active(false);
    paramsBtn_.set_active(false);
    palette_.set_visible(false);
    paramScroll_.set_visible(false);
    paletteBtn_.set_tooltip_text("Show or hide the plugin palette");
    paramsBtn_.set_tooltip_text("Show or hide the parameter panel");
    listBtn_.set_tooltip_text("Show or hide the graph as a list of its "
                              "nodes and wires");
    listBtn_.set_active(false);
    outlineScroll_.set_visible(false);
    listBtn_.signal_toggled().connect([this]
    {
        outlineScroll_.set_visible(listBtn_.get_active());
        refreshOutline();
    });

    boxList_.set_selection_mode(Gtk::SelectionMode::SINGLE);
    nameAs(boxList_, "Nodes");
    /* Selected, not only activated: arrows move the selection, and the
       wiring under the list has to be about the row they are on. */
    boxList_.signal_row_selected().connect([this](Gtk::ListBoxRow *row)
    {
        const int i = row == NULL ? -1 : row->get_index();

        if (i >= 0 && i < (int)listed_.size() &&
            canvas_.selected() != listed_[i])
            canvas_.setSelected(listed_[i]);
    });
    wiring_.set_spacing(4);
    outline_.set_spacing(6);
    outline_.set_margin(6);
    outline_.append(boxList_);
    outline_.append(wiring_);
    outlineScroll_.set_policy(Gtk::PolicyType::NEVER,
                              Gtk::PolicyType::AUTOMATIC);
    outlineScroll_.set_child(outline_);
    outlineScroll_.set_size_request(-1, 120);

    scroller_.set_policy(Gtk::PolicyType::AUTOMATIC, Gtk::PolicyType::AUTOMATIC);
    scroller_.set_child(canvas_);

    /* The canvas takes the focus on a click, and a viewport scrolls to show
       what has it: all of the canvas, from its top-left corner. */
    if (Gtk::Viewport *v = dynamic_cast<Gtk::Viewport *>(scroller_.get_child()))
        v->set_scroll_to_focus(false);

    /* A floor for the graph. The panels either side keep their widths as
       the editor narrows -- the paned gives the canvas what is left -- and
       with nothing under it the graph went to a sliver long before the
       editor stopped getting narrower. */
    scroller_.set_size_request(160, -1);

    /* Palette on the left, canvas in the middle, parameters on the right --
       the order things are used in: pick, place, adjust. */
    /* pack1/pack2 with their resize and shrink flags are gone; a GTK4 paned
       takes a child for each side and the two flags are properties on it.
       resize=false, shrink=false for the palette is set_resize_start_child
       and set_shrink_start_child both off. */
    outer_.set_start_child(palette_);
    outer_.set_resize_start_child(false);
    outer_.set_shrink_start_child(false);
    outer_.set_end_child(split_);
    outer_.set_resize_end_child(true);
    outer_.set_shrink_end_child(false);
    outer_.set_position(paletteWidth_);

    /* The list under the canvas, when it is asked for. A group, since
       GTK's own role for a paned, generic, takes no name. */
    canvasBox_.append(pathBar_);
    canvasBox_.append(scroller_);
    scroller_.set_vexpand(true);
    pathBar_.set_spacing(6);
    pathBar_.set_visible(false);
    pathBar_.property_accessible_role() = Gtk::Accessible::Role::GROUP;
    nameAs(pathBar_, "Where you are");
    graphSplit_.set_start_child(canvasBox_);
    graphSplit_.set_resize_start_child(true);
    graphSplit_.set_shrink_start_child(false);
    graphSplit_.set_end_child(outlineScroll_);
    graphSplit_.set_resize_end_child(false);
    graphSplit_.set_shrink_end_child(false);
    graphSplit_.property_accessible_role() = Gtk::Accessible::Role::GROUP;
    nameAs(graphSplit_, "Graph and list");

    split_.set_start_child(graphSplit_);
    split_.set_resize_start_child(true);
    split_.set_shrink_start_child(false);
    /* Vertically only: the panel's rows wrap into whatever width the pane
       gives them, so a horizontal bar would mean the wrapping had failed
       rather than that there was more to see. */
    paramScroll_.set_policy(Gtk::PolicyType::NEVER,
                            Gtk::PolicyType::AUTOMATIC);
    paramScroll_.set_propagate_natural_width(true);
    paramScroll_.set_child(params_);

    split_.set_end_child(paramScroll_);
    split_.set_resize_end_child(false);
    split_.set_shrink_end_child(false);

    /* No starting position here. It used to be 520 -- measured from the left,
       so it said "the canvas gets 520 pixels" and handed the parameter panel
       everything else, which on a wide window was most of it. What it should
       say is that the panel gets the width it asks for; that needs the paned's
       own width, so it waits for the first allocation. */
    split_.property_position().signal_changed().connect(
        sigc::mem_fun(*this, &NodeEditor::onSplitAllocate));
    split_.signal_map().connect(
        sigc::mem_fun(*this, &NodeEditor::onSplitAllocate));

    status_.set_xalign(0.0);
    status_.set_margin_start(6);
    status_.set_margin_end(6);
    status_.set_margin_top(2);
    status_.set_margin_bottom(2);

    toolbarScroll_.set_policy(Gtk::PolicyType::AUTOMATIC,
                              Gtk::PolicyType::NEVER);
    toolbarScroll_.set_child(toolbar_);
    append(toolbarScroll_);
    outer_.set_vexpand(true);
    append(outer_);

    {
        Gtk::Box *foot = manage(new Gtk::Box(Gtk::Orientation::HORIZONTAL, 0));

        status_.set_hexpand(true);
        foot->append(titleLbl_);
        foot->append(*manage(new Gtk::Separator(Gtk::Orientation::VERTICAL)));
        foot->append(status_);
        append(*foot);
    }

    arrangeBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onArrange));
    saveBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onSave));
    saveAsBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onSaveAs));
    revertBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onRevert));
    undoBtn_.set_icon_name("edit-undo-symbolic");
    redoBtn_.set_icon_name("edit-redo-symbolic");
    undoBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onUndo));
    redoBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onRedo));
    nameAs(undoBtn_, "Undo");
    nameAs(redoBtn_, "Redo");

    /* The editor's own, not the application's: it is a pane that can move
       to a window of its own, and the keys go with it. Heard before the
       field with the focus, whose text would take Ctrl+Z for itself. */
    Glib::RefPtr<Gtk::ShortcutController> keys =
        Gtk::ShortcutController::create();

    for (auto [trigger, act] :
         { std::pair<const char *, void (NodeEditor::*)(void)>(
               "<Primary>z", &NodeEditor::onUndo),
           std::pair<const char *, void (NodeEditor::*)(void)>(
               "<Primary><Shift>z", &NodeEditor::onRedo),
           std::pair<const char *, void (NodeEditor::*)(void)>(
               "<Primary>y", &NodeEditor::onRedo) })
        keys->add_shortcut(Gtk::Shortcut::create(
            Gtk::ShortcutTrigger::parse_string(trigger),
            Gtk::CallbackAction::create(
                [this, act = act] (Gtk::Widget &, const Glib::VariantBase &)
                {
                    Gtk::Widget *focus =
                        get_root() ? get_root()->get_focus() : nullptr;

                    /* A filter is typed into with no step taken. */
                    if (focus != nullptr && GTK_IS_TEXT(focus->gobj()) &&
                        !focus->is_ancestor(params_))
                        return false;

                    const double y =
                        paramScroll_.get_vadjustment()->get_value();

                    (this->*act)();

                    /* The step may have rebuilt the panel the focus was in,
                       leaving it on a field no longer in the window, and
                       the next key would go nowhere. Moving it on scrolls
                       the panel's viewport to its top, to show a focus it
                       no longer holds. */
                    focus = get_root() ? get_root()->get_focus() : nullptr;

                    if (focus == nullptr || !focus->is_ancestor(*this))
                    {
                        canvas_.grab_focus();
                        paramScroll_.get_vadjustment()->set_value(y);
                    }

                    return true;
                })));

    keys->add_shortcut(Gtk::Shortcut::create(
        Gtk::ShortcutTrigger::parse_string("<Primary>s"),
        Gtk::CallbackAction::create(
            [this] (Gtk::Widget &, const Glib::VariantBase &)
            {
                onSave();
                return true;
            })));

    keys->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    add_controller(keys);


    /* Tab stops -- a split's handle moves from the keys, and the graph
       takes the focus for Undo and its scroller's arrows -- that a screen
       reader had nothing to call. Groups, since GTK's own role for them,
       generic, takes no name. */
    for (auto [w, name] : { std::pair<Gtk::Widget *, const char *>(
                                &outer_, "Palette and graph"),
                            std::pair<Gtk::Widget *, const char *>(
                                &split_, "Graph and parameters"),
                            std::pair<Gtk::Widget *, const char *>(
                                &canvas_, "Patch graph") })
    {
        w->property_accessible_role() = Gtk::Accessible::Role::GROUP;
        nameAs(*w, name);
    }

    zoomInBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onZoomIn));
    zoomOutBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onZoomOut));
    zoomResetBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onZoomReset));
    zoomFitBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onZoomFit));

    canvas_.signal_box_moved().connect(
        sigc::mem_fun(*this, &NodeEditor::onBoxMoved));
    canvas_.signal_nudged().connect(
        sigc::mem_fun(*this, &NodeEditor::onNudged));
    canvas_.signal_delete_requested().connect(
        sigc::mem_fun(*this, &NodeEditor::onDeleteNode));
    canvas_.signal_wire_selected().connect(
        sigc::mem_fun(*this, &NodeEditor::onWireSelected));
    canvas_.signal_wire_context_requested().connect(
        sigc::mem_fun(*this, &NodeEditor::onWireContext));

    canvas_.signal_selected().connect(
        sigc::mem_fun(*this, &NodeEditor::onSelected));
    canvas_.signal_use_opened().connect(
        sigc::mem_fun(*this, &NodeEditor::onUseOpened));
    {
        /* Escape the canvas left alone, nothing being held: up a level. */
        Glib::RefPtr<Gtk::EventControllerKey> keys =
            Gtk::EventControllerKey::create();

        keys->signal_key_pressed().connect(
            [this] (guint keyval, guint, Gdk::ModifierType) {
                if (keyval != GDK_KEY_Escape || !looking())
                    return false;
                goBack();
                return true;
            }, false);
        add_controller(keys);
    }

    canvas_.signal_selection().connect(
        sigc::mem_fun(*this, &NodeEditor::onSelectionChanged));

    canvas_.signal_connect_requested().connect(
        sigc::mem_fun(*this, &NodeEditor::onConnect));

    canvas_.signal_disconnect_requested().connect(
        sigc::mem_fun(*this, &NodeEditor::onDisconnect));

    canvas_.signal_refused().connect(
        sigc::mem_fun(*this, &NodeEditor::onRefused));

    canvas_.signal_control_changed().connect(
        sigc::mem_fun(*this, &NodeEditor::onControlChanged));

    palette_.signal_add().connect(
        sigc::mem_fun(*this, &NodeEditor::onPaletteAdd));
    params_.signal_header_edited().connect(
        sigc::mem_fun(*this, &NodeEditor::onHeaderEdited));
    params_.signal_renamed().connect(
        sigc::mem_fun(*this, &NodeEditor::onRenamed));
    params_.signal_expression_edited().connect(
        sigc::mem_fun(*this, &NodeEditor::onExpressionEdited));
    params_.signal_bound().connect(
        sigc::mem_fun(*this, &NodeEditor::onBound));
    params_.setText(&text_);

    canvas_.set_has_tooltip(true);
    canvas_.signal_query_tooltip().connect(
        [this] (int x, int y, bool keyboard,
                const Glib::RefPtr<Gtk::Tooltip> &tip)
        {
            /* Asked from the keys, there is no pointer: x and y say
               nothing. */
            const string text = keyboard ? string() : tipAt(x, y);

            if (text.empty())
                return false;

            tip->set_text(text);

            return true;
        }, false);

    /* A plugin dragged in from the palette lands where it is dropped. */
    {
        Glib::RefPtr<Gtk::DropTarget> drop = Gtk::DropTarget::create(
            Glib::Value<Glib::ustring>::value_type(), Gdk::DragAction::COPY);

        drop->signal_drop().connect(
            [this] (const Glib::ValueBase &v, double x, double y)
            {
                Glib::Value<Glib::ustring> s;

                s.init(v.gobj());
                onPaletteDrop(s.get(), x, y);

                return true;
            }, false);
        canvas_.add_controller(drop);
    }

    palette_.signal_add_control().connect(
        sigc::mem_fun(*this, &NodeEditor::onPaletteAddControl));

    newBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onNewFile));
    deleteBtn_.signal_clicked().connect(
        sigc::mem_fun(*this, &NodeEditor::onDeleteNode));

    paletteBtn_.signal_toggled().connect(
        sigc::mem_fun(*this, &NodeEditor::onTogglePalette));
    paramsBtn_.signal_toggled().connect(
        sigc::mem_fun(*this, &NodeEditor::onToggleParams));

    /* Where the synth is actually loading plugins from, not where the build
       expected them -- an uninstalled tree has them in ./plugins. Asking the
       manager means the palette can only ever offer what this synth can
       load. */
    thPluginManager *pm = synth_ ? synth_->getPluginManager() : NULL;

    palette_.populate(pm ? pm->pluginPath() : string(PLUGIN_PATH), pm);

    params_.signal_param_edited().connect(
        sigc::mem_fun(*this, &NodeEditor::onParamEdited));

    /* Probes. The modules are loaded once here and shared by every probe that
       names one; the canvas is told how to get from a panel to the instance
       that draws in it. */
    scanVisuals();

    canvas_.setProbePainter(sigc::mem_fun(*this, &NodeEditor::paintProbe));
    canvas_.signal_context_requested().connect(
        sigc::mem_fun(*this, &NodeEditor::onContextRequested));
    canvas_.signal_probe_activated().connect(
        sigc::mem_fun(*this, &NodeEditor::onProbeActivated));

    saveBtn_.set_sensitive(false);
    saveAsBtn_.set_sensitive(false);
    revertBtn_.set_sensitive(false);
    deleteBtn_.set_sensitive(false);
    palette_.setSensitive(false);

}

/* GtkPaned's position is the width of its *left* child, so everything about
   the right one has to be expressed the long way round. */
/* The handle between the two children.
 *
 * It was a style property, which GTK4 removed along with the rest of them --
 * widget geometry comes from CSS now and there is no getter for it. The value
 * is the same one GTK3 defaulted to, and being a few pixels out only moves
 * the panel edge by that much. */
static const int PANED_HANDLE = 5;

int NodeEditor::paramsWidth (void) const
{
    return split_.get_width() - split_.get_position() - PANED_HANDLE;
}

void NodeEditor::setParamsWidth (int width)
{
    split_.set_position(split_.get_width() - width - PANED_HANDLE);
}

/* Hands the parameter panel whatever width it is owed, now that there is a
 * real one to measure against.
 *
 * What it is owed at startup is its own minimum: what it needs to show the
 * node that is selected, a name column and a value column, with nothing in it
 * wanting to be wider than its contents. That minimum is also the narrowest
 * the splitter can be dragged to, and it is the right place to start, because
 * anything beyond it is width taken off the canvas to show blank panel. The
 * position used to be a fixed 520 measured from the left, which said how much
 * the canvas got and gave the panel all the rest.
 *
 * The minimum rather than the natural width, deliberately. Both are honoured
 * by the paned, but the natural width is what a widget would like if space
 * were free, and here it is not -- it comes out of the graph. Selecting a node
 * whose parameters genuinely need more room still widens the panel, because
 * GtkPaned will not allocate a child less than its minimum. That is the one
 * case where taking the space is warranted, and it happens by itself.
 *
 * Afterwards position_set is on and the panel stays where it is put --
 * including where the user drags it to. */
void NodeEditor::onSplitAllocate (void)
{
    int want = pendingParams_;

    if (want == 0 || split_.get_width() < 2)
        return;

    if (want < 0)
    {
        /* get_preferred_width() is gone; measure() answers the same question
           for either orientation, and wants somewhere to put the baselines it
           has no opinion about here. */
        int nat = 0, minBaseline = 0, natBaseline = 0;

        params_.measure(Gtk::Orientation::HORIZONTAL, -1, want, nat,
                        minBaseline, natBaseline);
        paramsWidth_ = want;
    }

    pendingParams_ = 0;

    setParamsWidth(want);
}

/* Collapsing either panel gives its space to the canvas: a paned with one
   visible child allocates all of itself to that child, so there is nothing to
   do beyond hiding it. Expanding has to put back a width, which is why one is
   remembered on the way out. */
void NodeEditor::onTogglePalette (void)
{
    if (paletteBtn_.get_active())
    {
        palette_.show();
        outer_.set_position(paletteWidth_);
    }
    else
    {
        paletteWidth_ = outer_.get_position();
        palette_.hide();
    }
}

void NodeEditor::showPanels (bool palette, bool params)
{
    paletteBtn_.set_active(palette);
    paramsBtn_.set_active(params);
}

bool NodeEditor::paletteShown (void) const
{
    return paletteBtn_.get_active() && palette_.get_mapped();
}

bool NodeEditor::paramsShown (void) const
{
    return paramsBtn_.get_active() && paramScroll_.get_mapped();
}

void NodeEditor::onToggleParams (void)
{
    if (paramsBtn_.get_active())
    {
        paramScroll_.show();

        /* Not set here: showing the panel is itself a resize, so the paned's
           width is about to change and the position that expresses this width
           would be computed against the old one. */
        pendingParams_ = paramsWidth_;
    }
    else
    {
        paramsWidth_ = paramsWidth();
        paramScroll_.hide();
    }
}

NodeEditor::~NodeEditor (void)
{
    /* Instances before modules: closing one calls into the .so that is about
       to be dlclosed. The tick has to stop first for the same reason -- a
       timer that fires during teardown would drain a tap into a closed
       instance. */
    probeTick_.disconnect();

    /* Windows first: each one draws through an instance that disarmAllProbes
       is about to close. */
    closeAllEnlarged();

    disarmAllProbes();

    for (std::map<std::string, thVisual *>::iterator v = visuals_.begin();
         v != visuals_.end(); ++v)
        delete v->second;

    visuals_.clear();

    /* A popover with a parent set outlives its parent otherwise, and GTK
       complains loudly at teardown. */
    if (ctxPopover_.get_parent())
        ctxPopover_.unparent();

    /* parseTreeText() handed us a tree nobody else tracks. */
    delete tree_;
}

void NodeEditor::setStatus (const string &text)
{
    status_.set_text(text);

    /* Whatever this says now, it is not the selection count any more. */
    selStatus_ = false;
}

/* The status bar is shared: it reports what just happened -- saved, deleted,
 * could not parse -- and those messages are worth keeping on screen.
 *
 * "5 nodes selected" is a different kind of thing. It describes a state rather
 * than an event, so it has to go when that state does, and it stayed put after
 * deselecting because nothing owned it. These two make the ownership explicit:
 * the count is cleared only if the count is still what is showing, so
 * deselecting after a save does not wipe "Saved: 3 values". */
void NodeEditor::setSelectionStatus (const string &text)
{
    status_.set_text(text);
    selStatus_ = true;
}

void NodeEditor::clearSelectionStatus (void)
{
    if (!selStatus_)
        return;

    status_.set_text("");
    selStatus_ = false;
}

/* Is there anything the source does not have? Every edit is in text_ as it
 * is made, so: is text_ what the source says. */
bool NodeEditor::dirty (void) const
{
    return text_ != saved_;
}

void NodeEditor::writeLayout (void)
{
    NodeLayout::Text::write(text_, graph_);
    updateDirty();
}

/* The window this is packed into.
 *
 * get_toplevel() returns the widget itself when it has no parent yet, so the
 * cast is the check: a dialog asked for before this is in a window gets no
 * parent rather than a wrong one. */
Gtk::Window *NodeEditor::topLevel (void)
{
    /* get_toplevel() is gone; the root of the widget tree is what it was
       reaching for, and it answers NULL rather than the widget itself when
       there is not one yet -- which is the check this wanted. */
    return dynamic_cast<Gtk::Window *>(get_root());
}

void NodeEditor::updateTitle (void)
{
    string base = thUtil::basename(source_.c_str());

    /* A read-only source is worth saying in the title rather than only when
       Save is pressed: it changes where the work is going to end up. */
    const string ro = (!source_.empty() && !sourceWritable())
                      ? "  [read-only]" : "";

    if (source_.empty())
        titleLbl_.set_markup("<i>no file</i>");
    else
        titleLbl_.set_markup("<b>" + Glib::Markup::escape_text(base) + "</b>" +
                             (dirty() ? " *" : "") +
                             Glib::Markup::escape_text(ro));

    titleLbl_.set_tooltip_text(source_);
}

void NodeEditor::updateDirty (void)
{
    const bool dirty = this->dirty();

    /* Save is offered only when there is something to save: Save writes the
       layout block, and pressing it on a .dsp that had never been through
       the editor would add twenty comment lines to a file nobody edited. */
    saveBtn_.set_sensitive(!source_.empty() && dirty);

    /* Save As stays available with nothing changed: "give me my own copy of
       this patch" is a reason to use it, and for a read-only source it is the
       only way anything gets written at all. */
    saveAsBtn_.set_sensitive(!source_.empty());
    revertBtn_.set_sensitive(dirty);

    undoBtn_.set_sensitive(history_.canUndo());
    redoBtn_.set_sensitive(history_.canRedo());
    undoBtn_.set_tooltip_text(history_.canUndo()
                              ? "Undo " + history_.undoName() : "Undo");
    redoBtn_.set_tooltip_text(history_.canRedo()
                              ? "Redo " + history_.redoName() : "Redo");

    updateTitle();
}

bool NodeEditor::attached (void) const
{
    return synth_ != NULL && channel_ >= 0 &&
           synth_->getChannel(channel_) != NULL;
}

/* A control is a channel arg, and a channel arg is shared by every note
 * sounding on that channel -- notes copy the tree but chanarg references
 * resolve back through it. So this is heard immediately, on notes already
 * ringing, which is the whole point of putting sliders on the canvas.
 *
 * thArg::setValue(float) is the route the keyboard's own sliders use: a single
 * atomic store, no reallocation, safe to call from here while the audio thread
 * reads. */
const char *NodeEditor::applyControlLive (const string &name, double value)
{
    if (!attached())
        return "";

    thArg *arg = synth_->getChanArg(channel_, name);

    if (arg == NULL)
        return "  (not on the live channel)";

    arg->setValue((float)value);

    return "  (live)";
}

/* A node's own value is a different matter. Each note copy-constructs the
 * whole tree at note-on, so changing the channel's template changes what the
 * *next* note will sound like and leaves ringing notes alone. Saying so is
 * better than implying an immediacy that is not there. */
const char *NodeEditor::applyValueLive (const string &node, const string &arg,
                                        double value)
{
    if (!attached())
        return "";

    thMidiChan *chan = synth_->getChannel(channel_);
    thSynthTree *tree = chan ? chan->modnode() : NULL;

    if (tree == NULL)
        return "  (not on the live channel)";

    thNode *n = tree->findNode(node);
    thArg *a = n ? n->getArg(arg) : NULL;

    /* Only a plain value. Writing over an arg that points at another node or
       at a chanarg would break the link rather than change a number. */
    if (a == NULL || a->type() != thArg::ARG_VALUE)
        return "  (not on the live channel)";

    a->setValue((float)value);
    tree->edited();

    return "  (next note)";
}

/* The whole of a file, or false if reading it failed part way -- a disk
 * giving up, a file on a network mount that went away -- since taking what
 * had arrived by then as the patch is how one gets silently truncated on the
 * next Save.
 *
 * read() rather than `<< rdbuf()': copying the buffer swallows a read error
 * into failbit on the stream written to, so the one read from never says. An
 * empty file reads as an empty patch, which is a file like any other. */
static bool readFile (const string &path, string &out)
{
    ifstream in(path.c_str(), ios::binary);

    if (!in)
        return false;

    char buf[65536];

    out.clear();

    while (in.read(buf, sizeof(buf)) || in.gcount() > 0)
        out.append(buf, (size_t)in.gcount());

    return !in.bad();
}

bool NodeEditor::writeFile (const string &path, const string &text)
{
    ofstream out(path.c_str(), ios::binary | ios::trunc);

    if (!out)
        return false;

    out << text;
    out.flush();

    return !out.bad();
}

bool NodeEditor::sourceWritable (void) const
{
    if (source_.empty())
        return false;

    if (inlineSave_)
        return true;

    return access(source_.c_str(), W_OK) == 0;
}

void NodeEditor::markGrown (const std::set<string> &names)
{
    canvas_.setMarked(names);
    canvas_.queue_draw();
    setStatus(names.empty()
              ? string("Grown, with nothing added to the declared graph; "
                       "Save writes it into the piece.")
              : "Grown: " + std::to_string(names.size()) + " node" +
                (names.size() == 1 ? "" : "s") + " added to the declared "
                "graph, in green; Save writes it into the piece.");
}

bool NodeEditor::openInline (const string &name, const string &body,
                             int chan, const InlineSave &save)
{
    const string prevName = inlineName_, prevBody = inlineBody_;
    const InlineSave prevSave = inlineSave_;

    inlineName_ = name;
    inlineBody_ = body;
    inlineSave_ = save;

    if (open(name, chan))
        return true;

    inlineName_ = prevName;
    inlineBody_ = prevBody;
    inlineSave_ = prevSave;

    return false;
}

bool NodeEditor::open (const string &filename, int chan)
{
    /* Out of inline mode for any other file -- but only once it has
       opened, or a failure would leave the inline graph with no way to be
       saved. */
    const InlineSave prevSave = inlineSave_;

    if (filename != inlineName_)
        inlineSave_ = nullptr;

    /* Taken over only once it parses: the text there now is the graph still
       on screen, and the next Save writes it to source_. */
    string text;

    if (inlineSave_)
        text = inlineBody_;
    else if (!readFile(filename, text))
    {
        inlineSave_ = prevSave;
        setStatus("Could not read " + filename);
        return false;
    }

    const string prevText = text_;
    const string prevSource = source_;
    const int prevChannel = channel_;

    /* reload reads a file's probes only when none are armed. Put back as they
       are if this one does not open: a probe whose node is gone is in no
       text to read them back from. */
    vector<Probe> armed = probes_;

    for (Probe &p : armed)
    {
        p.inst = NULL;
        p.slot = -1;
    }

    disarmAllProbes();

    /* Another file opens at its patch, whatever use this one was inside. */
    const string prevInside = inside_;

    text_ = text;
    source_ = filename;
    channel_ = chan;
    inside_.clear();

    if (!reload())
    {
        text_ = prevText;
        source_ = prevSource;
        channel_ = prevChannel;
        inlineSave_ = prevSave;
        inside_ = prevInside;

        probes_ = armed;
        reapplyProbes();

        return false;
    }

    if (!prevInside.empty())
        showInside("");
    saved_ = text_;
    history_.clear();
    settle();

    if (!sourceWritable())
        setStatus(status_.get_text() + "  --  read-only; Save will ask where "
                  "to put it");

    updateDirty();

    return true;
}

bool NodeEditor::reload (const NodeLayout::PosMap *carry)
{
    /* The constructor already allows for this when it fills the palette; the
       rest of the class did not, and a NULL synth reached parseTree as a NULL
       `this' and a lock on a mutex at address 0x120b8. Nothing here works
       without a synth to parse with -- the graph comes out of a thSynthTree
       and only thSynth makes one. */
    if (synth_ == NULL)
    {
        setStatus("No synth to parse " + source_ + " with");
        return false;
    }

    thSynthTree *tree = synth_->parseTreeText(source_, text_);

    if (tree == NULL)
    {
        setStatus("Could not parse " + source_);
        return false;
    }

    NodeGraph g;

    if (!g.build(tree))
    {
        delete tree;
        setStatus("Could not build a graph for " + source_);
        return false;
    }

    g.layout();

    /* Saved positions override the computed ones, per box. A file with a
       partial layout block -- a node added by hand since the last save -- gets
       the laid-out position for the ones it does not mention, which is more
       useful than either ignoring the file or piling the strays at 0,0. */
    NodeLayout::PosMap pos;
    int restored = 0;

    if (NodeLayout::Text::read(text_, pos) && !pos.empty())
        restored = NodeLayout::apply(g, pos, g);

    if (carry != NULL)
        NodeLayout::apply(g, *carry, g);

    /* Swap in only once everything above has succeeded, so a failed open
       leaves the previous file on screen rather than a blank canvas. */
    delete tree_;
    tree_ = tree;
    graph_ = g;
    params_.setHeader(header());
    ctlText_.clear();

    for (const NodeGraph::Box &b : graph_.boxes())
        if (b.isControl)
            ctlText_[b.ctlArg] = b.ctlValue;

    canvas_.setGraph(&graph_);
    if (looking())
        showInside(inside_);

    /* Probes recorded in the file, the first time it is read.
     *
     * Only when nothing is armed: a reload happens after every structural edit
     * as well as on open, and re-reading the block then would resurrect a
     * probe that had just been removed. What is in memory is the live answer
     * once there is one; the file is only ever the starting point. */
    if (probes_.empty())
    {
        vector<NodeLayout::ProbeRef> saved;

        if (NodeLayout::Text::readProbes(text_, saved))
            for (size_t i = 0; i < saved.size(); i++)
            {
                if (visuals_.find(saved[i].visual) == visuals_.end())
                {
                    /* The .dsp names a module this build does not have. Worth
                       saying rather than dropping quietly -- the panel simply
                       not appearing reads as the file having lost it. */
                    setStatus("No visual module '" + saved[i].visual +
                              "' for the probe on " + saved[i].node + "." +
                              saved[i].arg);
                    continue;
                }

                if ((int)probes_.size() >= TH_MAX_PROBES)
                    break;

                Probe p;

                p.node = saved[i].node;
                p.arg = saved[i].arg;
                p.visual = saved[i].visual;
                p.module = visuals_[saved[i].visual];
                p.inst = NULL;
                p.slot = -1;

                probes_.push_back(p);
            }
    }

    /* The graph is new, so every panel in it is gone and every tap in the
       engine refers to a tree that no longer exists. Both are rebuilt from the
       probe list, which is keyed on names for exactly this reason. */
    reapplyProbes();

    /* Deliberately not zoomToFit() here. Opening every patch shrunk to fit
       makes a wide one unreadable and disguises the fact that it is wide,
       which is a way of not fixing it. Fit is a button for when an overview
       is what you want. */
    params_.setBox(NULL, -1);
    palette_.setSensitive(!looking());
    deleteBtn_.set_sensitive(false);
    updateDirty();

    char buf[256];

    char chanText[64] = "  not attached to a channel";

    if (attached())
        snprintf(chanText, sizeof(chanText), "  live on channel %d",
                 channel_ + 1);

    snprintf(buf, sizeof(buf),
             "%d nodes, %d connections (%d feedback), %d layers%s.%s",
             (int)graph_.boxes().size(), (int)graph_.edges().size(),
             graph_.feedbackCount(), graph_.layerCount(),
             restored ? ", layout restored" : "", chanText);

    setStatus(buf);

    return true;
}

void NodeEditor::onArrange (void)
{
    if (looking())
        return;

    if (tree_ == NULL)
        return;

    Gesture gesture(*this, "auto-arrange");

    const NodeCanvas::Held kept = canvas_.held();

    graph_.layout();
    canvas_.setGraph(&graph_);
    holdQuietly(kept);

    /* Auto-arranging discards hand placement, so it is itself an edit. */
    writeLayout();

    setStatus("Auto-arranged.");
}

void NodeEditor::onSave (void)
{
    if (source_.empty())
        return;

    string why;

    writeLayout();

    /* Everything is now in text_. Putting it where the user
       expects is a separate step, and the one that can fail for reasons that
       have nothing to do with the edits -- an installed patch, a read-only
       medium, someone else's file.

       Offer Save As rather than an error. The work is safe either way; all
       that is in question is where it lands.

       That offer used to be a question asked here and answered before this
       line finished. A GTK4 chooser is answered later, so the rest of the
       save is handed over as something to do afterwards. */
    if (inlineSave_)
    {
        const string body = text_;
        string name;

        if (!inlineSave_(body, name, why))
        {
            showError(topLevel(), "Could not save into the piece.", why);
            setStatus("Not saved: " + why);
            return;
        }

        inlineBody_ = body;
        inlineName_ = source_ = name;

        finishSave();
        return;
    }

    if (!sourceWritable() || !writeFile(source_, text_))
    {
        saveAsDialog(sigc::mem_fun(*this, &NodeEditor::finishSave),
                     "Not saved: " + source_ + " cannot be written. "
                     "Use Save As to put it somewhere else.");
        return;
    }

    finishSave();
}

/* What follows a save that got as far as a file, from either route. */
void NodeEditor::finishSave (void)
{
    saved_ = text_;

    /* Reparse rather than trusting the in-memory graph. The file is now the
       truth, and reading it back is the only way to see what it actually says
       -- including a value the writer had to round to something spellable.

       reload(), not open(): text_ is what was just written, so there is
       nothing to fetch. */
    if (!reloadKeepingSelection())
        return;

    settle();

    setStatus("Saved.");
}


/* One step, so an accidental Revert is one Undo away. What it goes back to
 * is read again -- the file may have changed since -- and taken as the file
 * only once it has parsed: a source that no longer parses is no reason to
 * lose what is on screen. */
void NodeEditor::onRevert (void)
{
    if (source_.empty())
        return;

    string disk;

    if (inlineSave_)
        disk = inlineBody_;
    else if (!readFile(source_, disk))
    {
        setStatus("Could not read " + source_);
        return;
    }

    Gesture gesture(*this, "revert");

    /* No positions of the step's own: the file's layout block, and the
       layout for whatever it does not place. */
    NodeHistory::Snapshot file;

    file.text = disk;

    if (!restore(file, ""))
    {
        setStatus("Not reverted: " + source_ + " does not parse.");
        return;
    }

    saved_ = disk;

    /* Every value, not only those that differ from a moment ago: what was
       pushed live since the file was read may have been on a node deleted
       since. */
    putBackAll();
    updateDirty();

    setStatus(attached() ? "Reverted to what is on disk, and the running "
                           "synth with it."
                         : "Reverted to what is on disk.");
}

void NodeEditor::onBoxMoved (int box)
{
    if (looking())
        return;

    Gesture gesture(*this, "move " + graph_.boxes()[box].name);

    writeLayout();
}

/* Presses moving the same boxes, each soon after the last, are one step. */
void NodeEditor::onNudged (int box)
{
    if (looking())
        return;

    string which;

    for (int b : canvas_.selection())
        if (b >= 0 && b < (int)graph_.boxes().size())
            which += " " + NodeLayout::keyFor(graph_, b);

    Gesture gesture(*this, "move " + graph_.boxes()[box].name,
                    "nudge" + which);

    writeLayout();
}

/* The header as the parse read it: what the patch selector shows. */
NodeParamsView::Header NodeEditor::header (void) const
{
    return NodePanel::headerOf(tree_);
}

void NodeEditor::onHeaderEdited (string field, string value)
{
    if (looking())
        return;

    if (source_.empty())
        return;

    const string was = text_;
    Gesture gesture(*this, "set the " + field);
    string why;

    if (NodeEdit::Text::setInfo(text_, field, value, why) != NodeEdit::OK)
    {
        setStatus("Cannot set the " + field + ": " + why + ".");
        say(status_.get_text());
        params_.setHeader(header());
        return;
    }

    if (text_ == was || !reloadAfter(was))
        return;

    setStatus(value.empty() ? "The " + field + " is gone."
                            : "The " + field + " is now \"" + value + "\".");
    say(status_.get_text());
}

bool NodeEditor::rename (int box, const string &to)
{
    if (looking())
        return false;

    if (source_.empty() || box < 0 || box >= (int)graph_.boxes().size())
        return false;

    const bool control = graph_.boxes()[box].isControl;
    const string from = control ? graph_.boxes()[box].ctlArg
                                : graph_.boxes()[box].name;
    const string key = (control ? "@" : "") + from;
    const string now = (control ? "@" : "") + to;

    if (to == from)
        return true;

    Gesture gesture(*this, "rename " + key);
    const string was = text_;
    string why;
    const NodeEdit::Result r =
        control ? NodeEdit::Text::renameControl(text_, from, to, why)
                : NodeEdit::Text::renameNode(text_, from, to, why);

    if (r != NodeEdit::OK)
    {
        setStatus("Cannot rename " + key + ": " + why + ".");
        say(status_.get_text());
        params_.setBox(&graph_, box);
        return false;
    }

    NodeLayout::Text::rename(text_, key, now);

    const auto as = [&] (const string &k)
    {
        return NodeLayout::renamedKey(k, key, now);
    };

    NodeLayout::PosMap kept;

    for (size_t b = 0; b < graph_.boxes().size(); b++)
        if (graph_.boxes()[b].attachedTo < 0)
            kept[as(NodeLayout::keyFor(graph_, (int)b))] =
                make_pair(graph_.boxes()[b].x, graph_.boxes()[b].y);

    const NodeCanvas::Held before = canvas_.held();
    NodeCanvas::Held held = before;

    for (string &k : held.keys)
        k = as(k);

    held.shown = as(held.shown);

    /* Read back from the text, which now names them by the new name. */
    disarmAllProbes();

    if (!reload(&kept))
    {
        text_ = was;
        reload();
        holdQuietly(before);
        updateDirty();
        setStatus("Cannot rename " + key + ": the patch would not parse.");
        say(status_.get_text());
        return false;
    }

    holdQuietly(held);

    /* Drawn by name, so a big view of a probe on it follows it. */
    for (Enlarged &e : enlarged_)
        if (!control && e.node == from)
        {
            e.node = to;
            e.win->set_title(to + e.win->get_title().raw().substr(from.size()));
            e.area->set_draw_func(
                sigc::bind(sigc::mem_fun(*this, &NodeEditor::paintEnlarged),
                           to, e.arg));
        }

    setStatus("Renamed " + key + " to " + now + "." +
              (attached() ? "  The patch playing keeps the old name until it "
                            "is loaded again."
                          : ""));
    say(status_.get_text());

    return true;
}

void NodeEditor::onExpressionEdited (string node, string arg, string text)
{
    if (looking())
        return;

    if (source_.empty())
        return;

    const string what = node + "." + arg;
    Gesture gesture(*this, "edit " + what);
    string edited = text_, why;
    const NodeEdit::Result r =
        NodeEdit::Text::setExpression(edited, node, arg, text, why);

    if (r == NodeEdit::OK && edited == text_)
        return;

    if (r == NodeEdit::OK)
    {
        const string was = text_;

        text_ = edited;

        if (reparse())
        {
            setStatus(what + " is now " + text + ".");
            say(status_.get_text());
            refreshOutline();
            return;
        }

        text_ = was;
        why = "that does not parse";
    }

    setStatus("Cannot set " + what + ": " + why + ".");
    say(status_.get_text());
    params_.setBox(&graph_, canvas_.selected());
}

void NodeEditor::onBound (string node, string arg, bool here, double value)
{
    if (looking())
        return;

    const string what = node + "." + arg;
    Gesture gesture(*this, (here ? "set " : "give back ") + what);

    if (!rewire([&] (string &text, string &why)
            { return NodeEdit::Text::setBound(text, node, arg, here, value, why); },
            here ? what + " is set here." : what + " is its template's again."))
        params_.setBox(&graph_, canvas_.selected());
    say(status_.get_text());
}

/* An icon: what it would take is its name and its tooltip. */
void NodeEditor::nameDelete (const string &what)
{
    nameAs(deleteBtn_, what);
    deleteBtn_.set_tooltip_text(what);
}

string NodeEditor::tipAt (double x, double y) const
{
    return canvas_.tipAt(x, y);
}

bool NodeEditor::deletable (const NodeGraph::Box &b)
{
    return !b.isIoSource && !b.isIoSink && !b.isExpr;
}

/* One box selected: the panel shows it, and Delete names what it would take.
 *
 * Controls are deletable now that they can be created. The io node is still
 * not: a .dsp without one does not load. */
static void later (std::function<void ()> run);

/* The use `path' opened, read-only, or the patch for "" or a path that
   names no use now. By value: a caller's may be a box's name in the view
   this rebuilds. */
void NodeEditor::showInside (string path)
{
    if (path.empty() || tree_ == NULL || !insideGraph_.buildInside(tree_, path))
    {
        const bool was = looking();

        inside_.clear();
        canvas_.setReadOnly(false);
        canvas_.setGraph(&graph_);
        params_.setText(&text_);
        if (was)
            setStatus("The patch.");
    }
    else
    {
        inside_ = path;
        insideGraph_.layout();
        canvas_.setReadOnly(true);
        canvas_.setGraph(&insideGraph_);
        params_.setText(NULL);
        setStatus("Inside " + path + ", template " + useTemplate(path) +
                  ": read-only. Escape goes back.");
    }
    params_.setBox(NULL, -1);
    palette_.setSensitive(!looking());
    deleteBtn_.set_sensitive(false);
    fillPathBar();
    refreshOutline();
    say(status_.get_text());
}

const thUseBox *NodeEditor::useRecord (const string &path) const
{
    if (tree_ != NULL)
        for (const thUseBox &u : tree_->templateRecord().uses)
            if (u.name == path)
                return &u;
    return NULL;
}

string NodeEditor::useTemplate (const string &path) const
{
    const thUseBox *u = useRecord(path);

    return u != NULL ? u->templ : "";
}

void NodeEditor::onUseOpened (int box)
{
    const NodeGraph &g = shown();

    if (box >= 0 && box < (int)g.boxes().size() && g.boxes()[box].isUse)
        showInside(g.boxes()[box].name);
}

/* One level up: the use this one is inside, or the patch. */
void NodeEditor::goBack (void)
{
    const thUseBox *u = useRecord(inside_);

    showInside(u != NULL ? u->parent : "");
}

/* `Patch > player > wind': each level a button back to it, the last the
   one shown. Hidden at the patch. */
void NodeEditor::fillPathBar (void)
{
    while (Gtk::Widget *w = pathBar_.get_first_child())
        pathBar_.remove(*w);
    pathBar_.set_visible(looking());
    if (!looking())
        return;

    std::vector<string> levels(1, "");

    for (string::size_type at = 0;
         (at = inside_.find('.', at)) != string::npos; at++)
        levels.push_back(inside_.substr(0, at));
    levels.push_back(inside_);

    for (size_t i = 0; i < levels.size(); i++)
    {
        const string &to = levels[i];
        const string name = to.empty() ? string("Patch")
                                       : to.substr(to.rfind('.') + 1);

        if (i > 0)
            pathBar_.append(*Gtk::manage(new Gtk::Label(">")));
        if (i + 1 == levels.size())
        {
            Gtk::Label *here = Gtk::manage(new Gtk::Label(
                name + " (" + useTemplate(to) + ")"));

            here->add_css_class("heading");
            pathBar_.append(*here);
            continue;
        }

        Gtk::Button *go = Gtk::manage(new Gtk::Button(name));

        nameAs(*go, to.empty() ? string("Back to the patch") : "Back to " + to);
        go->signal_clicked().connect([this, to] {
            later([this, to] { showInside(to); });
        });
        pathBar_.append(*go);
    }
}

void NodeEditor::onSelected (int box)
{
    params_.setBox(&shown(), box);
    refreshOutline();

    if (looking())
    {
        if (box >= 0 && box < (int)insideGraph_.boxes().size())
            say(insideGraph_.boxes()[box].name + ", " + insideGraph_.boxes()[box].plugin);
        return;
    }

    /* A group is still a group when one of its members is pressed to drag it,
       and this fires for that. So ask the canvas how many are actually held
       rather than inferring it from `box' -- otherwise grabbing one node of
       five would clear the count and relabel the button while all five stay
       selected and Delete still takes all five.
    
       By the time this runs on a band release the selection is already the new
       one, so the count is the right question to ask. */
    if (canvas_.selection().size() > 1)
        return;

    clearSelectionStatus();

    deleteBtn_.set_sensitive(box >= 0 && box < (int)graph_.boxes().size() &&
                             deletable(graph_.boxes()[box]));

    /* The label needs resetting when nothing is selected too. It was only set
       for a real box, so after a group it stayed on "Delete 5" -- greyed out,
       but still offering to remove five things nobody had chosen any more. */
    if (box >= 0 && box < (int)graph_.boxes().size())
        nameDelete(graph_.boxes()[box].isControl ? "Delete control"
                                                 : "Delete node");
    else
        nameDelete("Delete node");

    if (box >= 0 && box < (int)graph_.boxes().size())
        say(graph_.boxes()[box].name + ", " + graph_.boxes()[box].plugin);
}

/* The selection put back after a rebuild is not news; the edit that
   rebuilt is what gets said. */
void NodeEditor::holdQuietly (const NodeCanvas::Held &kept)
{
    quiet_++;
    canvas_.hold(kept);
    quiet_--;
}

/* For a screen reader, what a key just did on the graph: the canvas is
   drawn, and has nothing of its own to read out. */
void NodeEditor::say (const string &text)
{
    if (quiet_ == 0)
        ::announce(canvas_, text);
}

/* A rubber band gathered `n' boxes.
 *
 * onSelected has already run with -1 for anything but a single box, which
 * emptied the panel and disabled Delete. This puts Delete back for a group and
 * says how many it would take, so the count is visible before pressing it
 * rather than only in the status bar afterwards. */
void NodeEditor::onSelectionChanged (int n)
{
    if (looking())
        return;

    if (n <= 1)
        return;             /* onSelected has it */

    /* Whether any of them can actually go. A band across the right-hand end
       of a patch catches the audio output, and a selection of nothing but the
       io halves has nothing to delete. */
    int can = 0;

    const vector<int> &sel = canvas_.selection();

    for (size_t i = 0; i < sel.size(); i++)
        if (sel[i] >= 0 && sel[i] < (int)graph_.boxes().size() &&
            deletable(graph_.boxes()[sel[i]]))
            can++;

    deleteBtn_.set_sensitive(can > 0);

    char buf[48];

    snprintf(buf, sizeof(buf), "Delete %d", can);
    nameDelete(buf);

    snprintf(buf, sizeof(buf), "%d nodes selected.", (int)sel.size());
    setSelectionStatus(buf);
    say(buf);
}

vector<string> NodeEditor::takenNames (void) const
{
    vector<string> names;

    for (size_t b = 0; b < graph_.boxes().size(); b++)
        if (!graph_.boxes()[b].isControl)
            names.push_back(graph_.boxes()[b].name);

    return names;
}

/* Adds a node of the chosen type, named so it does not collide.
 *
 * A node's ports come from its plugin, and the only thing that knows them is
 * a parse -- so the honest way to show a new node is to write it into text_
 * and reparse.
 *
 * What it is written to is text_, not the user's .dsp, so Revert undoes this
 * like anything else, by reading the source again. */
/* In the middle of what is in view: added below the whole graph, a node in
   a patch scrolled to its top was one nobody could see arrive. */
void NodeEditor::onPaletteAdd (string spelling)
{
    if (looking())
        return;

    double x, y, w, h;

    canvas_.visibleRect(x, y, w, h);
    addNodeAt(spelling, x + w / 2, y + h / 2);
}

/* A plugin dropped from the palette, at a point on the canvas in its own
   pixels. */
void NodeEditor::onPaletteDrop (const string &spelling, double x, double y)
{
    if (looking())
        return;

    double gx, gy;

    canvas_.toContent(x, y, gx, gy);
    addNodeAt(spelling, gx, gy);
}

void NodeEditor::addNodeAt (const string &spelling, double cx, double cy)
{
    if (source_.empty())
    {
        setStatus("Open or create a .dsp first.");
        return;
    }

    const string name =
        NodeCatalog::suggestName(spelling.substr(spelling.find("::") + 2),
                                 takenNames());
    Gesture gesture(*this, "add " + name);

    string why;

    /* Whatever the plugin declares a default for, written into the new block.
     *
     * describe() has to load the plugin to answer, which is the same load the
     * palette already does to show a plugin's ports when it is selected -- so
     * by the time anything can be added, this is a lookup. A plugin that will
     * not load has no defaults and gets none; the add itself is unaffected,
     * since it is a text splice that never needed the plugin. */
    vector<pair<string, double> > initial;

    {
        NodeCatalog::Entry e;

        if (palette_.describe(spelling, e))
            for (size_t i = 0; i < e.defaults.size(); i++)
                initial.push_back(make_pair(e.defaults[i].name,
                                            e.defaults[i].value));
    }

    const string was = text_;
    NodeEdit::Result r =
        NodeEdit::Text::addNode(text_, name, spelling, initial, why);

    if (r != NodeEdit::OK)
    {
        setStatus("Could not add " + spelling + ": " + why);
        return;
    }

    /* reload(), emphatically not open(): the node has just been written to
       text_, and open() would read the source over it -- undoing the add in
       the act of displaying it. */
    if (!reloadAfter(was, false))
        return;

    /* Placed on the point, then selected, so its parameters are the ones
       showing. */
    const int box = graph_.boxByName(name);

    if (box >= 0)
    {
        graph_.placeNear(box, cx, cy);
        canvas_.setGraph(&graph_);
        canvas_.setSelected(box);

        writeLayout();
    }

    setStatus("Added " + name + " (" + spelling + ").  Wire it up, then Save.");
}

/* The new-control form.
 *
 * It used to be a stack of widgets and a `while (dlg.run() == OK)' loop: ask,
 * validate, complain and ask again without losing what had been typed. GTK4
 * has no run(), so the widgets outlive the call that built them -- hence the
 * form struct -- and the loop becomes the dialog simply not closing when the
 * answer will not do.
 *
 * `done' is what to do with a good answer. */
void NodeEditor::askControl (const ControlFormSetup &setup,
                             const sigc::slot<void (ControlForm *)> &done)
{
    Gtk::Window *top = topLevel();

    if (top == NULL)
        return;

    ControlForm *form = new ControlForm;

    form->done = done;
    form->was = setup.name;
    form->dlg = new Gtk::Dialog(setup.title, *top, true);

    form->dlg->add_button("Cancel", Gtk::ResponseType::CANCEL);
    form->dlg->add_button(setup.okText, Gtk::ResponseType::OK);
    form->dlg->set_default_response(Gtk::ResponseType::OK);

    Gtk::Grid *grid = manage(new Gtk::Grid);

    grid->set_row_spacing(4);
    grid->set_column_spacing(8);
    grid->set_margin_start(8);
    grid->set_margin_end(8);
    grid->set_margin_top(8);
    grid->set_margin_bottom(8);

    form->name = manage(new Gtk::Entry);
    form->label = manage(new Gtk::Entry);
    form->group = manage(new Gtk::Entry);

    form->name->set_text(setup.name);
    form->name->set_activates_default(true);
    form->label->set_text(setup.label);
    form->label->set_activates_default(true);
    form->label->set_placeholder_text("optional");
    form->group->set_text(setup.group);
    form->group->set_activates_default(true);
    form->group->set_placeholder_text("optional");

    form->min = manage(new Gtk::SpinButton(
        Gtk::Adjustment::create(setup.min, -1000000, 1000000, 0.1, 1), 0.1, 4));
    form->max = manage(new Gtk::SpinButton(
        Gtk::Adjustment::create(setup.max, -1000000, 1000000, 0.1, 1), 0.1, 4));

    form->value = NULL;

    if (setup.askValue)
        form->value = manage(new Gtk::SpinButton(
            Gtk::Adjustment::create(setup.value, -1000000, 1000000, 0.1, 1),
            0.1, 4));

    const char *labels[] = { "Name", "Label", "Group", "Minimum", "Maximum",
                             "Value" };
    Gtk::Widget *fields[] = { form->name, form->label, form->group, form->min,
                              form->max, form->value };

    int row = 0;

    for (int i = 0; i < 6; i++)
    {
        if (fields[i] == NULL)
            continue;

        Gtk::Label *l = manage(new Gtk::Label(labels[i]));

        l->set_xalign(1.0);

        grid->attach(*l, 0, row, 1, 1);
        grid->attach(*fields[i], 1, row, 1, 1);

        row++;
    }

    Gtk::Label *hint = manage(new Gtk::Label);

    /* The group is the one field nothing about the canvas explains, so the
       hint says what it buys: four sliders sharing one draw as a titled block
       against the node they drive rather than as four unrelated rows. */
    hint->set_markup(
        "<small>The name is what nodes read as <tt>@name</tt>.  Sliders "
        "sharing a <i>group</i> are drawn as one titled block.</small>");
    hint->set_xalign(0.0);
    hint->set_wrap(true);
    hint->set_max_width_chars(44);
    grid->attach(*hint, 0, row, 2, 1);

    grid->set_hexpand(true);
    form->dlg->get_content_area()->append(*grid);

    form->dlg->signal_response().connect(
        sigc::bind(sigc::mem_fun(*this, &NodeEditor::onAskControlResponse),
                   form));

    form->dlg->present();
}

void NodeEditor::onAskControlResponse (int response, ControlForm *form)
{
    if (response != Gtk::ResponseType::OK)
    {
        closeDialog(form->dlg);
        delete form;
        return;
    }

    string complaint;

    const string name = form->name->get_text().raw();
    bool taken = false;

    for (const NodeGraph::Box &b : graph_.boxes())
        taken = taken || (b.isControl && b.ctlArg == name &&
                          b.ctlArg != form->was);

    if (!NodeEdit::validName(name))
        complaint = "A control name must start with a letter and contain "
                    "only letters, digits and underscores, and not be one "
                    "of the format's own words.";
    else if (taken)
        complaint = "The patch already has a control called @" + name + ".";
    else if (!NodeEdit::validLabel(form->label->get_text()))
        complaint = "A label cannot contain a quote -- the .dsp string syntax "
                    "has no way to escape one.";
    else if (!NodeEdit::validLabel(form->group->get_text()))
        complaint = "A group name cannot contain a quote -- the .dsp string "
                    "syntax has no way to escape one.";
    else if (form->max->get_value() <= form->min->get_value())
        complaint = "The maximum must be above the minimum.";

    /* Left open, which is what the loop was for: a rejected name can be
       corrected rather than the whole form being thrown away. */
    if (!complaint.empty())
    {
        showWarning(form->dlg, complaint);
        return;
    }

    const sigc::slot<void (ControlForm *)> done = form->done;

    done(form);

    closeDialog(form->dlg);
    delete form;
}


void NodeEditor::onPaletteAddControl (void)
{
    if (source_.empty())
    {
        setStatus("Open or create a .dsp first.");
        return;
    }

    /* A name nothing else uses, offered as a starting point. */
    vector<string> taken;

    for (size_t b = 0; b < graph_.boxes().size(); b++)
        if (graph_.boxes()[b].isControl)
            taken.push_back(graph_.boxes()[b].ctlArg);

    ControlFormSetup setup;

    setup.title = "New control";
    setup.okText = "Add";
    setup.name = NodeCatalog::suggestName("ctl", taken);
    setup.askValue = true;
    setup.value = 0.5;
    setup.min = 0;
    setup.max = 1;

    askControl(setup, sigc::mem_fun(*this, &NodeEditor::addControlFromForm));
}

void NodeEditor::addControlFromForm (ControlForm *form)
{
    const string name = form->name->get_text();
    Gesture gesture(*this, "add @" + name);
    const string label = form->label->get_text();
    const string group = form->group->get_text();
    const double value = form->value->get_value();
    const double min = form->min->get_value();
    const double max = form->max->get_value();

    string why;
    const string was = text_;

    if (NodeEdit::Text::addControl(text_, name, value, min, max, label, group,
                                   why)
        != NodeEdit::OK)
    {
        setStatus("Could not add @" + name + ": " + why);
        return;
    }

    if (!reloadAfter(was, false))
        return;

    const int box = graph_.boxByName("@" + name);

    if (box >= 0)
    {
        graph_.moveBox(box, 20.0, graph_.height() + 20.0);
        graph_.refreshExtent();
        canvas_.setGraph(&graph_);
        canvas_.setSelected(box);

        writeLayout();
    }

    setStatus("Added @" + name +
              ".  Drag from its output to a parameter to use it.");
}

/* Right-click on a control box, or on the strip it is drawn as.
 *
 * The range is the one thing about a control that a slider cannot tell you and
 * cannot change: a cutoff declared 0..1 has a slider that reaches a tenth of
 * the filter, and nothing on the canvas says so or offers to fix it. */
void NodeEditor::onEditControl (int box)
{
    if (box < 0 || box >= (int)graph_.boxes().size())
        return;

    const NodeGraph::Box &b = graph_.boxes()[box];

    if (!b.isControl)
        return;

    ControlFormSetup setup;

    setup.title = "Control @" + b.ctlArg;
    setup.okText = "Apply";
    setup.name = b.ctlArg;
    setup.askValue = false;
    setup.value = b.ctlValue;
    setup.min = b.ctlMin;
    setup.max = b.ctlMax;
    setup.group = b.ctlGroup;

    /* Box::ctlLabel falls back to the control's name when the .dsp declares no
       .label, so handing it back as the label would turn every unlabelled
       control into one labelled with its own name the first time this dialog
       was opened and accepted. The arg is where the empty string lives. */
    {
        thArg *ca = tree_ ? tree_->getChanArg(b.ctlArg) : NULL;

        if (ca)
            setup.label = ca->label();
    }

    askControl(setup, sigc::mem_fun(*this, &NodeEditor::editControlFromForm));
}

void NodeEditor::editControlFromForm (ControlForm *form)
{
    const string name = form->name->get_text();
    Gesture gesture(*this, (name == form->was ? "retype @" : "rename @") +
                               form->was);

    if (!rename(graph_.boxByName("@" + form->was), name))
        return;

    const string label = form->label->get_text();
    const string group = form->group->get_text();
    const double min = form->min->get_value();
    const double max = form->max->get_value();

    string why;
    const string was = text_;

    if (NodeEdit::Text::setControlMeta(text_, name, min, max, label, group,
                                       why)
        != NodeEdit::OK)
    {
        setStatus("Could not retype @" + name + ": " + why);
        return;
    }

    /* Immediate and reopened, like adding a node rather than like moving a
       slider. A control's range decides how its strip is drawn and what its
       slider can reach, and both come from a parse -- so a range that had
       changed in the file and not on the canvas would be a slider lying about
       where its own ends are. Revert still undoes it. */
    if (!reloadAfter(was))
        return;

    const int box = graph_.boxByName("@" + name);

    if (box >= 0)
        canvas_.setSelected(box);

    string lo, hi;

    if (!NodeEdit::format(min, lo)) lo = "?";
    if (!NodeEdit::format(max, hi)) hi = "?";

    setStatus("@" + name + " now runs " + lo + " to " + hi + ".");
}

/* Deletes everything selected.
 *
 * Names are collected before anything is removed, because removing the first
 * one reparses and every box index after it means something different. A name
 * survives that; an index does not.
 *
 * The io halves are skipped rather than refused: a rubber band across the
 * right-hand side of a patch will catch the audio output, and there is no
 * reading of "delete these six nodes" under which the user meant to be told
 * off about the one that cannot go. A .dsp without an io node does not load,
 * so it simply stays. An expression stays too: it is an arg's text, and
 * cutting the wire it feeds is what removes it. */
void NodeEditor::onDeleteNode (void)
{
    if (looking())
        return;

    if (source_.empty())
        return;

    vector<pair<string, bool> > victims;   /* name, isControl */
    bool ioStays = false, exprStays = false;

    const vector<int> &sel = canvas_.selection();

    for (size_t i = 0; i < sel.size(); i++)
    {
        if (sel[i] < 0 || sel[i] >= (int)graph_.boxes().size())
            continue;

        const NodeGraph::Box &sb = graph_.boxes()[sel[i]];

        ioStays = ioStays || sb.isIoSource || sb.isIoSink;
        exprStays = exprStays || sb.isExpr;

        if (!deletable(sb))
            continue;

        victims.push_back(make_pair(sb.isControl ? sb.ctlArg : sb.name,
                                    sb.isControl));
    }

    const char *stays = ioStays && exprStays
        ? "  The io node and expressions stay."
        : ioStays ? "  The io node stays."
        : exprStays ? "  Expressions stay; cutting a wire into one removes it."
        : "";

    if (victims.empty())
    {
        if (*stays)
        {
            setStatus(string("Nothing to delete.") + stays);
            say(status_.get_text());
        }

        return;
    }

    const bool isControl = victims[0].second;
    const string name = victims[0].first;
    Gesture gesture(*this, "delete " + string(isControl ? "@" : "") + name +
                           (victims.size() > 1 ? " and the rest" : ""));

    string why;
    int refs = 0;
    const string was = text_;

    int done = 0, failedAt = -1;

    for (size_t i = 0; i < victims.size(); i++)
    {
        int n = 0;

        const NodeEdit::Result r =
            victims[i].second
                ? NodeEdit::Text::removeControl(text_, victims[i].first, n,
                                                why)
                : NodeEdit::Text::removeNode(text_, victims[i].first, n, why);

        if (r != NodeEdit::OK)
        { failedAt = (int)i; break; }

        refs += n;
        done++;
    }

    if (!done)
    {
        /* With the @ back on, as the success path has it. Controls are
           stored without one -- that is the spelling NodeEdit wants -- but a
           control and a node can share a name, so a message naming a bare
           `cutoff' does not say which of them would not go. */
        setStatus("Could not delete " +
                  string(victims[0].second ? "@" : "") + victims[0].first +
                  ": " + why);
        say(status_.get_text());
        return;
    }

    if (!reloadAfter(was, false))
    {
        say(status_.get_text());
        return;
    }

    char buf[256];

    const string shown = (isControl ? "@" : "") + name;


    /* The references are the part nobody asked for, so they are the part
       worth reporting. Left in place they would make the file load with
       "Node x not found" and read zero. */
    if (failedAt >= 0)
        snprintf(buf, sizeof(buf),
                 "Deleted %d of %d, then stopped at %s: %s.  Undo puts "
                 "them back.",
                 done, (int)victims.size(),
                 (string(victims[failedAt].second ? "@" : "") +
                  victims[failedAt].first).c_str(),
                 why.c_str());
    else if (done == 1 && refs)
        snprintf(buf, sizeof(buf),
                 "Deleted %s, and disconnected %d input%s that read from it.",
                 shown.c_str(), refs, refs == 1 ? "" : "s");
    else if (done == 1)
        snprintf(buf, sizeof(buf), "Deleted %s.%s", shown.c_str(), stays);
    else
        snprintf(buf, sizeof(buf),
                 "Deleted %d nodes, and disconnected %d input%s that read "
                 "from them.%s",
                 done, refs, refs == 1 ? "" : "s", stays);

    setStatus(buf);
    say(buf);
}

/* A new .dsp: ask where, write the smallest file that loads, open it. */
/* Where should this go? Asks, writes there, and adopts it as the source.
 *
 * text_ is already complete by the time this runs -- Save flushes everything
 * into it before deciding where to put it -- so this is a write and a change
 * of address, nothing more.
 *
 * Adopting the new path matters: after saving a read-only patch somewhere of
 * your own, the next Save should go there without asking again. */
void NodeEditor::saveAsDialog (const sigc::slot<void ()> &done,
                               const string &ifRefused)
{
    Gtk::Window *top = topLevel();

    if (top == NULL)
        return;   /* not in a window yet; nothing to parent on */

    Gtk::FileChooserDialog *dlg =
        new Gtk::FileChooserDialog(*top, "Save DSP As",
                                   Gtk::FileChooser::Action::SAVE);

    dlg->set_modal(true);
    dlg->set_transient_for(*top);
    dlg->add_button("Cancel", Gtk::ResponseType::CANCEL);
    dlg->add_button("Save", Gtk::ResponseType::OK);

    if (!source_.empty())
    {
        dlg->set_current_name(thUtil::basename(source_.c_str()));

        /* Not the source's own folder as the starting point when it cannot be
           written -- offering the directory that just refused the write is
           not much of a suggestion. */
        if (sourceWritable())
            dlg->set_current_folder(
                Gio::File::create_for_path(thUtil::dirname(source_.c_str())));
    }
    else
        dlg->set_current_name("untitled.dsp");

    dlg->signal_response().connect(
        sigc::bind(sigc::mem_fun(*this, &NodeEditor::onSaveAsResponse),
                   dlg, done, ifRefused));

    dlg->present();
}

void NodeEditor::onSaveAsResponse (int response, Gtk::FileChooserDialog *dlg,
                                   sigc::slot<void ()> done, string ifRefused)
{
    const string path = response == Gtk::ResponseType::OK
                        ? chosenPath(*dlg) : string();

    closeDialog(dlg);

    if (path.empty())
    {
        if (!ifRefused.empty())
            setStatus(ifRefused);

        return;
    }

    confirmOverwrite(topLevel(), path,
        sigc::bind(sigc::mem_fun(*this, &NodeEditor::saveAsConfirmed),
                   path, done, ifRefused));
}

void NodeEditor::saveAsConfirmed (string path, sigc::slot<void ()> done,
                                  string ifRefused)
{
    if (!writeFile(path, text_))
    {
        showError(topLevel(), "Could not save there.", path);

        if (!ifRefused.empty())
            setStatus(ifRefused);

        return;
    }

    /* Adopting the new path matters: after saving a read-only patch somewhere
       of your own, the next Save should go there without asking again. An
       inline graph saved to a file is that file's from here on. */
    source_ = path;
    inlineSave_ = nullptr;

    done();
}

void NodeEditor::onSaveAs (void)
{
    if (source_.empty())
        return;

    saveAsDialog(sigc::mem_fun(*this, &NodeEditor::finishSaveAs), string());
}

void NodeEditor::finishSaveAs (void)
{
    saved_ = text_;

    if (!reloadKeepingSelection())
        return;

    settle();

    setStatus("Saved as " + source_ + ".");
}

NodeEditor::Gesture::Gesture (NodeEditor &ed, const string &what,
                              const string &join)
    : ed_(ed), outer_(ed.gestures_++ == 0), what_(what), join_(join)
{
    if (outer_)
    {
        was_.text = ed.text_;
        was_.positions = ed.settled_;
    }
}

NodeEditor::Gesture::~Gesture (void)
{
    ed_.gestures_--;

    if (!outer_)
        return;

    ed_.settle();

    if (ed_.text_ == was_.text)
        return;

    const double now = std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();

    ed_.history_.record(was_, what_, join_, now);
    ed_.updateDirty();
}

NodeHistory::Snapshot NodeEditor::snapshot (void) const
{
    NodeHistory::Snapshot s;

    s.text = text_;

    for (size_t b = 0; b < graph_.boxes().size(); b++)
        if (graph_.boxes()[b].attachedTo < 0)
            s.positions[NodeLayout::keyFor(graph_, (int)b)] =
                make_pair(graph_.boxes()[b].x, graph_.boxes()[b].y);

    return s;
}

int NodeEditor::putBackLive (const NodeGraph &before, bool &complete)
{
    int told = 0;

    for (const NodeHistory::LiveChange &c :
             NodeHistory::liveChanges(before, graph_, complete))
    {
        if (c.control)
            applyControlLive(c.arg, c.value);
        else
            applyValueLive(c.node, c.arg, c.value);

        told++;
    }

    return told;
}

void NodeEditor::putBackAll (void)
{
    for (const NodeGraph::Box &b : graph_.boxes())
    {
        if (b.isControl)
        {
            applyControlLive(b.ctlArg, b.ctlValue);
            continue;
        }

        if (b.isExpr || b.isProbe)
            continue;

        for (const NodeGraph::Param &p : b.params)
            if (p.kind == NodeGraph::Param::VALUE && p.hasValue)
                applyValueLive(b.name, p.name, p.value);
    }
}

/* The positions are the step's, not where the boxes are now: undoing a drag
   is moving the box back. The probes are rebuilt only when the step changed
   which there are, so an Undo of something else leaves their traces be. */
bool NodeEditor::restore (const NodeHistory::Snapshot &s, const string &done)
{
    const NodeGraph before = graph_;
    const string was = text_;
    vector<NodeLayout::ProbeRef> had, has;

    NodeLayout::Text::readProbes(text_, had);
    NodeLayout::Text::readProbes(s.text, has);

    bool probes = had.size() != has.size();

    for (size_t i = 0; !probes && i < had.size(); i++)
        probes = had[i].node != has[i].node || had[i].arg != has[i].arg ||
                 had[i].visual != has[i].visual;

    /* Before the probes go, which renumbers the boxes. */
    const NodeCanvas::Held kept = canvas_.held();

    if (probes)
        disarmAllProbes();

    text_ = s.text;

    if (!reload(&s.positions))
    {
        text_ = was;

        if (probes)
            reload(&settled_);

        holdQuietly(kept);

        return false;
    }

    holdQuietly(kept);

    bool complete = true;

    settle();
    putBackLive(before, complete);
    updateDirty();

    setStatus(done + (attached() && !complete
                      ? "  -- the rest is heard once the patch is loaded "
                        "again"
                      : ""));
    say(status_.get_text());

    return true;
}

void NodeEditor::onUndo (void)
{
    if (looking())
        return;

    const string what = history_.undoName();
    NodeHistory::Snapshot s, back;

    if (!history_.undo(snapshot(), s))
        return;

    if (!restore(s, "Undid " + what + "."))
    {
        history_.redo(s, back);
        updateDirty();
        setStatus("Could not undo " + what + ": that text does not parse.");
    }
}

void NodeEditor::onRedo (void)
{
    if (looking())
        return;

    const string what = history_.redoName();
    NodeHistory::Snapshot s, back;

    if (!history_.redo(snapshot(), s))
        return;

    if (!restore(s, "Redid " + what + "."))
    {
        history_.undo(s, back);
        updateDirty();
        setStatus("Could not redo " + what + ": that text does not parse.");
    }
}

/* reload() after a structural edit to text_. One whose result will not parse
   puts `was' back, so the text goes on saying what the canvas -- which
   reload leaves alone when it fails -- is showing. */
bool NodeEditor::reloadAfter (const string &was, bool keep)
{
    if (keep ? reloadKeepingSelection() : reload())
        return true;

    text_ = was;
    updateDirty();

    return false;
}

bool NodeEditor::reloadKeepingSelection (const NodeLayout::PosMap *carry)
{
    const NodeCanvas::Held kept = canvas_.held();

    if (!reload(carry))
        return false;

    holdQuietly(kept);

    return true;
}



void NodeEditor::onNewFile (void)
{
    Gtk::Window *top = topLevel();

    if (top == NULL)
        return;

    Gtk::FileChooserDialog *dlg =
        new Gtk::FileChooserDialog(*top, "New DSP",
                                   Gtk::FileChooser::Action::SAVE);

    dlg->set_modal(true);
    dlg->set_transient_for(*top);
    dlg->add_button("Cancel", Gtk::ResponseType::CANCEL);
    dlg->add_button("Create", Gtk::ResponseType::OK);
    dlg->set_current_name("untitled.dsp");

    if (!source_.empty())
        dlg->set_current_folder(
            Gio::File::create_for_path(thUtil::dirname(source_.c_str())));

    dlg->signal_response().connect(
        sigc::bind(sigc::mem_fun(*this, &NodeEditor::onNewFileResponse), dlg));

    dlg->present();
}

void NodeEditor::onNewFileResponse (int response, Gtk::FileChooserDialog *dlg)
{
    const string path = response == Gtk::ResponseType::OK
                        ? chosenPath(*dlg) : string();

    closeDialog(dlg);

    if (path.empty())
        return;

    confirmOverwrite(topLevel(), path,
        sigc::bind(sigc::mem_fun(*this, &NodeEditor::createFileAt), path));
}

void NodeEditor::createFileAt (string path)
{
    string base = thUtil::basename(path.c_str());

    const string::size_type dot = base.rfind(".dsp");

    if (dot != string::npos)
        base = base.substr(0, dot);

    string why;

    /* The chooser has already confirmed the overwrite, so say so and let
       createFile do the replacing.

       This used to ::remove(path) first, to get past createFile's refusal to
       overwrite. That deleted the user's existing .dsp before finding out
       whether the new one could be written -- so a full disk or a read-only
       directory took the old file with it and left nothing behind. createFile
       writes a temporary and renames, so the old file is now replaced only
       once the new one is complete. */
    if (NodeEdit::createFile(path, base, "", true, why) != NodeEdit::OK)
    {
        showError(topLevel(), "Could not create the file.", why);
        return;
    }

    /* Not attached to a channel: nothing has loaded it. */
    if (open(path, -1))
        setStatus("Created " + base +
                  ".dsp -- an io node and nothing else. Add nodes from the "
                  "palette.");
}


/* A value typed in goes into text_ there and then, and the graph and the
 * running synth take it once the text has. One the text will not take is
 * refused, and the panel goes back to what the text says; one typed back to
 * what the file says goes back in the file's spelling, so it leaves nothing
 * to save. */
void NodeEditor::onParamEdited (int box, string name, double value)
{
    if (looking())
        return;

    if (box < 0 || box >= (int)graph_.boxes().size())
        return;

    const string node = graph_.boxes()[box].name;
    Gesture gesture(*this, "set " + node + "." + name, node + "." + name);
    string text = text_, why;

    if (NodeEdit::Text::setValue(text, node, name, value, saved_, why) !=
        NodeEdit::OK)
    {
        params_.setBox(&graph_, canvas_.selected());
        setStatus(node + "." + name + " not changed: " + why);
        return;
    }

    /* One element of an array is written by the block that makes every
       element, so each of them takes it -- on the canvas and in the sound. A
       reparse would say the same, and would take the panel being typed into
       or dragged with it. */
    const bool shared = NodeEdit::Text::shared(text_, node, name);
    const string base = node.substr(0, node.find('[')) + "[";
    const char *live = "";

    text_ = text;

    for (size_t b = 0; b < graph_.boxes().size(); b++)
    {
        const string &other = graph_.boxes()[b].name;

        if ((int)b == box ||
            (shared && other.compare(0, base.size(), base) == 0))
        {
            graph_.setParamValue((int)b, name, (float)value);
            live = applyValueLive(other, name, value);
        }
    }

    updateDirty();

    char buf[256];

    snprintf(buf, sizeof(buf), "%s.%s = %g%s", node.c_str(), name.c_str(),
             value, live);

    setStatus(buf);
}

/* A wire made or cut goes into text_ there and then, after anything held
 * aside, and the graph is parsed again from it -- as the browser's editor
 * does. Changing the graph in place instead let it drift from the text: an
 * expression cut out of an arg stayed on the canvas, and a control wired to
 * a second node kept being drawn as if it had one.
 *
 * Every box is put back where it was, whether or not the text says where:
 * the wiring decides the layout's columns, and a wire is not a reason for
 * the rest of the graph to move. */
bool NodeEditor::rewire (const std::function<NodeEdit::Result (string &,
                                                               string &)>
                             &edit,
                         const string &done)
{
    string text = text_, why;

    if (edit(text, why) != NodeEdit::OK || text == text_)
    {
        setStatus(why.empty() ? "Nothing to change." : "Cannot: " + why);
        return false;
    }

    const string was = text_;

    text_ = text;

    if (!reparse())
    {
        text_ = was;
        return false;
    }

    setStatus(done);
    refreshOutline();

    return true;
}

/* Parses text_ again, every box but the strips put back where it was. */
bool NodeEditor::reparse (void)
{
    /* Not the strips, which go where their node does. A control that a wire
       leaves free-standing takes the layout's place for it: where its strip
       was is on top of the node it was on. */
    NodeLayout::PosMap kept;

    for (size_t b = 0; b < graph_.boxes().size(); b++)
        if (graph_.boxes()[b].attachedTo < 0)
            kept[NodeLayout::keyFor(graph_, (int)b)] =
                make_pair(graph_.boxes()[b].x, graph_.boxes()[b].y);

    return reloadKeepingSelection(&kept);
}

void NodeEditor::onConnect (int fromBox, int fromPort, int toBox, int toPort)
{
    if (looking())
        return;

    connectPorts(fromBox, fromPort, toBox, toPort);
}

bool NodeEditor::connectPorts (int fromBox, int fromPort, int toBox,
                               int toPort)
{
    string why;

    if (!graph_.canConnect(fromBox, fromPort, toBox, toPort, why))
    {
        setStatus("Cannot connect: " + why);
        return false;
    }

    const NodeGraph::Box &from = graph_.boxes()[fromBox];
    const string node = graph_.boxes()[toBox].name;
    const string arg = graph_.boxes()[toBox].ports[toPort].name;
    Gesture gesture(*this, "wire into " + node + "." + arg);

    if (from.isControl)
    {
        const string ctl = from.ctlArg;

        return rewire([&] (string &text, string &w)
            { return NodeEdit::Text::connectControl(text, node, arg, ctl,
                                                    w); },
            node + "." + arg + " <- @" + ctl);
    }

    const string src = from.name, port = from.ports[fromPort].name;

    return rewire([&] (string &text, string &w)
        { return NodeEdit::Text::connect(text, node, arg, src, port, w); },
        node + "." + arg + " <- " + src + "->" + port);
}

/* ---- the graph as a list ----
 *
 * Each action is the call the canvas's gesture makes: a row is a click on
 * its box (canvas_.setSelected, and onSelected shows its panel), a cut is
 * onDisconnect, a wire onConnect, which says why the graph refuses one, a
 * watch armProbe, and a delete onDeleteNode on the box chosen. */
void NodeEditor::refreshOutline (void)
{
    if (!outlineScroll_.get_visible())
        return;

    const std::vector<NodeGraph::Box> &boxes = shown().boxes();
    std::vector<int> listed;
    std::vector<std::string> rows;

    for (size_t b = 0; b < boxes.size(); b++)
        if (!boxes[b].isProbe)
        {
            listed.push_back((int)b);
            rows.push_back(boxes[b].name + " (" + boxes[b].plugin + ")");
        }

    /* The same boxes keep their rows, so the one with the focus keeps it. */
    if (rows != listedRows_)
    {
        listedRows_ = rows;
        listed_ = listed;

        while (Gtk::Widget *row = boxList_.get_first_child())
            boxList_.remove(*row);

        for (const std::string &text : rows)
        {
            Gtk::Label *l = Gtk::manage(new Gtk::Label(text));

            l->set_xalign(0);
            boxList_.append(*l);
        }
    }

    const int chosen = canvas_.selected();
    const auto at = std::find(listed_.begin(), listed_.end(), chosen);

    if (at == listed_.end())
        boxList_.unselect_all();
    else
        boxList_.select_row(*boxList_.get_row_at_index(
            (int)(at - listed_.begin())));

    showWiring(chosen);
}

void NodeEditor::outlineHome (void)
{
    if (Gtk::ListBoxRow *row = boxList_.get_selected_row())
        row->grab_focus();
}

/* An action from a button under the list, run once its click is over:
   every action makes the list again, and the button with it, which must
   not go while its own handler is still running. */
static void
later (std::function<void ()> run)
{
    Glib::signal_idle().connect_once(std::move(run));
}

void NodeEditor::showWiring (int b)
{
    while (Gtk::Widget *w = wiring_.get_first_child())
        wiring_.remove(*w);

    const std::vector<NodeGraph::Box> &boxes = shown().boxes();

    if (b < 0 || b >= (int)boxes.size() || boxes[b].isProbe)
        return;

    const NodeGraph::Box &box = boxes[b];
    const std::vector<NodeGraph::Edge> &edges = shown().edges();
    auto row = [this](std::initializer_list<Gtk::Widget *> kids)
    {
        Gtk::Box *r = Gtk::manage(new Gtk::Box(Gtk::Orientation::HORIZONTAL,
                                               6));

        for (Gtk::Widget *k : kids)
            r->append(*k);

        wiring_.append(*r);
    };
    auto label = [](const std::string &text)
    {
        Gtk::Label *l = Gtk::manage(new Gtk::Label(text));

        l->set_xalign(0);
        return l;
    };

    Gtk::Label *head = label(box.name + "'s wires");

    head->add_css_class("heading");
    wiring_.append(*head);

    std::vector<int> ins, outs;

    for (size_t p = 0; p < box.ports.size(); p++)
        (box.ports[p].isInput ? ins : outs).push_back((int)p);

    for (int p : ins)
    {
        int edge = -1;

        for (size_t e = 0; e < edges.size(); e++)
            if (edges[e].toBox == b && edges[e].toPort == p)
                edge = (int)e;

        const std::string what = box.ports[p].name + " from " +
            (edge < 0 ? std::string("nothing")
                      : boxes[edges[edge].fromBox].name + "." +
                        boxes[edges[edge].fromBox]
                            .ports[edges[edge].fromPort].name);

        /* An expression's inputs are its text's, which a cut cannot
           rewrite (onDisconnect refuses). */
        if (edge < 0 || box.isExpr || looking())
        {
            row({ label(what) });
            continue;
        }

        Gtk::Button *cut = Gtk::manage(new Gtk::Button("Disconnect"));

        nameAs(*cut, "Disconnect " + box.name + "." + box.ports[p].name);
        cut->signal_clicked().connect([this, edge]
        {
            later([this, edge]
            {
                const size_t was = graph_.edges().size();

                onDisconnect(edge);

                if (graph_.edges().size() != was)
                    outlineHome();
            });
        });
        row({ label(what), cut });
    }

    if (looking())
        return;

    if (!ins.empty() && !box.isExpr)
    {
        std::vector<std::pair<int, int>> sources;
        std::vector<Glib::ustring> inNames, fromNames;

        for (int p : ins)
            inNames.push_back(box.ports[p].name);

        for (size_t o = 0; o < boxes.size(); o++)
            for (size_t p = 0; (int)o != b && p < boxes[o].ports.size(); p++)
                if (!boxes[o].ports[p].isInput && !boxes[o].isProbe)
                {
                    sources.emplace_back((int)o, (int)p);
                    fromNames.push_back(boxes[o].name + "." +
                                        boxes[o].ports[p].name);
                }

        Gtk::DropDown *to = Gtk::manage(new Gtk::DropDown(inNames));
        Gtk::DropDown *from = Gtk::manage(new Gtk::DropDown(fromNames));
        Gtk::Button *go = Gtk::manage(new Gtk::Button("Connect"));

        nameAs(*to, "Input");
        nameAs(*from, "From");
        go->signal_clicked().connect([this, b, ins, sources, to, from]
        {
            const guint t = to->get_selected();
            const guint f = from->get_selected();

            if (t >= ins.size() || f >= sources.size())
                return;

            const std::pair<int, int> src = sources[f];
            const int in = ins[t];

            later([this, b, src, in]
            {
                if (connectPorts(src.first, src.second, b, in))
                    outlineHome();
            });
        });
        row({ label("Connect"), to, label("from"), from, go });
    }

    /* An output to watch, as the context menu offers, and the ones being
       watched to stop. */
    if (!outs.empty() && !visuals_.empty())
    {
        std::vector<Glib::ustring> outNames, visualNames;

        for (int p : outs)
            outNames.push_back(box.ports[p].name);

        for (const auto &v : visuals_)
            visualNames.push_back(v.first);

        Gtk::DropDown *port = Gtk::manage(new Gtk::DropDown(outNames));
        Gtk::DropDown *visual = Gtk::manage(new Gtk::DropDown(visualNames));
        Gtk::Button *go = Gtk::manage(new Gtk::Button("Watch"));
        const std::string name = box.name;

        nameAs(*port, "Output");
        nameAs(*visual, "With");
        go->signal_clicked().connect(
            [this, name, outNames, visualNames, port, visual]
        {
            const guint p = port->get_selected();
            const guint v = visual->get_selected();

            if (p >= outNames.size() || v >= visualNames.size())
                return;

            const std::string arg = outNames[p], with = visualNames[v];

            later([this, name, arg, with]
            {
                if (armProbe(name, arg, with))
                    outlineHome();
            });
        });
        row({ label("Watch"), port, label("with a"), visual, go });
    }

    for (const Probe &p : probes_)
        if (p.node == box.name)
        {
            Gtk::Button *stop = Gtk::manage(new Gtk::Button(
                "Stop watching " + p.node + "." + p.arg));
            const std::string node = p.node, arg = p.arg;

            stop->signal_clicked().connect([this, node, arg]
            {
                later([this, node, arg]
                {
                    for (size_t i = 0; i < probes_.size(); i++)
                        if (probes_[i].node == node && probes_[i].arg == arg)
                        {
                            disarmProbe(i);
                            setStatus("Stopped watching " + node + "." + arg);
                            outlineHome();
                            break;
                        }
                });
            });
            wiring_.append(*stop);
        }

    /* The box itself, as the toolbar's Delete takes it; not the io halves,
       which are the patch's ends rather than a node in it, nor an
       expression, which is a node's arg rather than a node. */
    if (!box.isIoSource && !box.isIoSink && !box.isExpr)
    {
        Gtk::Button *gone = Gtk::manage(new Gtk::Button(
            "Delete " + box.name));

        const std::string name = box.name;

        gone->signal_clicked().connect([this, b, name]
        {
            later([this, b, name]
            {
                /* This box only: Delete takes the canvas's selection, which
                   a rubber band may have made several. */
                canvas_.setSelected(b);
                onDeleteNode();

                bool still = false;

                for (const NodeGraph::Box &x : graph_.boxes())
                    still |= x.name == name;

                /* Its row went with it: the focus to the list's first. */
                if (!still)
                    if (Gtk::ListBoxRow *first = boxList_.get_row_at_index(0))
                        first->grab_focus();
            });
        });
        wiring_.append(*gone);
    }
}

void NodeEditor::onDisconnect (int edge)
{
    if (looking())
        return;

    if (edge < 0 || edge >= (int)graph_.edges().size())
        return;

    const NodeGraph::Edge &ed = graph_.edges()[edge];

    /* A leaf of an expression is not a line in the file -- the arithmetic is,
       and cutting one term out of it means editing the text. The wire out of
       an expression is a different matter: its far end is an ordinary arg,
       and disconnecting that rewrites the arg to `= 0', which removes the
       whole expression. */
    if (graph_.boxes()[ed.toBox].isExpr)
    {
        setStatus("That is part of an expression. Disconnect " +
                  graph_.boxes()[ed.toBox].exprNode + "." +
                  graph_.boxes()[ed.toBox].exprArg + " to remove all of it.");
        say(status_.get_text());
        return;
    }

    const string node = graph_.boxes()[ed.toBox].name;
    const string arg = graph_.boxes()[ed.toBox].ports[ed.toPort].name;
    Gesture gesture(*this, "cut " + node + "." + arg);

    rewire([&] (string &text, string &why)
        { return NodeEdit::Text::disconnect(text, node, arg, 0, why); },
        "Disconnected " + node + "." + arg + ".");
    say(status_.get_text());
}

/* A slider moved. `commit' is false while dragging and true on release.
 *
 * The graph has already been updated by the canvas, so this only has to
 * refresh what else is showing the number and, on release, write the edit
 * into text_. Writing only on release means a drag across the track is one
 * change rather than one per pixel. */
void NodeEditor::onControlChanged (int box, double value, bool commit)
{
    if (looking())
        return;

    if (box < 0 || box >= (int)graph_.boxes().size())
        return;

    const NodeGraph::Box &b = graph_.boxes()[box];

    /* Everything reading this control shows the new number too. */
    params_.setBox(&graph_, canvas_.selected());

    const char *live = applyControlLive(b.ctlArg, value);

    char buf[192];

    snprintf(buf, sizeof(buf), "@%s = %g%s", b.ctlArg.c_str(), value, live);

    setStatus(buf);

    if (!commit)
        return;

    Gesture gesture(*this, "set @" + b.ctlArg);
    string text = text_, why;

    if (NodeEdit::Text::setChanArg(text, b.ctlArg, value, saved_, why) !=
        NodeEdit::OK)
    {
        /* Back to what text_ says, on the canvas and in the sound, rather
           than holding a value that would fail at Save. */
        const double was = ctlText_[b.ctlArg];

        graph_.setControlValue(box, (float)was);
        applyControlLive(b.ctlArg, was);
        params_.setBox(&graph_, canvas_.selected());
        canvas_.queue_draw();

        setStatus("@" + b.ctlArg + " not changed: " + why);
        return;
    }

    text_ = text;
    ctlText_[b.ctlArg] = value;

    updateDirty();
}

void NodeEditor::onRefused (string why)
{
    setStatus("Cannot connect: " + why);
}

void NodeEditor::onZoomIn (void)
{
    canvas_.setZoom(canvas_.zoom() * 1.25);
}

void NodeEditor::onZoomOut (void)
{
    canvas_.setZoom(canvas_.zoom() / 1.25);
}

void NodeEditor::onZoomReset (void)
{
    canvas_.setZoom(1.0);
}

void NodeEditor::onZoomFit (void)
{
    canvas_.zoomToFit();
}

/* ------------------------------------------------------------------------
 * Probes. See the Probe struct in NodeEditor.h for what one is made of.
 * ------------------------------------------------------------------------ */

void NodeEditor::scanVisuals (void)
{
    thPluginManager *pm = synth_ ? synth_->getPluginManager() : NULL;

    string root = pm ? pm->pluginPath() : string(PLUGIN_PATH);

    if (root.empty() || root[root.size() - 1] != '/')
        root += '/';

    root += "visual/";

    /* Kept so the menu can say where it looked.
     *
     * "No visual modules installed" on its own is a bad message, and it cost a
     * real debugging session: thPluginManager::resolveRoot tries ./plugins
     * before the directory next to the binary, so running an uninstalled build
     * from the top of the source tree finds the *source* plugins/ -- which,
     * in a tree that once had an autotools build, still holds 62 stale .so
     * files and satisfies the "does this look like a plugin root" test. Every
     * DSP plugin then loads from there too, silently, and visual/ has only a
     * .cpp in it. Naming the directory turns that from a mystery into a
     * sentence. */
    visualRoot_ = root;

    std::error_code ec;

    /* A tree with no visual modules is not an error -- the editor works
       exactly as it did before them, minus the menu entries. */
    if (!std::filesystem::is_directory(root, ec))
        return;

    for (const auto &f : std::filesystem::directory_iterator(root, ec))
    {
        if (ec)
            break;

        if (f.path().extension() != PLUGIN_SUFFIX)
            continue;

        thVisual *v = new thVisual(f.path().string());

        if (v->state() != thVisual::LOADED)
        {
            /* thVisual has already said why on stderr. */
            delete v;
            continue;
        }

        /* Keyed by the name the module gives itself rather than by its
           filename. That is what a `# @probe' line records and what the menu
           shows, and a module whose two disagreed would be findable by one
           spelling and not the other. */
        if (visuals_.find(v->name()) != visuals_.end())
        {
            fprintf(stderr, "NodeEditor: two visual modules both called '%s'; "
                    "keeping %s\n", v->name().c_str(),
                    visuals_[v->name()]->path().c_str());
            delete v;
            continue;
        }

        visuals_[v->name()] = v;
    }
}

int NodeEditor::probeForBox (int box) const
{
    if (box < 0 || box >= (int)graph_.boxes().size())
        return -1;

    const NodeGraph::Box &b = graph_.boxes()[box];

    if (!b.isProbe || b.attachedTo < 0)
        return -1;

    const string &host = graph_.boxes()[b.attachedTo].name;

    for (size_t i = 0; i < probes_.size(); i++)
        if (probes_[i].node == host && probes_[i].arg == b.probeArg)
            return (int)i;

    return -1;
}

bool NodeEditor::armProbe (const string &node, const string &arg,
                           const string &visual)
{
    Gesture gesture(*this, "watch " + node + "." + arg);

    std::map<std::string, thVisual *>::iterator m = visuals_.find(visual);

    if (m == visuals_.end())
    {
        setStatus("No visual module called '" + visual + "'");
        return false;
    }

    /* Already watching this point: retarget rather than stack a second panel
       on the same signal. */
    for (size_t i = 0; i < probes_.size(); i++)
        if (probes_[i].node == node && probes_[i].arg == arg)
        {
            if (probes_[i].visual == visual)
                return true;

            disarmProbe(i);
            break;
        }

    if ((int)probes_.size() >= TH_MAX_PROBES)
    {
        char buf[128];

        snprintf(buf, sizeof(buf), "All %d probes are in use -- remove one "
                 "first", TH_MAX_PROBES);
        setStatus(buf);
        return false;
    }

    Probe p;

    p.node = node;
    p.arg = arg;
    p.visual = visual;
    p.module = m->second;
    p.inst = NULL;
    p.slot = -1;

    probes_.push_back(p);

    reapplyProbes();

    /* A probe is written into the file's layout block, so arming one is an
       unsaved change like moving a box. Here rather than in reapplyProbes,
       which also runs on open -- a patch that came with probes in it is not
       dirty for having them. */
    writeLayout();

    setStatus("Watching " + node + "." + arg + " with " + visual +
              (attached() ? "" : " -- nothing is playing this patch"));

    return true;
}

/* Lets go of everything a probe holds outside probes_. Separate from erasing
   it so that disarming several does not rebuild the graph once per probe --
   and, at teardown, does not re-arm the ones not gone yet. */
void NodeEditor::releaseProbe (Probe &p)
{
    if (p.module && p.inst)
        p.module->close(p.inst);

    p.inst = NULL;

    if (synth_ && p.slot >= 0)
        synth_->disarmProbe(p.slot);

    p.slot = -1;
}

void NodeEditor::disarmProbe (size_t index)
{
    if (index >= probes_.size())
        return;

    Gesture gesture(*this, "stop watching " + probes_[index].node + "." +
                           probes_[index].arg);

    releaseProbe(probes_[index]);

    probes_.erase(probes_.begin() + index);

    reapplyProbes();
    writeLayout();
}

void NodeEditor::disarmAllProbes (void)
{
    for (size_t i = 0; i < probes_.size(); i++)
        releaseProbe(probes_[i]);

    probes_.clear();

    reapplyProbes();
}

/* Rebuilds everything a probe owns outside itself: its panel in the graph, its
   instance, and its tap in the engine.
 *
 * Called whenever any of the three could have gone stale, which is after every
 * reload and after every arm or disarm. Doing all of it every time rather than
 * patching up the difference is deliberate -- there are at most eight, none of
 * it is expensive, and the alternative is three kinds of partial update to get
 * wrong. */
void NodeEditor::reapplyProbes (void)
{
    /* Panels first, from the names. Any panel already in the graph belongs to
       the graph that has just been thrown away. */
    for (int b = (int)graph_.boxes().size() - 1; b >= 0; b--)
        if (graph_.boxes()[b].isProbe)
            graph_.removeProbe(b);

    for (size_t i = 0; i < probes_.size(); i++)
    {
        Probe &p = probes_[i];

        int host = -1;

        for (size_t b = 0; b < graph_.boxes().size(); b++)
            if (!graph_.boxes()[b].isProbe && !graph_.boxes()[b].isControl &&
                graph_.boxes()[b].name == p.node)
            {
                /* The io node is one node in the file and two boxes on
                   screen, and only the source half has outputs. Picking by
                   name alone would find whichever came first. */
                bool has = false;

                for (size_t k = 0; k < graph_.boxes()[b].ports.size(); k++)
                    if (!graph_.boxes()[b].ports[k].isInput &&
                        graph_.boxes()[b].ports[k].name == p.arg)
                        has = true;

                if (has)
                {
                    host = (int)b;
                    break;
                }
            }

        if (host < 0)
            continue;   /* the node or the port is gone; see below */

        const double h = NodeGraph::probeHeadHeight() +
                         (p.module ? p.module->preferredHeight() : 24);

        graph_.addProbe(host, p.arg, p.visual, h);
    }

    NodeLayout::attachKeeping(graph_);

    /* Instances. One per probe, opened at the synth's rate. */
    for (size_t i = 0; i < probes_.size(); i++)
    {
        Probe &p = probes_[i];

        if (p.inst == NULL && p.module)
            p.inst = p.module->open(synth_ ? (unsigned int)
                                    synth_->getSampleRate() : 44100u);
    }

    /* Taps. Re-asked rather than kept, because loading a patch onto the
       channel disarms every probe on it -- the ids a probe holds are only
       meaningful against the tree they were measured on. */
    for (size_t i = 0; i < probes_.size(); i++)
    {
        Probe &p = probes_[i];

        if (!attached())
        {
            p.slot = -1;
            continue;
        }

        if (p.slot >= 0 && synth_->probe(p.slot) != NULL)
            continue;   /* still good */

        string why;

        p.slot = synth_->armProbe(channel_, p.node, p.arg, why);
    }

    /* Four windows at a time, so a drain that has fallen a frame or two behind
       catches up in one read rather than four.

       Compared against the size actually wanted rather than against one
       window: with the old test a buffer sized for a 1024-sample window stayed
       at 4096 after the window grew to 2048, which is not wrong but quietly
       costs twice the reads it should. */
    {
        const size_t want =
            (size_t)(synth_ ? synth_->getWindowlen() : 1024) * 4;

        if (probeDrain_.size() < want)
            probeDrain_.resize(want);
    }

    updateProbeTick();

    canvas_.queue_draw();

    refreshOutline();
}

void NodeEditor::updateProbeTick (void)
{
    /* Only when something can actually change.
     *
     * A probe on a patch nothing is playing has no tap and never will until
     * the channel is loaded, so thirty wake-ups a second would redraw an
     * unchanging panel forever. An editor looking at a .dsp that is not loaded
     * -- which is most of them, most of the time -- should cost what it did
     * before probes existed.
     *
     * An open enlarged window keeps it running regardless of that, because
     * something has to notice when its probe goes and close it, and the tick
     * is that something. It stops on the next pass, once syncEnlarged has
     * emptied the list. */
    const bool want = (attached() && !probes_.empty()) || !enlarged_.empty();

    if (want == probeTick_.connected())
        return;

    if (want)
    {
        /* 30fps. Fast enough to read a meter and slow enough that the 0.8ms
           repaint measured by canvasbench is under 3% of the budget. */
        probeTick_ = Glib::signal_timeout().connect(
            sigc::mem_fun(*this, &NodeEditor::onProbeTick), 33);
    }
    else
        probeTick_.disconnect();
}

bool NodeEditor::onProbeTick (void)
{
    bool anything = false;

    for (size_t i = 0; i < probes_.size(); i++)
    {
        Probe &p = probes_[i];

        if (p.inst == NULL || synth_ == NULL)
            continue;

        /* No tap: ask for one.
         *
         * This is how a probe recovers from the engine dropping its tap, which
         * a patch load on its channel does to every probe on that channel. The
         * first version set slot to -1 here and then skipped anything with a
         * negative slot at the top of this loop, so the comment promising to
         * ask again on the next frame described something that could never
         * happen -- once dropped, a probe was silent for good.
         *
         * The engine's armProbe rather than the editor's: the panel already
         * exists and the slot is the only thing missing, and the editor's
         * would rebuild the graph from inside a timer. */
        if (p.slot < 0)
        {
            if (!attached())
                continue;

            string why;

            p.slot = synth_->armProbe(channel_, p.node, p.arg, why);

            if (p.slot < 0)
                continue;
        }

        thProbe *tap = synth_->probe(p.slot);

        if (tap == NULL)
        {
            /* Dropped between that arm and now. Try again next frame. */
            p.slot = -1;
            continue;
        }

        /* Everything waiting, not one window: the tap publishes a window at a
           time and this runs at a thirtieth of a second, so there are usually
           one or two and occasionally more. A visual module must not care
           where the boundaries fell, which is the property visualcheck
           asserts. */
        for (;;)
        {
            const unsigned int got =
                tap->read(&probeDrain_[0], (unsigned int)probeDrain_.size());

            if (got == 0)
                break;

            p.module->feed(p.inst, &probeDrain_[0], got);
            anything = true;
        }
    }

    /* One redraw for all of them. queue_draw invalidates the whole widget, so
       calling it per probe would only make the same frame more expensive. */
    if (anything || !probes_.empty())
        canvas_.queue_draw();

    /* And the enlarged windows, which also drops the ones whose probe has
       gone. Here rather than in disarmProbe so that a probe removed by a
       reload -- which does not go through disarmProbe -- is caught too. */
    syncEnlarged();

    return true;
}

void NodeEditor::paintProbe (int box, const Cairo::RefPtr<Cairo::Context> &cr,
                             int w, int h)
{
    const int i = probeForBox(box);

    if (i < 0)
        return;

    const Probe &p = probes_[i];

    if (p.module && p.inst)
        p.module->draw(p.inst, cr->cobj(), w, h);
}

/* Right-click: offer to watch this port, or to stop watching it. */
void NodeEditor::onContextRequested (int box, int port, double x, double y)
{
    if (looking())
        return;

    if (box < 0 || box >= (int)graph_.boxes().size())
        return;

    const NodeGraph::Box &b = graph_.boxes()[box];

    Gtk::Box *menu = Gtk::manage(new Gtk::Box(Gtk::Orientation::VERTICAL, 2));

    menu->set_margin(4);

    /* On a panel: the only thing to offer is removing it. */
    if (b.isProbe)
    {
        Gtk::Button *btn =
            Gtk::manage(new Gtk::Button("Stop watching " + b.probeArg));

        /* By name, resolved when clicked. An index captured while the menu was
           being built would be stale if anything disarmed a probe in between,
           and "stop watching this" removing a different one is exactly the
           sort of bug that gets blamed on the engine. */
        const string node = graph_.boxes()[b.attachedTo].name;
        const string arg = b.probeArg;

        btn->set_has_frame(false);
        btn->signal_clicked().connect([this, node, arg]() {
            ctxPopover_.popdown();

            for (size_t i = 0; i < probes_.size(); i++)
                if (probes_[i].node == node && probes_[i].arg == arg)
                {
                    disarmProbe(i);
                    setStatus("Stopped watching " + node + "." + arg);
                    return;
                }
        });

        menu->append(*btn);
    }
    else if (b.isControl && (port < 0 || port >= (int)b.ports.size() ||
                             b.ports[port].isInput))
    {
        /* Not on the output port: that still offers to watch it, since a
           control is a signal like any other. Anywhere else on a control --
           its strip, its slider, its frame -- the useful answer is its range,
           which is the one thing about it the canvas can neither show nor
           change. */
        Gtk::Button *btn = Gtk::manage(
            new Gtk::Button("Range, label and group of @" + b.ctlArg +
                            "\xe2\x80\xa6"));

        /* By name, like the probe entry above and for the same reason: a box
           index captured while the menu was open would be stale if anything
           rebuilt the graph in between. */
        const string ctl = b.ctlArg;

        btn->set_has_frame(false);
        btn->set_tooltip_text(
            "The minimum and maximum the slider runs between, what it is "
            "labelled, and which titled block it is drawn in.");
        btn->signal_clicked().connect([this, ctl]() {
            ctxPopover_.popdown();
            onEditControl(graph_.boxByName("@" + ctl));
        });

        menu->append(*btn);
    }
    else if (port >= 0 && port < (int)b.ports.size() &&
             !b.ports[port].isInput)
    {
        const string node = b.name;
        const string arg = b.ports[port].name;

        if (visuals_.empty())
        {
            Gtk::Label *lbl = Gtk::manage(new Gtk::Label(
                "No visual modules in " + visualRoot_));

            lbl->set_margin(6);
            lbl->set_wrap(true);
            lbl->set_max_width_chars(48);
            lbl->set_tooltip_text(
                "Set THINK_PLUGIN_PATH to the plugins directory of the build "
                "you are running, or remove stale .so files from the source "
                "tree -- thinksynth looks in ./plugins before the directory "
                "beside its own binary.");
            menu->append(*lbl);
        }

        for (std::map<std::string, thVisual *>::iterator v = visuals_.begin();
             v != visuals_.end(); ++v)
        {
            const string name = v->first;

            Gtk::Button *btn =
                Gtk::manage(new Gtk::Button("Watch " + arg + " with " + name));

            btn->set_has_frame(false);
            btn->set_tooltip_text(v->second->desc());
            btn->signal_clicked().connect([this, node, arg, name]() {
                ctxPopover_.popdown();
                armProbe(node, arg, name);
            });

            menu->append(*btn);
        }
    }
    else if (!deletable(b))
    {
        /* Not a port and not a panel. Saying so is better than a menu that
           silently does not appear, which reads as a broken right-click. */
        Gtk::Label *lbl = Gtk::manage(
            new Gtk::Label("Right-click an output port to watch it"));

        lbl->set_margin(6);
        menu->append(*lbl);
    }

    /* The box itself, as Delete would take it: what is selected when the box
       is part of that, else the box alone -- a right-click does not select,
       and a Delete here taking whatever was would take the wrong thing. */
    if (!b.isProbe && deletable(b))
    {
        const string key = NodeLayout::keyFor(graph_, box);
        Gtk::Button *btn = Gtk::manage(new Gtk::Button(
            "Delete " + string(b.isControl ? "@" + b.ctlArg : b.name)));

        btn->set_has_frame(false);
        btn->signal_clicked().connect([this, key]() {
            ctxPopover_.popdown();

            /* A control drawn on its node is attached and deletable; a
               probe's panel, which shares its host's name, is neither. */
            for (int i = 0; i < (int)graph_.boxes().size(); i++)
                if (!graph_.boxes()[i].isProbe &&
                    NodeLayout::keyFor(graph_, i) == key)
                {
                    if (!canvas_.isSelected(i))
                        canvas_.setSelected(i);

                    onDeleteNode();
                    return;
                }
        });

        menu->append(*btn);
    }

    popMenu(menu, x, y);
}

void NodeEditor::popMenu (Gtk::Widget *menu, double x, double y)
{
    ctxPopover_.set_parent(canvas_);
    ctxPopover_.set_child(*menu);
    ctxPopover_.set_has_arrow(false);

    Gdk::Rectangle at((int)x, (int)y, 1, 1);

    ctxPopover_.set_pointing_to(at);
    ctxPopover_.popup();
}

/* `from.out -> to.in', as the status bar and the menu name a wire. */
string NodeEditor::wireName (int edge) const
{
    const NodeGraph::Edge &e = graph_.edges()[edge];

    return graph_.boxes()[e.fromBox].name + "." +
           graph_.boxes()[e.fromBox].ports[e.fromPort].name + " -> " +
           graph_.boxes()[e.toBox].name + "." +
           graph_.boxes()[e.toBox].ports[e.toPort].name;
}

void NodeEditor::onWireSelected (int edge)
{
    if (looking())
        return;

    if (edge >= 0 && edge < (int)graph_.edges().size())
    {
        setStatus("The wire " + wireName(edge) + ".  Delete cuts it.");
        say(status_.get_text());
    }
}

void NodeEditor::onWireContext (int edge, double x, double y)
{
    if (looking())
        return;

    if (edge < 0 || edge >= (int)graph_.edges().size())
        return;

    /* By name, resolved when clicked, as the probe entries are. */
    const string wire = wireName(edge);
    Gtk::Box *menu = Gtk::manage(new Gtk::Box(Gtk::Orientation::VERTICAL, 2));
    Gtk::Button *btn = Gtk::manage(new Gtk::Button("Disconnect " + wire));

    menu->set_margin(4);
    btn->set_has_frame(false);
    btn->signal_clicked().connect([this, wire]() {
        ctxPopover_.popdown();

        for (int e = 0; e < (int)graph_.edges().size(); e++)
            if (wireName(e) == wire)
            {
                onDisconnect(e);
                return;
            }
    });

    menu->append(*btn);
    popMenu(menu, x, y);
}

/* ------------------------------------------------------------------------
 * The enlarged view. See the Enlarged struct in NodeEditor.h.
 * ------------------------------------------------------------------------ */

void NodeEditor::onProbeActivated (int box)
{
    if (looking())
        return;

    const int i = probeForBox(box);

    if (i < 0)
        return;

    const string node = probes_[i].node;
    const string arg = probes_[i].arg;

    /* Already open: raise it rather than opening a second window on the same
       signal, which would be two views of one instance and no way to tell
       them apart. */
    for (size_t e = 0; e < enlarged_.size(); e++)
        if (enlarged_[e].node == node && enlarged_[e].arg == arg)
        {
            enlarged_[e].win->present();
            return;
        }

    Enlarged en;

    en.node = node;
    en.arg = arg;
    en.win = new Gtk::Window();
    en.area = Gtk::manage(new Gtk::DrawingArea());

    en.win->set_title(node + "." + arg + " -- " + probes_[i].visual);

    /* Four times the panel in each direction, which for a spectrogram is the
       difference between a smudge and a picture. Resizable from there. */
    en.win->set_default_size(512, 320);
    en.win->set_child(*en.area);

    en.area->set_draw_func(
        sigc::bind(sigc::mem_fun(*this, &NodeEditor::paintEnlarged),
                   node, arg));

    /* Closing hides; it does not destroy.
     *
     * The same shape as every other secondary window here -- see
     * MainSynthWindow::onSubWindowClose -- and worth stating precisely, since
     * the obvious reason for it turns out not to be the reason.
     *
     * GTK4's default close-request handler calls gtk_window_destroy, and the
     * fear is that this frees a window allocated with `new' and leaves
     * enlarged_ holding a dangling pointer. Measured: it does not. gtkmm's
     * wrapper holds its own reference, so after a default close the C++ object
     * and its child are both still alive and syncEnlarged reaps them safely.
     * There is no use-after-free here to fix.
     *
     * What it does buy: the list, not the window manager, decides when one of
     * these goes -- so a window that has been closed is hidden rather than
     * destroyed, and onProbeActivated can raise it again with present()
     * without relying on GTK tolerating present-after-destroy, which is not
     * something it promises. And Ctrl+W goes through close() rather than
     * hiding directly, so the title bar's button and the key take one path;
     * two ways to close one window that do different things is how one of them
     * ends up untested. */
    {
        Gtk::Window *win = en.win;

        en.win->signal_close_request().connect([win]() -> bool {
            win->set_visible(false);
            return true;
        }, false);

        /* A key controller in the capture phase rather than an application
           accelerator, because these windows are deliberately not added to the
           application and an accelerator registered there would never reach
           them. See MainSynthWindow::addCloseAccel, which says it at length. */
        Glib::RefPtr<Gtk::EventControllerKey> keys =
            Gtk::EventControllerKey::create();

        keys->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
        keys->signal_key_pressed().connect(
            [win](guint keyval, guint, Gdk::ModifierType state) -> bool {
                if ((keyval == GDK_KEY_w || keyval == GDK_KEY_W) &&
                    (state & Gdk::ModifierType::CONTROL_MASK) ==
                        Gdk::ModifierType::CONTROL_MASK)
                {
                    win->close();
                    return true;
                }

                return false;
            }, false);

        en.win->add_controller(keys);
    }

    enlarged_.push_back(en);

    /* The tick has to be running for syncEnlarged to notice this window's
       probe going away. It already is -- a probe had to exist to get here --
       but saying so keeps the invariant in one place. */
    updateProbeTick();

    en.win->present();

    /* The tick may not be running: a probe can be armed on a patch that is not
       playing, and there is nothing to drain. The window still has to be
       drawn once. */
    en.area->queue_draw();
}

void NodeEditor::paintEnlarged (const Cairo::RefPtr<Cairo::Context> &cr,
                                int w, int h, string node, string arg)
{
    /* Looked up every frame. The probe list is rebuilt by every reload and
       compacted by every disarm, so anything cached when the window opened
       would be pointing at a different probe by now -- or at none. */
    for (size_t i = 0; i < probes_.size(); i++)
        if (probes_[i].node == node && probes_[i].arg == arg)
        {
            if (probes_[i].module && probes_[i].inst)
                probes_[i].module->draw(probes_[i].inst, cr->cobj(), w, h);

            return;
        }

    /* The probe has gone but the window has not caught up yet -- syncEnlarged
       closes it on the next tick. Drawing nothing is better than drawing the
       wrong signal for one frame. */
}

void NodeEditor::syncEnlarged (void)
{
    for (size_t e = 0; e < enlarged_.size(); )
    {
        bool alive = false;

        for (size_t i = 0; i < probes_.size() && !alive; i++)
            if (probes_[i].node == enlarged_[e].node &&
                probes_[i].arg == enlarged_[e].arg)
                alive = true;

        /* A window the user closed counts as gone too: GTK hides it rather
           than destroying it, so without this the list would grow a dead
           entry per open and every one of them would be redrawn forever. */
        if (!alive || !enlarged_[e].win->get_visible())
        {
            delete enlarged_[e].win;
            enlarged_.erase(enlarged_.begin() + e);

            /* Nothing to renumber: the draw functions are bound to names. */
            continue;
        }

        enlarged_[e].area->queue_draw();
        e++;
    }

    /* The tick may have just lost its last reason to run: an editor that is
       not attached keeps it going only for the windows, so closing the last
       one has to stop it. Without this the timer ran forever on an editor with
       no probes and no windows, since updateProbeTick was reached from nowhere
       else once the list was empty. */
    updateProbeTick();
}

void NodeEditor::closeAllEnlarged (void)
{
    for (size_t e = 0; e < enlarged_.size(); e++)
        delete enlarged_[e].win;

    enlarged_.clear();
}
