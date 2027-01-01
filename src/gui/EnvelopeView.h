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

#ifndef ENVELOPE_VIEW_H
#define ENVELOPE_VIEW_H

#include <map>
#include <string>
#include <vector>

#include <gtkmm.h>

#include "TurnKnob.h"

/* An envelope's shape, with a handle on each stage: wasm/web/envelope.js.
 *
 * The bars under it are its controls, for a screen reader and the keyboard
 * too: a handle turns those, and the picture is drawn from where they are. */
class EnvelopeView : public Gtk::DrawingArea
{
public:
    /* By stage, as thPanelRow has it. They go when this does. */
    explicit EnvelopeView (const std::map<std::string, TurnKnob *> &bars);

    struct Point { double x, y; };
    struct Outline
    {
        std::vector<Point> corners;
        std::map<std::string, Point> handles;
        double unit, tall, foot;    /* px: a stage's travel, sustain's, and
                                       where the floor is */
    };

    /* The shape in a box w by h. `at' has how far along its own travel each
       stage is, so that 4 ms shows beside 5 s; one that is not there takes no
       room. */
    static Outline outline (const std::map<std::string, double> &at,
                            double w, double h);

private:
    struct Axis
    {
        TurnKnob *bar;
        bool upright;
        double px;              /* for its whole travel */
        double p, moved;
        bool moving;
    };

    Outline shape (void) const;
    void draw (const Cairo::RefPtr<Cairo::Context> &cr, int w, int h);
    void begin (double x, double y);
    void update (double dx, double dy);
    void end (bool keep);
    void onCancel (Gdk::EventSequence *);
    bool onKey (guint key, guint, Gdk::ModifierType);

    std::map<std::string, TurnKnob *> bars_;
    std::vector<Axis> axes_;    /* those in the hand */
    TurnKnob::Place start_ = { 0, 0 };  /* as the drag began */
    double lastX_ = 0, lastY_ = 0;
    bool touch_ = false;
    Gtk::GestureDrag *drag_;
};

#endif /* ENVELOPE_VIEW_H */
