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

#include "EnvelopeView.h"

#include <algorithm>
#include <cmath>

static const double HANDLE_PX = 4.5;
static const double REACH_PX = 28;
static const double SLOP_PX = 6;
static const double FINE = 0.1;
static const int HEIGHT_PX = 64;

EnvelopeView::EnvelopeView (const std::map<std::string, TurnKnob *> &bars)
    : bars_(bars)
{
    const Glib::RefPtr<Gtk::GestureDrag> drag = Gtk::GestureDrag::create();

    set_content_height(HEIGHT_PX);
    gtk_accessible_update_state(GTK_ACCESSIBLE(gobj()),
                                GTK_ACCESSIBLE_STATE_HIDDEN, TRUE, -1);
    set_cursor("grab");
    set_draw_func(sigc::mem_fun(*this, &EnvelopeView::draw));

    drag_ = drag.get();
    drag->signal_drag_begin().connect(
        sigc::mem_fun(*this, &EnvelopeView::begin));
    drag->signal_drag_update().connect(
        sigc::mem_fun(*this, &EnvelopeView::update));
    drag->signal_drag_end().connect(sigc::hide(sigc::hide(
        sigc::bind(sigc::mem_fun(*this, &EnvelopeView::end), true))));
    drag->signal_cancel().connect(
        sigc::mem_fun(*this, &EnvelopeView::onCancel));
    add_controller(drag);

    for (const auto &b : bars_)
    {
        b.second->signalShown().connect(
            sigc::mem_fun(*this, &EnvelopeView::queue_draw));

        /* One of them has the focus while a handle is held, and would put back
           only itself. */
        const Glib::RefPtr<Gtk::EventControllerKey> keys =
            Gtk::EventControllerKey::create();

        keys->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
        keys->signal_key_pressed().connect(
            sigc::mem_fun(*this, &EnvelopeView::onKey), false);
        b.second->add_controller(keys);
    }
}

EnvelopeView::Outline
EnvelopeView::outline (const std::map<std::string, double> &at, double w,
                       double h)
{
    const auto has = [&at] (const char *k) { return at.count(k) != 0; };
    const double edge = HANDLE_PX + 2;
    const double foot = h - edge;
    const double level = has("s") ? at.at("s") : has("d") ? 0 : 1;
    const double flat = foot - (foot - edge) * level;
    const double held = has("r") ? w * 0.1 : 0;
    const int legs = has("a") + has("d") + has("f") + has("r");
    Outline o;
    double x = edge;

    o.unit = (w - 2 * edge - held) / std::max(legs, 1);
    o.tall = foot - edge;
    o.foot = foot;

    const auto leg = [&] (const char *k, double y)
    {
        if (!has(k))
            return;
        x += o.unit * at.at(k);
        o.corners.push_back({ x, y });
        o.handles[k] = { x, y };
    };

    o.corners.push_back({ x, has("a") ? foot : edge });
    leg("a", edge);
    leg("d", flat);
    x += held;
    o.corners.push_back({ x, flat });
    leg("f", (flat + foot) / 2);
    leg("r", foot);
    o.corners.push_back({ x, foot });

    return o;
}

EnvelopeView::Outline EnvelopeView::shape (void) const
{
    std::map<std::string, double> at;

    for (const auto &b : bars_)
        at[b.first] = b.second->position();

    return outline(at, get_width(), get_height());
}

void EnvelopeView::draw (const Cairo::RefPtr<Cairo::Context> &cr, int w, int)
{
    using turnknob::Color;

    const Outline o = shape();
    const auto source = [&] (Color c, double alpha = 1)
    {
        Gdk::RGBA rgba = bars_.begin()->second->color(c);

        rgba.set_alpha(rgba.get_alpha() * alpha);
        Gdk::Cairo::set_source_rgba(cr, rgba);
    };
    const auto path = [&]
    {
        cr->begin_new_path();
        for (const Point &c : o.corners)
            cr->line_to(c.x, c.y);
    };

    source(Color::EDGE, 0.5);
    cr->set_line_width(1);
    cr->move_to(0, o.foot);
    cr->line_to(w, o.foot);
    cr->stroke();

    path();
    cr->line_to(o.corners[0].x, o.foot);
    cr->close_path();
    source(Color::VAL, 0.2);
    cr->fill();

    path();
    source(Color::VAL);
    cr->set_line_width(2.5);
    cr->set_line_join(Cairo::Context::LineJoin::ROUND);
    cr->stroke();

    for (const auto &h : o.handles)
    {
        cr->begin_new_path();
        cr->arc(h.second.x, h.second.y, HANDLE_PX, 0, 2 * G_PI);
        source(Color::CAP);
        cr->fill_preserve();
        source(Color::INK);
        cr->set_line_width(1.6);
        cr->stroke();
    }
}

void EnvelopeView::begin (double x, double y)
{
    const Outline o = shape();
    const Glib::RefPtr<Gdk::Device> device =
        drag_->get_current_event_device();
    std::string near;
    double least = REACH_PX;

    for (const auto &h : o.handles)
    {
        const double far = std::hypot(x - h.second.x, y - h.second.y);

        /* Decay where it lies on the attack, as it alone can be pulled
           away. */
        if (far < least || (far == least && h.first == "d"))
        {
            least = far;
            near = h.first;
        }
    }

    if (near.empty())
    {
        drag_->set_state(Gtk::EventSequenceState::DENIED);
        return;
    }

    touch_ = device && device->get_source() == Gdk::InputSource::TOUCHSCREEN;
    start_ = TurnKnob::placeOf(*this);
    lastX_ = lastY_ = 0;
    axes_ = { { bars_[near], false, o.unit, 0, 0, false } };
    if (near == "d" && bars_.count("s"))
        axes_.push_back({ bars_["s"], true, -o.tall, 0, 0, false });

    /* A number being typed is kept. */
    axes_[0].bar->face().grab_focus();

    /* A finger drags decay both ways, and may scroll from the rest. */
    if (!touch_ || near == "d")
        drag_->set_state(Gtk::EventSequenceState::CLAIMED);
}

/* Each way starts on its own, so that a drag along the decay is not also a
   change of the sustain. */
void EnvelopeView::update (double dx, double dy)
{
    const TurnKnob::Place now = TurnKnob::placeOf(*this);

    dx += now.x - start_.x;
    dy += now.y - start_.y;

    const bool fine = (drag_->get_current_event_state() &
                       (Gdk::ModifierType::SHIFT_MASK |
                        Gdk::ModifierType::CONTROL_MASK |
                        Gdk::ModifierType::META_MASK)) != Gdk::ModifierType();
    const double byX = dx - lastX_, byY = dy - lastY_;
    bool first = std::none_of(axes_.begin(), axes_.end(),
                                    [] (const Axis &a) { return a.moving; });

    lastX_ = dx;
    lastY_ = dy;

    for (Axis &a : axes_)
    {
        double step = a.upright ? byY : byX;

        if (!a.moving)
        {
            a.moved += step;
            if (std::fabs(a.moved) <= SLOP_PX)
                continue;
            /* A finger going more down than along is scrolling. */
            if (touch_ && axes_.size() == 1 && std::fabs(dx) <= std::fabs(dy))
                continue;
            if (!a.bar->take())
            {
                a.moved = std::copysign(SLOP_PX, a.moved);
                continue;
            }
            a.moving = true;
            a.p = a.bar->position();
            step = a.moved - std::copysign(SLOP_PX, a.moved);
            if (first)
                a.bar->face().grab_focus();
            first = false;
            drag_->set_state(Gtk::EventSequenceState::CLAIMED);
        }

        a.p = std::clamp(a.p + step / a.px * (fine ? FINE : 1), 0.0, 1.0);
        a.bar->turnTo(a.p, fine);
    }
}

void EnvelopeView::end (bool keep)
{
    const std::vector<Axis> was = std::move(axes_);

    axes_.clear();
    for (const Axis &a : was)
        if (a.moving)
            a.bar->letGo(keep);
}

/* The window took the finger, to scroll with. */
void EnvelopeView::onCancel (Gdk::EventSequence *)
{
    end(!touch_);
}

bool EnvelopeView::onKey (guint key, guint, Gdk::ModifierType)
{
    if (key != GDK_KEY_Escape || axes_.empty())
        return false;
    end(false);

    return true;
}
