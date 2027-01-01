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

/*
 * A window to try the knob in: every size and travel, one that crosses zero,
 * a stepped one, a locked one, one the program moves, faders and bars, in a
 * panel that scrolls, with what each says listed beside them.
 */

#include "TurnKnob.h"

#include <cmath>
#include <deque>

using namespace turnknob;

static Control control (double min, double max, double home, int decimals,
                        const char *unit = "", const char *unitLong = "",
                        Travel travel = Travel::EVEN, double step = 0)
{
    Control d;

    d.min = min;
    d.max = max;
    d.home = home;
    d.decimals = decimals;
    d.unit = unit;
    d.unitLong = unitLong;
    d.travel = travel;
    d.step = step;

    return d;
}

class Try : public Gtk::ApplicationWindow
{
public:
    Try (void);

private:
    TurnKnob *add (Gtk::FlowBox &to, const char *label, const Control &d,
                   Size size = Size::M,
                   TurnKnob::Shape shape = TurnKnob::Shape::KNOB);
    Gtk::FlowBox *row (const char *title);
    void say (const Glib::ustring &what);

    Gtk::Paned across_;
    Gtk::Box rows_;
    Gtk::Label heard_;
    std::deque<Glib::ustring> lines_;
    double phase_ = 0;
};

void Try::say (const Glib::ustring &what)
{
    Glib::ustring all;

    lines_.push_front(what);
    if (lines_.size() > 24)
        lines_.pop_back();
    for (const Glib::ustring &line : lines_)
        all += line + "\n";
    heard_.set_text(all);
}

Gtk::FlowBox *Try::row (const char *title)
{
    Gtk::Label *const name = Gtk::make_managed<Gtk::Label>(title);
    Gtk::FlowBox *const flow = Gtk::make_managed<Gtk::FlowBox>();

    name->set_xalign(0);
    name->add_css_class("heading");
    flow->set_selection_mode(Gtk::SelectionMode::NONE);
    flow->set_max_children_per_line(20);
    rows_.append(*name);
    rows_.append(*flow);

    return flow;
}

TurnKnob *Try::add (Gtk::FlowBox &to, const char *label, const Control &d,
                    Size size, TurnKnob::Shape shape)
{
    TurnKnob *const k = Gtk::make_managed<TurnKnob>(d, label, shape, size);
    const auto tell = [this, k, label = Glib::ustring(label)] (
                          const char *what)
    {
        say(label + " " + what + " " +
            format(k->control(), k->value()));
    };

    k->signalInput().connect([tell] { tell("input"); });
    k->signalChange().connect([tell] { tell("change"); });
    k->set_size_request(shape == TurnKnob::Shape::FADER ? 36 : 76, -1);
    to.append(*k);
    k->get_parent()->set_focusable(false);

    return k;
}

Try::Try (void)
    : rows_(Gtk::Orientation::VERTICAL, 6)
{
    set_title("Turn knob");
    set_default_size(760, 560);

    Gtk::CheckButton *const dark = Gtk::make_managed<Gtk::CheckButton>("Dark");
    const Glib::RefPtr<Gtk::Settings> how = Gtk::Settings::get_default();

    dark->signal_toggled().connect([dark, how]
    {
        how->property_gtk_application_prefer_dark_theme() = dark->get_active();
    });

    rows_.set_margin(12);
    rows_.append(*dark);

    Gtk::FlowBox *flow = row("Sizes and travels");

    add(*flow, "Cutoff", control(20, 20000, 600, 1, "Hz", "hertz",
                                 Travel::RATIO), Size::L);
    add(*flow, "Attack time", control(0, 5000, 100, 1, "ms", "milliseconds",
                                      Travel::CUBED));
    add(*flow, "Amount", control(0, 100, 25, 2, "%", "percent"));
    add(*flow, "Small", control(0, 1, 0.5, 3), Size::S);

    flow = row("Balance, steps, locked, moved by the program");
    add(*flow, "Balance", control(-100, 100, 0, 0));
    add(*flow, "Voices", control(1, 8, 4, 0, "", "", Travel::EVEN, 1));
    add(*flow, "Locked", control(0, 100, 40, 0))->setLocked(true);

    TurnKnob *const moved = add(*flow, "Moved", control(0, 10, 5, 2));

    Glib::signal_timeout().connect([this, moved]
    {
        phase_ += 0.02;
        moved->setValue(5 + 4 * std::sin(phase_));
        return true;
    }, 40);

    flow = row("Faders");
    for (const char *name : { "16'", "8'", "4'", "2'" })
        add(*flow, name, control(0, 8, 4, 0, "", "", Travel::EVEN, 1),
            Size::M, TurnKnob::Shape::FADER);

    flow = row("Bars");
    add(*flow, "Attack", control(0, 5000, 100, 1, "ms", "milliseconds",
                                 Travel::CUBED),
        Size::M, TurnKnob::Shape::BAR);
    add(*flow, "Balance", control(-100, 100, 0, 0), Size::M,
        TurnKnob::Shape::BAR);
    add(*flow, "Locked", control(0, 100, 40, 0), Size::M,
        TurnKnob::Shape::BAR)->setLocked(true);

    flow = row("More, to scroll past");
    for (int i = 1; i <= 24; i++)
        add(*flow, ("Knob " + std::to_string(i)).c_str(),
            control(0, 1, i / 24.0, 2));

    Gtk::ScrolledWindow *const scroll =
        Gtk::make_managed<Gtk::ScrolledWindow>();

    scroll->set_policy(Gtk::PolicyType::NEVER, Gtk::PolicyType::AUTOMATIC);
    scroll->set_child(rows_);

    heard_.set_xalign(0);
    heard_.set_yalign(0);
    heard_.set_margin(12);
    heard_.set_size_request(200, -1);

    across_.set_start_child(*scroll);
    across_.set_end_child(heard_);
    across_.set_resize_end_child(false);
    across_.set_shrink_end_child(false);
    set_child(across_);
}

int main (int argc, char **argv)
{
    return Gtk::Application::create("", Gio::Application::Flags::NON_UNIQUE)
        ->make_window_and_run<Try>(argc, argv);
}
