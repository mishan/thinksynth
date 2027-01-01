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

#ifndef CELL_LAYOUT_H
#define CELL_LAYOUT_H

#include <glibmm/extraclassinit.h>
#include <gtkmm.h>

#include <algorithm>
#include <cmath>
#include <functional>

/* Children side by side, as many to a line as fit, each a whole number of
 * cells wide, so that what is under one another lines up. FlowBox's columns
 * are all as wide as its widest child.
 *
 * A child's class says how wide it is: a cell, half of one, a line to itself,
 * or a line that asks for four. A knob must have one, or a longer number would
 * widen it, and move it from under the hand that turns it. A child with none
 * takes the cells it wants. */
class CellLayout : public Gtk::LayoutManager
{
public:
    static constexpr const char *ONE_CELL = "onecell";
    static constexpr const char *HALF_CELL = "halfcell";
    static constexpr const char *WHOLE_LINE = "wholeline";
    static constexpr const char *FOUR_CELL_LINE = "fourcellline";
    /* What a whole line asks for where nothing holds it narrower. */
    static constexpr int LINE_CELLS = 5;

    static Glib::RefPtr<CellLayout> create (void)
    {
        return Glib::make_refptr_for_instance(new CellLayout);
    }

    /* As wide as a knob, its name and its number, and wider with the text. An
       even number, for its halves. */
    static int cell (Gtk::Widget &w)
    {
        const Glib::RefPtr<Pango::Context> text = w.get_pango_context();
        const Pango::FontDescription font = text->get_font_description();
        double px = (double)font.get_size() / PANGO_SCALE;

        if (!font.get_size_is_absolute())
            px *= pango_cairo_context_get_resolution(text->gobj()) / 72;

        /* 38 of them at 11 points. */
        return 2 * std::max(38, (int)std::lround(px * 38 * 72 / (11 * 96)));
    }

protected:
    CellLayout (void) {}

    Gtk::SizeRequestMode
    get_request_mode_vfunc (const Gtk::Widget &) const override
    {
        return Gtk::SizeRequestMode::HEIGHT_FOR_WIDTH;
    }

    void measure_vfunc (const Gtk::Widget &w, Gtk::Orientation way, int width,
                        int &least, int &wants, int &, int &) const override
    {
        Gtk::Widget &box = const_cast<Gtk::Widget &>(w);

        least = wants = 0;

        if (way == Gtk::Orientation::VERTICAL)
        {
            if (width < 0)
            {
                int unused;

                measure_vfunc(w, Gtk::Orientation::HORIZONTAL, -1, unused,
                              width, unused, unused);
            }
            least = wants = lay(box, width, [] (Gtk::Widget &, int, int, int,
                                                int) {});
            return;
        }

        const int one = cell(box);
        int beside = 0;

        for (Gtk::Widget *c = box.get_first_child(); c != NULL;
             c = c->get_next_sibling())
            if (c->should_layout())
            {
                int min = 0;
                const int nat = cells(*c, one, min);

                least = std::max(least, min);
                if (whole(*c))
                    wants = std::max(wants, nat);
                else
                    beside += nat;
            }

        /* A line of half cells ends with a whole one. */
        beside = (beside + one - 1) / one * one;
        wants = std::max({ wants, beside, least });
    }

    void allocate_vfunc (const Gtk::Widget &w, int width, int, int) override
    {
        const bool rtl = w.get_direction() == Gtk::TextDirection::RTL;

        lay(const_cast<Gtk::Widget &>(w), width,
            [rtl, width] (Gtk::Widget &c, int x, int y, int cw, int ch)
            {
                c.size_allocate(Gtk::Allocation(rtl ? width - x - cw : x, y,
                                                cw, ch), -1);
            });
    }

private:
    static bool whole (const Gtk::Widget &w)
    {
        return w.has_css_class(WHOLE_LINE) ||
               w.has_css_class(FOUR_CELL_LINE);
    }

    /* The width a child has, in whole or half cells. */
    static int cells (Gtk::Widget &c, int one, int &min)
    {
        int nat = 0, unused;

        if (c.has_css_class(ONE_CELL))
            return min = one;
        if (c.has_css_class(HALF_CELL))
            return min = one / 2;
        if (c.has_css_class(FOUR_CELL_LINE))
        {
            min = one;
            return 4 * one;
        }

        c.measure(Gtk::Orientation::HORIZONTAL, -1, min, nat, unused, unused);
        if (whole(c))
            return std::max(nat, LINE_CELLS * one);

        return (nat + one - 1) / one * one;
    }

    /* Puts every child in its place, and says how high that came to. */
    int lay (Gtk::Widget &box, int width,
             const std::function<void(Gtk::Widget &, int, int, int, int)>
                 &place) const
    {
        const int one = cell(box);
        const int fits = std::max(one, width / one * one);
        int x = 0, y = 0, line = 0;

        for (Gtk::Widget *c = box.get_first_child(); c != NULL;
             c = c->get_next_sibling())
        {
            if (!c->should_layout())
                continue;

            int min = 0, high = 0, unused;
            const int nat = cells(*c, one, min);
            const int cw = std::max(min, whole(*c) ? width
                                                   : std::min(nat, fits));

            if (x > 0 && (whole(*c) || x + cw > width))
            {
                x = 0;
                y += line;
                line = 0;
            }
            c->measure(Gtk::Orientation::VERTICAL, cw, high, unused, unused,
                       unused);
            place(*c, x, y, cw, high);
            line = std::max(line, high);
            x = whole(*c) ? width : x + cw;
        }

        return y + line;
    }
};

/* A box of them. Tab goes through it in its children's order: GTK's own goes
 * by where their middles are, and so to the shorter of two in a line first. */
class CellBox : public Glib::ExtraClassInit, public Gtk::Box
{
public:
    CellBox (void)
        : Glib::ObjectBase("thCellBox"), Glib::ExtraClassInit(classInit)
    {
        set_layout_manager(CellLayout::create());
    }

private:
    static gboolean focus (GtkWidget *w, GtkDirectionType way)
    {
        const bool on = way == GTK_DIR_TAB_FORWARD;

        if (!on && way != GTK_DIR_TAB_BACKWARD)
            return GTK_WIDGET_CLASS(g_type_class_peek(GTK_TYPE_BOX))
                ->focus(w, way);

        GtkWidget *c = gtk_widget_get_focus_child(w);

        if (c == NULL)
            c = on ? gtk_widget_get_first_child(w)
                   : gtk_widget_get_last_child(w);
        for (; c != NULL; c = on ? gtk_widget_get_next_sibling(c)
                                 : gtk_widget_get_prev_sibling(c))
            if (gtk_widget_child_focus(c, way))
                return TRUE;

        return FALSE;
    }

    static void classInit (void *klass, void *)
    {
        GTK_WIDGET_CLASS(klass)->focus = focus;
    }
};

#endif /* CELL_LAYOUT_H */
