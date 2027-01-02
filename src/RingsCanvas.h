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

#ifndef RINGS_CANVAS_H
#define RINGS_CANVAS_H 1

#include <string>
#include <vector>

#include <sigc++/sigc++.h>

#include "CanvasContent.h"
#include "thcScheduler.h"

/* Every loop of a piece in one picture: a ring per stage that says it is
 * one (composer_ring), one inside another, the first chain's outermost.
 *
 * One turn is one time through that ring, so rings of different lengths
 * turn at different speeds and each has a hand of its own. A hit that has
 * drifted is joined to the step it was written on, and one that is held is
 * an arc as long as it sounds. A hit sits further out the higher its note,
 * within its ring, and a ring with rows of notes is wider for it.
 *
 * A press picks a ring and a drag turns one that can be turned. The drag is handed on as the
 * stage's own gesture, in the coordinates composer_input already takes, so
 * what it does and how it is written into the piece are the stage's, and
 * a room carries it like any other.
 *
 * A canvas's content and no widget, as the roll is (RollCanvas.h), and
 * like it always exactly the size of its view. */
class RingsCanvas : public CanvasContent
{
public:
    explicit RingsCanvas (thcScheduler *sched) : sched_(sched) {}

    struct Ring
    {
        int         chain, stage;   /* the scheduler's numbering */
        int         channel;        /* -1 for one that plays none */
        std::string name;           /* the chain's, and the stage's if the
                                       chain has other rings */
        bool        heard;          /* not muted, nor out of the section */
        thcRing     ring;
        bool        keeps;          /* it can change by itself */
        std::string changes;        /* composer_keep's text; "" as written */
    };

    /* The piece's loops as they are now, outermost first. */
    std::vector<Ring> rings (void) const;

    /* The ring picked, by its stage; -1 for none. */
    void pick (int chain, int stage);

    void draw (const Cairo::RefPtr<Cairo::Context> &cr, int width,
               int height) override;

    /* Up and Down pick the next ring out or in; Left and Right turn the
       one picked by a step. */
    bool keyPressed (Key key, unsigned mods = 0) override;

    void pressAt (double x, double y, int button);
    void motionTo (double x, double y);
    void releaseAt (double x, double y, int button);

    /* Where a step of a ring is drawn, in shell pixels, for a harness. */
    bool stepAt (int chain, int stage, int step, double &x, double &y) const;

    /* Whether a hit sounds at `now', or for a point, has its step. One that
       is held can have begun on the turn before, but not before `start',
       when the chain did. */
    static bool sounds (const thcRing &ring, const thcRingHit &hit,
                        double now, double start);

    sigc::signal<void (int, int)> sigPick;

    /* A gesture for a stage's composer_input. */
    sigc::signal<void (int, int, const thcInputEvent &)> sigInput;

protected:
    void contentExtent (double &w, double &h) const override;

private:
    double outer (void) const;

    /* Where each ring goes: the middle of its band, and how wide that is. */
    struct Band { double r, width; };
    std::vector<Band> bands (const std::vector<Ring> &all) const;
    void send (int chain, int stage, thcInputType type, double turn,
               int button);

    thcScheduler *sched_;
    int  chain_ = -1, stage_ = -1;      /* picked */
    bool held_ = false;
    int  heldChain_ = -1, heldStage_ = -1;  /* whose drag it is */
    int  width_ = 0, height_ = 0;
};

#endif /* RINGS_CANVAS_H */
