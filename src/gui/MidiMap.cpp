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

#include <iostream>
#include <sstream>

#include <gtkmm.h>
#include <stdio.h>

#include "think.h"
#include "gthPatchfile.h"
#include "MidiMap.h"
#include "MidiRoutesView.h"
#include "gthPrefs.h"
#include "ColumnUtil.h"

/* A channel's instrument as Channels names it: its patch file
   without ".patch", or its .dsp when no patch file has been saved. Both
   the destination combo and the connection list use it. */
static string instrumentName (gthPatchManager::PatchFile *patch)
{
    if (patch == NULL)
        return "Untitled";

    string name = patch->filename.empty()
        ? thUtil::basename(patch->doc.dsp.c_str())
        : thUtil::basename(patch->filename.c_str());

    const string ext = ".patch";

    if (name.size() > ext.size() &&
        name.compare(name.size() - ext.size(), ext.size(), ext) == 0)
        name.erase(name.size() - ext.size());

    return name.empty() ? "Untitled" : name;
}

MidiMap::MidiMap (thSynth *argsynth)
    : Gtk::Box(Gtk::Orientation::VERTICAL)
{
    rebuilding_ = false;
    settingDetails_ = false;

    /* All of these are read before anything necessarily sets them, and -1
       for the channel cannot accidentally name channel 0. */
    selectedDestChan_ = -1;
    selectedMin_ = 0;
    selectedMax_ = 0;
    selectedExp_ = 0;

    gthPatchManager *patchMgr = gthPatchManager::instance();

    synth_ = argsynth;

    mainVBox_ = manage(new Gtk::Box(Gtk::Orientation::VERTICAL));
    inputVBox_ = manage(new Gtk::Box(Gtk::Orientation::VERTICAL, 0));
    inputVBox_->set_size_request(-1, 140);
    newConnectionFrame_ = manage(new Gtk::Frame("Connection Source"));
    destinationFrame_ = manage(new Gtk::Frame("Connection Destination"));
    detailsFrame_ = manage(new Gtk::Frame("Connection Details"));
    connectFrame_ = manage(new Gtk::Frame("Connections"));
    /* Source over destination rather than beside it: this is a pane, and
       side by side the two made it the widest thing in the window. */
    srcDestHBox_ = manage(new Gtk::Box(Gtk::Orientation::VERTICAL, 3));
    newConnectionHBox_ = manage(new Gtk::Box(Gtk::Orientation::HORIZONTAL, 0));
    destinationHBox_ = manage(new Gtk::Box(Gtk::Orientation::HORIZONTAL, 4));
    destinationHBox_->set_homogeneous(true);
    /* The range on one row and the curve under it. Six equal cells in
       one row, each as wide as a spin button, made this alone the width
       of a window. */
    detailsHBox_ = manage(new Gtk::Box(Gtk::Orientation::VERTICAL, 3));
    buttonsHBox_ = manage(new Gtk::Box(Gtk::Orientation::HORIZONTAL, 0));
    buttonsHBox_->set_homogeneous(true);

    channelLbl_ = manage(new Gtk::Label("MIDI Channel"));
    channelAdj_ = Gtk::Adjustment::create(1, 1, 16);
    channelSpinBtn_ = manage(new Gtk::SpinButton(channelAdj_, 1, 0));
    channelSpinBtn_->signal_value_changed().connect(
        sigc::mem_fun(*this,&MidiMap::onChannelChanged));
    selectedChan_ = 0;

    controllerLbl_ = manage(new Gtk::Label("Controller"));
    controllerAdj_ = Gtk::Adjustment::create(0, 0, 127);
    controllerSpinBtn_ = manage(new Gtk::SpinButton(controllerAdj_, 1, 0));
    controllerSpinBtn_->signal_value_changed().connect(
        sigc::mem_fun(*this,&MidiMap::onControllerChanged));
    selectedController_ = 0;

    minLbl_ = manage(new Gtk::Label("Minimum"));
    minAdj_ = Gtk::Adjustment::create(0, 0, 0);
    minSpinBtn_ = manage(new Gtk::SpinButton(minAdj_, .1, 4));
    minSpinBtn_->signal_value_changed().connect(sigc::mem_fun(
                                                *this,&MidiMap::onMinChanged));
    maxLbl_ = manage(new Gtk::Label("Maximum"));
    maxAdj_ = Gtk::Adjustment::create(0, 0, 0);
    maxSpinBtn_ = manage(new Gtk::SpinButton(maxAdj_, .1, 4));
    maxSpinBtn_->signal_value_changed().connect(sigc::mem_fun(
                                                *this,&MidiMap::onMaxChanged));

    /* Room for a range's top end at four decimals: "127.0000" was cut to
       "127.000" in the width GTK gives a spin button by default. */
    minSpinBtn_->set_width_chars(9);
    maxSpinBtn_->set_width_chars(9);

    expLbl_ = manage(new Gtk::Label("Exponential"));
    expCheckBtn_ = manage(new Gtk::CheckButton);
    expCheckBtn_->signal_toggled().connect(sigc::mem_fun(
                                                *this,&MidiMap::onExpToggled));

    addBtn_ = manage(new Gtk::Button("A_dd/Modify Connection", true));
    addBtn_->signal_clicked().connect(sigc::mem_fun(*this,
                                                   &MidiMap::onAddButton));
    delBtn_ = manage(new Gtk::Button("_Remove Connection", true));
    delBtn_->signal_clicked().connect(sigc::mem_fun(*this,
                                                   &MidiMap::onDelButton));

    /* Nothing is selected yet, and Remove is the one button that only means
       something against a selected connection. onConnectionMoved turns it on
       and off from there. */
    delBtn_->set_sensitive(false);
    addBtn_->set_hexpand(true);
    buttonsHBox_->append(*addBtn_);
    delBtn_->set_hexpand(true);
    buttonsHBox_->append(*delBtn_);

    destChanCombo_ = manage(new Gtk::ComboBoxText);
    destChanCombo_->signal_changed().connect(
        sigc::mem_fun(*this, &MidiMap::onDestChanSelected));
    fillDestChanCombo();

    destArgCombo_ = manage(new Gtk::ComboBoxText);
    destArgCombo_->signal_changed().connect(
        sigc::mem_fun(*this, &MidiMap::onDestArgSelected));
    fillDestArgCombo(selectedDestChan_);

    mainVBox_->set_vexpand(true);
    append(*mainVBox_);

    channelLbl_->set_hexpand(true);
    newConnectionHBox_->append(*channelLbl_);
    newConnectionHBox_->append(*channelSpinBtn_);
    controllerLbl_->set_hexpand(true);
    newConnectionHBox_->append(*controllerLbl_);
    newConnectionHBox_->append(*controllerSpinBtn_);
    newConnectionFrame_->set_child(*newConnectionHBox_);

    destChanCombo_->set_hexpand(true);
    destinationHBox_->append(*destChanCombo_);
    destArgCombo_->set_hexpand(true);
    destinationHBox_->append(*destArgCombo_);
    destinationFrame_->set_child(*destinationHBox_);

    newConnectionFrame_->set_hexpand(true);
    srcDestHBox_->append(*newConnectionFrame_);
    destinationFrame_->set_hexpand(true);
    srcDestHBox_->append(*destinationFrame_);

    Gtk::Box *rangeRow = manage(new Gtk::Box(Gtk::Orientation::HORIZONTAL, 6));
    Gtk::Box *curveRow = manage(new Gtk::Box(Gtk::Orientation::HORIZONTAL, 6));

    minLbl_->set_hexpand(true);
    rangeRow->append(*minLbl_);
    rangeRow->append(*minSpinBtn_);
    maxLbl_->set_hexpand(true);
    rangeRow->append(*maxLbl_);
    rangeRow->append(*maxSpinBtn_);
    expLbl_->set_hexpand(true);
    expLbl_->set_xalign(1.0);
    curveRow->append(*expLbl_);
    curveRow->append(*expCheckBtn_);
    detailsHBox_->append(*rangeRow);
    detailsHBox_->append(*curveRow);
    detailsFrame_->set_child(*detailsHBox_);

    connectScroll_.set_child(connectView_);
    connectScroll_.set_policy(Gtk::PolicyType::AUTOMATIC, Gtk::PolicyType::AUTOMATIC);
    connectScroll_.set_size_request(-1, 128);

    /* A column view with no rows is a header over a blank box, which
       reads as broken rather than as empty; this says what it is for. */
    connectEmpty_.set_text("No controllers routed yet. Pick a source and a "
                           "parameter below, then Add.");
    connectEmpty_.add_css_class("dim-label");
    connectEmpty_.set_wrap(true);
    connectEmpty_.set_justify(Gtk::Justification::CENTER);
    connectEmpty_.set_margin(12);
    connectEmpty_.set_can_target(false);
    connectOverlay_.set_child(connectScroll_);
    connectOverlay_.add_overlay(connectEmpty_);

    connectFrame_->set_child(connectOverlay_);

    connectModel_ = Gio::ListStore<MidiMapRow>::create();
    connectSelection_ = Gtk::SingleSelection::create(connectModel_);

    /* Nothing selected until the user picks something. SingleSelection
       otherwise selects row 0 as soon as the model is filled, which would fire
       the handlers below and load a connection into the editor that the user
       never asked for. */
    connectSelection_->set_autoselect(false);
    connectSelection_->set_can_unselect(true);
    connectSelection_->set_selected(GTK_INVALID_LIST_POSITION);

    connectView_.set_model(connectSelection_);

    /* The row that is current, however it became current -- mouse or
       keyboard. The TreeView spelling was signal_cursor_changed; the
       ColumnView equivalent is the selection model saying so. */
    connectSelection_->property_selected().signal_changed().connect(
        sigc::mem_fun(*this, &MidiMap::onConnectionSelected));
    connectSelection_->property_selected().signal_changed().connect(
        sigc::mem_fun(*this, &MidiMap::onConnectionMoved));

    populateConnections();

    /* +1 on the channel, here rather than in the model: MIDI numbers channels
       from zero and everything a user reads numbers them from one. The
       controller is *not* shifted -- controller 0 is called 0 everywhere,
       including in every MIDI reference -- which is what the previous list
       showed and what this keeps. */
    connectView_.append_column(gthTextColumn("Channel",
        [](const Glib::RefPtr<Glib::ObjectBase> &o) {
            Glib::RefPtr<MidiMapRow> r =
                std::dynamic_pointer_cast<MidiMapRow>(o);
            return r ? Glib::ustring::format(r->chan() + 1) : Glib::ustring();
        }, Gtk::Align::END));

    connectView_.append_column(gthTextColumn("Controller",
        [](const Glib::RefPtr<Glib::ObjectBase> &o) {
            Glib::RefPtr<MidiMapRow> r =
                std::dynamic_pointer_cast<MidiMapRow>(o);
            return r ? Glib::ustring::format(r->controller()) : Glib::ustring();
        }, Gtk::Align::END));

    connectView_.append_column(gthTextColumn("Instrument",
        [](const Glib::RefPtr<Glib::ObjectBase> &o) {
            Glib::RefPtr<MidiMapRow> r =
                std::dynamic_pointer_cast<MidiMapRow>(o);
            return r ? r->instrument() : Glib::ustring();
        }));

    connectView_.append_column(gthTextColumn("Parameter",
        [](const Glib::RefPtr<Glib::ObjectBase> &o) {
            Glib::RefPtr<MidiMapRow> r =
                std::dynamic_pointer_cast<MidiMapRow>(o);
            return r ? r->argName() : Glib::ustring();
        }));

    srcDestHBox_->set_vexpand(true);
    inputVBox_->append(*srcDestHBox_);
    detailsFrame_->set_vexpand(true);
    inputVBox_->append(*detailsFrame_);
    buttonsHBox_->set_vexpand(true);
    inputVBox_->append(*buttonsHBox_);

    connectFrame_->set_vexpand(true);
    mainVBox_->append(*connectFrame_);
    mainVBox_->append(*inputVBox_);

    /* Which engine channels live MIDI input plays: this machine's routes,
       over any a piece names. */
    Gtk::Frame *routesFrame = manage(new Gtk::Frame("Input routes"));
    MidiRoutesView *routes = MidiRoutesView::forPrefs(gthPrefs::instance());

    routes->set_margin(6);
    routesFrame->set_child(*routes);
    mainVBox_->append(*routesFrame);


    patchMgr->signal_patches_changed().connect(
        sigc::mem_fun(*this, &MidiMap::onPatchChanged));
}

MidiMap::~MidiMap (void)
{
}

void MidiMap::set_sensitive (bool sensitive)
{
    destArgCombo_->set_sensitive(sensitive);
    addBtn_->set_sensitive(sensitive);
    minSpinBtn_->set_sensitive(sensitive);
    maxSpinBtn_->set_sensitive(sensitive);
    expCheckBtn_->set_sensitive(sensitive);
}

/* The old Gtk::Combo held a list of arbitrary widgets, so each entry could
 * carry its own button-press and focus handlers bound to the channel it stood
 * for. Gtk::ComboBoxText is model-backed: entries are (id, text) pairs and the
 * widget has a single signal_changed. The channel number therefore travels as
 * the entry's id and is recovered on selection, rather than being baked into
 * per-item signal bindings.
 */
void MidiMap::fillDestChanCombo (void)
{
    gthPatchManager *patchMgr = gthPatchManager::instance();
    int numPatches = patchMgr->numPatches();
    bool first = true;

    /* Rebuilding the model fires signal_changed; suppress it or selecting a
       channel would recurse back through here. */
    rebuilding_ = true;

    destChanCombo_->remove_all();

    for (int i = 0; i < numPatches; i++)
    {
        if (patchMgr->isLoaded(i) == false)
            continue;

        gthPatchManager::PatchFile *patch = patchMgr->getPatch(i);
        std::ostringstream chanStr, idStr;

        chanStr << i + 1 << ": ";
        idStr << i;

        destChanCombo_->append(idStr.str(),
                               chanStr.str() + instrumentName(patch));

        if (first)
        {
            first = false;
            selectedDestChan_ = i;
        }
    }

    rebuilding_ = false;

    setDestChanCombo();
}

/* Selects the current channel. Under Gtk::Combo this meant rebuilding the list
   with the selection pushed to the front; now it is just set_active_id. */
void MidiMap::setDestChanCombo (void)
{
    std::ostringstream idStr;

    idStr << selectedDestChan_;

    rebuilding_ = true;
    destChanCombo_->set_active_id(idStr.str());
    rebuilding_ = false;
}

/* signal_changed replaces the per-item button-press and focus handlers. */
void MidiMap::onDestChanSelected (void)
{
    if (rebuilding_)
        return;

    Glib::ustring id = destChanCombo_->get_active_id();

    if (id.empty())
        return;

    onDestChanComboChanged(atoi(id.c_str()));
}

/* Same treatment as the channel combo. thArg pointers cannot be ids, so the
   arg name is the id and is looked back up on selection -- which is also safer
   than holding a raw thArg* in a widget across a patch reload. */
void MidiMap::fillDestArgCombo (int chan)
{
    bool first = true;

    /* Cleared before the rebuild, not after. Leaving it set meant a channel
       with no visible args kept the arg from the channel before it, and every
       control below went on editing something the combo no longer showed. */
    selectedArg_.clear();
    thArg *arg = NULL;

    rebuilding_ = true;
    destArgCombo_->remove_all();

    if (synth_->getChannel(chan))
    {
        gthPatchManager *patchMgr = gthPatchManager::instance();
        thArgMap argList = patchMgr->getChannelArgs(chan);

        for (thArgMap::iterator i = argList.begin(); i != argList.end(); i++)
        {
            if (i->second == NULL || i->second->widgetType() == thArg::HIDE)
                continue;

            destArgCombo_->append(i->first,
                                  (i->second->label().length() > 0) ?
                                  i->second->label() : i->second->name());

            if (first)
            {
                first = false;
                arg = i->second;
            }
        }
    }

    rebuilding_ = false;

    /* Through the same path as a pick from the combo, so the spinners
       take the arg's range too. Setting only selectedMin_ and selectedMax_
       left them at the 0..0 they were built with: the window opened with
       Minimum and Maximum both 0 and neither able to move. */
    if (arg)
    {
        onDestArgComboChanged(arg);
        setDestArgCombo(chan);
    }

    /* The details and the Add button only mean anything with an arg selected.
       They used to be disabled when the list came up empty and stopped being
       so during the port, which left them live with no arg selected. */
    set_sensitive(arg != NULL);
}

void MidiMap::setDestArgCombo (int chan)
{
    if (selectedArg_.empty())
        return;

    rebuilding_ = true;
    destArgCombo_->set_active_id(selectedArg_);
    rebuilding_ = false;
}

void MidiMap::onDestArgSelected (void)
{
    if (rebuilding_)
        return;

    Glib::ustring id = destArgCombo_->get_active_id();

    if (id.empty())
        return;

    gthPatchManager *patchMgr = gthPatchManager::instance();
    thArgMap argList = patchMgr->getChannelArgs(selectedDestChan_);
    thArgMap::iterator i = argList.find(id);

    if (i != argList.end() && i->second)
        onDestArgComboChanged(i->second);
}

void MidiMap::populateConnections (void)
{
    gthPatchManager *patchMgr = gthPatchManager::instance();
    thMidiControllerConnection *connection;
    string instrument;
    
    connectModel_->remove_all();

    thMidiController::ConnectionMap *connectionMap =
        synth_->getMidiConnectionMap();

    for (thMidiController::ConnectionMap::iterator i =
             connectionMap->begin(); i != connectionMap->end(); i++)
    {
        connection = i->second;
        instrument = instrumentName(
            patchMgr->getPatch(connection->destChan()));
        
        std::ostringstream chanStr;
        chanStr << connection->destChan() + 1 << ": ";
        instrument = chanStr.str() + instrument;

        /* Bound by name; shown by label, while the patch has it. */
        thArg *arg = synth_->getChanArg(connection->destChan(),
                                        connection->argName());

        connectModel_->append(MidiMapRow::create(connection->chan(),
                                                connection->controller(),
                                                instrument,
                                                arg && !arg->label().empty()
                                                    ? arg->label()
                                                    : connection->argName()));
    }

    connectEmpty_.set_visible(connectModel_->get_n_items() == 0);
}


void MidiMap::onChannelChanged (void)
{
    selectedChan_ = (int)channelSpinBtn_->get_value() - 1;
}

void MidiMap::onControllerChanged (void)
{
    selectedController_ = (int)controllerSpinBtn_->get_value();
}

void MidiMap::onDestChanComboChanged (int chan)
{
    fillDestArgCombo(chan);
    selectedDestChan_ = chan;
}

void MidiMap::onDestArgComboChanged (thArg *arg)
{
    selectedArg_ = arg->name();
    setDetails(arg->min(), arg->max(), arg->min(), arg->max());
}

/* Both spinners to the range [lo, hi] and the values min and max.
 *
 * set_range clamps a spinner's value and says so through value-changed, so
 * setting the ranges one at a time let onMinChanged and onMaxChanged
 * overwrite selectedMin_ and selectedMax_ mid-way: going from 0..0 to an
 * arg of 20..20000 left Maximum at 20, and from 20..20000 to one of 0..1
 * left both at 1. The handlers stand aside until both are set, and the
 * selection is taken from the arguments rather than read back. */
void MidiMap::setDetails (double lo, double hi, double min, double max)
{
    settingDetails_ = true;

    minSpinBtn_->set_range(lo, hi);
    maxSpinBtn_->set_range(lo, hi);
    minSpinBtn_->set_value(min);
    maxSpinBtn_->set_value(max);

    settingDetails_ = false;

    selectedMin_ = minSpinBtn_->get_value();
    selectedMax_ = maxSpinBtn_->get_value();
}

void MidiMap::onMinChanged (void)
{
    if (!settingDetails_)
        selectedMin_ = minSpinBtn_->get_value();
}

void MidiMap::onMaxChanged (void)
{
    if (!settingDetails_)
        selectedMax_ = maxSpinBtn_->get_value();
}

void MidiMap::onExpToggled (void)
{
    selectedExp_ = expCheckBtn_->get_active();
}

void MidiMap::onConnectionSelected (void)
{
    /* Nothing to hit-test: the selection has already moved to the row, which
       is what this hears about. The old button-press binding had to work out
       which row had been hit for itself. */
}

void MidiMap::onConnectionMoved (void)
{
    thMidiControllerConnection *selectedConnection;

    {
        Glib::RefPtr<MidiMapRow> row =
            std::dynamic_pointer_cast<MidiMapRow>(
                connectSelection_->get_selected_item());

        /* Nothing selected -- the model was just replaced, or the user
           cleared it. There is no connection to show, so the one thing that
           only makes sense against a selected one goes insensitive and the
           editor is left alone: channel, controller, destination and details
           are also how a *new* connection is composed, and blanking them
           would take the Add button's inputs away with them. */
        if (!row)
        {
            delBtn_->set_sensitive(false);
            return;
        }

        delBtn_->set_sensitive(true);

        {
            /* Straight off the row, in the engine's own numbering. */
            selectedChan_ = row->chan();
            selectedController_ = row->controller();
            channelSpinBtn_->set_value(selectedChan_ + 1);
            controllerSpinBtn_->set_value(selectedController_);
            selectedConnection = synth_->getMidiControllerConnection(
                (unsigned char)selectedChan_,
                (unsigned int)selectedController_);

            /* The list and the controller map can disagree: a connection is
               looked up by channel and controller, and thMidiController now
               refuses an out-of-range pair rather than indexing past its
               array; and the patch on the channel may since have lost the
               arg it names. Every field below reads through these. */
            thArg *arg = selectedConnection
                ? synth_->getChanArg(selectedConnection->destChan(),
                                     selectedConnection->argName())
                : NULL;
            selectedArg_ = arg ? arg->name() : "";
            set_sensitive(arg != NULL);
            if (arg == NULL)
                return;

            selectedDestChan_ = selectedConnection->destChan();
            selectedExp_ = selectedConnection->scale();
            setDestChanCombo();
            setDestArgCombo(selectedDestChan_);
            setDetails(arg->min(), arg->max(),
                       selectedConnection->min(), selectedConnection->max());
            expCheckBtn_->set_active(selectedExp_);
        }
    }
}

void MidiMap::onAddButton (void)
{
    thMidiControllerConnection *connection;

    if (selectedArg_.empty())
        return;

    connection = synth_->getMidiControllerConnection(
        (unsigned char)selectedChan_,
        (unsigned int)selectedController_);

    if (connection)
        delete connection;

    synth_->newMidiControllerConnection((unsigned char)selectedChan_,
                                        (unsigned int)selectedController_,
                                        new thMidiControllerConnection(
                                            selectedMin_, selectedMax_, 
                                            selectedExp_, selectedChan_, 
                                            selectedController_, 
                                            selectedDestChan_, 
                                            selectedArg_));
    populateConnections();
}

void MidiMap::onDelButton (void)
{
    thMidiControllerConnection *connection =
    synth_->getMidiControllerConnection(selectedChan_, selectedController_);

    if (connection)
    {
        delete connection;

        synth_->newMidiControllerConnection((unsigned char)selectedChan_,
                                            (unsigned int)selectedController_,
                                            NULL);

        populateConnections();
    }
}

void MidiMap::onPatchChanged (void)
{
    const string was = selectedArg_;
    const float min = selectedMin_, max = selectedMax_;

    populateConnections();
    setDestChanCombo();
    fillDestArgCombo(selectedDestChan_);

    /* What was picked stays, with its range, while the patch has it. */
    rebuilding_ = true;
    if (destArgCombo_->set_active_id(was))
    {
        thArg *arg = synth_->getChanArg(selectedDestChan_, was);

        selectedArg_ = was;
        if (arg)
            setDetails(arg->min(), arg->max(), min, max);
    }
    rebuilding_ = false;
}
