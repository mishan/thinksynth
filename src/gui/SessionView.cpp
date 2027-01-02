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

#include <math.h>
#include <stdio.h>

#include <algorithm>
#include <utility>

#include <gtkmm.h>

#include "Access.h"
#include "SessionView.h"

static std::string
shown (double v)
{
    char buf[32];

    snprintf(buf, sizeof(buf), "%.3f", v);

    std::string s(buf);

    s.erase(s.find_last_not_of('0') + 1);

    if (!s.empty() && s.back() == '.')
        s.pop_back();

    return s == "-0" ? "0" : s;
}

/* Whether the focus is in `e': an entry gives it to the text inside. */
static bool
inside (Gtk::Entry &e)
{
    Gtk::Root *root = e.get_root();
    Gtk::Widget *at = root == NULL ? NULL : root->get_focus();

    return at != NULL && (at == &e || at->is_ancestor(e));
}

/* The focus ring the theme gives a button, on cells that are frames. */
static void
addStyle (void)
{
    static bool added = false;
    const Glib::RefPtr<Gdk::Display> display = Gdk::Display::get_default();

    if (added || !display)
        return;

    added = true;

    Glib::RefPtr<Gtk::CssProvider> css = Gtk::CssProvider::create();

    css->load_from_data(
        ".session-cell { padding: 4px 8px; border-radius: 4px;"
        " border: 1px solid alpha(currentColor, 0.15); }"
        ".session-cell:focus { outline: 2px solid currentColor;"
        " outline-offset: -2px; }"
        ".session-cell.playing { background: alpha(currentColor, 0.18);"
        " font-weight: bold; }"
        ".session-cell.part label { text-decoration: underline;"
        " font-weight: bold; }"
        ".session-cell.cued { border: 1px dashed currentColor; }"
        ".session-cell.off { background: alpha(currentColor, 0.08); }");
    Gtk::StyleProvider::add_provider_for_display(
        display, css, GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}

static void
setClass (Gtk::Widget &w, const char *name, bool on)
{
    if (on)
        w.add_css_class(name);
    else
        w.remove_css_class(name);
}

SessionView::Cell::Cell (float xalign)
{
    property_accessible_role() = Gtk::Accessible::Role::BUTTON;
    add_css_class("session-cell");
    set_child(text_);
    text_.set_justify(Gtk::Justification::CENTER);
    text_.set_xalign(xalign);

    /* The cell's name says it. */
    gtk_accessible_update_state(GTK_ACCESSIBLE(text_.gobj()),
                                GTK_ACCESSIBLE_STATE_HIDDEN, TRUE, -1);
}

SessionView::SessionView (void)
    : Gtk::Box(Gtk::Orientation::VERTICAL, 6)
{
    addStyle();
    set_margin(6);

    auto labeled = [this] (const char *text, Gtk::Widget &w)
    {
        Gtk::Label *l = manage(new Gtk::Label(text, true));

        l->set_mnemonic_widget(w);
        who_.append(*l);
        who_.append(w);
    };

    name_.set_width_chars(10);
    name_.set_max_width_chars(14);
    name_.set_tooltip_text("Enter renames");
    length_.set_width_chars(8);
    length_.set_max_width_chars(12);
    length_.set_tooltip_text("As the piece writes it: 16 bars, 8 beats, 30 s. "
                             "Enter sets it");
    hold_.set_tooltip_text("Plays again until another section is cued");
    add_.set_tooltip_text("A new section after this one");
    copy_.set_tooltip_text("This section again, after it");

    labeled("Sectio_n", name_);
    labeled("Len_gth", length_);
    who_.append(hold_);

    for (Gtk::Button *b : { &add_, &copy_, &remove_, &earlier_, &later_ })
        does_.append(*b);

    Gtk::Label *after = manage(new Gtk::Label("A_t the end", true));

    after->set_mnemonic_widget(ending_);
    does_.append(*after);
    does_.append(ending_);
    does_.append(drift_);
    drift_.set_tooltip_text("Lets each section say how much the rings change "
                            "by themselves: a knob for every ring that does "
                            "not, at 0 to begin with");

    /* Sideways, so the form's width is not the pane's minimum. */
    Gtk::Box *form = manage(new Gtk::Box(Gtk::Orientation::VERTICAL, 6));
    Gtk::ScrolledWindow *across = manage(new Gtk::ScrolledWindow);

    form->append(who_);
    form->append(does_);
    across->set_policy(Gtk::PolicyType::AUTOMATIC, Gtk::PolicyType::NEVER);
    across->set_child(*form);
    append(*across);

    cells_.set_row_spacing(2);
    cells_.set_column_spacing(2);
    cells_.property_accessible_role() = Gtk::Accessible::Role::GROUP;
    nameAs(cells_, "Session");
    scroll_.set_child(cells_);
    scroll_.set_vexpand(true);
    append(scroll_);

    about_.set_xalign(0);
    about_.set_wrap(true);
    append(about_);

    said_.set_xalign(0);
    said_.set_wrap(true);
    said_.add_css_class("dim-label");
    append(said_);

    /* A field's text goes in on Enter; Escape or leaving puts it back. */
    auto typed = [this] (Gtk::Entry &e, std::function<void (std::string)> make)
    {
        Gtk::Entry *entry = &e;
        Glib::RefPtr<Gtk::EventControllerKey> keys =
            Gtk::EventControllerKey::create();
        Glib::RefPtr<Gtk::EventControllerFocus> focus =
            Gtk::EventControllerFocus::create();

        entry->signal_activate().connect(
            [entry, make]
            {
                std::string v = entry->get_text();

                v.erase(0, v.find_first_not_of(" \t"));
                v.erase(v.find_last_not_of(" \t") + 1);

                if (!v.empty())
                    make(v);
            });
        keys->signal_key_pressed().connect(
            [this, entry] (guint keyval, guint, Gdk::ModifierType)
            {
                if (keyval != GDK_KEY_Escape)
                    return false;

                const thSession::Column *c = chosen() < 0
                    ? NULL : &grid_.columns[chosen()];

                entry->set_text(c == NULL ? "" : entry == &name_ ? c->name
                                                                 : c->length);
                return true;
            }, false);
        /* Another window's focus is not leaving the field. */
        focus->signal_leave().connect(
            [this, entry]
            {
                if (!inside(*entry))
                    showForm();
            });
        entry->add_controller(keys);
        entry->add_controller(focus);
    };

    typed(name_, [this] (std::string v)
    {
        if (chosen() < 0 || v == grid_.columns[chosen()].name)
            return;

        thSessionEdit e;

        e.kind = thSessionEdit::RENAME;
        e.name = v;
        change(e, v);
    });
    typed(length_, [this] (std::string v)
    {
        if (chosen() < 0 || v == grid_.columns[chosen()].length)
            return;

        thSessionEdit e;

        e.kind = thSessionEdit::LENGTH;
        e.length = v;
        change(e, grid_.columns[chosen()].name);
    });
    hold_.signal_toggled().connect([this]
    {
        if (showing_ || chosen() < 0)
            return;

        thSessionEdit e;

        e.kind = thSessionEdit::HOLD;
        e.set = hold_.get_active();
        change(e, grid_.columns[chosen()].name);
    });
    add_.signal_clicked().connect([this]
    {
        thSessionEdit e;

        e.kind = thSessionEdit::ADD;
        e.name = freeName("part");
        change(e, e.name);
    });
    copy_.signal_clicked().connect([this]
    {
        thSessionEdit e;

        e.kind = thSessionEdit::DUPLICATE;
        e.name = freeName(grid_.columns[chosen()].name);
        change(e, e.name);
    });
    remove_.signal_clicked().connect([this]
    {
        const int i = chosen();
        const int then = i + 1 < columns() ? i + 1 : i - 1;
        thSessionEdit e;

        e.kind = thSessionEdit::REMOVE;
        change(e, then < 0 ? "" : grid_.columns[then].name);
    });

    drift_.signal_clicked().connect([this]
    {
        thSessionEdit e;

        e.kind = thSessionEdit::DRIFT;
        toKnob_ = true;
        change(e, grid_.columns[chosen()].name);
    });

    /* Earlier: after the one two before it, or first; later: after the
       one after it. */
    earlier_.signal_clicked().connect([this]
    {
        const int i = chosen();
        thSessionEdit e;

        e.kind = thSessionEdit::MOVE;
        e.after = i < 2 ? "" : grid_.columns[i - 2].name;
        change(e, grid_.columns[i].name);
    });
    later_.signal_clicked().connect([this]
    {
        const int i = chosen();
        thSessionEdit e;

        e.kind = thSessionEdit::MOVE;
        e.after = grid_.columns[i + 1].name;
        change(e, grid_.columns[i].name);
    });

    /* Round from the first, ended after the last, or round to one. */
    ending_.property_selected().signal_changed().connect([this]
    {
        const guint at = ending_.get_selected();

        if (showing_ || at >= endings_.size())
            return;

        thSessionEdit e;

        e.kind = at == 1 ? thSessionEdit::END : thSessionEdit::LOOP;
        e.section = at < 2 ? "" : grid_.columns[at - 2].name;
        edit_.emit(e, chosen() < 0 ? "" : grid_.columns[chosen()].name);
    });

    Glib::RefPtr<Gtk::EventControllerKey> keys =
        Gtk::EventControllerKey::create();

    keys->signal_key_pressed().connect(
        [this] (guint keyval, guint, Gdk::ModifierType state)
        { return key(keyval, state); }, false);
    cells_.add_controller(keys);

    value_.set_width_chars(5);
    value_.set_max_width_chars(6);
    value_.signal_activate().connect([this] { finishTyping(true, true); });

    Glib::RefPtr<Gtk::EventControllerFocus> leave =
        Gtk::EventControllerFocus::create();

    /* At idle: GTK is still walking up from the entry as it says so, and
       never comes back from one taken out of the window then. */
    leave->signal_leave().connect(
        [this]
        {
            Glib::signal_idle().connect_once(
                sigc::mem_fun(*this, &SessionView::leftTyping));
        });
    value_.add_controller(leave);

    setGrid(thSession(), {}, "No piece is loaded.");
}

SessionView::Cell *
SessionView::cell (int r, int c) const
{
    return r >= 0 && r < (int)made_.size() && c >= 0 &&
           c < (int)made_[r].size() ? made_[r][c] : NULL;
}

int
SessionView::chosen (void) const
{
    return grid_.columns.empty() ? -1
        : std::clamp(c_, 1, columns()) - 1;
}

std::string
SessionView::freeName (const std::string &stem) const
{
    std::string name = stem;

    for (int n = 2; std::any_of(grid_.columns.begin(), grid_.columns.end(),
                                [&name] (const thSession::Column &c)
                                { return c.name == name; }); n++)
        name = stem + std::to_string(n);

    return name;
}

void
SessionView::change (thSessionEdit edit, const std::string &then)
{
    if (chosen() >= 0)
        edit.section = grid_.columns[chosen()].name;

    edit_.emit(edit, then);
}

void
SessionView::setGrid (const thSession &grid, const std::vector<int> &channels,
                      const std::string &why)
{
    finishTyping(false, inside(value_));

    Cell *was = cell(r_, c_);
    const bool focused = was != NULL && was->is_focus();
    const bool resized = made_.empty() ||
                         grid.columns.size() != grid_.columns.size() ||
                         grid.rows.size() != grid_.rows.size();

    /* The keyboard goes from the button, which goes, to the knob it made. */
    const int made = toKnob_ ? newKnob(grid) : -1;

    toKnob_ = false;
    grid_ = grid;
    channels_ = channels;
    channels_.resize(grid_.rows.size(), -1);

    if (resized)
        build();

    fill();

    const bool none = grid_.columns.empty();

    scroll_.set_visible(!none);
    about_.set_text(!why.empty() ? why
        : none ? "This piece has no sections. Add makes the first."
        : !grid_.cueKnob.empty() ? "@" + grid_.cueKnob + " cues the sections"
                                 : "");
    about_.set_visible(!about_.get_text().empty());

    int c = c_;

    for (int i = 0; i < columns(); i++)
        if (grid_.columns[i].name == follow_)
            c = i + 1;

    follow_.clear();
    does_.set_sensitive(why.empty());
    who_.set_sensitive(!none);
    drift_.set_visible(!none && grid_.stillRings);
    go(made < 0 ? r_ : made, c, focused || made >= 0);

    if (made >= 0)
        bringUp(*cell(made, c));
}

/* What was just made or shown has no place until it is laid out, and taking
   the keyboard before then scrolls to the top. A frame's ticks come before
   its layout, so the first is too soon. */
void
SessionView::bringUp (Gtk::Widget &to)
{
    to.add_tick_callback([this, &to, first = true]
                         (const Glib::RefPtr<Gdk::FrameClock> &) mutable
    {
        graphene_rect_t at;

        if (std::exchange(first, false) || to.get_height() == 0 ||
            !gtk_widget_compute_bounds(to.gobj(),
                                       cells_.Gtk::Widget::gobj(), &at))
            return true;

        const auto down = scroll_.get_vadjustment();
        const double top = at.origin.y;
        const double least = top + at.size.height - down->get_page_size();

        /* set_value and not clamp_page, which leaves the scroll to the top
           running. */
        down->set_value(std::min(std::max(down->get_value(), least),
                                   top));
        return false;
    });
}

/* The row of a knob `grid' has and this one does not; -1 for none. */
int
SessionView::newKnob (const thSession &grid) const
{
    for (size_t i = 0; i < grid.rows.size(); i++)
        if (grid.rows[i].knob &&
            std::none_of(grid_.rows.begin(), grid_.rows.end(),
                         [&] (const thSession::Row &r)
                         { return r.knob && r.name == grid.rows[i].name; }))
            return (int)i + 1;

    return -1;
}

void
SessionView::build (void)
{
    while (Gtk::Widget *w = cells_.get_first_child())
        cells_.remove(*w);

    made_.assign(grid_.columns.empty() ? 0 : grid_.rows.size() + 1, {});

    for (int r = 0; r < (int)made_.size(); r++)
        for (int c = 0; c <= columns(); c++)
        {
            /* Nothing to go to in the corner. */
            if (r == 0 && c == 0)
            {
                made_[r].push_back(NULL);
                continue;
            }

            Cell *l = manage(new Cell(c == 0 ? 0 : 0.5));

            made_[r].push_back(l);
            cells_.attach(*l, c, r);

            Glib::RefPtr<Gtk::GestureClick> click = Gtk::GestureClick::create();
            Gtk::GestureClick *g = click.get();

            click->signal_released().connect(
                [this, r, c, g] (int, double, double)
                {
                    press(r, c, (g->get_current_event_state() &
                                 Gdk::ModifierType::SHIFT_MASK) !=
                                    Gdk::ModifierType());
                });
            l->add_controller(click);
        }
}

std::string
SessionView::spoken (int r, int c) const
{
    if (cell(r, c) == NULL)
        return "";

    if (r == 0)
    {
        const thSession::Column &col = grid_.columns[c - 1];

        return col.name + ", " + col.length + (col.hold ? ", hold" : "") +
               (col.playing ? running_ ? ", playing" : ", starts here" : "") +
               (col.cued ? ", cued" : "");
    }

    const thSession::Row &row = grid_.rows[r - 1];
    const std::string name = (row.knob ? "@" : "") + row.name;

    if (c == 0)
        return name;

    const thSession::Cell &v = row.cells[c - 1];

    return name + " in " + grid_.columns[c - 1].name + ": " +
           (!v.written ? row.knob ? "not set" : "1, not written"
            : !row.knob && v.value == 0 ? "0, off" : shown(v.value));
}

void
SessionView::fillHeading (int c)
{
    const thSession::Column &col = grid_.columns[c - 1];
    Cell *l = cell(0, c);

    l->set_text((col.playing ? "\xe2\x96\xb8 " : "") + col.name + "\n" +
                col.length + (col.hold ? ", hold" : "") +
                (col.cued ? ", cued" : ""));
    setClass(*l, "playing", col.playing && running_);
    setClass(*l, "cued", col.cued);
    nameAs(*l, spoken(0, c));
}

void
SessionView::fill (void)
{
    if (made_.empty())
        return;

    for (int c = 1; c <= columns(); c++)
    {
        fillHeading(c);
        describeAs(*cell(0, c),
                   "Enter cues it, Shift with Enter for the next bar");
    }

    for (int r = 1; r <= rows(); r++)
    {
        const thSession::Row &row = grid_.rows[r - 1];
        const int channel = channels_[r - 1];
        const bool mine = channel >= 0 && channel == current_;
        Cell *head = cell(r, 0);
        const bool part = !row.knob && row.name == part_;
        std::string about = part ? "the part picked; " : "";

        if (mine)
            about += "the current channel; ";

        if (channel >= 0)
            about += "channel " + std::to_string(channel + 1) + "; ";

        if (!row.knob && !row.notes)
            about += "plays no notes; ";

        if (row.cues)
            about += "drives @" + grid_.cueKnob + "; ";

        if (about.empty())
            about = "a knob; ";

        head->set_text((mine ? "\xe2\x96\xb8 " : "") + spoken(r, 0));
        setClass(*head, "dim-label", !row.knob && !row.notes);
        setClass(*head, "part", part);
        nameAs(*head, spoken(r, 0));
        describeAs(*head, about.substr(0, about.size() - 2));

        for (int c = 1; c <= columns(); c++)
        {
            const thSession::Cell &v = row.cells[c - 1];
            Cell *l = cell(r, c);

            l->set_text(v.written ? shown(v.value) : row.knob ? "" : "1");
            setClass(*l, "dim-label", !v.written);
            setClass(*l, "off", !row.knob && v.written && v.value == 0);
            nameAs(*l, spoken(r, c));
        }
    }
}

void
SessionView::open (size_t section, size_t chain)
{
    /* The pane may have come up under the pointer, where the second click
       of a double-click would edit it. */
    set_can_target(false);
    untouched_.disconnect();
    untouched_ = Glib::signal_timeout().connect(
        sigc::mem_fun(*this, &SessionView::takePointer),
        get_settings()->property_gtk_double_click_time());

    go((int)chain + 1, (int)section + 1, true);
}

bool
SessionView::takePointer (void)
{
    set_can_target(true);
    return false;
}

void
SessionView::go (int r, int c, bool focus)
{
    r = std::clamp(r, 0, rows());
    c = std::clamp(c, 0, columns());

    if (r == 0 && c == 0)
        c = 1;

    Cell *to = cell(r, c);
    Cell *was = cell(r_, c_);

    if (to != NULL)
    {
        /* Before the old one lets go, so the focus is never nowhere. */
        to->set_focusable(true);

        if (focus)
            to->grab_focus();

        if (was != NULL && was != to)
            was->set_focusable(false);

        r_ = r;
        c_ = c;
    }

    showForm();
}

void
SessionView::showForm (void)
{
    const int i = chosen();
    const thSession::Column *col = i < 0 ? NULL : &grid_.columns[i];
    std::vector<std::string> ends = { "Repeat from the first" };

    showing_ = true;

    name_.set_text(col == NULL ? "" : col->name);

    length_.set_text(col == NULL ? "" : col->length);

    hold_.set_active(col != NULL && col->hold);

    if (col != NULL)
    {
        ends.push_back("End after the last");

        for (const thSession::Column &c : grid_.columns)
            ends.push_back("Loop to " + c.name);
    }

    if (ends != endings_)
    {
        endings_ = ends;

        std::vector<Glib::ustring> items(ends.begin(), ends.end());

        ending_.set_model(Gtk::StringList::create(items));
    }

    guint at = grid_.ending == thSession::ENDS ? 1 : 0;

    for (size_t c = 0; c < grid_.columns.size(); c++)
        if (grid_.ending == thSession::LOOPS &&
            grid_.columns[c].name == grid_.loopTo)
            at = c + 2;

    ending_.set_selected(at);

    /* Off a button about to go insensitive, or the focus leaves the pane. */
    const bool lost = (col == NULL &&
                       (copy_.is_focus() || remove_.is_focus())) || (i <= 0 && earlier_.is_focus())
                      || (i + 1 >= columns() && later_.is_focus());

    if (lost)
        add_.grab_focus();

    copy_.set_sensitive(col != NULL);
    remove_.set_sensitive(col != NULL);
    ending_.set_sensitive(col != NULL);
    earlier_.set_sensitive(i > 0);
    later_.set_sensitive(i >= 0 && i + 1 < columns());
    showing_ = false;
}

void
SessionView::at (int playing, int cued, bool running)
{
    const bool turned = running != running_;
    int was = -1;

    running_ = running;

    for (int i = 0; i < columns(); i++)
    {
        thSession::Column &col = grid_.columns[i];
        const bool plays = i == playing, waits = i == cued;

        if (col.cued)
            was = i;

        if (col.playing == plays && col.cued == waits && !(turned && plays))
            continue;

        col.playing = plays;
        col.cued = waits;
        fillHeading(i + 1);
    }

    if (was >= 0 && was == playing && was != cued)
        say(grid_.columns[was].name + " starts");
}

void
SessionView::setCurrentChannel (int channel)
{
    current_ = channel;
    fill();
}

void
SessionView::setPart (const std::string &chain)
{
    if (chain == part_)
        return;

    part_ = chain;
    fill();
}

void
SessionView::say (const std::string &text)
{
    said_.set_text(text);
    ::announce(said_, text);
}

void
SessionView::press (int r, int c, bool shift)
{
    if (cell(r, c) == NULL)
        return;

    go(r, c, true);
    finishTyping(false, false);
    act(r, c, shift, false);
}

void
SessionView::act (int r, int c, bool shift, bool enter)
{
    if (r == 0)
    {
        cue_.emit((size_t)(c - 1), shift);
        return;
    }

    const thSession::Row &row = grid_.rows[r - 1];

    if (c == 0)
    {
        if (!row.knob)
            picked_.emit((size_t)(r - 1), channels_[r - 1]);

        if (channels_[r - 1] < 0)
            say(row.knob ? "@" + row.name + " is a knob, not a channel"
                         : row.name + " plays no channel");
    }
    else if (row.knob || enter)
        type(r, c);
    else
        toggle_.emit(grid_.columns[c - 1].name, row.name);
}

bool
SessionView::key (guint keyval, Gdk::ModifierType state)
{
    if (typing_)
    {
        if (keyval != GDK_KEY_Escape)
            return false;

        finishTyping(false, true);
        return true;
    }

    if (cell(r_, c_) == NULL)
        return false;

    const bool ctrl = (state & Gdk::ModifierType::CONTROL_MASK) !=
                      Gdk::ModifierType();
    const bool shift = (state & Gdk::ModifierType::SHIFT_MASK) !=
                       Gdk::ModifierType();

    if ((state & Gdk::ModifierType::ALT_MASK) != Gdk::ModifierType())
        return false;

    switch (keyval)
    {
        case GDK_KEY_Left:  case GDK_KEY_KP_Left:  go(r_, c_ - 1, true); break;
        case GDK_KEY_Right: case GDK_KEY_KP_Right: go(r_, c_ + 1, true); break;
        case GDK_KEY_Up:    case GDK_KEY_KP_Up:    go(r_ - 1, c_, true); break;
        case GDK_KEY_Down:  case GDK_KEY_KP_Down:  go(r_ + 1, c_, true); break;
        case GDK_KEY_Home:  case GDK_KEY_KP_Home:
            go(ctrl ? 0 : r_, ctrl ? 1 : 0, true);
            break;
        case GDK_KEY_End:   case GDK_KEY_KP_End:
            go(ctrl ? rows() : r_, columns(), true);
            break;
        case GDK_KEY_Return: case GDK_KEY_KP_Enter:
            act(r_, c_, shift, true);
            break;
        case GDK_KEY_space:
            act(r_, c_, shift, false);
            break;
        case GDK_KEY_Delete: case GDK_KEY_BackSpace:
            if (r_ > 0 && c_ > 0 && grid_.rows[r_ - 1].knob &&
                grid_.rows[r_ - 1].cells[c_ - 1].written)
            {
                thSessionEdit e;

                e.row = spoken(r_, 0);
                e.set = false;
                change(e, "");
            }
            break;
        default:
            return false;
    }

    return true;
}

void
SessionView::type (int r, int c)
{
    const thSession::Cell &v = grid_.rows[r - 1].cells[c - 1];

    typing_ = true;
    typedR_ = r;
    typedC_ = c;
    std::string text;

    if (v.written)
        thcGenEdit::format(v.value, text);

    value_.set_text(text);
    nameAs(value_, spoken(r, 0) + " in " + grid_.columns[c - 1].name);
    cell(r, c)->set_visible(false);
    cells_.attach(value_, c, r);
    value_.grab_focus();
    bringUp(value_);
}

void
SessionView::leftTyping (void)
{
    if (!inside(value_))
        finishTyping(false, false);
}

/* Enter keeps what was typed; Escape or leaving puts the cell back. */
void
SessionView::finishTyping (bool keep, bool focus)
{
    if (!typing_)
        return;

    typing_ = false;

    std::string text = value_.get_text();
    Cell *l = cell(typedR_, typedC_);

    l->set_visible(true);

    if (focus)
    {
        l->grab_focus();
        bringUp(*l);
    }

    cells_.remove(value_);

    text.erase(0, text.find_first_not_of(" \t"));
    text.erase(text.find_last_not_of(" \t") + 1);

    if (!keep || text.empty())
        return;

    char *end = NULL;
    const double value = g_ascii_strtod(text.c_str(), &end);

    if (*end != '\0' || !std::isfinite(value))
    {
        say(text + " is not a number");
        return;
    }

    const thSession::Cell &was = grid_.rows[typedR_ - 1].cells[typedC_ - 1];

    if (was.written && was.value == value)
        return;

    thSessionEdit e;

    e.section = grid_.columns[typedC_ - 1].name;
    e.row = spoken(typedR_, 0);
    e.value = value;
    edit_.emit(e, "");
}
