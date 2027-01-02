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
 */

#ifndef SESSION_VIEW_H
#define SESSION_VIEW_H

#include <string>
#include <vector>

#include <gtkmm.h>

#include "SessionModel.h"

/* The piece's form as a grid: a column per section in play order, a row
 * per chain and then per knob, and in each cell what the section writes
 * there. The browser page's Session pane (wasm/web/sessionview.js) on the
 * desktop's terms.
 *
 * A column's heading cues its section: for the end of the one playing,
 * with Shift for the next bar line, and stopped, it goes there. A chain's
 * cell turns the chain off and back on; Enter types a level, or a knob's
 * value, and Delete takes a knob's value out of the section. A row's name
 * picks its chain in every view, and its channel.
 *
 * One Tab stop for the grid: the arrows move between cells, Home and End
 * along a row, and only the cell last moved to is focusable. Above it, the
 * section that cell is in, as written.
 *
 * Nothing here edits: it asks, by name, and the Composer answers with a
 * new grid.
 */
class SessionView : public Gtk::Box
{
public:
    /* A frame around its text, as a label takes the focus only for text
       that can be selected. To a screen reader a button: Orca reads a grid
       cell by its text, "0", and not by its name. */
    class Cell : public Gtk::Frame
    {
    public:
        explicit Cell (float xalign);

        void set_text (const std::string &text) { text_.set_text(text); }
        std::string get_text (void) const { return text_.get_text(); }

    protected:
        Gtk::Label text_;
    };

    SessionView (void);

    /* The piece's form, and each row's engine channel, -1 for none. With
       `why', the piece did not read and there is no form to show. */
    void setGrid (const thSession &grid, const std::vector<int> &channels,
                  const std::string &why = "");

    /* The section the keyboard is in once the next grid comes. */
    void follow (const std::string &section) { follow_ = section; }

    /* The keyboard to a chain's cell in a section, from a press elsewhere. */
    void open (size_t section, size_t chain);

    /* The scheduler's sections and whether it plays: the headings marked,
       and the one cued said as it starts. */
    void at (int playing, int cued, bool running);

    void setCurrentChannel (int channel);

    /* The chain picked, in whichever view; empty for none. */
    void setPart (const std::string &chain);

    /* `text' under the grid and to a screen reader. */
    void say (const std::string &text);
    std::string said (void) const { return said_.get_text(); }

    /* Section `column' to be cued, `bar' for the next bar line. */
    sigc::signal<void (size_t, bool)> &signal_cue (void) { return cue_; }

    /* An edit, and the section the keyboard goes to if it is made. */
    sigc::signal<void (thSessionEdit, std::string)> &signal_edit (void)
    {
        return edit_;
    }

    /* A chain's cell clicked: its section and the chain. */
    sigc::signal<void (std::string, std::string)> &signal_toggle (void)
    {
        return toggle_;
    }

    /* A chain's name picked: the chain, and its channel, -1 for none. */
    sigc::signal<void (size_t, int)> &signal_picked (void)
    {
        return picked_;
    }

    /* Row 0 is the headings and column 0 the rows' names. NULL out of the
       grid. */
    Cell *cell (int r, int c) const;
    int rows (void) const { return (int)grid_.rows.size(); }
    int columns (void) const { return (int)grid_.columns.size(); }

    /* A click on a cell, and a key on the grid: what the controllers
       call, and what a harness presses with. */
    void press (int r, int c, bool shift);
    bool key (guint keyval, Gdk::ModifierType state);

    /* What a cell says of itself: "kick in verse: 0.5". */
    std::string spoken (int r, int c) const;

protected:
    void build (void);              /* the cells, for a grid's new size  */
    void fill (void);               /* and what each says                */
    void fillHeading (int c);
    void go (int r, int c, bool focus);
    void bringUp (Gtk::Widget &to); /* scrolled to, once it has a place  */
    bool takePointer (void);
    void act (int r, int c, bool shift, bool enter);

    /* The section the keyboard is in, or -1. */
    int chosen (void) const;
    void showForm (void);
    void change (thSessionEdit edit, const std::string &then);
    std::string freeName (const std::string &stem) const;
    int newKnob (const thSession &grid) const;

    void type (int r, int c);
    void finishTyping (bool keep, bool focus);
    void leftTyping (void);

    thSession grid_;
    std::vector<int> channels_;
    int current_ = -1;
    std::string part_;
    int r_ = 1, c_ = 1;
    bool running_ = false;
    std::string follow_;
    bool toKnob_ = false;           /* and the row, of a knob to come    */
    sigc::connection untouched_;    /* gives back the pointer (open)     */

    Gtk::Box who_{Gtk::Orientation::HORIZONTAL, 6};
    Gtk::Box does_{Gtk::Orientation::HORIZONTAL, 6};
    Gtk::Entry name_, length_;
    Gtk::CheckButton hold_{"_Hold", true};
    Gtk::Button add_{"_Add", true}, copy_{"_Duplicate", true},
                remove_{"Re_move", true}, earlier_{"_Earlier", true},
                later_{"_Later", true}, drift_{"Add D_rift", true};
    Gtk::DropDown ending_;
    std::vector<std::string> endings_;
    bool showing_ = false;          /* the form is being filled          */

    Gtk::Label about_, said_;
    Gtk::ScrolledWindow scroll_;
    Gtk::Grid cells_;
    std::vector<std::vector<Cell *> > made_;

    /* The entry over the cell being typed in. */
    Gtk::Entry value_;
    bool typing_ = false;
    int typedR_ = 0, typedC_ = 0;

    sigc::signal<void (size_t, bool)> cue_;
    sigc::signal<void (thSessionEdit, std::string)> edit_;
    sigc::signal<void (std::string, std::string)> toggle_;
    sigc::signal<void (size_t, int)> picked_;
};

#endif /* SESSION_VIEW_H */
