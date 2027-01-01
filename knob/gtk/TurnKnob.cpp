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

#include "TurnKnob.h"

#include <algorithm>
#include <cmath>

using namespace turnknob;

/* ---- the face ----
 *
 * A type of its own, in C, for its accessible role and for the interface a
 * screen reader reads and sets a slider's value by, which gtkmm does not
 * wrap. */

typedef struct
{
    GtkDrawingArea parent;
    std::function<bool(double)> *set;
} KnobFace;

typedef struct { GtkDrawingAreaClass parent; } KnobFaceClass;

static gboolean faceSet (GtkAccessibleRange *range, double v)
{
    KnobFace *face = (KnobFace *)range;

    return face->set != NULL && (*face->set)(v);
}

static void faceRange (GtkAccessibleRangeInterface *range)
{
    range->set_current_value = faceSet;
}

G_DEFINE_TYPE_WITH_CODE(KnobFace, knob_face, GTK_TYPE_DRAWING_AREA,
                        G_IMPLEMENT_INTERFACE(GTK_TYPE_ACCESSIBLE_RANGE,
                                              faceRange))

static void knob_face_class_init (KnobFaceClass *klass)
{
    gtk_widget_class_set_css_name(GTK_WIDGET_CLASS(klass), "knobface");
    gtk_widget_class_set_accessible_role(GTK_WIDGET_CLASS(klass),
                                         GTK_ACCESSIBLE_ROLE_SLIDER);
}

static void knob_face_init (KnobFace *face)
{
    face->set = NULL;
}

/* ---- the look ---- */

static void addStyle (void)
{
    static bool added = false;
    const Glib::RefPtr<Gdk::Display> display = Gdk::Display::get_default();

    if (added || !display)
        return;

    added = true;

    Glib::RefPtr<Gtk::CssProvider> css = Gtk::CssProvider::create();

    css->load_from_data(
        ".turnknob { font-size: 0.85em; }"
        ".turnknob > .name { min-height: 3em; }"
        ".turnknob knobface { border-radius: 6px; }"
        ".turnknob knobface:focus {"
        " outline: 1px solid alpha(currentColor, 0.4); }"
        ".turnknob knobface:focus-visible {"
        " outline: 2px solid currentColor; }"
        ".turnknob button, .turnknob entry {"
        " min-width: 0; min-height: 1.9em; padding: 0 3px; }"
        ".turnknob button { font-weight: normal; }"
        ".turnknob.bar knobface { border-radius: 3px; }"
        ".turnknob.bar .words { padding: 2px 5px 6px; }"
        ".turnknob.bar button, .turnknob.bar entry {"
        " min-height: 1.5em; padding: 0; }");
    Gtk::StyleProvider::add_provider_for_display(
        display, css, GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}

static void paint (const Cairo::RefPtr<Cairo::Context> &cr, const Op &o,
                   const Gdk::RGBA (&colors)[7])
{
    const auto source = [&] (Color c)
    {
        const Gdk::RGBA &rgba = colors[(int)c];

        cr->set_source_rgba(rgba.get_red(), rgba.get_green(), rgba.get_blue(),
                            rgba.get_alpha());
    };

    cr->begin_new_path();
    if (o.shape == Op::LINE)
    {
        cr->move_to(o.x, o.y);
        cr->line_to(o.x2, o.y2);
    }
    else if (o.shape == Op::ARC)
        cr->arc(o.x, o.y, o.r, o.a0, o.a1);
    else
        cr->arc(o.x, o.y, o.r, 0, 2 * G_PI);

    if (o.fill != Color::NONE)
    {
        source(o.fill);
        cr->fill_preserve();
    }
    if (o.stroke != Color::NONE)
    {
        source(o.stroke);
        cr->set_line_width(o.w);
        cr->set_line_cap(o.round ? Cairo::Context::LineCap::ROUND
                                 : Cairo::Context::LineCap::BUTT);
        cr->stroke_preserve();
    }
}

Gdk::RGBA TurnKnob::color (Color c) const
{
    /* The theme says light or dark by the color of its text. */
    const Gdk::RGBA ink = face_->get_color();
    const bool dark = 0.299 * ink.get_red() + 0.587 * ink.get_green() +
                      0.114 * ink.get_blue() > 0.5;
    const Gdk::RGBA colors[7] = {
        Gdk::RGBA("transparent"),
        Gdk::RGBA(dark ? "#3a333e" : "#ffffff"),
        Gdk::RGBA(dark ? "#17131a" : "#b9aebe"),
        Gdk::RGBA(dark ? "#a095a822" : "#ffffff52"),
        Gdk::RGBA(dark ? "#8a808f" : "#82788a"),
        ink,
        paint_.value_or(Gdk::RGBA(dark ? "#26c4e8" : "#017890")),
    };

    return colors[(int)c];
}

void TurnKnob::draw (const Cairo::RefPtr<Cairo::Context> &cr, int w, int h)
{
    Gdk::RGBA colors[7];
    const Marks m = marks(rangeOf(control_, state_), value());
    const bool fader = shape_ == Shape::FADER;
    const bool bar = shape_ == Shape::BAR;
    const double size = pixels(size_);

    for (int c = 0; c < 7; c++)
        colors[c] = color((Color)c);

    if (locked())
        cr->push_group();
    if (bar)
    {
        const double r = 3;

        cr->arc(w - r - 0.5, r + 0.5, r, -G_PI / 2, 0);
        cr->arc(w - r - 0.5, h - r - 0.5, r, 0, G_PI / 2);
        cr->arc(r + 0.5, h - r - 0.5, r, G_PI / 2, G_PI);
        cr->arc(r + 0.5, r + 0.5, r, G_PI, 1.5 * G_PI);
        cr->close_path();
        Gdk::Cairo::set_source_rgba(cr, colors[(int)Color::CAP]);
        cr->fill_preserve();
        Gdk::Cairo::set_source_rgba(cr, colors[(int)Color::EDGE]);
        cr->set_line_width(1);
        cr->stroke_preserve();
        cr->clip();
        cr->translate(0, h - BAR.h);
        cr->scale(w / BAR.w, 1);
    }
    else
        cr->translate((w - (fader ? FADER.w : size)) / 2,
                      (h - (fader ? FADER.h : size)) / 2);
    for (const Op &o : fader ? faderOps(m, locked())
                     : bar   ? barOps(m)
                             : knobOps(size_, m, locked()))
        paint(cr, o, colors);
    if (locked())
    {
        cr->pop_group_to_source();
        cr->paint_with_alpha(0.55);
    }
}

/* ---- the knob ---- */

/* Wide enough to be touched, however small it is drawn. */
static const int TOUCH_PX = 44;

TurnKnob::TurnKnob (const Control &control, const Glib::ustring &label,
                    Shape shape, Size size)
    : Gtk::Box(Gtk::Orientation::VERTICAL), control_(control), label_(label),
      shape_(shape), size_(size)
{
    addStyle();
    add_css_class("turnknob");
    set_valign(Gtk::Align::START);

    name_.add_css_class("name");
    name_.set_wrap(true);
    name_.set_wrap_mode(Pango::WrapMode::WORD_CHAR);
    name_.set_justify(Gtk::Justification::CENTER);
    name_.set_yalign(1);
    name_.set_max_width_chars(shape == Shape::FADER ? 4 : 9);

    KnobFace *face = (KnobFace *)g_object_new(knob_face_get_type(), NULL);

    /* Kept past the box it is in, which lets go of its children before it
       goes itself. */
    g_object_ref_sink(face);
    face->set = new std::function<bool(double)>([this] (double v)
    {
        if (locked() || drag_ || typing_)
            return false;

        /* Rounded as a typed one is. */
        if (const std::optional<double> to =
                parse(control_, number(control_, v)))
            act(Act::KEY, *to);

        return true;
    });
    face_ = Glib::wrap(&face->parent);
    face_->set_focusable(true);
    if (shape != Shape::BAR)
        face_->set_halign(Gtk::Align::CENTER);

    const int across = shape == Shape::BAR
        ? TOUCH_PX : std::max(TOUCH_PX, (int)pixels(size));

    face_->set_content_width(shape == Shape::FADER ? (int)FADER.w : across);
    face_->set_content_height(shape == Shape::FADER ? (int)FADER.h : across);
    face_->set_draw_func(sigc::mem_fun(*this, &TurnKnob::draw));
    if (shape == Shape::FADER)
        gtk_accessible_update_property(GTK_ACCESSIBLE(face_->gobj()),
            GTK_ACCESSIBLE_PROPERTY_ORIENTATION, GTK_ORIENTATION_VERTICAL, -1);

    /* The keyboard's way to it is Enter on the face. */
    number_.set_focusable(false);
    number_.set_has_frame(false);
    /* Whatever the number, the knob is no wider than it is let be. */
    number_.set_label("0");
    if (Gtk::Label *text = dynamic_cast<Gtk::Label *>(number_.get_child()))
        text->set_ellipsize(Pango::EllipsizeMode::END);
    number_.signal_clicked().connect(
        sigc::mem_fun(*this, &TurnKnob::openBox));

    box_.set_alignment(0.5);
    box_.set_width_chars(1);
    box_.set_max_width_chars(1);

    value_.set_hhomogeneous(false);
    value_.add(number_);
    value_.add(box_);

    layOut();
    watchFace();
    watchBox();
    render();
}

void TurnKnob::layOut (void)
{
    if (shape_ != Shape::BAR)
    {
        append(name_);
        append(*face_);
        append(value_);
        return;
    }

    add_css_class("bar");
    name_.set_xalign(0);
    name_.set_justify(Gtk::Justification::LEFT);
    number_.set_halign(Gtk::Align::START);
    box_.set_alignment(0);
    words_.set_orientation(Gtk::Orientation::VERTICAL);
    words_.set_valign(Gtk::Align::START);
    words_.add_css_class("words");
    words_.append(name_);
    words_.append(value_);
    bar_.set_child(*face_);
    bar_.add_overlay(words_);
    bar_.set_measure_overlay(words_);
    append(bar_);
}

/* On a bar's number, which drags it and is opened by a click, or on the box it
   is then typed in. */
bool TurnKnob::onNumber (double x, double y) const
{
    const Gtk::Widget &it = typing_ ? (const Gtk::Widget &)box_ : number_;
    graphene_rect_t r;
    graphene_point_t at = GRAPHENE_POINT_INIT((float)x, (float)y);

    return shape_ == Shape::BAR &&
           gtk_widget_compute_bounds(
               const_cast<GtkWidget *>(it.gobj()),
               GTK_WIDGET(face_->gobj()), &r) &&
           graphene_rect_contains_point(&r, &at);
}

TurnKnob::Place TurnKnob::placeOf (Gtk::Widget &w)
{
    graphene_point_t at = GRAPHENE_POINT_INIT(0, 0);
    GtkRoot *const root = gtk_widget_get_root(w.gobj());

    if (root == NULL ||
        !gtk_widget_compute_point(w.gobj(), GTK_WIDGET(root), &at, &at))
        return { 0, 0 };

    return { at.x, at.y };
}

/* The parts outlive it for a moment, and what they say then is to nobody. */
TurnKnob::~TurnKnob (void)
{
    KnobFace *face = (KnobFace *)face_->gobj();

    delete face->set;
    face->set = NULL;
    settling_.disconnect();
    for (sigc::connection &c : watch_)
        c.disconnect();
    g_object_unref(face);
}

void TurnKnob::watchFace (void)
{
    const Glib::RefPtr<Gtk::GestureDrag> drag = Gtk::GestureDrag::create();
    Gtk::GestureDrag *const g = drag.get();

    watch_.push_back(drag->signal_drag_begin().connect(
        [this, g] (double x, double y)
    {
        const Glib::RefPtr<Gdk::Device> device = g->get_current_event_device();
        const bool touch = device &&
            device->get_source() == Gdk::InputSource::TOUCHSCREEN;

        /* The box being typed in has its own use for a press, and one hand
           is enough. */
        if (drag_ || (typing_ && onNumber(x, y)))
        {
            g->set_state(Gtk::EventSequenceState::DENIED);
            return;
        }

        start_ = placeOf(*face_);
        press(x, y, touch);
        /* A finger may still be scrolling, but not from a fader's cap. */
        if (!touch || (drag_ && drag_->up != 0))
            g->set_state(Gtk::EventSequenceState::CLAIMED);
    }));
    watch_.push_back(drag->signal_drag_update().connect(
        [this, g] (double dx, double dy)
    {
        const Place now = placeOf(*face_);
        double x = 0, y = 0;

        g->get_start_point(x, y);
        motion(x + dx + now.x - start_.x,
               y + dy + now.y - start_.y,
               (g->get_current_event_state() &
                (Gdk::ModifierType::SHIFT_MASK |
                 Gdk::ModifierType::CONTROL_MASK |
                 Gdk::ModifierType::META_MASK)) != Gdk::ModifierType());
        if (dragged_)
            g->set_state(Gtk::EventSequenceState::CLAIMED);
    }));
    watch_.push_back(drag->signal_drag_end().connect(
        [this, g] (double, double) { release(g->get_current_event_time()); }));
    watch_.push_back(drag->signal_cancel().connect(
        [this] (Gdk::EventSequence *) { cancel(); }));
    if (shape_ == Shape::BAR)
        bar_.add_controller(drag);
    else
        face_->add_controller(drag);

    const Glib::RefPtr<Gtk::EventControllerScroll> scroll =
        Gtk::EventControllerScroll::create();
    Gtk::EventControllerScroll *const s = scroll.get();

    scroll->set_flags(Gtk::EventControllerScroll::Flags::BOTH_AXES);
    watch_.push_back(scroll->signal_scroll().connect(
        [this, s] (double dx, double dy)
    {
        const Gdk::ModifierType mods = s->get_current_event_state();
        const bool shift = (mods & Gdk::ModifierType::SHIFT_MASK) !=
                           Gdk::ModifierType();
        /* A notch is told as 1, and a touchpad's move in pixels. */
        const double by = s->get_unit() == Gdk::ScrollUnit::WHEEL ? 100 : 1;

        if ((mods & (Gdk::ModifierType::CONTROL_MASK |
                     Gdk::ModifierType::ALT_MASK)) != Gdk::ModifierType())
            return false;

        /* With Shift a wheel may be told as sideways. */
        return scrolled(by * (shift ? -(dy != 0 ? dy : dx)
                              : std::fabs(dy) >= std::fabs(dx) ? -dy : dx),
                        shift);
    }, false));
    add_controller(scroll);

    const Glib::RefPtr<Gtk::EventControllerKey> keys =
        Gtk::EventControllerKey::create();

    watch_.push_back(keys->signal_key_pressed().connect(
        [this] (guint key, guint, Gdk::ModifierType mods)
        {
            return keyPressed(key, mods);
        }, false));
    face_->add_controller(keys);

    const Glib::RefPtr<Gtk::EventControllerFocus> focus =
        Gtk::EventControllerFocus::create();

    watch_.push_back(focus->signal_leave().connect(
        [this] { tell(blur(state_, control_)); }));
    face_->add_controller(focus);

    const Glib::RefPtr<Gtk::EventControllerKey> held =
        Gtk::EventControllerKey::create();
    const Glib::RefPtr<Gtk::EventControllerFocus> within =
        Gtk::EventControllerFocus::create();

    held->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    watch_.push_back(held->signal_key_pressed().connect(
        [this] (guint key, guint, Gdk::ModifierType)
        {
            return enterAgain(key, true);
        }, false));
    watch_.push_back(held->signal_key_released().connect(
        [this] (guint key, guint, Gdk::ModifierType)
        {
            enterAgain(key, false);
        }));
    add_controller(held);
    /* Its release would be heard elsewhere. */
    watch_.push_back(within->signal_leave().connect(
        [this] { enterDown_ = false; }));
    add_controller(within);

    watch_.push_back(signal_unmap().connect([this]
    {
        endDrag();
        closeBox(false);
        settle();
    }));
}

void TurnKnob::watchBox (void)
{
    watch_.push_back(box_.signal_activate().connect([this]
    {
        if (enterBox())
            face_->grab_focus();
    }));
    watch_.push_back(box_.signal_changed().connect(
        [this] { sayWrong(false); }));

    /* Before a popover or a dialog closes by it. */
    const Glib::RefPtr<Gtk::EventControllerKey> keys =
        Gtk::EventControllerKey::create();

    keys->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    watch_.push_back(keys->signal_key_pressed().connect(
        [this] (guint key, guint, Gdk::ModifierType)
        {
            if (key != GDK_KEY_Escape)
                return false;
            closeBox(false);
            face_->grab_focus();
            return true;
        }, false));
    box_.add_controller(keys);

    const Glib::RefPtr<Gtk::EventControllerFocus> focus =
        Gtk::EventControllerFocus::create();

    watch_.push_back(focus->signal_leave().connect([this] { closeBox(true); }));
    box_.add_controller(focus);
}

void TurnKnob::setControl (const Control &control)
{
    control_ = control;
    render();
}

void TurnKnob::setLabel (const Glib::ustring &label)
{
    label_ = label;
    render();
}

void TurnKnob::setSpokenLabel (const Glib::ustring &label)
{
    spokenLabel_ = label;
    render();
}

void TurnKnob::setValue (double v)
{
    if (!std::isfinite(v))
        return;
    if (!telling_ && state_.act && state_.act->kind != Act::KEY &&
        state_.act->kind != Act::RESET)
    {
        missed_ = v;
        behind_ = true;
    }
    code(state_, v);
    render();
}

double TurnKnob::position (void) const
{
    return posOf(rangeOf(control_, state_), value());
}

bool TurnKnob::take (void)
{
    closeBox(true);
    if (locked() || drag_)
        return false;

    tell(begin(state_, control_, Act::DRAG));
    /* As for a press. */
    if (!state_.act)
        return false;
    drag_.emplace();
    elsewhere_ = true;

    return true;
}

void TurnKnob::turnTo (double p, bool fine)
{
    if (drag_)
        tell(set(state_, control_,
                 turn(rangeOf(control_, state_), p, fine)));
}

void TurnKnob::letGo (bool keep)
{
    if (drag_ && !keep)
        takeBack();
    endDrag();
}

double TurnKnob::value (void) const
{
    return shown(control_, state_);
}

void TurnKnob::setLocked (bool locked)
{
    const Events heard = lock(state_, control_, locked);

    if (locked)
    {
        drag_.reset();
        elsewhere_ = false;
        if (typing_)
        {
            const bool had =
                (box_.get_state_flags() & Gtk::StateFlags::FOCUS_WITHIN) !=
                Gtk::StateFlags::NORMAL;

            typing_ = false;
            value_.set_visible_child(number_);
            if (had)
                face_->grab_focus();
        }
    }
    tell(heard);
}

void TurnKnob::setPaint (const Gdk::RGBA &color)
{
    paint_ = color;
    face_->queue_draw();
}

/* To where the program has it by now. */
void TurnKnob::takeBack (void)
{
    if (missed_ && !state_.act->dead && value() != state_.act->from)
    {
        state_.act->was = state_.act->from = *missed_;
        missed_.reset();
    }
    tell(undo(state_, control_));
}

void TurnKnob::tell (const Events &heard)
{
    /* A hand that changed nothing leaves the value to the program. */
    if (std::find(heard.begin(), heard.end(), Event::CHANGE) != heard.end())
        missed_.reset();
    else if (!state_.act && missed_)
    {
        code(state_, missed_);
        missed_.reset();
    }

    render();

    const bool within = telling_;

    telling_ = true;
    for (Event e : heard)
    {
        /* The value they leave is the last word. */
        if (e == Event::INPUT || behind_)
        {
            behind_ = false;
            input_.emit();
        }
        if (e == Event::CHANGE)
            change_.emit();
    }
    telling_ = within;
    if (!state_.act)
        behind_ = false;
}

/* A whole act that makes one value. */
void TurnKnob::act (Act::Kind kind, double v)
{
    tell(begin(state_, control_, kind));
    tell(set(state_, control_, v));
    tell(end(state_, control_));
}

double TurnKnob::keyedTo (Key key, bool shift) const
{
    return keyed(rangeOf(control_, state_), value(), key, shift);
}

void TurnKnob::press (double x, double y, bool touch)
{
    closeBox(true);
    face_->grab_focus();
    dragged_ = false;
    lastX_ = x;
    lastY_ = y;

    if (locked())
        return;

    const double up = shape_ == Shape::FADER ? FADER.h - 2 * FADER.end : 0;

    if (touch && up != 0)
    {
        /* A finger on a fader's track is scrolling. */
        const double cap = face_->get_height() / 2.0 + up / 2 -
                           up * marks(rangeOf(control_, state_), value()).p;

        if (std::fabs(y - cap) > TOUCH_PX / 2.0)
            return;
    }

    tell(begin(state_, control_, Act::DRAG));
    /* Whoever heard the act before it end may have locked the knob. */
    if (!state_.act)
        return;
    drag_ = dragStart(rangeOf(control_, state_), value(), x, y, touch, up);
}

void TurnKnob::motion (double x, double y, bool fine)
{
    if (!drag_ || elsewhere_)
        return;

    const std::optional<double> v =
        dragMove(rangeOf(control_, state_), *drag_, x, y, fine);

    lastX_ = x;
    lastY_ = y;
    if (!v)
        return;
    dragged_ = true;
    tell(set(state_, control_, *v));
}

/* Twice in the same place is back to the start. */
void TurnKnob::release (double at)
{
    if (!drag_ || elsewhere_)
        return;

    const Tap now = { drag_->touch, at, lastX_, lastY_, dragged_ };
    const Glib::RefPtr<Gtk::Settings> how = get_settings();
    const bool again = tap_ && (now.touch ? isSecondTap(*tap_, now)
        : !tap_->touch && !tap_->moved && !now.moved &&
          at - tap_->at <= how->property_gtk_double_click_time() &&
          std::hypot(now.x - tap_->x, now.y - tap_->y) <=
              how->property_gtk_double_click_distance());

    endDrag();
    if (!now.moved && onNumber(now.x, now.y))
    {
        tap_.reset();
        openBox();
        return;
    }
    tap_ = again ? std::nullopt : std::optional<Tap>(now);
    if (again)
        act(Act::RESET, keyedTo(Key::RESET));
}

/* The window took the finger, to scroll with. */
void TurnKnob::cancel (void)
{
    if (elsewhere_)
        return;
    if (drag_ && drag_->touch)
        takeBack();
    endDrag();
}

void TurnKnob::endDrag (void)
{
    if (!drag_)
        return;
    drag_.reset();
    elsewhere_ = false;
    tell(end(state_, control_));
}

bool TurnKnob::scrolled (double by, bool fine)
{
    if (!face_->has_focus() || locked())
        return false;
    if (drag_)
        return true;

    settling_.disconnect();
    settling_ = Glib::signal_timeout().connect(
        [this] { settle(); return false; }, WHEEL_SETTLES_MS);
    tell(wheel(state_, control_, by, fine));

    return true;
}

void TurnKnob::settle (void)
{
    settling_.disconnect();
    if (state_.act && state_.act->kind == Act::WHEEL)
        tell(end(state_, control_));
}

static std::optional<Key> keyOf (guint key)
{
    switch (key)
    {
        case GDK_KEY_Up: case GDK_KEY_KP_Up:
        case GDK_KEY_Right: case GDK_KEY_KP_Right:
            return Key::UP;
        case GDK_KEY_Down: case GDK_KEY_KP_Down:
        case GDK_KEY_Left: case GDK_KEY_KP_Left:
            return Key::DOWN;
        case GDK_KEY_Page_Up: case GDK_KEY_KP_Page_Up:
            return Key::PAGE_UP;
        case GDK_KEY_Page_Down: case GDK_KEY_KP_Page_Down:
            return Key::PAGE_DOWN;
        case GDK_KEY_Home: case GDK_KEY_KP_Home:
            return Key::HOME;
        case GDK_KEY_End: case GDK_KEY_KP_End:
            return Key::END;
        case GDK_KEY_Delete: case GDK_KEY_KP_Delete: case GDK_KEY_BackSpace:
            return Key::RESET;
        default:
            return std::nullopt;
    }
}

static bool isEnter (guint key)
{
    return key == GDK_KEY_Return || key == GDK_KEY_KP_Enter ||
           key == GDK_KEY_ISO_Enter;
}

/* Enter opens the box and closes it, so one held down would do both over and
   over. */
bool TurnKnob::enterAgain (guint key, bool down)
{
    if (!isEnter(key))
        return false;

    const bool again = down && enterDown_;

    enterDown_ = down;

    return again;
}

bool TurnKnob::keyPressed (guint key, Gdk::ModifierType mods)
{
    /* Whatever is held to turn it finely. */
    if (key == GDK_KEY_Escape && drag_ && !state_.act->dead)
    {
        takeBack();
        return true;
    }

    if ((mods & (Gdk::ModifierType::CONTROL_MASK |
                 Gdk::ModifierType::ALT_MASK | Gdk::ModifierType::META_MASK |
                 Gdk::ModifierType::SUPER_MASK)) != Gdk::ModifierType())
        return false;

    const bool enter = isEnter(key);
    const std::optional<Key> to = keyOf(key);

    if (!enter && !to)
        return false;
    if (locked() || drag_)
        return true;
    if (enter)
        openBox();
    else
        act(Act::KEY, keyedTo(*to, (mods & Gdk::ModifierType::SHIFT_MASK) !=
                                       Gdk::ModifierType()));

    return true;
}

void TurnKnob::openBox (void)
{
    if (typing_ || drag_ || locked())
        return;

    tell(begin(state_, control_, Act::TYPING));
    /* As for a press. */
    if (!state_.act)
        return;
    typing_ = true;
    was_ = number(control_, value());
    box_.set_text(was_);
    sayWrong(false);
    gtk_accessible_update_property(GTK_ACCESSIBLE(box_.gobj()),
        GTK_ACCESSIBLE_PROPERTY_LABEL,
        ((spokenLabel_.empty() ? label_ : spokenLabel_) + ", " +
         format(control_, control_.min, true) + " to " +
         format(control_, control_.max, true)).c_str(), -1);
    value_.set_visible_child(box_);
    box_.grab_focus();
}

/* The box's text is no number. */
void TurnKnob::sayWrong (bool wrong)
{
    if (wrong)
        box_.add_css_class("error");
    else
        box_.remove_css_class("error");
    gtk_accessible_update_state(GTK_ACCESSIBLE(box_.gobj()),
                                GTK_ACCESSIBLE_STATE_INVALID,
                                wrong ? GTK_ACCESSIBLE_INVALID_TRUE
                                      : GTK_ACCESSIBLE_INVALID_FALSE, -1);
}

bool TurnKnob::enterBox (void)
{
    if (box_.get_text() != was_ && !parse(control_, box_.get_text()))
    {
        sayWrong(true);
        box_.select_region(0, -1);
        return false;
    }
    closeBox(true);

    return true;
}

void TurnKnob::closeBox (bool keep)
{
    if (!typing_)
        return;

    const Glib::ustring text = box_.get_text();
    const std::optional<double> v = keep && text != was_
        ? parse(control_, text) : std::nullopt;

    /* Before the box goes, whose losing the focus asks. */
    typing_ = false;
    value_.set_visible_child(number_);
    if (v)
        tell(set(state_, control_, *v));
    tell(end(state_, control_));
}

/* Tells a screen reader only what differs: a program may set many values
   many times a second. */
void TurnKnob::render (void)
{
    const Control range = rangeOf(control_, state_);
    const Glib::ustring text = format(control_, value());
    const Glib::ustring spoken = format(control_, value(), true);
    const Glib::ustring &name = spokenLabel_.empty() ? label_ : spokenLabel_;
    const Glib::ustring all = label_ + "\n" + name + "\n" + text + "\n" +
        spoken + "\n" +
        number(control_, range.min) + "\n" + number(control_, range.max) +
        (locked() ? "\nlocked" : "");
    GtkAccessible *const face = GTK_ACCESSIBLE(face_->gobj());

    face_->queue_draw();
    shown_.emit();
    if (all == said_)
        return;
    said_ = all;

    name_.set_text(label_);
    name_.set_visible(!label_.empty());
    number_.set_label(text);
    number_.set_can_target(!locked() && shape_ != Shape::BAR);
    (shape_ == Shape::BAR ? (Gtk::Widget &)bar_ : *face_).set_cursor(
        locked() ? "default" : shape_ == Shape::BAR ? "ew-resize"
                                                    : "ns-resize");

    gtk_accessible_update_property(face,
        GTK_ACCESSIBLE_PROPERTY_LABEL, name.c_str(),
        GTK_ACCESSIBLE_PROPERTY_VALUE_MIN, range.min,
        GTK_ACCESSIBLE_PROPERTY_VALUE_MAX, range.max,
        GTK_ACCESSIBLE_PROPERTY_VALUE_NOW, value(),
        GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, spoken.c_str(), -1);
    gtk_accessible_update_state(face, GTK_ACCESSIBLE_STATE_DISABLED,
                                locked(), -1);
    gtk_accessible_reset_relation(GTK_ACCESSIBLE(number_.gobj()),
                                  GTK_ACCESSIBLE_RELATION_LABELLED_BY);
    gtk_accessible_update_property(GTK_ACCESSIBLE(number_.gobj()),
        GTK_ACCESSIBLE_PROPERTY_LABEL,
        (locked() ? name + ", " + text
                  : text + ", type a value for " + name).c_str(), -1);
}
