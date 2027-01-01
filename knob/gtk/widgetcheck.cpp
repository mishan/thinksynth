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
 * What the rules cannot say: that the widget turns a drag, a wheel, keys and
 * a typed number into acts, tells of each once, and is a slider to a screen
 * reader. Skips itself without a display.
 */

#include "TurnKnob.h"

#include <cstdio>
#include <functional>

using namespace turnknob;

static int failed;

static void check (bool ok, const std::string &what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
    failed += !ok;
}

class Hand : public TurnKnob
{
public:
    Hand (const Control &d, Shape shape = Shape::KNOB)
        : TurnKnob(d, "Level", shape)
    {
        signalInput().connect([this] { heard += "i"; });
        signalChange().connect([this] { heard += "c"; });
    }

    using TurnKnob::press;
    using TurnKnob::motion;
    using TurnKnob::release;
    using TurnKnob::cancel;
    using TurnKnob::scrolled;
    using TurnKnob::openBox;
    using TurnKnob::enterBox;
    using TurnKnob::closeBox;
    using TurnKnob::box;
    using TurnKnob::typing;
    using TurnKnob::enterAgain;

    void reader (double v)
    {
        GtkAccessibleRange *const range = GTK_ACCESSIBLE_RANGE(face().gobj());

        GTK_ACCESSIBLE_RANGE_GET_IFACE(range)->set_current_value(range, v);
    }

    bool key (guint k, Gdk::ModifierType mods = Gdk::ModifierType())
    {
        return keyPressed(k, mods);
    }

    void drag (double dx, bool touch = false, double at = 0)
    {
        press(20, 20, touch);
        motion(20 + dx, 20, false);
        release(at);
    }

    std::string heard;
};

static Control percent (void)
{
    Control d;

    d.max = 100;
    d.home = 25;
    d.unit = "%";
    d.unitLong = "percent";

    return d;
}

/* Runs the main loop until `done', or for ten seconds: on a macOS runner one
   turn of it can take two. */
static bool until (const std::function<bool(void)> &done)
{
    const gint64 end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;

    while (!done() && g_get_monotonic_time() < end)
        g_main_context_iteration(NULL, FALSE);

    return done();
}

/* Whether a button or label in `w' says `text'. */
static bool showing (Gtk::Widget &w, const Glib::ustring &text)
{
    Gtk::Label *const label = dynamic_cast<Gtk::Label *>(&w);

    if (label != NULL && label->get_text() == text)
        return true;
    for (Gtk::Widget *c = w.get_first_child(); c != NULL;
         c = c->get_next_sibling())
        if (showing(*c, text))
            return true;

    return false;
}

static bool spoken (Gtk::Widget &w, const char *what)
{
    char *const wrong = gtk_test_accessible_check_property(
        GTK_ACCESSIBLE(w.gobj()), GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, what);
    const bool ok = wrong == NULL;

    if (!ok)
        printf("      %s\n", wrong);
    g_free(wrong);

    return ok;
}

static void hands (Gtk::Window &window, TurnKnob::Shape shape)
{
    struct Case
    {
        const char *what;
        std::function<void(Hand &)> does;
        double value;
        const char *heard;
    };
    const Case cases[] = {
        { "a drag tells each value and the end once",
          [] (Hand &k)
          {
              k.press(20, 20, false);
              k.motion(47, 20, false);
              k.motion(72, 20, false);
              k.release(0);
          }, 45, "iic" },
        { "a press alone does nothing",
          [] (Hand &k) { k.drag(0); }, 25, "" },
        { "a second click goes back to the start",
          [] (Hand &k)
          {
              k.setValue(60);
              k.drag(0, false, 100);
              k.drag(0, false, 200);
          }, 25, "ic" },
        { "two clicks far apart do not",
          [] (Hand &k)
          {
              k.setValue(60);
              k.drag(0, false, 100);
              k.drag(0, false, 5000);
          }, 60, "" },
        { "nor do two short drags",
          [] (Hand &k) { k.drag(27, false, 100); k.drag(27, false, 200); },
          45, "icic" },
        { "Escape puts back what a drag began with, and ends it",
          [] (Hand &k)
          {
              k.press(20, 20, false);
              k.motion(47, 20, false);
              k.key(GDK_KEY_Escape);
              k.motion(147, 20, false);
              k.release(0);
          }, 25, "ii" },
        { "and with Control held to turn it finely",
          [] (Hand &k)
          {
              k.press(20, 20, false);
              k.motion(47, 20, false);
              k.key(GDK_KEY_Escape, Gdk::ModifierType::CONTROL_MASK);
              k.release(0);
          }, 25, "ii" },
        { "a screen reader does not set a knob in the hand",
          [] (Hand &k)
          {
              k.press(20, 20, false);
              k.motion(47, 20, false);
              k.reader(90);
              k.motion(72, 20, false);
              k.key(GDK_KEY_Escape);
              k.release(0);
          }, 25, "iii" },
        { "nor one being typed in",
          [] (Hand &k)
          {
              k.openBox();
              k.box().set_text("61");
              k.reader(90);
              k.closeBox(true);
          }, 61, "ic" },
        { "locked by who heard the last act end, a press begins none",
          [] (Hand &k)
          {
              k.signalChange().connect([&k] { k.setLocked(true); });
              k.face().grab_focus();
              k.scrolled(100, false);
              k.press(20, 20, false);
              k.key(GDK_KEY_Escape);
              k.motion(47, 20, false);
              k.release(0);
          }, 26, "ic" },
        { "nor opens the box",
          [] (Hand &k)
          {
              k.signalChange().connect([&k] { k.setLocked(true); });
              k.face().grab_focus();
              k.scrolled(100, false);
              k.openBox();
              if (k.typing())
                  k.heard += "open";
          }, 26, "ic" },
        { "Enter held down opens the box once",
          [] (Hand &k)
          {
              /* An even number, or a box opened again would look the same. */
              for (int i = 0; i < 4; i++)
                  if (!k.enterAgain(GDK_KEY_Return, true) &&
                      !(k.typing() && k.enterBox()))
                      k.key(GDK_KEY_Return);
              if (!k.typing())
                  k.setValue(0);
              k.closeBox(false);
              k.enterAgain(GDK_KEY_Return, false);
              if (k.enterAgain(GDK_KEY_Return, true))
                  k.setValue(1);
          }, 25, "" },
        { "a finger taken to scroll with leaves no change",
          [] (Hand &k)
          {
              k.press(20, 20, true);
              k.motion(56, 20, false);
              k.cancel();
              k.release(0);
          }, 25, "ii" },
        { "the program does not move a knob in the hand",
          [] (Hand &k)
          {
              k.press(20, 20, false);
              k.motion(47, 20, false);
              k.setValue(90);
              k.release(0);
          }, 35, "iic" },
        { "but does once a press has changed nothing",
          [] (Hand &k)
          {
              k.press(20, 20, false);
              k.setValue(90);
              k.release(0);
          }, 90, "" },
        { "or a drag was taken back",
          [] (Hand &k)
          {
              k.press(20, 20, false);
              k.motion(47, 20, false);
              k.setValue(90);
              k.key(GDK_KEY_Escape);
              k.release(0);
          }, 90, "ii" },
        { "or a box was closed as it was opened",
          [] (Hand &k)
          {
              k.openBox();
              k.setValue(80);
              k.setValue(90);
              k.closeBox(true);
          }, 90, "" },
        { "and not once a number was typed",
          [] (Hand &k)
          {
              k.openBox();
              k.setValue(90);
              k.box().set_text("61");
              k.closeBox(true);
              k.openBox();
              k.closeBox(false);
          }, 61, "ic" },
        { "a program that has it otherwise hears where a drag was left",
          [] (Hand &k)
          {
              double has = 25;

              k.signalInput().connect([&] { k.setValue(has = k.value()); });
              k.press(20, 20, false);
              k.motion(47, 20, false);
              k.setValue(has = 90);
              k.release(0);
              if (has != k.value())
                  k.heard += "apart";
              k.signalInput().clear();
          }, 35, "iic" },
        { "and one taken back goes where the program had it",
          [] (Hand &k)
          {
              double has = 25;

              k.signalInput().connect([&] { k.setValue(has = k.value()); });
              k.press(20, 20, false);
              k.motion(47, 20, false);
              k.setValue(has = 90);
              k.key(GDK_KEY_Escape);
              k.release(0);
              if (has != k.value())
                  k.heard += "apart";
              k.signalInput().clear();
          }, 90, "ii" },
        { "an arrow key is an act",
          [] (Hand &k) { k.key(GDK_KEY_Up); }, 26, "ic" },
        { "with Control it is not the knob's",
          [] (Hand &k) { k.key(GDK_KEY_Up, Gdk::ModifierType::CONTROL_MASK); },
          25, "" },
        { "Delete goes back to the start",
          [] (Hand &k) { k.setValue(60); k.key(GDK_KEY_Delete); }, 25, "ic" },
        { "Enter, a number, Enter",
          [] (Hand &k)
          {
              k.key(GDK_KEY_Return);
              k.box().set_text("61,5");
              k.enterBox();
          }, 61.5, "ic" },
        { "the box left alone changes nothing",
          [] (Hand &k)
          {
              k.setValue(33.333);
              k.openBox();
              k.closeBox(true);
          }, 33.333, "" },
        { "and Escape keeps nothing of it",
          [] (Hand &k)
          {
              k.openBox();
              k.box().set_text("61");
              k.closeBox(false);
          }, 25, "" },
        { "a press on the knob keeps what was typed",
          [] (Hand &k)
          {
              k.openBox();
              k.box().set_text("61");
              k.drag(0);
          }, 61, "ic" },
        { "locked, no hand moves it, and the program does",
          [] (Hand &k)
          {
              k.setLocked(true);
              k.drag(50);
              k.key(GDK_KEY_Up);
              k.scrolled(100, false);
              k.openBox();
              k.setValue(70);
          }, 70, "" },
        { "locking ends a drag, and says so",
          [] (Hand &k)
          {
              k.press(20, 20, false);
              k.motion(47, 20, false);
              k.setLocked(true);
              k.key(GDK_KEY_Escape);
              k.motion(147, 20, false);
              k.release(0);
          }, 35, "ic" },
        { "a hand on a picture of it turns it, in one act",
          [] (Hand &k)
          {
              if (k.take())
                  k.turnTo(0.5);
              k.key(GDK_KEY_Up);
              k.reader(90);
              k.turnTo(0.7);
              k.letGo();
              k.turnTo(0.1);
              if (k.position() != 0.7)
                  k.heard += "where";
          }, 70, "iic" },
        { "and a second one on the knob takes nothing from it",
          [] (Hand &k)
          {
              k.take();
              k.turnTo(0.5);
              k.motion(200, 20, false);
              k.release(0);
              k.cancel();
              k.turnTo(0.7);
              k.letGo();
          }, 70, "iic" },
        { "and can put back what it found",
          [] (Hand &k) { k.take(); k.turnTo(0.5); k.letGo(false); },
          25, "ii" },
        { "the last word is that hand's, and not a program's",
          [] (Hand &k)
          {
              k.take();
              k.turnTo(0.5);
              k.setValue(90);
              k.letGo();
          }, 50, "iic" },
        { "and it keeps what was being typed",
          [] (Hand &k)
          {
              k.openBox();
              k.box().set_text("61");
              k.take();
              k.letGo();
          }, 61, "ic" },
        { "locked, it has nothing to turn",
          [] (Hand &k)
          {
              k.setLocked(true);
              if (k.take())
                  k.heard += "taken";
              k.turnTo(0.5);
              k.letGo();
          }, 25, "" },
        { "taking it away ends a drag, and says so",
          [] (Hand &k)
          {
              k.press(20, 20, false);
              k.motion(47, 20, false);
              k.set_visible(false);
          }, 35, "ic" },
    };

    for (const Case &c : cases)
    {
        Hand k(percent(), shape);

        window.set_child(k);
        c.does(k);
        if (k.value() != c.value || k.heard != c.heard)
            printf("      %g, heard \"%s\"\n", k.value(), k.heard.c_str());
        check(k.value() == c.value && k.heard == c.heard,
              (shape == TurnKnob::Shape::BAR ? "bar: " : "") +
                  std::string(c.what));
        window.unset_child();
    }
}

int main (void)
{
    if (!gtk_init_check())
    {
        printf("skipped: no display\n");
        return 0;
    }
    Gtk::Application::create("");       /* starts gtkmm */

    Gtk::Window window;

    window.present();
    until([&] { return window.is_active(); });
    hands(window, TurnKnob::Shape::KNOB);
    hands(window, TurnKnob::Shape::BAR);

    {
        Hand k(percent());
        Gtk::Button other;
        Gtk::Box both;

        both.append(k);
        both.append(other);
        window.set_child(both);
        until([&] { return k.face().get_width() > 0; });

        other.grab_focus();
        check(!k.scrolled(100, false) && k.value() == 25,
              "the wheel is not a knob's that was not chosen");
        k.face().grab_focus();
        check(k.scrolled(100, false) && k.scrolled(100, false) &&
              k.value() == 27 && k.heard == "ii" &&
              until([&] { return k.heard == "iic"; }),
              "and turns the one that was, one act till it rests");

        check(gtk_test_accessible_has_role(GTK_ACCESSIBLE(k.face().gobj()),
                                           GTK_ACCESSIBLE_ROLE_SLIDER) &&
              spoken(k.face(), "27 percent"),
              "a screen reader meets a slider and its real value");
        k.setValue(40);
        check(spoken(k.face(), "40 percent"), "and is told as it moves");

        k.heard = "";
        k.reader(52);
        check(k.value() == 52 && k.heard == "ic", "and can set it");

        k.openBox();
        k.box().set_text("loud");
        check(!k.enterBox() && k.typing() && k.value() == 52,
              "text that is no number keeps the box open");
        k.box().set_text("61");
        other.grab_focus();
        check(until([&] { return !k.typing(); }) && k.value() == 61,
              "and leaving the box keeps the number");

        k.openBox();
        k.setLocked(true);
        check(k.face().has_focus(),
              "locked as somebody types, the knob has the focus");
        k.setLocked(false);

        Control d = percent();

        d.unit = "pc";
        k.setControl(d);
        check(showing(k, "61 pc"), "a new unit is shown");
        window.unset_child();
    }

    {
        Control d = percent();

        d.home = 0;

        Hand k(d, TurnKnob::Shape::FADER);

        window.set_child(k);
        until([&] { return k.face().get_height() > 0; });
        k.press(10, k.face().get_height() / 2.0, true);
        k.motion(10, 0, false);
        k.release(0);
        check(k.value() == 0, "a finger on a fader's track is scrolling");

        const double cap = k.face().get_height() / 2.0 + 43;

        k.press(10, cap, true);
        k.motion(10, cap - 6 - 43, false);
        k.release(0);
        check(k.value() == 50, "and on its cap drags it by its track");
        window.unset_child();
    }

    {
        Hand k(percent());
        Gtk::ScrolledWindow scroll;
        Gtk::Box tall;
        GListModel *const all =
            gtk_widget_observe_controllers(k.face().gobj());
        GtkGesture *drag = NULL;

        for (guint i = 0; i < g_list_model_get_n_items(all); i++)
        {
            GObject *const c = G_OBJECT(g_list_model_get_item(all, i));

            if (GTK_IS_GESTURE_DRAG(c))
                drag = GTK_GESTURE(c);
            g_object_unref(c);
        }
        g_object_unref(all);

        tall.set_size_request(-1, 3000);
        tall.append(k);
        scroll.set_child(tall);
        window.set_child(scroll);
        until([&] { return k.face().get_width() > 0 &&
                           scroll.get_vadjustment()->get_upper() >= 3000; });

        const double was = TurnKnob::placeOf(k.face()).y;

        g_signal_emit_by_name(drag, "drag-begin", 20.0, 20.0);
        scroll.get_vadjustment()->set_value(40);

        const bool moved = until([&]
        {
            return TurnKnob::placeOf(k.face()).y == was - 40;
        });

        g_signal_emit_by_name(drag, "drag-update", 0.0, 40.0);
        check(moved && k.value() == 25,
              "a panel that scrolls under a still hand turns nothing");
        g_signal_emit_by_name(drag, "drag-update", 27.0, 40.0);
        check(k.value() > 25, "and the hand then does");
        g_signal_emit_by_name(drag, "drag-end", 27.0, 40.0);
        window.unset_child();
    }

    {
        Hand k(percent(), TurnKnob::Shape::BAR);

        k.set_halign(Gtk::Align::START);
        k.set_size_request(90, -1);
        window.set_child(k);
        until([&] { return k.face().get_width() > 0; });

        Gtk::Button *number = NULL;
        const std::function<void(Gtk::Widget &)> find = [&] (Gtk::Widget &w)
        {
            if (Gtk::Button *b = dynamic_cast<Gtk::Button *>(&w))
                number = b;
            for (Gtk::Widget *c = w.get_first_child(); c != NULL;
                 c = c->get_next_sibling())
                find(*c);
        };
        graphene_rect_t r = GRAPHENE_RECT_INIT(0, 0, 0, 0);

        find(k);
        if (number != NULL &&
            !gtk_widget_compute_bounds(GTK_WIDGET(number->gobj()),
                                       GTK_WIDGET(k.face().gobj()), &r))
            number = NULL;

        const double x = r.origin.x + r.size.width / 2;
        const double y = r.origin.y + r.size.height / 2;

        check(number != NULL && r.size.width > 0 &&
                  k.face().get_width() == 90 && k.face().get_height() >= 44 &&
                  k.face().get_height() < 50,
              "a bar is as wide as it is let be, and high enough to touch");
        k.press(x, y, false);
        k.motion(x + 27, y, false);
        k.release(0);
        check(k.value() == 35 && !k.typing(), "its number drags it");
        k.press(x, y, false);
        k.motion(x + 27, y, false);
        k.motion(x, y, false);
        k.release(0);
        check(!k.typing(), "and let go where it began is no click");
        k.setValue(35);
        k.press(x, y, false);
        k.release(5000);
        check(k.typing() && k.value() == 35 &&
                  until([&] { return k.box().get_width() > 70; }),
              "and clicked is a box to type in, as wide as the bar");
        k.closeBox(false);
        for (double at : { 9000.0, 9100.0 })
        {
            k.press(85, 5, false);
            k.release(at);
        }
        check(!k.typing() && k.value() == 25,
              "two clicks beside it go back to the start");
        window.unset_child();
    }

    /* As a panel drawn again takes them away: focused, in the hand, typed
       in. */
    {
        Gtk::Box panel;
        std::string heard;

        window.set_child(panel);
        for (int i = 0; i < 4; i++)
        {
            Hand *const k = Gtk::make_managed<Hand>(percent());

            panel.append(*k);
            k->signalChange().connect([&heard] { heard += "c"; });
            until([&] { return k->face().get_width() > 0; });
            k->face().grab_focus();
            if (i == 1)
            {
                k->press(20, 20, false);
                k->motion(47, 20, false);
            }
            else if (i == 2)
                k->openBox();
            else if (i == 3)
                k->scrolled(100, false);
            panel.remove(*k);
            until([] { return !g_main_context_pending(NULL); });
        }
        check(heard == "cc", "one its parent owns can be taken away");
        window.unset_child();
    }

    printf(failed ? "%d failed\n" : "all passed\n", failed);

    return failed != 0;
}
