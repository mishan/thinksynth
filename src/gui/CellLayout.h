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

#include <gtkmm.h>

#include <algorithm>
#include <functional>

/* Children side by side, as many to a line as fit, each a whole number of
 * cells wide, so that what is under one another lines up. A half cell is one
 * too, for what is narrow; two of them share a cell.
 *
 * A child of the class WHOLE_LINE has a line to itself. FlowBox does neither:
 * its columns are all as wide as its widest child. */
class CellLayout : public Gtk::LayoutManager
{
public:
    static constexpr const char *WHOLE_LINE = "wholeline";
    /* What such a line asks for where nothing holds it narrower. */
    static constexpr int LINE_CELLS = 5;

    static Glib::RefPtr<CellLayout> create (int cell)
    {
        return Glib::make_refptr_for_instance(new CellLayout(cell));
    }

protected:
    explicit CellLayout (int cell) : cell_(cell) {}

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

        for (Gtk::Widget *c = box.get_first_child(); c != NULL;
             c = c->get_next_sibling())
            if (c->should_layout())
            {
                int min = 0;
                const int nat = cells(*c, min);

                least = std::max(least, min);
                if (whole(*c))
                    wants = std::max(wants, nat);
                else
                    wants += nat;
            }

        /* A line of half cells ends with a whole one. */
        wants = (wants + cell_ - 1) / cell_ * cell_;
        wants = std::max(wants, least);
    }

    void allocate_vfunc (const Gtk::Widget &w, int width, int, int) override
    {
        lay(const_cast<Gtk::Widget &>(w), width,
            [] (Gtk::Widget &c, int x, int y, int cw, int ch)
            {
                c.size_allocate(Gtk::Allocation(x, y, cw, ch), -1);
            });
    }

private:
    static bool whole (const Gtk::Widget &w)
    {
        return w.has_css_class(WHOLE_LINE);
    }

    /* The width a child wants, in whole or half cells. */
    int cells (Gtk::Widget &c, int &min) const
    {
        int nat = 0, unused;

        c.measure(Gtk::Orientation::HORIZONTAL, -1, min, nat, unused, unused);
        if (whole(c))
            return std::max(nat, LINE_CELLS * cell_);
        if (nat <= cell_ / 2)
            return cell_ / 2;

        return (nat + cell_ - 1) / cell_ * cell_;
    }

    /* Puts every child in its place, and says how high that came to. */
    int lay (Gtk::Widget &box, int width,
             const std::function<void(Gtk::Widget &, int, int, int, int)>
                 &place) const
    {
        const int fits = std::max(cell_, width / cell_ * cell_);
        int x = 0, y = 0, line = 0;

        for (Gtk::Widget *c = box.get_first_child(); c != NULL;
             c = c->get_next_sibling())
        {
            if (!c->should_layout())
                continue;

            int min = 0, high = 0, unused;
            const int nat = cells(*c, min);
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

    const int cell_;
};

#endif /* CELL_LAYOUT_H */
