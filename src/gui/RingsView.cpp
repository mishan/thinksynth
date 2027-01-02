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

#include <set>

#include "Access.h"
#include "RingsView.h"
#include "../gui-util.h"

RingsView::RingsView (thcScheduler *sched)
    : RingsCanvas(sched)
{
    property_accessible_role() = Gtk::Accessible::Role::GROUP;
    set_focusable(true);
    set_draw_func(sigc::mem_fun(*this, &RingsView::onDraw));
    add_tick_callback([this](const Glib::RefPtr<Gdk::FrameClock> &)
    {
        queue_draw();
        return true;
    });

    auto click = Gtk::GestureClick::create();

    click->set_button(GDK_BUTTON_PRIMARY);
    click->signal_pressed().connect([this](int, double x, double y)
    {
        grab_focus();
        pressAt(x, y, 1);
    });
    click->signal_released().connect(
        [this](int, double x, double y) { releaseAt(x, y, 1); });

    /* Taken from it part way, by a grab elsewhere: let go where it is. */
    click->signal_cancel().connect(
        [this](Gdk::EventSequence *) { releaseAt(x_, y_, 1); });
    add_controller(click);

    auto motion = Gtk::EventControllerMotion::create();

    motion->signal_motion().connect([this](double x, double y)
    {
        x_ = x;
        y_ = y;
        motionTo(x, y);
    });
    add_controller(motion);

    auto keys = Gtk::EventControllerKey::create();

    keys->signal_key_pressed().connect(
        [this](guint keyval, guint, Gdk::ModifierType state)
        { return key(keyval, state); }, false);
    add_controller(keys);

    auto focus = Gtk::EventControllerFocus::create();

    focus->signal_enter().connect([this] { say(); });
    add_controller(focus);
}

void
RingsView::showPick (int chain, int stage)
{
    const bool moved = chain != chain_ || stage != stage_;

    chain_ = chain;
    stage_ = stage;
    RingsCanvas::pick(chain, stage);

    if (moved && has_focus())
        say();
}

void
RingsView::describe (void)
{
    std::string names;

    for (const Ring &r : rings())
        names += (names.empty() ? "" : ", ") + r.name;

    nameAs(*this, names.empty() ? "Rings: this piece has none"
                                : "Rings: " + names);
    describeAs(*this, "Up and Down pick a ring; Left and Right turn "
                      "a rhythm");
}

void
RingsView::say (void)
{
    for (const Ring &r : rings())
    {
        if (r.chain != chain_ || r.stage != stage_)
            continue;

        std::set<int> on;

        for (int h = 0; h < r.ring.hitCount; h++)
            on.insert(r.ring.hits[h].home + 1);

        said_ = r.name + ": " + std::to_string(r.ring.steps) + " steps";

        for (int step : on)
            said_ += (step == *on.begin() ? ", hits on " : ", ") +
                     std::to_string(step);

        if (r.ring.steps == 1)
            said_ = r.name + ": at most one note each time round";

        ::announce(*this, said_);
    }
}

bool
RingsView::key (guint keyval, Gdk::ModifierType state)
{
    const Key key = keyval == GDK_KEY_Up ? KEY_UP
        : keyval == GDK_KEY_Down ? KEY_DOWN
        : keyval == GDK_KEY_Left ? KEY_LEFT
        : keyval == GDK_KEY_Right ? KEY_RIGHT : KEY_NONE;
    const auto held = Gdk::ModifierType::SHIFT_MASK |
                      Gdk::ModifierType::CONTROL_MASK |
                      Gdk::ModifierType::ALT_MASK |
                      Gdk::ModifierType::SUPER_MASK |
                      Gdk::ModifierType::META_MASK;

    if (key == KEY_NONE || (state & held) != Gdk::ModifierType() ||
        !keyPressed(key))
        return false;

    /* A turn moves every hit; a pick is said as it is shown. */
    if (key == KEY_LEFT || key == KEY_RIGHT)
        say();

    return true;
}

bool
RingsView::shellViewport (double &x, double &y, double &w, double &h) const
{
    x = y = 0;
    w = get_width();
    h = get_height();

    return w >= 1 && h >= 1;
}

void
RingsView::onDraw (const Cairo::RefPtr<Cairo::Context> &cr, int width,
                   int height)
{
    draw(cr, width, height);

    if (!rings().empty())
        return;

    const std::string text = "No part of this piece is a ring.";
    Cairo::TextExtents ext;

    cr->set_font_size(13);
    cr->get_text_extents(text, ext);
    gthInk(cr, 0.6);
    cr->move_to((width - ext.width) / 2, height / 2.0);
    cr->show_text(text);
}
