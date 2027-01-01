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

#include "config.h"

#include "RingsCanvas.h"

#include <algorithm>
#include <cmath>

#include "ComposerCanvas.h"
#include "gui-util.h"
#include "thcPlugin.h"
#include "thMath.h"

/* A stage's own picture is a square, as composer_input is told: how big
   makes no difference to it, only where in it. */
static const double PICTURE = 100;

/* A point at `turn' of the way round, from twelve o'clock, clockwise. */
static void
onCircle (double r, double turn, double &x, double &y)
{
    x = r * sin(2 * M_PI * turn);
    y = -r * cos(2 * M_PI * turn);
}

std::vector<RingsCanvas::Ring>
RingsCanvas::rings (void) const
{
    std::vector<Ring> out;
    const int section = sched_->sections().empty()
        ? -1 : sched_->sectionAt(sched_->now());

    for (size_t c = 0; c < sched_->chainCount(); c++)
    {
        const thcChain *chain = sched_->chain(c);
        const size_t first = out.size();

        for (size_t s = 0; s < chain->stages.size(); s++)
        {
            thcStage *stage = chain->stages[s].get();
            Ring r;

            if (stage == NULL || stage->plugin == NULL ||
                !stage->plugin->ring(stage->state, r.ring))
                continue;

            ComposerCanvas::Selection sel;

            sel.kind = ComposerCanvas::Selection::STAGE;
            sel.chain = c;
            sel.index = s;

            r.chain = (int)c;
            r.stage = (int)s;
            r.name = chain->name;
            r.channel = ComposerCanvas::channelOf(sched_, sel);
            r.heard = sched_->audible(*chain) &&
                (section < 0 ||
                 sched_->sectionLevelOf((size_t)section, chain->name) > 0);

            for (int p = 0; p < stage->plugin->paramCount() &&
                            r.changes.empty(); p++)
                stage->plugin->keep(stage->state, p, r.changes);

            out.push_back(r);
        }

        if (out.size() > first + 1)
            for (size_t i = first; i < out.size(); i++)
                out[i].name += " " +
                    chain->stages[(size_t)out[i].stage]->name;
    }

    return out;
}

void
RingsCanvas::contentExtent (double &w, double &h) const
{
    double x = 0, y = 0;

    if (!shellViewport(x, y, w, h) || w < 1 || h < 1)
    {
        w = width_;
        h = height_;
    }
}

double
RingsCanvas::outer (void) const
{
    return std::max(std::min(width_, height_) / 2.0 - 16, 1.0);
}

double
RingsCanvas::radius (size_t ring, size_t count) const
{
    const double most = outer() * 0.17;
    const double gap = count > 1
        ? std::min(most, outer() * 0.82 / (double)(count - 1)) : most;

    return outer() - (double)ring * gap;
}

void
RingsCanvas::pick (int chain, int stage)
{
    chain_ = chain;
    stage_ = stage;
    requestRedraw();
}

void
RingsCanvas::draw (const Cairo::RefPtr<Cairo::Context> &cr, int width,
                   int height)
{
    double r, g, b;

    width_ = width;
    height_ = height;

    gthGround(r, g, b);
    cr->set_source_rgb(r, g, b);
    cr->paint();

    const std::vector<Ring> all = rings();

    if (all.empty())
        return;

    const double gap = radius(0, all.size()) - radius(1, all.size());
    const double dot = std::max(2.0, std::min(7.0, gap * 0.2));
    const double now = sched_->now();

    cr->save();
    cr->translate(width / 2.0, height / 2.0);

    for (size_t i = 0; i < all.size(); i++)
    {
        const Ring &it = all[i];
        const thcRing &ring = it.ring;
        const double size = radius(i, all.size());
        const bool picked = it.chain == chain_ && it.stage == stage_;
        const double alpha = it.heard ? 1 : 0.25;
        double x, y;

        gthStageColor(it.channel, r, g, b);

        cr->set_line_width(picked ? 2 : 1);

        if (picked)
            cr->set_source_rgba(r, g, b, 0.9);
        else
            gthInk(cr, 0.16);

        cr->arc(0, 0, size, 0, 2 * M_PI);
        cr->stroke();

        for (int s = 0; s < ring.steps; s++)
        {
            onCircle(size, (double)s / ring.steps, x, y);
            gthInk(cr, 0.3);
            cr->arc(x, y, std::max(1.0, dot * 0.3), 0, 2 * M_PI);
            cr->fill();
        }

        /* How far round it is, in steps; before it begins, nowhere. */
        double place = -1;

        if (ring.period > 0 && sched_->running())
            place = fmod(std::max(now - ring.at, 0.0) / ring.period,
                         ring.steps);

        int low = 127, high = 0;

        for (int h = 0; h < ring.hitCount; h++)
            if (ring.hits[h].written >= 0)
            {
                low = std::min(low, ring.hits[h].written);
                high = std::max(high, ring.hits[h].written);
            }

        auto out = [&](int note)
        {
            return note < 0 || high <= low ? size
                : size + gap * 0.44 *
                  (std::max(-0.2, std::min(1.2, (double)(note - low) /
                                                (high - low))) - 0.5);
        };

        for (int h = 0; h < ring.hitCount; h++)
        {
            const thcRingHit &hit = ring.hits[h];
            const bool moved = hit.step != hit.home ||
                               hit.note != hit.written;

            onCircle(out(hit.note), (double)hit.step / ring.steps, x, y);

            if (moved)
            {
                double hx, hy;

                onCircle(out(hit.written), (double)hit.home / ring.steps,
                         hx, hy);
                cr->set_line_width(1.2);
                gthMark(cr, alpha);
                cr->move_to(hx, hy);
                cr->line_to(x, y);
                cr->stroke();
                cr->arc(hx, hy, dot * 0.6, 0, 2 * M_PI);
                cr->stroke();
            }

            /* A rest is a hit that sounds nothing: its place, and no dot. */
            cr->set_source_rgba(r, g, b, alpha);
            cr->arc(x, y, dot, 0, 2 * M_PI);

            if (hit.note < 0)
            {
                cr->set_line_width(1);
                cr->stroke();
                continue;
            }

            cr->fill();

            if (place >= hit.step && place < hit.step + 1 && it.heard)
            {
                gthInk(cr, 0.95);
                cr->arc(x, y, dot + 1.5, 0, 2 * M_PI);
                cr->fill();
            }

            if (moved)
            {
                gthMark(cr, alpha);
                cr->set_line_width(1.8);
                cr->arc(x, y, dot + 3, 0, 2 * M_PI);
                cr->stroke();
            }
        }

        if (place >= 0)
        {
            double x1, y1;

            onCircle(size - gap * 0.4, place / ring.steps, x, y);
            onCircle(size + gap * 0.4, place / ring.steps, x1, y1);
            gthInk(cr, it.heard ? 0.55 : 0.2);
            cr->set_line_width(1.4);
            cr->move_to(x, y);
            cr->line_to(x1, y1);
            cr->stroke();
        }
    }

    cr->restore();
}

void
RingsCanvas::send (int chain, int stage, thcInputType type, double turn,
                   int button)
{
    thcInputEvent ev = {};
    double x, y;

    /* On the ring of the stage's own picture, which draws it a margin in. */
    onCircle(PICTURE / 2 - 8, turn, x, y);

    ev.type = type;
    ev.x = PICTURE / 2 + x;
    ev.y = PICTURE / 2 + y;
    ev.w = ev.h = PICTURE;
    ev.button = button;

    sigInput.emit(chain, stage, ev);
}

static double
turnOf (double dx, double dy)
{
    const double turn = atan2(dx, -dy) / (2 * M_PI);

    return turn < 0 ? turn + 1 : turn;
}

void
RingsCanvas::pressAt (double x, double y, int button)
{
    const std::vector<Ring> all = rings();
    const double dx = x - width_ / 2.0, dy = y - height_ / 2.0;
    const double from = sqrt(dx * dx + dy * dy);
    size_t best = all.size();

    if (held_ || button != 1 || all.empty())
        return;

    for (size_t i = 0; i < all.size(); i++)
        if (best == all.size() ||
            fabs(from - radius(i, all.size())) <
                fabs(from - radius(best, all.size())))
            best = i;

    const double gap = radius(0, all.size()) - radius(1, all.size());

    if (fabs(from - radius(best, all.size())) > gap * 0.5)
        return;

    pick(all[best].chain, all[best].stage);
    held_ = true;
    heldChain_ = chain_;
    heldStage_ = stage_;
    sigPick.emit(chain_, stage_);
    send(chain_, stage_, THC_IN_PRESS, turnOf(dx, dy), button);
}

void
RingsCanvas::motionTo (double x, double y)
{
    if (held_)
        send(heldChain_, heldStage_, THC_IN_DRAG,
             turnOf(x - width_ / 2.0, y - height_ / 2.0), 1);
}

void
RingsCanvas::releaseAt (double x, double y, int)
{
    /* Any button: of several, a browser tells only of the last let go. */
    if (!held_)
        return;

    held_ = false;
    send(heldChain_, heldStage_, THC_IN_RELEASE,
         turnOf(x - width_ / 2.0, y - height_ / 2.0), 1);
}

bool
RingsCanvas::keyPressed (Key key, unsigned mods)
{
    const std::vector<Ring> all = rings();

    if (mods != 0 || held_ || all.empty())
        return false;

    size_t at = 0;

    while (at < all.size() &&
           (all[at].chain != chain_ || all[at].stage != stage_))
        at++;

    if (key == KEY_UP || key == KEY_DOWN)
    {
        if (at == all.size())
            at = 0;
        else if (key == KEY_UP && at > 0)
            at--;
        else if (key == KEY_DOWN && at + 1 < all.size())
            at++;

        pick(all[at].chain, all[at].stage);
        sigPick.emit(chain_, stage_);
        return true;
    }

    if ((key != KEY_LEFT && key != KEY_RIGHT) || at == all.size())
        return false;

    const double step = 1.0 / all[at].ring.steps;

    send(chain_, stage_, THC_IN_PRESS, 0, 1);
    send(chain_, stage_, THC_IN_DRAG, key == KEY_RIGHT ? step : 1 - step, 1);
    send(chain_, stage_, THC_IN_RELEASE, key == KEY_RIGHT ? step : 1 - step,
         1);

    return true;
}

bool
RingsCanvas::stepAt (int chain, int stage, int step, double &x,
                     double &y) const
{
    const std::vector<Ring> all = rings();

    for (size_t i = 0; i < all.size(); i++)
        if (all[i].chain == chain && all[i].stage == stage)
        {
            onCircle(radius(i, all.size()),
                     (double)step / all[i].ring.steps, x, y);
            x += width_ / 2.0;
            y += height_ / 2.0;
            return true;
        }

    return false;
}
