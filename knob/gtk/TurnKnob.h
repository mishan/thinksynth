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

#ifndef TURN_KNOB_H
#define TURN_KNOB_H

/*
 * A knob, an upright fader or a flat bar, for GTK4: the web's <turn-knob> (../README.md)
 * with the same properties, signals and rules.
 *
 * One stop for the Tab key: the face, a slider to a screen reader. The name is
 * above it, and the value below is a button that opens a box to type in; a bar
 * has both on it.
 */

#include <gtkmm.h>

#include "Draw.h"

class TurnKnob : public Gtk::Box
{
public:
    enum class Shape { KNOB, FADER, BAR };

    explicit TurnKnob (const turnknob::Control &control = {},
                       const Glib::ustring &label = "",
                       Shape shape = Shape::KNOB,
                       turnknob::Size size = turnknob::Size::M);
    ~TurnKnob (void) override;

    void setControl (const turnknob::Control &control);
    const turnknob::Control &control (void) const { return control_; }

    void setLabel (const Glib::ustring &label);
    /* What a screen reader says for it, where what is around the knob is part
       of its name to the eye. Empty for the label. */
    void setSpokenLabel (const Glib::ustring &label);

    /* Fires nothing. While a person drags, types or turns the wheel it
       waits, and is dropped if they change the value: theirs is then
       told again as the act ends. One set as an input is told is taken for
       its echo. */
    void setValue (double v);
    double value (void) const;

    /* Shows a value that cannot be changed. */
    void setLocked (bool locked);
    bool locked (void) const { return state_.locked; }

    /* The color of the value's arc. */
    void setPaint (const Gdk::RGBA &color);
    /* What it draws with, for a picture beside it. */
    Gdk::RGBA color (turnknob::Color c) const;

    /* How far along its travel it is, 0 to 1. */
    double position (void) const;
    /* A drag by a hand on something else, a picture of this knob's value: to
       where a turn that far along would land, from `take', which says whether
       there is anything to turn, till `letGo', which can put back the value
       from before. */
    bool take (void);
    void turnTo (double p, bool fine = false);
    void letGo (bool keep = true);

    /* Where a widget is in its window. A drag is told in the widget's own
       pixels, which move with a panel that scrolls to show what has just had
       the focus. */
    struct Place { double x, y; };
    static Place placeOf (Gtk::Widget &w);

    /* The slider, for whatever names or describes this from outside. */
    Gtk::Widget &face (void) { return *face_; }

    /* For each value a person makes, and once at the end of an act if the
       value differs from before it. A handler must not delete the knob. */
    sigc::signal<void(void)> &signalInput (void) { return input_; }
    sigc::signal<void(void)> &signalChange (void) { return change_; }
    /* For whatever draws the value too: it may be another, whoever set it. */
    sigc::signal<void(void)> &signalShown (void) { return shown_; }

protected:
    /* What the event controllers say, in the face's pixels. */
    void press (double x, double y, bool touch);
    void motion (double x, double y, bool fine);
    void release (double at);
    void cancel (void);
    bool scrolled (double pixels, bool fine);
    bool keyPressed (guint key, Gdk::ModifierType mods);
    /* Whether this is Enter repeating itself. */
    bool enterAgain (guint key, bool down);
    void openBox (void);
    /* Whether it closed: text that is no number keeps it open. */
    bool enterBox (void);
    void closeBox (bool keep);

    Gtk::Entry &box (void) { return box_; }
    bool typing (void) const { return typing_; }

private:
    void tell (const turnknob::Events &heard);
    void takeBack (void);
    void act (turnknob::Act::Kind kind, double v);
    double keyedTo (turnknob::Key key, bool shift = false) const;
    void endDrag (void);
    void settle (void);
    void sayWrong (bool wrong);
    void layOut (void);
    bool onNumber (double x, double y) const;
    void watchFace (void);
    void watchBox (void);
    void render (void);
    void draw (const Cairo::RefPtr<Cairo::Context> &cr, int w, int h);

    turnknob::Control control_;
    turnknob::State state_;
    std::optional<double> missed_;      /* set by the program meanwhile */
    bool behind_ = false;               /* ...and since the last input */
    bool telling_ = false;              /* what is set now is an echo */
    Glib::ustring label_, spokenLabel_;
    Shape shape_;
    turnknob::Size size_;
    std::optional<Gdk::RGBA> paint_;

    std::optional<turnknob::Drag> drag_;
    bool dragged_ = false;
    bool elsewhere_ = false;    /* the drag is by `take' */
    Place start_ = { 0, 0 };    /* of the face, at a press */
    double lastX_ = 0, lastY_ = 0;
    std::optional<turnknob::Tap> tap_;
    sigc::connection settling_;
    std::vector<sigc::connection> watch_;   /* to the parts' signals */

    Gtk::Overlay bar_;          /* the face under the words, for a bar */
    Gtk::Box words_;
    Gtk::Label name_;
    Gtk::DrawingArea *face_;
    Gtk::Stack value_;
    Gtk::Button number_;
    Gtk::Entry box_;
    bool typing_ = false;
    bool enterDown_ = false;
    Glib::ustring was_;         /* the box's text as it opened */
    Glib::ustring said_;        /* the last value given a screen reader */

    sigc::signal<void(void)> input_, change_, shown_;
};

#endif /* TURN_KNOB_H */
