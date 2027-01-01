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

#ifndef RINGS_VIEW_H
#define RINGS_VIEW_H 1

#include <gtkmm.h>

#include "../RingsCanvas.h"

/* RingsCanvas as a widget: a piece's loops in one picture, turning while it
 * plays. The arrows are on a ring as the pointer is, and which one, and
 * where its hits are written, is said. */
class RingsView : public RingsCanvas, public Gtk::DrawingArea
{
public:
    explicit RingsView (thcScheduler *sched);

    /* The ring picked elsewhere; -1 for none. */
    void showPick (int chain, int stage);

    /* The piece's rings, named for who cannot see them: after a load. */
    void describe (void);

    /* What was last said of the ring picked. */
    const std::string &said (void) const { return said_; }

    /* A key as the controller has it. */
    bool key (guint keyval, Gdk::ModifierType state);

protected:
    void requestRedraw (void) override { queue_draw(); }

    /* Nothing: the drawing is the size of its view. */
    void resizeShell (int, int) override {}

    bool shellViewport (double &x, double &y,
                        double &w, double &h) const override;

private:
    void onDraw (const Cairo::RefPtr<Cairo::Context> &cr, int width,
                 int height);
    void say (void);

    int chain_ = -1, stage_ = -1;
    double x_ = 0, y_ = 0;          /* where the pointer last was */
    std::string said_;
};

#endif /* RINGS_VIEW_H */
