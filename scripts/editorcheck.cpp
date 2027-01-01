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
 * editorcheck -- does arming a probe in the editor actually put samples on the
 *                screen?
 *
 * dspprobe proves the tap sums the right buffer. visualcheck proves a module
 * survives what it is handed and draws deterministically. dspgraph proves a
 * panel lands where it should. Nothing so far joins them up, and the joining
 * is where a probe becomes three things at once -- a Box in the graph, a slot
 * in the engine, an instance of a module -- held together by NodeEditor and by
 * nothing else.
 *
 * So this drives the real editor: opens a .dsp on a live channel, arms a
 * probe through the same call the menu makes, plays a chord, pumps the main
 * loop so the frame tick runs, and then asks the module what it saw. If any
 * link in that chain is wrong the meter reads silence, which is exactly the
 * failure a screenshot would not show.
 *
 * A subclass, because arming and the probe list are the editor's own business
 * and there is no reason to widen them for a test. Protected is the access
 * level that means "and for anything that is a NodeEditor", which this is.
 *
 * NEEDS A DISPLAY, like canvasbench and unlike everything else here: it builds
 * real widgets. Run it under xvfb-run on a headless box. It is a gate all the
 * same -- what it covers is not otherwise covered -- so it is in the ctest
 * list, guarded by whether a display can be had.
 *
 *   xvfb-run -a ./build/scripts/editorcheck -p build/plugins/ dsp/ts1.dsp
 */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <vector>

#include <gtkmm.h>

#include "think.h"
#include "NodeCatalog.h"
#include "NodeEdit.h"
#include "NodeGraph.h"
#include "NodeLayout.h"
#include "gui/NodeEditor.h"
#include "gui/ArgPanelView.h"
#include "gui/EnvelopeView.h"
#include "gui/PanelView.h"
#include "gui/NodeParamsView.h"
#include "gui/NodePalette.h"

/* Picked up automatically by LeakSanitizer, the same way visualcheck and
 * dspstress supply theirs -- so this stays a real gate under CI's
 * ASAN_OPTIONS=detect_leaks=1 rather than needing an environment variable
 * nobody will remember.
 *
 * Building a GTK window means initialising fontconfig and, under Xvfb, Mesa's
 * EGL. Both keep global caches they never free: 1.8MB in 44008 allocations
 * here, every one of them inside those two libraries and none reachable from
 * anything in this tree. Suppressed by module rather than by turning leak
 * detection off, so a real leak in NodeEditor -- an instance not closed, a
 * module not unloaded -- still fails the run. Verified by leaking one on
 * purpose.
 */
extern "C" const char *__lsan_default_suppressions (void)
{
    return "leak:libfontconfig\n"
           "leak:libEGL\n"
           "leak:libGLX\n"
           "leak:libglapi\n"
           "leak:swrast\n"
           "leak:libgallium\n";
}

namespace {

int failures = 0;
int checks = 0;

void ok (bool cond, const char *fmt, ...)
#ifdef __GNUC__
    __attribute__((format(printf, 2, 3)))
#endif
;

void ok (bool cond, const char *fmt, ...)
{
    checks++;

    if (cond)
        return;

    va_list ap;

    va_start(ap, fmt);
    printf("FAIL  ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);

    failures++;
}

/* The way in. Nothing here does anything the menu does not; it only reaches
   the same calls without a pointer. */
class TestEditor : public NodeEditor {
public:
    TestEditor (thSynth *synth) : NodeEditor(synth) { }

    using NodeEditor::armProbe;
    using NodeEditor::disarmProbe;
    using NodeEditor::probes_;
    using NodeEditor::status;
    using NodeEditor::ctxPopover_;
    using NodeEditor::visuals_;
    using NodeEditor::disarmAllProbes;
    using NodeEditor::graph;
    using NodeEditor::reload;
    using NodeEditor::onProbeActivated;
    using NodeEditor::paintEnlarged;
    using NodeEditor::enlarged_;
    using NodeEditor::probeTick_;
    using NodeEditor::showPanels;
    using NodeEditor::paletteShown;
    using NodeEditor::paramsShown;
    using NodeEditor::onSave;
    using NodeEditor::listBtn_;
    using NodeEditor::listed_;
    using NodeEditor::boxList_;
    using NodeEditor::wiring_;
    using NodeEditor::onDisconnect;
    using NodeEditor::onConnect;
    using NodeEditor::onDeleteNode;
    using NodeEditor::onUndo;
    using NodeEditor::onRedo;
    using NodeEditor::onArrange;
    using NodeEditor::undoBtn_;
    using NodeEditor::redoBtn_;
    using NodeEditor::text;
    using NodeEditor::onBoxMoved;
    using NodeEditor::onParamEdited;
    using NodeEditor::onControlChanged;
    using NodeEditor::onRevert;
    using NodeEditor::onPaletteAdd;
    using NodeEditor::onPaletteDrop;
    using NodeEditor::tipAt;
    using NodeEditor::header;
    using NodeEditor::onEditControl;
    using NodeEditor::rename;
    using NodeEditor::onExpressionEdited;
    using NodeEditor::onBound;
    using NodeEditor::looking;
    using NodeEditor::shown;
    using NodeEditor::goBack;

    /* The box index of the first probe panel, or -1. */
    int firstPanel (void) const
    {
        for (size_t b = 0; b < graph().boxes().size(); b++)
            if (graph().boxes()[b].isProbe)
                return (int)b;

        return -1;
    }

    /* Save is a button handler with no return value; this is the same write
       path, reporting whether it worked. */
    bool save (void)
    {
        writeLayout();
        return writeFile(sourceFile(), text());
    }

    const string &sourceFile (void) const { return filename(); }

    /* How many panels the graph is carrying. */
    int panels (void) const
    {
        int n = 0;

        for (size_t b = 0; b < graph().boxes().size(); b++)
            if (graph().boxes()[b].isProbe)
                n++;

        return n;
    }
};

void pump (double seconds)
{
    const std::chrono::steady_clock::time_point until =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds((int)(seconds * 1000));

    while (std::chrono::steady_clock::now() < until)
    {
        while (Glib::MainContext::get_default()->pending())
            Glib::MainContext::get_default()->iteration(false);

        Glib::usleep(1000);
    }
}

/* The peak the meter is showing, read back out of the module by drawing it and
   looking at the pixels.
 *
 * Deliberately not by reaching into the module's state, which the ABI does not
 * expose and should not: what is being checked is that something arrived and
 * was drawn, and the pixels are the only honest evidence of that. A silent
 * meter draws its bar at zero width, so any non-background pixel in the bar's
 * row means the chain delivered. */
bool drewSomething (thVisual *v, void *inst)
{
    Cairo::RefPtr<Cairo::ImageSurface> a =
        Cairo::ImageSurface::create(Cairo::Surface::Format::ARGB32, 128, 24);
    Cairo::RefPtr<Cairo::ImageSurface> b =
        Cairo::ImageSurface::create(Cairo::Surface::Format::ARGB32, 128, 24);

    /* Against a fresh instance rather than against "not blank": the frame, the
       knee tick and the text are drawn whatever the signal is, so a picture is
       never blank and comparing to blank would pass on silence. What says
       something arrived is that this instance draws differently from one that
       has been fed nothing. */
    void *fresh = v->open(TH_DEFAULT_SAMPLES);

    {
        Cairo::RefPtr<Cairo::Context> cr = Cairo::Context::create(a);

        v->draw(inst, cr->cobj(), 128, 24);
    }

    {
        Cairo::RefPtr<Cairo::Context> cr = Cairo::Context::create(b);

        v->draw(fresh, cr->cobj(), 128, 24);
    }

    v->close(fresh);

    a->flush();
    b->flush();

    const int stride = a->get_stride();

    return memcmp(a->get_data(), b->get_data(), (size_t)stride * 24) != 0;
}

/* Every Gtk::Scale under `w', depth first. */
void collectScales (Gtk::Widget *w, std::vector<Gtk::Scale *> &out)
{
    if (w == NULL)
        return;

    Gtk::Scale *scale = dynamic_cast<Gtk::Scale *>(w);

    if (scale != NULL)
        out.push_back(scale);

    for (Gtk::Widget *c = w->get_first_child(); c != NULL;
         c = c->get_next_sibling())
        collectScales(c, out);
}

/* The editor's own binding for `accel', taken as a key press would: GTK
   matches the key to the trigger, and this goes from the trigger on. */
static bool press (Gtk::Widget *w, const char *accel)
{
    GtkShortcutTrigger *want = gtk_shortcut_trigger_parse_string(accel);
    GListModel *controllers = gtk_widget_observe_controllers(w->gobj());
    bool done = false;

    for (guint i = 0; !done && i < g_list_model_get_n_items(controllers); i++)
    {
        GObject *c = (GObject *)g_list_model_get_item(controllers, i);

        if (GTK_IS_SHORTCUT_CONTROLLER(c))
            for (guint k = 0; !done && k < g_list_model_get_n_items(
                                               G_LIST_MODEL(c)); k++)
            {
                GtkShortcut *s =
                    (GtkShortcut *)g_list_model_get_item(G_LIST_MODEL(c), k);

                if (gtk_shortcut_trigger_equal(gtk_shortcut_get_trigger(s),
                                               want))
                    done = gtk_shortcut_action_activate(
                        gtk_shortcut_get_action(s),
                        GTK_SHORTCUT_ACTION_EXCLUSIVE, w->gobj(), NULL);

                g_object_unref(s);
            }

        g_object_unref(c);
    }

    g_object_unref(controllers);
    g_object_unref(want);

    return done;
}

/* Every widget of one type under `w', depth first. */
template <typename T>
void collectWidgets (Gtk::Widget *w, std::vector<T *> &out)
{
    if (w == NULL)
        return;

    T *found = dynamic_cast<T *>(w);

    if (found != NULL)
        out.push_back(found);

    for (Gtk::Widget *c = w->get_first_child(); c != NULL;
         c = c->get_next_sibling())
        collectWidgets<T>(c, out);
}

/* PanelView over a thPanel built by hand, rather than by a provider.
 *
 * Everything else here draws a panel some provider filled in, and a provider
 * uses thPanelBuilder, which keeps a panel's rows and its groupOrder in step
 * and only ever makes the two kinds of row ArgPanel has. setPanel is public
 * and takes neither of those for granted, so the cases a provider cannot
 * currently produce are checked at that boundary instead of left until some
 * later provider produces one. */
void checkPanelViewRows (void)
{
    thPanel panel;

    thPanelRow loose;

    loose.kind = thPanelRow::SLIDER;
    loose.id = "a";
    loose.label = "A";
    loose.lo = 0;
    loose.hi = 1;
    loose.step = 0.0001;
    loose.decimals = 4;
    loose.value = 0.25;

    thPanelRow grouped = loose;

    grouped.id = "b";
    grouped.label = "B";
    grouped.group = "Nowhere";

    thPanelRow words;

    words.kind = thPanelRow::TEXT;
    words.id = "c";
    words.label = "C";
    words.text = "c4 e4 g4";

    panel.rows.push_back(loose);
    panel.rows.push_back(grouped);
    panel.rows.push_back(words);

    /* `Nowhere' deliberately left out of groupOrder: a row is drawn for what
       it carries, not for what some other list remembers about it. Drawing
       only the groups named there loses the row silently -- indexOf still
       finds it and setValue still writes to it, and it is on no screen. */
    Gtk::Window *win = new Gtk::Window();
    PanelView *view = Gtk::manage(new PanelView);

    view->setPanel(panel);

    win->set_child(*view);
    win->set_default_size(500, 300);
    win->set_visible(true);

    pump(0.3);

    std::vector<Gtk::Scale *> scales;
    std::vector<Gtk::Entry *> entries;

    collectWidgets<Gtk::Scale>(view, scales);
    collectWidgets<Gtk::Entry>(view, entries);

    ok(scales.size() == 2,
       "a row whose group is not in groupOrder is drawn anyway (%zu sliders)",
       scales.size());

    /* One Entry and not three: a GTK4 SpinButton is not one, so the only
       plain box on this panel is the text row's. */
    ok(entries.size() == 1, "and the text row got a box (%zu)",
       entries.size());

    int edits = 0;

    view->signal_edited().connect(
        [&](const string &, const string &) { edits++; });

    view->setValue("b", 0.75);

    pump(0.2);

    ok(fabs(scales[1]->get_value() - 0.75) < 1e-4,
       "a value pushed into that row reaches its slider (%f)",
       scales[1]->get_value());

    /* A string row is set with the string. Spelling a double into it is what
       setValue would have had to do, and a note set is not a number. */
    view->setText("c", "d4 f4 a4");

    pump(0.2);

    Gtk::Entry *box = entries.empty() ? NULL : entries[0];

    ok(box != NULL && box->get_text() == "d4 f4 a4",
       "and a text row takes the words it is given (%s)",
       box ? box->get_text().c_str() : "(no box)");

    ok(edits == 0,
       "and none of that came back round as an edit (%d)", edits);

    win->set_visible(false);
    delete win;
}

/* The same panel drawn as knobs (PanelView::setKnobs): what each row makes of
 * its knob, how they are laid out, and that a value goes in and out as it does
 * in a list. */
void checkPanelViewKnobs (void)
{
    struct Want
    {
        const char *group, *label, *units;
        double lo, hi;
        int decimals;
        const char *shown, *unit;
        turnknob::Travel travel;
        double step;
    };
    using turnknob::Travel;
    static const Want wants[] = {
        { "Bark", "Bark", "", 0, 8, 4, "Bark", "", Travel::EVEN, 0 },
        { "Bark", "Bark Decay", "ms", 10, 1500, 0, "Decay", "ms",
          Travel::RATIO, 0 },
        { "Bark", "Rate (Hz)", "", 0, 20, 1, "Rate", "Hz", Travel::CUBED, 0 },
        { "Bark", "Slow (Hz)", "", 0, 5, 1, "Slow", "Hz", Travel::EVEN, 0 },
        { "Bark", "Hold", "s", 0, 2, 2, "Hold", "s", Travel::CUBED, 0 },
        { "Pitch", "Pitch 2", "", -24, 24, 0, "Pitch 2", "", Travel::EVEN, 1 },
        { "Pitch", "Bend (semitones)", "", 0, 12, 0, "Bend", "st",
          Travel::EVEN, 1 },
        { "Pitch", "Grain", "ms", 5, 60, 0, "Grain", "ms", Travel::EVEN, 1 },
        { "", "Drive", "", 0, 1, 4, "Drive", "", Travel::EVEN, 0 },
    };
    const size_t n = sizeof wants / sizeof *wants;
    thPanel panel;

    for (size_t i = 0; i < n; i++)
    {
        thPanelRow row;

        row.id = "k" + std::to_string(i);
        row.group = wants[i].group;
        row.label = wants[i].label;
        row.units = wants[i].units;
        row.lo = wants[i].lo;
        row.hi = wants[i].hi;
        row.decimals = wants[i].decimals;
        row.step = pow(10, -row.decimals);
        row.value = row.lo;
        row.home = row.hi;
        panel.rows.push_back(row);
    }

    /* Not in the order they are drawn in: a menu is before its group's
       knobs, and what is in no group is last. */
    thPanelRow menu;

    menu.kind = thPanelRow::CHOICE;
    menu.id = "wave";
    menu.label = "Wave";
    menu.group = "Bark";
    menu.choices = { { "sine", 0 }, { "saw", 1 } };
    panel.rows.push_back(menu);

    for (int i = 0; i < 9; i++)
    {
        thPanelRow bar;

        bar.id = "bar" + std::to_string(i);
        bar.label = std::to_string(i + 1) + "'";
        bar.group = "Drawbars";
        bar.hi = 8;
        bar.step = 1;
        panel.rows.push_back(bar);
    }

    Gtk::Window *win = new Gtk::Window();
    PanelView *view = Gtk::manage(new PanelView);
    std::vector<string> edits;

    view->signal_edited().connect([&] (const string &row, const string &text)
    {
        edits.push_back(row + "=" + text);
    });
    view->setKnobs(true);
    view->setPanel(panel);
    win->set_child(*view);
    win->set_default_size(480, 700);
    win->set_visible(true);
    pump(0.4);

    std::vector<TurnKnob *> all;
    std::vector<Gtk::Scale *> scales;
    std::vector<Gtk::DropDown *> menus;

    collectWidgets<TurnKnob>(view, all);
    collectWidgets<Gtk::Scale>(view, scales);
    collectWidgets<Gtk::DropDown>(view, menus);

    ok(all.size() == n + 9 && scales.empty() && menus.size() == 1,
       "as knobs, every slider is one and a menu stays a menu "
       "(%zu, %zu, %zu)", all.size(), scales.size(), menus.size());

    if (all.size() != n + 9 || menus.size() != 1)
        return;

    /* As drawn: Bark, Pitch, Drawbars, then the loose one. */
    std::vector<TurnKnob *> knobs(all.begin(), all.begin() + (n - 1));

    knobs.push_back(all.back());

    for (size_t i = 0; i < n; i++)
    {
        const turnknob::Control &d = knobs[i]->control();
        Gtk::Label *name =
            dynamic_cast<Gtk::Label *>(knobs[i]->get_first_child());
        const string shown = name ? name->get_text().raw() : "";

        ok(shown == wants[i].shown && d.unit == wants[i].unit &&
           d.travel == wants[i].travel && d.step == wants[i].step &&
           d.min == wants[i].lo && d.max == wants[i].hi &&
           d.home == wants[i].hi && d.decimals == wants[i].decimals,
           "%s in %s is %s, in %s, travel %d, step %g", wants[i].label,
           *wants[i].group ? wants[i].group : "no group", shown.c_str(),
           d.unit.c_str(), (int)d.travel, d.step);
    }

    /* Where a widget is in the panel. */
    const auto at = [view] (Gtk::Widget &w)
    {
        graphene_rect_t r;

        if (!gtk_widget_compute_bounds(w.gobj(), GTK_WIDGET(view->gobj()), &r))
            r = GRAPHENE_RECT_INIT(-1, -1, 0, 0);

        return r;
    };
    const auto astray = [&] (float cell)
    {
        int wrong = 0;

        for (size_t i = 0; i < all.size(); i++)
        {
            const graphene_rect_t r = at(*all[i]);
            const bool bar = i >= n - 1 && i < n + 8;
            const float x = r.origin.x - at(*all[0]).origin.x;

            wrong += r.size.width != (bar ? cell / 2 : cell) ||
                     fmodf(x + cell * 100, bar ? cell / 2 : cell) != 0 ||
                     r.origin.x + r.size.width > view->get_width();
        }

        return wrong;
    };

    const float one = at(*all[0]).size.width;

    ok(one >= 72 && astray(one) == 0,
       "they stand in columns, and drawbars are faders two to a column "
       "(%g wide, %d astray)", one, astray(one));
    ok(at(*all[0]).origin.y > at(*menus[0]).origin.y &&
       at(*all[1]).origin.y == at(*all[0]).origin.y,
       "a menu has a line above its group's knobs");

    win->set_default_size(240, 900);
    pump(0.4);
    ok(view->get_width() < 300 && astray(one) == 0,
       "narrow, they wrap and still do (%d wide, %d astray)",
       view->get_width(), astray(one));
    win->set_default_size(480, 700);
    pump(0.3);

    std::vector<Gtk::Expander *> groups;

    collectWidgets<Gtk::Expander>(view, groups);
    ok(groups.size() == 4 && groups[3]->get_label() == "General",
       "each group folds, the loose ones under General (%zu)", groups.size());

    if (groups.size() == 4)
    {
        const float beside = at(*groups[3]).origin.y;

        groups[1]->set_expanded(false);
        pump(0.3);

        int over = 0;

        for (size_t i = 0; i < groups.size(); i++)
            for (size_t j = i + 1; j < groups.size(); j++)
            {
                const graphene_rect_t a = at(*groups[i]), b = at(*groups[j]);

                over += graphene_rect_intersection(&a, &b, NULL);
            }
        ok(over == 0 && at(*groups[1]).size.width > 400 &&
           at(*groups[2]).origin.y > at(*groups[1]).origin.y,
           "a folded one has a line of its own, over no other "
           "(%d over, %g wide, was at %g)", over,
           at(*groups[1]).size.width, beside);
        groups[1]->set_expanded(true);
        pump(0.2);
    }

    /* Tab goes as they are drawn, and each is told from its like. Drawbars
       beside a lower group are the tallest in their line. */
    win->set_default_size(1100, 700);
    pump(0.4);

    ok(groups.at(0)->get_width() == 5 * one,
       "a menu over five knobs takes no more room than they do (%d)",
       groups.at(0)->get_width());

    std::vector<Gtk::Widget *> stops;

    all[0]->face().grab_focus();
    for (size_t i = 0; i < 60; i++)
    {
        Gtk::Widget *const now = win->get_focus();

        for (TurnKnob *k : all)
            if (&k->face() == now)
                stops.push_back(k);
        gtk_widget_child_focus(GTK_WIDGET(win->gobj()), GTK_DIR_TAB_FORWARD);
        if (win->get_focus() == &all[0]->face())
            break;
    }

    size_t same = 0;

    while (same < stops.size() && same < all.size() &&
           stops[same] == all[same])
        same++;
    ok(same == all.size() && stops.size() == all.size(),
       "Tab goes through them as they are drawn (%zu of %zu)", same,
       all.size());

    const auto named = [] (TurnKnob *k, const char *what)
    {
        char *const wrong = gtk_test_accessible_check_property(
            GTK_ACCESSIBLE(k->face().gobj()), GTK_ACCESSIBLE_PROPERTY_LABEL,
            what);
        const bool right = wrong == NULL;

        g_free(wrong);

        return right;
    };

    ok(named(all[1], "Bark Decay") && named(all[3], "Slow, Bark") &&
       named(all.back(), "Drive"),
       "a screen reader hears which group's it is");

    /* Large text, and a number that grows under the hand. */
    const Glib::RefPtr<Gtk::Settings> how = Gtk::Settings::get_default();
    const int dpi = how->property_gtk_xft_dpi();

    win->set_default_size(480, 700);
    for (double by : { 1.0, 1.06, 1.25, 1.5, 2.0 })
    {
        how->property_gtk_xft_dpi() = (int)((dpi > 0 ? dpi : 96 * 1024) * by);
        pump(0.3);

        int moved = 0;
        std::vector<graphene_rect_t> places;

        for (TurnKnob *k : all)
            places.push_back(at(*k));
        view->setValue("k0", 7.7777);
        view->setValue("k1", 1444);
        view->setValue("k6", 11);
        view->setValue("k8", 0.8888);
        pump(0.2);
        for (size_t i = 0; i < all.size(); i++)
        {
            const graphene_rect_t r = at(*all[i]);

            moved += !graphene_rect_equal(&r, &places[i]);
        }
        view->setValue("k0", 0);
        view->setValue("k1", 10);
        view->setValue("k6", 0);
        view->setValue("k8", 0);
        pump(0.2);

        ok(moved == 0 && astray(at(*all[0]).size.width) == 0 &&
               at(*all[0]).size.width >= one * by * 0.8,
           "text at %g: a longer number moves no knob (%d moved, %g wide)", by,
           moved, at(*all[0]).size.width);
    }
    how->property_gtk_xft_dpi() = dpi;
    pump(0.3);

    view->set_direction(Gtk::TextDirection::RTL);
    for (Gtk::Widget *w : std::vector<Gtk::Widget *>{
             all[0]->get_parent(), all[0]->get_parent()->get_parent(),
             groups.at(0)->get_parent() })
        w->set_direction(Gtk::TextDirection::RTL);
    pump(0.3);
    ok(at(*all[1]).origin.x < at(*all[0]).origin.x,
       "read from the right, they stand from the right");
    for (Gtk::Widget *w : std::vector<Gtk::Widget *>{
             view, all[0]->get_parent(), all[0]->get_parent()->get_parent(),
             groups.at(0)->get_parent() })
        w->set_direction(Gtk::TextDirection::LTR);

    const auto turned = [] (TurnKnob *k, double v)
    {
        GtkAccessibleRange *range = GTK_ACCESSIBLE_RANGE(k->face().gobj());

        GTK_ACCESSIBLE_RANGE_GET_IFACE(range)->set_current_value(range, v);
    };

    view->setValue("k0", 0.699999988);
    view->setValue("bar3", 5);
    ok(edits.empty() && knobs[0]->value() == 0.7 &&
       all[n - 1 + 3]->value() == 5,
       "a value pushed in moves its knob, as the row shows it, and is no edit "
       "(%g, %zu)", knobs[0]->value(), edits.size());

    turned(knobs[0], 0.3);
    turned(all[n - 1 + 8], 7);
    ok(edits == std::vector<string>({ "k0=0.3000", "bar8=7" }),
       "one turned is an edit of its row, spelled as a list spells it "
       "(%s)", edits.empty() ? "none" : edits[0].c_str());

    /* Half typed, and the panel is another's. */
    std::vector<Gtk::Entry *> boxes;
    std::vector<Gtk::Button *> numbers;

    edits.clear();
    collectWidgets<Gtk::Button>(knobs[0], numbers);
    collectWidgets<Gtk::Entry>(knobs[0], boxes);
    g_signal_emit_by_name(numbers.at(0)->gobj(), "clicked");
    pump(0.2);
    boxes.at(0)->set_text("6");
    ok(boxes.at(0)->get_mapped(), "a number pressed is a box to type in");
    view->setPanel(panel);
    pump(0.2);
    ok(edits.empty(),
       "what was being typed goes with its panel and not into the next "
       "(%zu)", edits.size());

    /* A name may be nothing but spaces. */
    thPanel blank;

    for (const char *group : { "Filter", " " })
        for (const char *label : { " ", "Attack" })
        {
            blank.rows.push_back(panel.rows.back());
            blank.rows.back().group = group;
            blank.rows.back().label = label;
            blank.rows.back().id = "blank" + std::to_string(blank.rows.size());
        }
    view->setPanel(blank);
    pump(0.2);
    all.clear();
    collectWidgets<TurnKnob>(view, all);
    ok(all.size() == 4 && named(all[0], "blank1") &&
           named(all[1], "Attack, Filter") && named(all[3], "Attack"),
       "one named with spaces is called by its id (%zu)", all.size());

    /* Whole numbers in no group are no drawbars. */
    thPanel loose;

    for (int i = 0; i < 5; i++)
    {
        loose.rows.push_back(panel.rows.back());
        loose.rows.back().group = "";
        loose.rows.back().id = "loose" + std::to_string(i);
    }
    view->setPanel(loose);
    pump(0.2);
    all.clear();
    collectWidgets<TurnKnob>(view, all);
    ok(all.size() == 5 && at(*all[0]).size.width == one,
       "whole numbers in no group are knobs (%zu)", all.size());

    view->setKnobs(false);
    view->setPanel(panel);
    pump(0.2);
    all.clear();
    collectWidgets<TurnKnob>(view, all);
    ok(all.empty(), "and the same view is a list again (%zu)", all.size());

    win->set_visible(false);
    delete win;
}

/* A key as `w' hears it, and whether it took it. */
bool pressKey (Gtk::Widget *w, guint key)
{
    GListModel *all = gtk_widget_observe_controllers(GTK_WIDGET(w->gobj()));
    gboolean taken = FALSE;

    for (guint i = 0; i < g_list_model_get_n_items(all) && !taken; i++)
    {
        GObject *c = G_OBJECT(g_list_model_get_item(all, i));

        if (GTK_IS_EVENT_CONTROLLER_KEY(c))
            g_signal_emit_by_name(c, "key-pressed", key, key, 0, &taken);
        g_object_unref(c);
    }
    g_object_unref(all);

    return taken;
}

/* Takes hold of `shape' at a point, for the rest of a drag by signals. */
GtkGesture *holdShape (EnvelopeView *shape, double x, double y)
{
    GListModel *all =
        gtk_widget_observe_controllers(GTK_WIDGET(shape->gobj()));
    GtkGesture *drag = NULL;

    for (guint i = 0; i < g_list_model_get_n_items(all); i++)
    {
        GObject *c = G_OBJECT(g_list_model_get_item(all, i));

        if (GTK_IS_GESTURE_DRAG(c))
            drag = GTK_GESTURE(c);
        g_object_unref(c);
    }
    g_object_unref(all);
    if (drag != NULL)
        g_signal_emit_by_name(drag, "drag-begin", x, y);

    return drag;
}

/* An envelope's shape over its bars. */
void checkEnvelope (void)
{
    Gtk::Window *win = new Gtk::Window();
    PanelView *view = Gtk::manage(new PanelView);
    std::set<string> edited;

    view->signal_edited().connect([&] (const string &row, const string &)
    {
        edited.insert(row);
    });
    view->setKnobs(true);
    win->set_child(*view);
    win->set_default_size(480, 400);
    win->set_visible(true);

    const auto panelOf = [] (const string &stages)
    {
        thPanel panel;

        for (char stage : stages)
        {
            thPanelRow row;

            row.id = row.label = row.stage = string(1, stage);
            row.group = "Envelope";
            row.decimals = 3;
            row.hi = 1;
            row.value = row.home = 0.5;
            panel.rows.push_back(row);
        }

        return panel;
    };

    for (const string stages : { "adsr", "ads", "ar", "ad", "adsfr", "dsr" })
    {
        view->setPanel(panelOf(stages));
        pump(0.3);

        std::vector<EnvelopeView *> shapes;
        std::vector<TurnKnob *> bars;

        collectWidgets<EnvelopeView>(view, shapes);
        collectWidgets<TurnKnob>(view, bars);
        ok(shapes.size() == 1 && bars.size() == stages.size(),
           "%s: a shape over a bar for each", stages.c_str());
        if (shapes.size() != 1 || bars.size() != stages.size())
            continue;

        EnvelopeView *const shape = shapes[0];
        const auto values = [&]
        {
            std::map<string, double> all;

            for (size_t i = 0; i < bars.size(); i++)
                all[string(1, stages[i])] = bars[i]->value();

            return all;
        };
        const auto handles = [&]
        {
            return EnvelopeView::outline(values(), shape->get_width(),
                                         shape->get_height()).handles;
        };
        const auto reset = [&]
        {
            for (char s : stages)
                view->setValue(string(1, s), 0.5);
            edited.clear();
        };
        const int cell = bars[0]->get_width() + bars[0]->get_margin_end();

        ok(shape->get_width() == cell * (stages.size() == 5 ? 5 : 4) - 4,
           "%s: as wide as its columns (%d, a cell is %d)", stages.c_str(),
           shape->get_width(), cell);

        /* What each handle turns, whichever way it is pulled: that and
           nothing else, until Escape. */
        string wrong;
        const double far = 20;

        for (const auto &h : handles())
            for (const auto &by : { std::pair<double, double>(far, 0),
                                    { -far, 0 }, { 0, far }, { 0, -far },
                                    { far, far }, { 3, 3 } })
                for (bool escaped : { false, true })
                {
                    const double dx = by.first, dy = by.second;
                    std::map<string, int> want;

                    reset();
                    if (fabs(dx) == far)
                        want[h.first] = dx > 0 ? 1 : -1;
                    if (h.first == "d" && fabs(dy) == far &&
                        stages.find('s') != string::npos)
                        want["s"] = dy > 0 ? -1 : 1;

                    GtkGesture *const drag =
                        holdShape(shape, h.second.x + 2, h.second.y - 2);

                    g_signal_emit_by_name(drag, "drag-update", dx / 2,
                                          dy / 2);
                    g_signal_emit_by_name(drag, "drag-update", dx, dy);

                    bool good = true;
                    std::set<string> turned;

                    for (const auto &v : values())
                    {
                        const int way = (v.second > 0.5) - (v.second < 0.5);

                        good = good && way == want[v.first];
                        if (way != 0)
                            turned.insert(v.first);
                    }
                    good = good && turned == edited;
                    if (!turned.empty())
                    {
                        /* The arrow keys are then for the one it is on. */
                        const string on = turned.count(h.first) ? h.first
                                                                : "s";

                        good = good &&
                               bars[stages.find(on)]->face().is_focus();
                    }

                    if (escaped)
                    {
                        bool taken = false;

                        for (TurnKnob *b : bars)
                            taken = taken || pressKey(b, GDK_KEY_Escape);
                        for (const auto &v : values())
                            good = good && v.second == 0.5;
                        good = good && taken;
                    }

                    const std::map<string, double> left = values();

                    g_signal_emit_by_name(drag, "drag-end", dx, dy);
                    good = good && left == values();
                    if (!good)
                        wrong += " " + h.first + "(" + std::to_string((int)dx)
                                 + "," + std::to_string((int)dy) + ")" +
                                 (escaped ? "esc" : "");
                }
        ok(wrong.empty(), "%s: a handle turns its own stage, and Escape puts "
           "all of it back:%s", stages.c_str(), wrong.c_str());

        /* Two in one place: the later, which alone can be pulled away. */
        for (const string two : { "ad", "fr" })
        {
            if (stages.find(two) == string::npos)
                continue;

            reset();
            view->setValue(two.substr(1), 0);
            view->setValue("s", two == "ad" ? 1 : 0);

            const auto h = handles()[two.substr(1)];
            GtkGesture *const drag = holdShape(shape, h.x, h.y);

            g_signal_emit_by_name(drag, "drag-update", far, 0.0);
            g_signal_emit_by_name(drag, "drag-end", far, 0.0);
            ok(values()[two.substr(1)] > 0 &&
                   values()[two.substr(0, 1)] == 0.5,
               "%s: of %s in one place, %c is the one taken",
               stages.c_str(), two.c_str(), two[1]);
        }

        /* Another stage set by the program in mid-drag is where it was set,
           and the one in the hand is not moved. */
        reset();
        {
            const auto h = *handles().rbegin();
            const string other = h.first == "r" ? stages.substr(0, 1) : "r";
            GtkGesture *const drag = holdShape(shape, h.second.x, h.second.y);

            g_signal_emit_by_name(drag, "drag-update", -far, 0.0);

            const double mine = values()[h.first];

            edited.clear();
            view->setValue(h.first, 0.9);
            if (stages.find(other) != string::npos)
                view->setValue(other, 0.25);
            g_signal_emit_by_name(drag, "drag-end", -far, 0.0);

            std::map<string, double> now = values();

            ok(mine < 0.5 && now[h.first] == mine &&
                   edited == std::set<string>({ h.first }) &&
                   (stages.find(other) == string::npos || now[other] == 0.25),
               "%s: the program sets the others meanwhile, and is told where "
               "the hand left its own (%g, %g)", stages.c_str(), mine,
               now[h.first]);
        }

        /* Nothing near, nothing held. */
        reset();
        {
            GtkGesture *const drag =
                holdShape(shape, shape->get_width() - 1, 0);

            g_signal_emit_by_name(drag, "drag-update", -far, far);
            g_signal_emit_by_name(drag, "drag-end", -far, far);
            ok(edited.empty(), "%s: a press far from a handle turns nothing",
               stages.c_str());
        }

        /* The panel is another's in mid-drag. */
        {
            const auto h = *handles().begin();
            GtkGesture *const drag = holdShape(shape, h.second.x, h.second.y);

            g_object_ref(drag);
            g_signal_emit_by_name(drag, "drag-update", far, 0.0);

            const bool held = !edited.empty();

            edited.clear();
            view->setPanel(panelOf(stages));
            g_signal_emit_by_name(drag, "drag-update", 2 * far, 0.0);
            g_signal_emit_by_name(drag, "drag-end", 2 * far, 0.0);
            g_object_unref(drag);
            pump(0.2);
            bars.clear();
            collectWidgets<TurnKnob>(view, bars);
            ok(held && edited.empty() && bars.at(0)->value() == 0.5,
               "%s: a drag ends with its panel", stages.c_str());
        }
    }

    /* A panel that scrolls under the hand, as to show the bar it is on. */
    {
        Gtk::ScrolledWindow *scroll = Gtk::manage(new Gtk::ScrolledWindow);

        g_object_ref(view->gobj());
        win->unset_child();
        scroll->set_child(*view);
        g_object_unref(view->gobj());
        win->set_child(*scroll);
        win->set_default_size(480, 110);
        view->setPanel(panelOf("adsr"));
        pump(0.4);

        std::vector<EnvelopeView *> shapes;
        std::vector<TurnKnob *> bars;

        collectWidgets<EnvelopeView>(view, shapes);
        collectWidgets<TurnKnob>(view, bars);

        const Glib::RefPtr<Gtk::Adjustment> up = scroll->get_vadjustment();
        const auto d = EnvelopeView::outline(
            { { "a", 0.5 }, { "d", 0.5 }, { "s", 0.5 }, { "r", 0.5 } },
            shapes.at(0)->get_width(), shapes.at(0)->get_height())
                .handles["d"];
        GtkGesture *const drag = holdShape(shapes.at(0), d.x, d.y);

        pump(0.5);

        const double by = up->get_value();

        g_signal_emit_by_name(drag, "drag-update", 20.0, by);
        ok(by > 10 && bars.at(1)->value() > 0.5 && bars.at(2)->value() == 0.5,
           "a panel that scrolls under a still hand turns nothing "
           "(%g px, %g)", by, bars.at(2)->value());
        g_signal_emit_by_name(drag, "drag-end", 20.0, by);
    }

    win->set_default_size(160, 600);
    view->setPanel(panelOf("adsr"));
    pump(0.4);

    std::vector<EnvelopeView *> shapes;
    std::vector<TurnKnob *> bars;

    collectWidgets<EnvelopeView>(view, shapes);
    collectWidgets<TurnKnob>(view, bars);
    ok(view->get_width() < 200 && shapes.size() == 1 && bars.size() == 4 &&
           shapes[0]->get_width() <= view->get_width() &&
           bars[3]->get_allocation().get_y() >
               bars[0]->get_allocation().get_y(),
       "narrow, the bars wrap and the shape shrinks (%d in %d)",
       shapes.empty() ? 0 : shapes[0]->get_width(), view->get_width());

    /* One that is no stage among them, and a list. */
    thPanel mixed = panelOf("adsr");

    mixed.rows[1].stage = "";
    for (bool knobs : { true, false })
    {
        view->setKnobs(knobs);
        view->setPanel(knobs ? mixed : panelOf("adsr"));
        pump(0.1);
        shapes.clear();
        collectWidgets<EnvelopeView>(view, shapes);
        ok(shapes.empty(), knobs ? "a group with more than stages is knobs"
                                 : "a list has no shape");
    }

    win->set_visible(false);
    delete win;
}

/* The parameter panel over a channel *effect's* chanargs.
 *
 * A channel has two chanarg maps, and one lookup reaches both: thSynth::
 * getChanArg reads `fx.delay' as the effect's. So the patch page draws the
 * second map with the same widget as the first, differing by the prefix its
 * lookups carry -- and the way that fails is silently, with a slider that
 * moves and changes nothing, because the name it looked up was the
 * instrument's and there is nothing there.
 *
 * What the panel says is scripts/panelcheck's business, and it says it with
 * no toolkit anywhere. What is left here is the half that needs a display:
 * that a thPanel becomes real widgets, and that dragging one of them reaches
 * the arg its row stands for.
 */
void checkEffectPanel (thSynth &synth, const string &pluginPath)
{
    const string fx =
        thUtil::findDataFile("fx/echo.dsp", "dsp", "THINK_DSP_PATH", DSP_PATH);

    if (fx.empty())
    {
        printf("      (fx/echo.dsp not found; skipping the effect panel)\n");
        return;
    }

    ok(synth.loadEffect(fx, 0) != NULL,
       "an effect loads onto the channel the editor was using");

    thArg *mix = synth.getChanArg(0, "fx.mix");

    ok(mix != NULL, "its parameters are reachable under `fx.'");

    if (mix == NULL)
        return;

    const float before = (*mix)[0];

    Gtk::Window *win = new Gtk::Window();
    ArgPanelView *table = Gtk::manage(new ArgPanelView);

    table->setChannel(0);
    table->setPrefix(TH_EFFECT_PREFIX);

    ok(table->rebuild(), "the effect's parameters make a panel");

    win->set_child(*table);
    win->set_default_size(500, 200);
    win->present();

    pump(0.2);

    std::vector<Gtk::Scale *> scales;

    collectScales(table, scales);

    /* One slider per row, in the panel's own order -- which is what lets the
       one belonging to `mix' be found without reaching into the widgets by
       name. */
    const int at = table->panel().indexOf("mix");

    ok(scales.size() == table->panel().rows.size(),
       "the panel drew a slider for each of its rows (%zu of %zu)",
       scales.size(), table->panel().rows.size());

    if (at >= 0 && scales.size() == table->panel().rows.size())
    {
        const double want = (before < 0.5) ? 0.8 : 0.2;

        scales[at]->set_value(want);

        pump(0.2);

        ok(fabs((double)(*mix)[0] - want) < 1e-6,
           "moving it moved the effect's parameter and not a name that is "
           "not there (%f -> %f, wanted %f)", (double)before,
           (double)(*mix)[0], want);
    }
    else
        ok(false, "the panel has a row for `mix' (%d)", at);

    /* The other direction: the arg moves behind the panel -- a MIDI
       controller, another window -- and the slider follows without that
       coming back round as an edit. */
    mix->setValue(0.35);

    pump(0.2);

    if (at >= 0 && (size_t)at < scales.size())
        ok(fabs(scales[at]->get_value() - 0.35) < 1e-4,
           "and the slider follows the arg when something else moves it "
           "(%f)", scales[at]->get_value());

    win->set_visible(false);
    delete win;
}

/* The panel over one node of a graph.
 *
 * What it says is scripts/panelcheck's business and is checked there with no
 * toolkit anywhere. What is left for here is the half that needs a display:
 * that a thPanel becomes real widgets, that a parameter the plugin writes is
 * drawn without one to type into, and that typing in the one that is offered
 * reports the edit the window is waiting for -- the box, the arg's name and
 * the number.
 *
 * The signal and no write, because there is nothing to write: a node's value
 * is a number in the .dsp, and splicing it is NodeEditor's.
 */
void checkNodePanel (thSynth &synth, const char *file)
{
    thSynthTree *tree = synth.parseTree(file);

    if (tree == NULL)
    {
        ok(false, "the patch parses for the node panel");
        return;
    }

    NodeGraph graph;

    if (!graph.build(tree))
    {
        ok(false, "it builds a graph");

        delete tree;

        return;
    }

    /* The first node with something a person could type into, which is the
       same question the page asks before it draws a panel at all. */
    int box = -1;

    for (size_t i = 0; i < graph.boxes().size() && box < 0; i++)
        if (!graph.boxes()[i].isControl &&
            NodePanel::settable(&graph, (int)i))
            box = (int)i;

    ok(box >= 0, "the patch has a node with a value to set");

    if (box < 0)
    {
        delete tree;

        return;
    }

    Gtk::Window *win = new Gtk::Window();
    NodeParamsView *panel = Gtk::manage(new NodeParamsView);

    int gotBox = -1;
    string gotArg;
    double gotValue = 0;
    int edits = 0;

    panel->signal_param_edited().connect(
        [&] (int b, string arg, double v)
        {
            gotBox = b;
            gotArg = arg;
            gotValue = v;
            edits++;
        });

    panel->setBox(&graph, box);

    win->set_child(*panel);
    win->set_default_size(420, 400);
    win->present();

    pump(0.2);

    /* A spin button per offered number and none for the rest. Every shipped
       graph has more parameters shown than offered -- outputs, wires,
       controls -- so this is not the trivial case. */
    std::vector<Gtk::SpinButton *> spins;

    collectWidgets<Gtk::SpinButton>(panel, spins);

    size_t offered = 0;

    for (size_t i = 0; i < panel->panel().rows.size(); i++)
        if (panel->panel().rows[i].editable &&
            panel->panel().rows[i].kind != thPanelRow::TEXT)
            offered++;

    ok(offered > 0 && offered < panel->panel().rows.size(),
       "the panel offers %zu of %zu rows, and shows the rest",
       offered, panel->panel().rows.size());

    ok(spins.size() == offered,
       "a box to type in for each offered row (%zu of %zu)",
       spins.size(), offered);

    /* Building the panel must not report an edit. The other way round, a
       patch was modified by the act of looking at it. */
    ok(edits == 0, "drawing it reported no edit (%d)", edits);

    if (!spins.empty())
    {
        const double want = spins[0]->get_value() + 1.0;

        spins[0]->set_value(want);

        /* Committed on Enter or on focus leaving, not on every increment:
           a spin button moves once per arrow click and each of those would
           otherwise be a separate splice into the file. */
        win->set_focus(*win);

        pump(0.2);

        ok(edits == 1 && gotBox == box && !gotArg.empty() &&
           fabs(gotValue - want) < 1e-6,
           "typing in one reports the box, the arg and the number "
           "(%d edits, box %d, `%s' = %f, wanted %f)",
           edits, gotBox, gotArg.c_str(), gotValue, want);

        /* And typing it back to what the file holds is reported too.
         *
           A node's value is not written when it is typed: the window keeps
           it as a pending edit until Save, so the panel goes on showing the
           file's number and typing that number back is how a person takes
           the edit back. Dropped as an echo -- which is the right answer for
           a channel's arg, where the write has already happened -- the
           window keeps the edit, stays modified, and saves a number the
           panel is not showing. */
        const double back = want - 1.0;

        spins[0]->set_value(back);
        win->set_focus(*win);

        pump(0.2);

        ok(edits == 2 && fabs(gotValue - back) < 1e-6,
           "and typing it back to what the file holds is reported as well, "
           "so the window can forget the edit (%d edits, %f)",
           edits, gotValue);
    }

    win->set_visible(false);
    delete win;

    delete tree;
}

/* A position saved in the file is where the box is drawn: on opening, and
   after a probe is armed, which lays its panel out above its node. A panel
   that would go off the top of the canvas moves its node down instead. */
void checkLayoutRestored (thSynth &synth, const char *file)
{
    const string copy = thUtil::tempFile("editorcheck-layout-");

    std::filesystem::copy_file(file, copy,
        std::filesystem::copy_options::overwrite_existing);

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->present();

    pump(0.2);

    ok(ed->open(copy), "an editor opens a copy of %s", file);

    /* A node with an output. */
    int box = -1;
    string out;

    for (size_t b = 0; b < ed->graph().boxes().size() && box < 0; b++)
    {
        const NodeGraph::Box &x = ed->graph().boxes()[b];

        if (x.attachedTo >= 0 || x.isControl || x.isExpr || x.isIoSource ||
            x.isIoSink)
            continue;

        for (const NodeGraph::Port &p : x.ports)
            if (!p.isInput)
            {
                box = (int)b;
                out = p.name;
                break;
            }
    }

    ok(box >= 0 && !ed->visuals_.empty(),
       "%s has a node with an output, and there is a visual to watch it with",
       file);

    if (box >= 0 && !ed->visuals_.empty())
    {
        const string visual = ed->visuals_.begin()->first;
        const string name = ed->graph().boxes()[box].name;
        const string key = NodeLayout::keyFor(ed->graph(), box);
        const double x = ed->graph().boxes()[box].x + 300;
        const double y = ed->graph().boxes()[box].y + 200;

        const auto placeAt = [&] (double px, double py)
        {
            std::filesystem::copy_file(file, copy,
                std::filesystem::copy_options::overwrite_existing);

            ofstream o(copy.c_str(), std::ios::binary | std::ios::app);

            o << "# @layout " << key << " " << (long)px << " " << (long)py
              << "\n";
        };

        const auto where = [&] ()
        {
            const int b = ed->graph().boxByName(name);

            return b < 0 ? make_pair(-1.0, -1.0)
                         : make_pair(ed->graph().boxes()[b].x,
                                     ed->graph().boxes()[b].y);
        };

        /* The top of the panel on `name', or 1e9 if it has none. */
        const auto panelTop = [&] ()
        {
            for (const NodeGraph::Box &p : ed->graph().boxes())
                if (p.isProbe && p.name == name)
                    return p.y;

            return 1e9;
        };

        placeAt(x, y);

        ok(ed->open(copy) && where() == make_pair(x, y),
           "a box opens where the file's layout puts it (%s at %g,%g, not "
           "%g,%g)", name.c_str(), where().first, where().second, x, y);

        ok(ed->armProbe(name, out, visual) && where() == make_pair(x, y) &&
           panelTop() < y,
           "and stays there when a probe is armed on it, the panel above it "
           "(%s at %g,%g)", name.c_str(), where().first, where().second);

        ed->disarmAllProbes();
        placeAt(x, 0);

        const bool armed = ed->open(copy) && ed->armProbe(name, out, visual);

        ok(armed && panelTop() >= 0 && where().second > 0,
           "a probe on a box the file puts at the top keeps its panel on the "
           "canvas, the box moving down under it (panel at %g, box at %g)",
           panelTop(), where().second);
    }

    w->set_visible(false);
    delete w;

    std::filesystem::remove(copy);
}

/* What Save writes for edits made through the editor, across the corpus,
 * held against the same edits applied with NodeEdit's own splices in the
 * order Save has always applied them: wires, then controls, then values, then
 * the layout block. The edits are on different args, so their order changes
 * no byte, and anything the editor does to the file in between -- a working
 * copy, a buffer, a reparse -- has to come out the same.
 *
 * Two runs a file: a wire cut, a control's slider and a value set and a box
 * dragged; then, over what that saved -- so over a layout block already
 * there -- a value set, a box dragged and a node added, which has to keep
 * both. Where the boxes end up is read back out of the saved file, not out
 * of the editor. */
void checkSaveCorpus (thSynth &synth, const string &pluginPath)
{
    const char *dsps = getenv("THINK_DSP_PATH");
    std::error_code ec;

    if (dsps == NULL || !std::filesystem::is_directory(dsps, ec))
    {
        ok(false, "THINK_DSP_PATH names the corpus");
        return;
    }

    vector<string> files;

    for (const auto &e : std::filesystem::recursive_directory_iterator(dsps))
        if (e.path().extension() == ".dsp")
            files.push_back(e.path().string());

    std::sort(files.begin(), files.end());

    NodeCatalog catalog;
    NodeCatalog::Entry simple;

    catalog.scan(pluginPath);
    catalog.describe("osc::simple", synth.getPluginManager(), simple);

    vector<pair<string, double> > defaults;

    for (const NodeCatalog::Default &d : simple.defaults)
        defaults.push_back(make_pair(d.name, d.value));

    const string copy = thUtil::tempFile("editorcheck-corpus-");

    const auto read = [] (const string &path)
    {
        ifstream in(path.c_str(), std::ios::binary);

        return string((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
    };

    /* Where a box's position is written: the same rounding as the file. */
    const auto at = [] (const NodeGraph::Box &b)
    {
        return make_pair((double)(long)(b.x + 0.5), (double)(long)(b.y + 0.5));
    };

    int compared = 0, mismatched = 0;
    int cuts = 0, sliders = 0, values = 0, drags = 0, adds = 0;

    for (const string &file : files)
    {
        /* One editor a file, so nothing one file armed reaches the next. */
        TestEditor *ed = Gtk::manage(new TestEditor(&synth));
        Gtk::Window *w = new Gtk::Window();

        w->set_child(*ed);
        w->set_default_size(1000, 600);
        w->present();

        pump(0.05);

        std::vector<NodeCanvasWidget *> canvases;

        collectWidgets(ed, canvases);

        NodeCanvas *canvas = canvases.empty() ? NULL : canvases[0];
        string input = read(file);

        /* The presses below are in the graph's own coordinates. */
        ok(canvas != NULL && canvas->zoom() == 1.0,
           "%s opens on a canvas at 1:1", file.c_str());

        for (int run = 0; run < 2 && canvas != NULL; run++)
        {
            {
                ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

                out << input;
            }

            if (!ed->open(copy))
            {
                ok(false, "the editor opens %s (run %d)", file.c_str(), run);
                break;
            }

            const NodeGraph &g = ed->graph();
            string want = input, why;
            pair<string, string> cut;

            /* What the oracle applies, in the order Save once applied them:
               wires, controls, values. The gestures go in the opposite order
               -- the drag first, the wire last -- and the editor writes each
               as it is made, so the bytes cannot depend on the order. */
            vector<pair<int, std::function<void (string &)> > > splices;
            int cutEdge = -1;

            if (run == 0)
                for (size_t e = 0; e < g.edges().size() && cutEdge < 0; e++)
                {
                    const NodeGraph::Edge &x = g.edges()[e];
                    const NodeGraph::Box &to = g.boxes()[x.toBox];
                    const string arg = to.ports[x.toPort].name;
                    string t = want;

                    if (to.isExpr || g.boxes()[x.fromBox].isExpr ||
                        NodeEdit::Text::disconnect(t, to.name, arg, 0, why) !=
                            NodeEdit::OK || t == want)
                        continue;

                    cutEdge = (int)e;
                    cut = make_pair(to.name, arg);
                    splices.push_back(make_pair(0, [=] (string &text)
                        { string w; NodeEdit::Text::disconnect(text, cut.first,
                                                               cut.second, 0,
                                                               w); }));
                }

            /* A box dragged by its title. */
            string dragged;
            pair<double, double> draggedTo;

            for (size_t b = 0; b < g.boxes().size(); b++)
            {
                const NodeGraph::Box &x = g.boxes()[b];

                if (x.attachedTo >= 0 || x.isProbe || x.isControl)
                    continue;

                const double px = x.x + 6, py = x.y + 6;
                const pair<double, double> from = at(x);

                canvas->onPressed(1, px, py);
                canvas->onMotion(px + 23, py + 11);
                canvas->onReleased(1, px + 23, py + 11);

                if (at(g.boxes()[b]) == make_pair(from.first + 23,
                                                  from.second + 11))
                {
                    dragged = NodeLayout::keyFor(g, (int)b);
                    draggedTo = at(g.boxes()[b]);
                    drags++;
                }
                else
                    ok(false, "%s (run %d): %s moves when dragged by its "
                       "title", file.c_str(), run, x.name.c_str());

                break;
            }

            /* A plain value on a node, other than the arg a wire is cut
               from, that the writer will set to 0.25. */
            [&] ()
            {
                for (size_t b = 0; b < g.boxes().size(); b++)
                {
                    const NodeGraph::Box &x = g.boxes()[b];

                    if (x.isIoSource || x.isIoSink || x.isControl ||
                        x.isExpr || x.isProbe)
                        continue;

                    for (const NodeGraph::Param &p : x.params)
                    {
                        string t = want;

                        if (p.kind != NodeGraph::Param::VALUE ||
                            !p.hasValue || p.isOutput || p.isExpr ||
                            p.value == 0.25f ||
                            make_pair(x.name, p.name) == cut ||
                            NodeEdit::Text::setValue(t, x.name, p.name, 0.25,
                                                     why) != NodeEdit::OK ||
                            t == want)
                            continue;

                        const string node = x.name, arg = p.name;

                        ed->onParamEdited((int)b, arg, 0.25);
                        splices.push_back(make_pair(2, [=] (string &text)
                            { string w; NodeEdit::Text::setValue(text, node,
                                                                 arg, 0.25,
                                                                 w); }));
                        values++;
                        return;
                    }
                }
            }();

            /* A press on a slider's track and a release, as a hand would --
               well away from the handle, so that a slider that snaps to whole
               values still lands on another one. The value is whatever the
               slider took. */
            if (run == 0)
                for (size_t b = 0; b < g.boxes().size(); b++)
                {
                    double x0, x1, y, hx;

                    if (!g.boxes()[b].isControl ||
                        !g.sliderGeometry((int)b, x0, x1, y, hx))
                        continue;

                    const float was = g.boxes()[b].ctlValue;
                    const double px = x0 + (x1 - x0) *
                                      (hx < (x0 + x1) / 2 ? 0.875 : 0.125);

                    canvas->onPressed(1, px, y);
                    canvas->onReleased(1, px, y);

                    const string ctl = g.boxes()[b].ctlArg;
                    const double v = g.boxes()[b].ctlValue;

                    if (g.boxes()[b].ctlValue == was)
                        ok(false, "%s: @%s's slider moves when pressed",
                           file.c_str(), ctl.c_str());
                    else
                    {
                        splices.push_back(make_pair(1, [=] (string &text)
                            { string w; NodeEdit::Text::setChanArg(text, ctl,
                                                                   v, w); }));
                        sliders++;
                    }

                    break;
                }

            if (cutEdge >= 0)
            {
                ed->onDisconnect(cutEdge);
                cuts++;
            }

            std::stable_sort(splices.begin(), splices.end(),
                             [] (const auto &a, const auto &b)
                             { return a.first < b.first; });

            for (const auto &sp : splices)
                sp.second(want);

            NodeLayout::PosMap before;
            string added;

            if (run == 1)
            {
                for (size_t b = 0; b < g.boxes().size(); b++)
                    if (g.boxes()[b].attachedTo < 0)
                        before[NodeLayout::keyFor(g, (int)b)] =
                            at(g.boxes()[b]);

                std::set<string> names;

                for (const NodeGraph::Box &x : g.boxes())
                    names.insert(x.name);

                ed->onPaletteAdd("osc::simple");

                for (const NodeGraph::Box &x : ed->graph().boxes())
                    if (!names.count(x.name))
                        added = x.name;

                if (added.empty() ||
                    NodeEdit::Text::addNode(want, added, "osc::simple",
                                            defaults, why) != NodeEdit::OK)
                    ok(false, "%s: a node is added from the palette (%s)",
                       file.c_str(), why.c_str());
                else
                    adds++;
            }

            NodeLayout::Text::write(want, ed->graph());

            ed->onSave();

            const string got = read(copy);

            compared++;

            if (got != want)
            {
                mismatched++;
                ok(false, "Save of %s (run %d) wrote what the same edits make "
                   "through NodeEdit", file.c_str(), run);
            }

            NodeLayout::PosMap saved;

            NodeLayout::Text::read(got, saved);

            if (!dragged.empty() &&
                (!saved.count(dragged) || saved[dragged] != draggedTo))
                ok(false, "%s (run %d): %s is saved where it was dragged "
                   "(%g,%g, not %g,%g)", file.c_str(), run, dragged.c_str(),
                   saved.count(dragged) ? saved[dragged].first : -1.0,
                   saved.count(dragged) ? saved[dragged].second : -1.0,
                   draggedTo.first, draggedTo.second);

            for (const auto &k : before)
                if (!saved.count(k.first) || saved[k.first] != k.second)
                {
                    ok(false, "%s: %s is where it was before a node was "
                       "added", file.c_str(), k.first.c_str());
                    break;
                }

            input = got;
        }

        w->set_visible(false);
        delete w;
    }

    ok(compared == 2 * (int)files.size() && mismatched == 0,
       "Save writes what NodeEdit's own splices make, in %d runs over %d "
       "files (%d differed)", compared, (int)files.size(), mismatched);
    ok(cuts > 0 && sliders > 0 && values > 0 && drags > 0 && adds > 0,
       "...having cut %d wires, moved %d sliders, set %d values, dragged %d "
       "boxes and added %d nodes", cuts, sliders, values, drags, adds);

    std::filesystem::remove(copy);
}

/* The editor holds the patch in memory and writes only the file it saves to,
   so it works with no temporary directory to write in: opening, editing,
   adding a node and saving. */
void checkNoScratchFile (thSynth &synth, const char *file)
{
    const string copy = thUtil::tempFile("editorcheck-scratch-");

    std::filesystem::copy_file(file, copy,
        std::filesystem::copy_options::overwrite_existing);

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->present();

    pump(0.2);

    /* TMPDIR on POSIX, TMP and TEMP on Windows: none of them anywhere. */
    const char *vars[] = { "TMPDIR", "TMP", "TEMP" };
    std::vector<std::pair<bool, string> > was;

    for (const char *v : vars)
    {
        bool set = false;
        const string value = Glib::getenv(v, set);

        was.push_back(std::make_pair(set, value));
        Glib::setenv(v, "/nonexistent/editorcheck");
    }

    const bool opened = ed->open(copy);
    size_t boxes = 0;

    if (opened)
    {
        boxes = ed->graph().boxes().size();
        ed->onPaletteAdd("osc::simple");
        ed->onSave();
    }

    for (size_t i = 0; i < was.size(); i++)
        if (was[i].first)
            Glib::setenv(vars[i], was[i].second);
        else
            Glib::unsetenv(vars[i]);

    TestEditor *again = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w2 = new Gtk::Window();

    w2->set_child(*again);

    ok(opened && again->open(copy) &&
       again->graph().boxes().size() == boxes + 1,
       "with no temporary directory, a graph opens, takes a node and saves "
       "it (%d boxes, then %d)", (int)boxes,
       (int)again->graph().boxes().size());

    delete w;
    delete w2;

    std::filesystem::remove(copy);
}

/* Unsaved means the text differs from the file: a box dragged away and back,
   or a probe armed and disarmed, on a file whose layout block already says
   where everything is, leaves nothing to save. */
void checkLayoutUndone (thSynth &synth, const char *file)
{
    const string copy = thUtil::tempFile("editorcheck-undone-");

    std::filesystem::copy_file(file, copy,
        std::filesystem::copy_options::overwrite_existing);

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(1000, 600);
    w->present();

    pump(0.2);

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    const bool opened = ed->open(copy) && !canvases.empty() &&
                        !ed->visuals_.empty();

    ok(opened, "an editor opens a copy of %s", file);

    /* A node with an output and room above it for a panel: one at the top of
       the canvas moves down for its panel, and stays moved. */
    int box = -1;
    string out;

    for (size_t b = 0; opened && b < ed->graph().boxes().size() && box < 0;
         b++)
    {
        const NodeGraph::Box &x = ed->graph().boxes()[b];

        if (x.attachedTo >= 0 || x.isControl || x.isExpr || x.isIoSource ||
            x.isIoSink || x.y < 200)
            continue;

        for (const NodeGraph::Port &p : x.ports)
            if (!p.isInput)
            {
                box = (int)b;
                out = p.name;
                break;
            }
    }

    ok(!opened || box >= 0, "%s has a node with an output and room above it",
       file);

    if (box >= 0)
    {
        /* Saved once, so the file's layout block holds every box. */
        ed->onBoxMoved(0);
        ed->onSave();

        /* Copies: arming a probe adds a box, and moves the rest. */
        const string name = ed->graph().boxes()[box].name;
        const double px = ed->graph().boxes()[box].x + 6;
        const double py = ed->graph().boxes()[box].y + 6;
        const bool clean = !ed->dirty();

        canvases[0]->onPressed(1, px, py);
        canvases[0]->onMotion(px + 40, py + 20);
        canvases[0]->onReleased(1, px + 40, py + 20);

        const bool moved = ed->dirty();

        canvases[0]->onPressed(1, px + 40, py + 20);
        canvases[0]->onMotion(px, py);
        canvases[0]->onReleased(1, px, py);

        ok(clean && moved && !ed->dirty(),
           "a box dragged away is unsaved and dragged back is not (%d %d %d)",
           clean, moved, ed->dirty());

        const bool armed = ed->armProbe(name, out,
                                        ed->visuals_.begin()->first) &&
                           ed->dirty();

        for (size_t i = 0; i < ed->probes_.size(); i++)
            if (ed->probes_[i].node == name && ed->probes_[i].arg == out)
                ed->disarmProbe(i);

        ok(armed && !ed->dirty(),
           "a probe armed is unsaved and disarmed again is not");
    }

    w->set_visible(false);
    delete w;

    std::filesystem::remove(copy);
}

/* A control's slider goes into the text when it is let go. One the file
   spells as arithmetic cannot be written, and goes back to what the text
   says rather than waiting to fail at Save; one moved and put back leaves
   nothing to save. */
void checkControlCommit (thSynth &synth)
{
    const string copy = thUtil::tempFile("editorcheck-control-");

    {
        ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

        out << "name \"Ctl\";\n"
               "@lvl = 0.25 + 0.25;\n"
               "@lvl.widget = 1;\n"
               "@lvl.min = 0;\n"
               "@lvl.max = 1;\n"
               "@cut = 0.50;\n"
               "@cut.widget = 1;\n"
               "@cut.min = 0;\n"
               "@cut.max = 1;\n"
               "node ionode { channels = 1; out0 = osc->out; "
               "play = env->play; };\n"
               "node osc osc::simple { freq = ionode->note; amp = @lvl; "
               "mul = @cut; };\n"
               "node env env::adsr { trigger = ionode->trigger; };\n"
               "io ionode;\n";
    }

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(1000, 600);
    w->present();

    pump(0.2);

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    const bool opened = ed->open(copy) && !canvases.empty();

    ok(opened, "an editor opens a graph with two controls");

    const auto control = [&] (const string &name)
    {
        for (size_t b = 0; opened && b < ed->graph().boxes().size(); b++)
            if (ed->graph().boxes()[b].isControl &&
                ed->graph().boxes()[b].ctlArg == name)
                return (int)b;

        return -1;
    };

    const int lvl = control("lvl");
    const int cut = control("cut");
    double x0, x1, y, hx;

    if (lvl >= 0 && ed->graph().sliderGeometry(lvl, x0, x1, y, hx))
    {
        const float was = ed->graph().boxes()[lvl].ctlValue;
        const double px = x0 + (x1 - x0) * (hx < (x0 + x1) / 2 ? 0.875 : 0.125);

        canvases[0]->onPressed(1, px, y);
        canvases[0]->onReleased(1, px, y);

        ok(ed->graph().boxes()[lvl].ctlValue == was && !ed->dirty(),
           "a slider the file spells as arithmetic goes back when let go "
           "(%g, not %g), with nothing to save",
           ed->graph().boxes()[lvl].ctlValue, was);
    }
    else
        ok(false, "@lvl has a slider");

    if (cut >= 0)
    {
        const double was = ed->graph().boxes()[cut].ctlValue;

        ed->onControlChanged(cut, 0.75, true);

        const bool moved = ed->dirty();

        ed->onControlChanged(cut, was, true);

        ok(moved && !ed->dirty(),
           "a slider moved is unsaved and put back is not, the file's "
           "`0.50' spelled as it was");
    }
    else
        ok(false, "@cut is a box");

    delete w;

    std::filesystem::remove(copy);
}

/* A wire goes into the text when it is made, in the order things were done:
   a value set and then wired over saves as the wire, where it used to fail at
   Save. And cutting the wire out of an expression takes the expression off
   the canvas there and then. */
void checkWireCommit (thSynth &synth)
{
    const string copy = thUtil::tempFile("editorcheck-wire-");

    {
        ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

        out << "name \"Wire\";\n"
               "node ionode { channels = 1; out0 = mix->out; "
               "play = env->play; };\n"
               "node lfo osc::simple { freq = 2; };\n"
               "node osc osc::simple { freq = ionode->note; amp = 1; };\n"
               "node env env::adsr { trigger = ionode->trigger; };\n"
               "node mix mixer::mul { in0 = osc->out; "
               "in1 = env->out * ionode->velocity; };\n"
               "io ionode;\n";
    }

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->present();

    pump(0.2);

    ok(ed->open(copy), "an editor opens a graph with a wire to make");

    const auto port = [&] (const string &box, const string &name, bool in,
                           int &b, int &p)
    {
        b = ed->graph().boxByName(box);
        p = -1;

        if (b >= 0)
            for (size_t k = 0; k < ed->graph().boxes()[b].ports.size(); k++)
                if (ed->graph().boxes()[b].ports[k].name == name &&
                    ed->graph().boxes()[b].ports[k].isInput == in)
                    p = (int)k;

        return b >= 0 && p >= 0;
    };

    int lfo, lfoOut, osc, oscAmp;

    if (port("lfo", "out", false, lfo, lfoOut) &&
        port("osc", "amp", true, osc, oscAmp))
    {
        /* The file says nowhere where its boxes go, and the wire moves lfo
           a column -- but none of them moves on the canvas. */
        NodeLayout::PosMap before;

        for (size_t b = 0; b < ed->graph().boxes().size(); b++)
            if (ed->graph().boxes()[b].attachedTo < 0)
                before[NodeLayout::keyFor(ed->graph(), (int)b)] =
                    make_pair(ed->graph().boxes()[b].x,
                              ed->graph().boxes()[b].y);

        ed->onParamEdited(osc, "amp", 0.5);
        ed->onConnect(lfo, lfoOut, osc, oscAmp);

        string moved;

        for (size_t b = 0; b < ed->graph().boxes().size(); b++)
        {
            const string key = NodeLayout::keyFor(ed->graph(), (int)b);

            if (before.count(key) &&
                before[key] != make_pair(ed->graph().boxes()[b].x,
                                         ed->graph().boxes()[b].y))
                moved += " " + key;
        }

        ok(moved.empty(), "wiring moves no box on the canvas (moved:%s)",
           moved.c_str());

        ed->onSave();

        string saved;

        {
            ifstream in(copy.c_str(), std::ios::binary);

            saved.assign((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
        }

        ok(!ed->dirty() && saved.find("amp = lfo->out") != string::npos,
           "a value set and then wired over saves as the wire");
    }
    else
        ok(false, "lfo has an output and osc an amp input");

    int expr = -1;

    for (size_t b = 0; b < ed->graph().boxes().size(); b++)
        if (ed->graph().boxes()[b].isExpr)
            expr = (int)b;

    int cut = -1;

    for (size_t e = 0; expr >= 0 && e < ed->graph().edges().size(); e++)
        if (ed->graph().edges()[e].fromBox == expr)
            cut = (int)e;

    ok(cut >= 0, "the graph has an expression with a wire out of it");

    if (cut >= 0)
    {
        ed->onDisconnect(cut);

        bool gone = true;

        for (const NodeGraph::Box &b : ed->graph().boxes())
            if (b.isExpr)
                gone = false;

        ok(gone, "cutting the wire out of an expression takes it off the "
           "canvas at once");
    }

    delete w;

    std::filesystem::remove(copy);
}

/* A value typed into the panel goes into the text as it is typed, and the
   graph says it at once. One the writer cannot spell is refused there and
   then, and one typed back to what the file says leaves the file's spelling. */
void checkValueCommit (thSynth &synth)
{
    const string copy = thUtil::tempFile("editorcheck-value-");

    {
        ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

        out << "name \"Value\";\n"
               "node ionode { channels = 1; out0 = osc->out; "
               "play = env->play; };\n"
               "node osc osc::simple { freq = ionode->note; amp = 1.0; };\n"
               "node env env::adsr { trigger = ionode->trigger; };\n"
               "io ionode;\n";
    }

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->present();

    pump(0.2);

    ok(ed->open(copy), "an editor opens a graph with a value to set");

    const int osc = ed->graph().boxByName("osc");

    const auto amp = [&] ()
    {
        for (const NodeGraph::Param &p : ed->graph().boxes()[osc].params)
            if (p.name == "amp")
                return (double)p.value;

        return -1.0;
    };

    if (osc >= 0)
    {
        ed->onParamEdited(osc, "amp", 0.5);

        ok(ed->dirty() && amp() == 0.5,
           "a value typed in is unsaved, and the graph says it (%g)", amp());

        const string before = ed->text();

        ed->onParamEdited(osc, "amp", 1e31);

        ok(amp() == 0.5 && ed->text() == before,
           "a value the writer cannot spell is refused, the text and the "
           "graph as they were (%g)", amp());

        ed->onParamEdited(osc, "amp", 1);

        ok(!ed->dirty(), "a value typed back leaves nothing to save, the "
           "file's `1.0' spelled as it was");
    }
    else
        ok(false, "osc is a box");

    /* One element of an array is the block that makes them all. */
    {
        ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

        out << "name \"Array\";\n"
               "node ionode { channels = 2; out[] = tone[]->out; "
               "play = env->play; };\n"
               "node tone[2] osc::simple { freq = ionode->note; amp = 1; };\n"
               "node env env::adsr { trigger = ionode->trigger; };\n"
               "io ionode;\n";
    }

    const auto ampOf = [&] (const string &name)
    {
        const int b = ed->graph().boxByName(name);

        if (b >= 0)
            for (const NodeGraph::Param &p : ed->graph().boxes()[b].params)
                if (p.name == "amp")
                    return (double)p.value;

        return -1.0;
    };

    const int one = ed->open(copy) ? ed->graph().boxByName("tone[1]") : -1;

    ok(one >= 0, "an editor opens a graph with an array of two");

    if (one >= 0)
    {
        ed->onParamEdited(one, "amp", 0.5);

        ok(ampOf("tone[0]") == 0.5 && ampOf("tone[1]") == 0.5,
           "a value set on one element of an array is every element's "
           "(%g, %g)", ampOf("tone[0]"), ampOf("tone[1]"));
    }

    delete w;

    std::filesystem::remove(copy);
}

/* A structural edit whose result will not parse leaves the text as it was:
   the canvas still shows the old graph, and Save would otherwise write a file
   that does not load. A node from a plugin that will not load -- one the
   palette lists from the directory -- is such an edit. */
void checkFailedReparse (thSynth &synth, const char *file)
{
    const string copy = thUtil::tempFile("editorcheck-reparse-");

    std::filesystem::copy_file(file, copy,
        std::filesystem::copy_options::overwrite_existing);

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->present();

    pump(0.2);

    ok(ed->open(copy), "an editor opens a copy of %s", file);

    const string before = ed->text();

    ed->onPaletteAdd("osc::notaplugin");

    ok(ed->text() == before && !ed->dirty(),
       "a node whose plugin will not load leaves the text as it was");

    delete w;

    std::filesystem::remove(copy);
}

/* What a graph says: its boxes and wires, and every number it shows. Positions
   and probe panels left out -- the one is where things are drawn and the
   other is not in the patch. */
struct GraphSays {
    std::multiset<string> shape;
    std::map<string, double> numbers;
};

GraphSays graphSays (const NodeGraph &g)
{
    GraphSays out;

    for (const NodeGraph::Box &b : g.boxes())
    {
        if (b.isProbe)
            continue;

        out.shape.insert("box " + b.name + (b.isIoSource ? "#in" : "") +
                         (b.isIoSink ? "#out" : "") +
                         (b.isControl ? " control" : "") +
                         (b.isExpr ? " expr" : ""));

        if (b.isControl)
            out.numbers[b.name] = b.ctlValue;

        /* A control's readers show its value too, and a slider has to keep
           them up to date. */
        for (const NodeGraph::Param &p : b.params)
            if (p.hasValue && (p.kind == NodeGraph::Param::VALUE ||
                               p.kind == NodeGraph::Param::CHANARG))
                out.numbers[b.name + "." + p.name] = p.value;
    }

    for (const NodeGraph::Edge &e : g.edges())
        out.shape.insert("wire " + g.boxes()[e.fromBox].name + "." +
                         g.boxes()[e.fromBox].ports[e.fromPort].name + " -> " +
                         g.boxes()[e.toBox].name + "." +
                         g.boxes()[e.toBox].ports[e.toPort].name);

    return out;
}

/* The same graph, or the first thing that differs. Numbers to a part in a
   hundred thousand: a value written with a unit comes back from the text a
   float's last bit away from the one typed. */
bool graphsAgree (const NodeGraph &a, const NodeGraph &b, string &why)
{
    const GraphSays x = graphSays(a), y = graphSays(b);

    /* As many of each: a wire drawn twice is not the wire. */
    for (const string &l : x.shape)
        if (x.shape.count(l) != y.shape.count(l))
        {
            why = "the text has " + std::to_string(x.shape.count(l)) + " of " +
                  l + " and the canvas " + std::to_string(y.shape.count(l));
            return false;
        }

    for (const string &l : y.shape)
        if (!x.shape.count(l))
        {
            why = "only the canvas has " + l;
            return false;
        }

    for (const auto &n : y.numbers)
        if (!x.numbers.count(n.first))
        {
            why = "only the canvas has a number for " + n.first;
            return false;
        }

    for (const auto &n : x.numbers)
    {
        const auto m = y.numbers.find(n.first);

        if (m == y.numbers.end() ||
            std::fabs(m->second - n.second) >
                1e-5 * std::max(1.0, std::fabs(n.second)))
        {
            char buf[96];

            snprintf(buf, sizeof(buf), " is %g in the text and %g on the "
                     "canvas", n.second,
                     m == y.numbers.end() ? 0.0 : m->second);
            why = n.first + buf;
            return false;
        }
    }

    return true;
}

/* Every kind of edit undone and redone. Undo puts back exactly the text and
 * the box positions from before the edit, and Redo exactly those from after
 * it; the canvas says what the text does at each end. Undoing to the file
 * leaves nothing to save. */
void checkUndo (thSynth &synth)
{
    const string copy = thUtil::tempFile("editorcheck-undo-");
    const string text =
        "name \"Undo\";\n"
        "@lvl = 0.5;\n@lvl.widget = 1;\n@lvl.min = 0;\n@lvl.max = 1;\n"
        "node ionode { channels = 1; out0 = mix->out; play = env->play; };\n"
        "node lfo osc::simple { freq = 2; };\n"
        "node osc osc::simple { freq = ionode->note; amp = 1; mul = @lvl; };\n"
        "node spare osc::simple { freq = 3; };\n"
        "node env env::adsr { trigger = ionode->trigger; };\n"
        "node mix mixer::mul { in0 = osc->out; in1 = env->out; };\n"
        "io ionode;\n";

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(1000, 600);
    w->present();

    pump(0.2);

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    if (canvases.empty() || ed->visuals_.empty())
    {
        ok(false, "an editor with a canvas and a visual to probe with");
        delete w;
        return;
    }

    NodeCanvas *canvas = canvases[0];
    const string visual = ed->visuals_.begin()->first;

    const auto reopen = [&] ()
    {
        ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

        out << text;
        out.close();

        return ed->open(copy);
    };

    const auto box = [&] (const string &name)
    {
        for (size_t b = 0; b < ed->graph().boxes().size(); b++)
            if (ed->graph().boxes()[b].name == name)
                return (int)b;

        return -1;
    };

    const auto port = [&] (int b, const string &name, bool in)
    {
        for (size_t k = 0; b >= 0 && k < ed->graph().boxes()[b].ports.size();
             k++)
            if (ed->graph().boxes()[b].ports[k].name == name &&
                ed->graph().boxes()[b].ports[k].isInput == in)
                return (int)k;

        return -1;
    };

    const auto drag = [&] (const string &name, double dx, double dy)
    {
        const int b = box(name);
        const double x = ed->graph().boxes()[b].x + 6;
        const double y = ed->graph().boxes()[b].y + 6;

        canvas->onPressed(1, x, y);
        canvas->onMotion(x + dx, y + dy);
        canvas->onReleased(1, x + dx, y + dy);
    };

    struct State {
        string text;
        NodeLayout::PosMap positions;
    };

    const auto now = [&] ()
    {
        State s;

        s.text = ed->text();

        for (size_t b = 0; b < ed->graph().boxes().size(); b++)
            if (ed->graph().boxes()[b].attachedTo < 0)
                s.positions[NodeLayout::keyFor(ed->graph(), (int)b)] =
                    std::make_pair(ed->graph().boxes()[b].x,
                                   ed->graph().boxes()[b].y);

        return s;
    };

    const auto agrees = [&] ()
    {
        NodeGraph fresh;
        thSynthTree *tree = synth.parseTreeText("undo", ed->text());
        string why;
        const bool good = tree != NULL && fresh.build(tree) &&
                          graphsAgree(fresh, ed->graph(), why);

        delete tree;

        return good;
    };

    struct Case {
        const char *what;
        std::function<void ()> setup, edit;
    };

    const std::function<void ()> none = [] { };

    const Case cases[] = {
        { "a value typed", none,
          [&] { ed->onParamEdited(box("osc"), "amp", 0.25); } },
        { "a slider pressed", none, [&] {
              double x0, x1, y, hx;
              const int b = box("@lvl");

              if (b >= 0 && ed->graph().sliderGeometry(b, x0, x1, y, hx))
              {
                  canvas->onPressed(1, x0 + (x1 - x0) * 0.875, y);
                  canvas->onReleased(1, x0 + (x1 - x0) * 0.875, y);
              } } },
        { "a wire drawn", none, [&] {
              const int a = box("lfo"), z = box("spare");

              ed->onConnect(a, port(a, "out", false), z,
                            port(z, "freq", true)); } },
        { "a wire cut", none, [&] {
              for (size_t e = 0; e < ed->graph().edges().size(); e++)
                  if (ed->graph().boxes()[ed->graph().edges()[e].toBox]
                          .name == "mix")
                  {
                      ed->onDisconnect((int)e);
                      break;
                  } } },
        { "a node added", none, [&] { ed->onPaletteAdd("osc::simple"); } },
        { "a node deleted", none, [&] {
              canvas->setSelected(box("spare"));
              ed->onDeleteNode(); } },
        { "a box dragged", none, [&] { drag("osc", 40, 25); } },
        { "an arrange", [&] { drag("osc", 300, 200); ed->onSave(); },
          [&] { ed->onArrange(); } },
        { "a probe armed", none,
          [&] { ed->armProbe("lfo", "out", visual); } },
        { "a probe disarmed", [&] {
              ed->armProbe("lfo", "out", visual);
              ed->onSave(); },
          [&] {
              for (size_t i = 0; i < ed->probes_.size(); i++)
                  if (ed->probes_[i].node == "lfo")
                      ed->disarmProbe(i); } },
    };

    for (const Case &c : cases)
    {
        if (!reopen())
        {
            ok(false, "the editor opens a graph to undo in");
            break;
        }

        c.setup();

        const State before = now();

        c.edit();

        const State after = now();

        ed->onUndo();

        const State undone = now();
        const bool back = undone.text == before.text &&
                          undone.positions == before.positions && agrees() &&
                          !ed->dirty();

        ed->onRedo();

        const State redone = now();

        ok(after.text != before.text && back &&
           redone.text == after.text && redone.positions == after.positions &&
           agrees(),
           "%s: undone is the text and the places from before it, with "
           "nothing to save, and redone those from after (changed %d, "
           "undone %d, redone %d)", c.what, after.text != before.text, back,
           redone.text == after.text && redone.positions == after.positions);
    }

    /* A panel's slider dragged through one arg is one step. */
    reopen();

    const string start = ed->text();

    ed->onParamEdited(box("osc"), "amp", 0.3);
    ed->onParamEdited(box("osc"), "amp", 0.4);
    ed->onParamEdited(box("osc"), "amp", 0.5);
    ed->onUndo();

    ok(ed->text() == start && !ed->undoBtn_.get_sensitive(),
       "one arg's value set over and over at once is one step");

    /* A retarget -- a probe moved to another visual -- is one step. */
    if (ed->visuals_.size() > 1)
    {
        reopen();
        ed->armProbe("lfo", "out", visual);

        const string armed = ed->text();

        ed->armProbe("lfo", "out", std::next(ed->visuals_.begin())->first);
        ed->onUndo();

        ok(ed->text() == armed, "a probe moved to another visual is one "
           "step");
    }

    /* An edit after an Undo leaves nothing to redo; opening a file starts
       over; the buttons are what undo and redo. */
    reopen();
    ed->onParamEdited(box("osc"), "amp", 0.25);
    ed->onUndo();
    ed->onConnect(box("lfo"), port(box("lfo"), "out", false), box("spare"),
                  port(box("spare"), "freq", true));

    ok(!ed->redoBtn_.get_sensitive(), "an edit after an Undo leaves nothing "
       "to redo");

    reopen();

    ok(!ed->undoBtn_.get_sensitive() && !ed->redoBtn_.get_sensitive(),
       "opening a file starts the history over");

    ed->onParamEdited(box("osc"), "amp", 0.25);
    g_signal_emit_by_name(ed->undoBtn_.gobj(), "clicked");

    const bool undid = ed->text() == text;

    g_signal_emit_by_name(ed->redoBtn_.gobj(), "clicked");

    ok(undid && ed->text() != text, "the Undo and Redo buttons undo and "
       "redo");

    /* And the keys, from whatever in the editor has the focus -- and a
       second one after the first has rebuilt the panel the focus was in. */
    {
        reopen();
        ed->onParamEdited(box("osc"), "amp", 0.25);

        const string edited = ed->text();

        canvas->setSelected(box("osc"));

        std::vector<Gtk::SpinButton *> fields;

        collectWidgets<Gtk::SpinButton>(ed, fields);

        const bool focused = !fields.empty() && fields[0]->grab_focus();
        const auto inEditor = [&] ()
        {
            Gtk::Window *w = dynamic_cast<Gtk::Window *>(ed->get_root());
            Gtk::Widget *f = w ? w->get_focus() : nullptr;

            return f != nullptr && f->is_ancestor(*ed);
        };

        const bool z = press(ed, "<Primary>z") && ed->text() == text &&
                       inEditor();
        const bool shiftZ = press(ed, "<Primary><Shift>z") &&
                            ed->text() == edited;

        ed->onUndo();

        ok(focused && z && shiftZ && press(ed, "<Primary>y") &&
           ed->text() == edited,
           "Ctrl+Z undoes, and Ctrl+Shift+Z and Ctrl+Y redo, the focus "
           "staying in the editor");
    }

    /* A number typed and not entered, in a panel the graph then takes the
       focus from after showing another: the box goes with what it was
       typed into, and changes nothing in the one shown now. */
    {
        reopen();
        canvas->setSelected(box("osc"));

        std::vector<Gtk::SpinButton *> fields;

        collectWidgets<Gtk::SpinButton>(ed, fields);

        const bool typed = !fields.empty() && fields[0]->grab_focus();

        if (typed)
            fields[0]->set_text("0.9");

        canvas->setSelected(-1);
        dynamic_cast<Gtk::Widget *>(canvas)->grab_focus();

        ok(typed && ed->text() == text, "a number left typed in a panel "
           "since replaced is no edit");
    }

    /* The palette's filter is typed into with no step taken: Ctrl+Z there
       is its own. */
    {
        reopen();
        ed->onParamEdited(box("osc"), "amp", 0.25);

        const string edited = ed->text();

        std::vector<NodePalette *> palette;
        std::vector<Gtk::Entry *> filter;

        collectWidgets<NodePalette>(ed, palette);

        if (palette.size() == 1)
        {
            palette[0]->set_visible(true);
            collectWidgets<Gtk::Entry>(palette[0], filter);
        }

        const bool focused = filter.size() == 1 && filter[0]->grab_focus();

        ok(focused && !press(ed, "<Primary>z") && ed->text() == edited,
           "Ctrl+Z in the palette's filter is the filter's");
    }

    /* A probe's panel selected when a Revert takes the probe away: the
       panels go before the reparse that keeps the selection, which then must
       not read past them. An editor of its own, with no probe from before. */
    {
        TestEditor *pe = Gtk::manage(new TestEditor(&synth));
        Gtk::Window *pw = new Gtk::Window();

        pw->set_child(*pe);
        pw->present();
        pump(0.05);

        std::vector<NodeCanvasWidget *> pc;

        collectWidgets(pe, pc);
        reopen();

        const bool armed = !pc.empty() && pe->open(copy) &&
                           pe->armProbe("lfo", "out", visual);

        for (size_t b = 0; armed && b < pe->graph().boxes().size(); b++)
            if (pe->graph().boxes()[b].isProbe)
                pc[0]->setSelected((int)b);

        if (armed)
            pe->onRevert();

        ok(armed && pc[0]->selected() < (int)pe->graph().boxes().size() &&
           pe->probes_.empty(),
           "Revert with a probe's panel selected takes the probe away and "
           "selects nothing past the end of the graph");

        delete pw;
    }

    /* A file opened is its own probes, not the last one's -- and one that
       does not open leaves the last one as it was. */
    {
        const auto panels = [&] ()
        {
            int n = 0;

            for (const NodeGraph::Box &b : ed->graph().boxes())
                n += b.isProbe;

            return n;
        };

        reopen();
        ed->armProbe("lfo", "out", visual);

        const string bad = copy + ".bad.dsp";

        ofstream(bad.c_str()) << "node {";

        const bool kept = !ed->open(bad) && ed->probes_.size() == 1 &&
                          panels() == 1;

        ok(kept && ed->status().find("Could not parse") == 0,
           "a file that does not parse leaves the probe on screen, and says "
           "it did not parse");

        canvas->setSelected(box("lfo"));
        ed->onDeleteNode();
        drag("osc", 40, 25);
        ed->open(bad);
        ::remove(bad.c_str());
        ok(ed->probes_.size() == 1 && panels() == 0,
           "...and a probe whose node is gone, and so not in the text, armed");

        reopen();
        ok(ed->probes_.empty() && panels() == 0,
           "opening a file without a probe drops the one armed before");
    }

    /* Revert is a step: an accidental one is one Undo away. */
    reopen();
    ed->onParamEdited(box("osc"), "amp", 0.25);

    const string edited = ed->text();

    ed->onRevert();

    const bool reverted = ed->text() == text && !ed->dirty();

    ed->onUndo();

    const bool unreverted = ed->text() == edited && ed->dirty();

    ed->onRedo();

    ok(reverted && unreverted && ed->text() == text && !ed->dirty(),
       "Revert is a step: undone, the edits are back and unsaved; redone, "
       "the file again (%d %d)", reverted, unreverted);

    /* What is on disk is what Revert goes back to, and a file that will not
       parse any more is no reason to lose what is on screen. */
    ed->onParamEdited(box("osc"), "amp", 0.25);

    const string kept = ed->text();

    {
        ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

        out << "not a graph\n";
    }

    ed->onRevert();

    ok(ed->text() == kept && ed->dirty(),
       "Revert to a file that no longer parses changes nothing");

    {
        ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

        out << text << "# changed on disk\n";
    }

    ed->onRevert();

    ok(ed->text() == text + "# changed on disk\n" && !ed->dirty(),
       "and to one changed on disk since, takes it as the file");

    ed->onUndo();

    ok(ed->text() == kept && ed->dirty(),
       "and undone, what was on screen is back, unsaved against the file "
       "as it is now");

    delete w;

    std::filesystem::remove(copy);
}

/* Undo, Redo and Revert put the running synth back as well as the text, on
 * an editor attached to a channel the synth is playing: a control, a node's
 * value, one element of an array -- which is every element -- and an arg of
 * the io node. */
/* A use opened, and one inside it: its template drawn, read-only, and no
   act there -- a delete, an undo, a value typed, a box moved, a save --
   writing a byte. Back a level at a time, and to the patch. */
void checkInside (thSynth &synth, const string &corpus)
{
    const string copy = thUtil::tempFile("editorcheck-inside-");

    std::filesystem::copy_file(corpus + "/trumpet.dsp", copy,
                               std::filesystem::copy_options::overwrite_existing);

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();
    std::vector<NodeCanvasWidget *> canvases;

    w->set_child(*ed);
    w->present();
    pump(0.2);
    collectWidgets(ed, canvases);

    const auto read = [&] {
        ifstream in(copy.c_str(), std::ios::binary);

        return string((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
    };

    if (canvases.empty() || !ed->open(copy))
    {
        ok(false, "the editor opens a copy of trumpet.dsp");
        delete w;
        return;
    }

    NodeCanvasWidget *canvas = canvases[0];

    ed->save();

    const string saved = read(), text = ed->text();
    const int player = ed->graph().boxByName("player");

    canvas->signal_use_opened().emit(player);

    const NodeGraph &in = ed->shown();

    ok(ed->looking() && canvas->graph() == &in && canvas->readOnly() &&
       in.boxByName("parameters") >= 0 && in.boxByName("player.lips") >= 0 &&
       in.boxByName("player.wind") >= 0,
       "a use opened shows its template's nodes, read-only");

    canvas->signal_use_opened().emit(in.boxByName("player.wind"));

    const NodeGraph &deeper = ed->shown();
    const int any = deeper.boxByName("player.wind.env");

    ok(any >= 0 && deeper.boxByName("player.lips") < 0,
       "and a use inside it, its own");

    canvas->setSelected(any);
    ed->onDeleteNode();
    ed->onUndo();
    for (size_t b = 0; b < ed->graph().boxes().size(); b++)
        for (const NodeGraph::Param &p : ed->graph().boxes()[b].params)
            ed->onParamEdited((int)b, p.name, 0.25);
    ed->onBoxMoved(any);
    ok(ed->text() == text, "inside, a delete, an undo, a value typed at "
       "any box and a move change nothing");
    ed->save();
    ok(read() == saved, "and a save writes what it wrote at the patch");
    ed->onRevert();
    ok(ed->looking() && ed->shown().boxByName("player.wind.env") >= 0,
       "read again, it is still open");

    ok(ed->open(copy) && !ed->looking() && canvas->graph() == &ed->graph() &&
       !canvas->readOnly(), "a file opened from inside a use opens at its patch");
    canvas->signal_use_opened().emit(ed->graph().boxByName("player"));
    canvas->signal_use_opened().emit(ed->shown().boxByName("player.wind"));
    ed->goBack();
    ok(ed->shown().boxByName("player.lips") >= 0 && ed->looking(),
       "back a level, the use it was inside");
    ed->goBack();
    ok(!ed->looking() && canvas->graph() == &ed->graph() && !canvas->readOnly() &&
       ed->graph().boxByName("player") == player,
       "and back again, the patch, editable");

    delete w;
    std::filesystem::remove(copy);
}

void checkUndoLive (thSynth &synth)
{
    const int chan = 7;
    const string copy = thUtil::tempFile("editorcheck-live-");

    {
        ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

        out << "name \"Live\";\n"
               "@lvl = 0.5;\n@lvl.widget = 1;\n@lvl.min = 0;\n"
               "@lvl.max = 1;\n"
               "node ionode { channels = 1; mono = 0; out0 = mix->out; "
               "play = env->play; };\n"
               "node osc osc::simple { freq = ionode->note; amp = 1; "
               "mul = @lvl; };\n"
               "node tone[2] osc::simple { freq = ionode->note; amp = 1; };\n"
               "node env env::adsr { trigger = ionode->trigger; };\n"
               "node mix mixer::mul { in0 = osc->out; in1 = env->out; };\n"
               "io ionode;\n";
    }

    if (synth.loadTree(copy, chan, 1.0f) == NULL)
    {
        ok(false, "the synth plays a graph on channel %d", chan + 1);
        std::filesystem::remove(copy);
        return;
    }

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->present();

    pump(0.2);

    const auto control = [&] ()
    {
        thArg *a = synth.getChanArg(chan, "lvl");

        return a ? (double)(*a)[0] : -1.0;
    };

    const auto value = [&] (const string &node, const string &arg)
    {
        thMidiChan *c = synth.getChannel(chan);
        thNode *n = c && c->modnode() ? c->modnode()->findNode(node) : NULL;
        thArg *a = n ? n->getArg(arg) : NULL;

        return a ? (double)(*a)[0] : -1.0;
    };

    const auto boxOf = [&] (const string &name, bool sink)
    {
        for (size_t b = 0; b < ed->graph().boxes().size(); b++)
            if (ed->graph().boxes()[b].name == name &&
                (!sink || ed->graph().boxes()[b].isIoSink))
                return (int)b;

        return -1;
    };

    ok(ed->open(copy, chan), "an editor opens the graph channel %d plays",
       chan + 1);

    int lvl = -1;

    for (size_t b = 0; b < ed->graph().boxes().size(); b++)
        if (ed->graph().boxes()[b].isControl &&
            ed->graph().boxes()[b].ctlArg == "lvl")
            lvl = (int)b;

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    /* The slider pressed and let go, as a hand would. */
    const auto slide = [&] (double along)
    {
        double x0, x1, y, hx;

        if (canvases.empty() || lvl < 0 ||
            !ed->graph().sliderGeometry(lvl, x0, x1, y, hx))
            return;

        canvases[0]->onPressed(1, x0 + (x1 - x0) * along, y);
        canvases[0]->onReleased(1, x0 + (x1 - x0) * along, y);
    };

    slide(0.9);

    const bool slid = control() > 0.8;

    ed->onUndo();

    ok(slid && (float)control() == 0.5f,
       "a control undone is put back in the running synth (%g)", control());

    ed->onParamEdited(boxOf("osc", false), "amp", 0.25);

    const bool set = (float)value("osc", "amp") == 0.25f;

    ed->onUndo();

    ok(set && value("osc", "amp") == 1,
       "a node's value undone is put back (%g)", value("osc", "amp"));

    ed->onParamEdited(boxOf("tone[1]", false), "amp", 0.5);

    const bool both = (float)value("tone[0]", "amp") == 0.5f &&
                      (float)value("tone[1]", "amp") == 0.5f;

    ed->onUndo();

    ok(both && value("tone[0]", "amp") == 1 && value("tone[1]", "amp") == 1,
       "one element of an array set is every element's, and so is its "
       "Undo (%g, %g)", value("tone[0]", "amp"), value("tone[1]", "amp"));

    ed->onParamEdited(boxOf("ionode", true), "mono", 1);

    const bool mono = value("ionode", "mono") == 1;

    ed->onUndo();

    ok(mono && value("ionode", "mono") == 0,
       "an arg of the io node undone is put back (%g)",
       value("ionode", "mono"));

    ed->onRedo();

    ok(value("ionode", "mono") == 1, "and redone, set again");

    slide(0.2);
    ed->onRevert();

    ok((float)control() == 0.5f,
       "Revert puts the running synth back too (%g)", control());

    /* A value pushed live on a node since deleted: Revert brings the node
       back, and its value with it. */
    ed->onParamEdited(boxOf("osc", false), "amp", 0.25);
    if (!canvases.empty())
        canvases[0]->setSelected(boxOf("osc", false));

    ed->onDeleteNode();
    ed->onRevert();

    ok(value("osc", "amp") == 1,
       "and a value set on a node deleted since (%g)", value("osc", "amp"));

    delete w;

    synth.removeChan(chan);
    std::filesystem::remove(copy);
}

/* Seeded runs of random edits through the editor's handlers and gestures,
 * over the corpus. After every edit, two things hold:
 *
 *   - the editor's text is what the same edits make applied straight through
 *     NodeEdit::Text, in the order they were made, each refused one skipped;
 *   - the graph on the canvas says what a fresh parse of that text says, so
 *     what is changed in place never drifts from the text;
 *   - Undo and Redo, among the edits, give back exactly the text from
 *     before the step undone and after the step redone, a run of values
 *     set on one arg being one step;
 *   - a value, a wire, an Undo or a Redo leaves selected what was, of what
 *     is still there.
 *
 * And Undo all the way gives back the file, Redo all the way the last
 * text, and Save writes that, with the layout block, to the file. */
void checkRandomEdits (thSynth &synth, const string &pluginPath)
{
    const char *dsps = getenv("THINK_DSP_PATH");
    std::error_code ec;

    if (dsps == NULL || !std::filesystem::is_directory(dsps, ec))
    {
        ok(false, "THINK_DSP_PATH names the corpus");
        return;
    }

    vector<string> files;

    for (const auto &e : std::filesystem::recursive_directory_iterator(dsps))
        if (e.path().extension() == ".dsp")
            files.push_back(e.path().string());

    std::sort(files.begin(), files.end());

    NodeCatalog catalog;
    NodeCatalog::Entry simple;

    catalog.scan(pluginPath);
    catalog.describe("osc::simple", synth.getPluginManager(), simple);

    vector<pair<string, double> > defaults;

    for (const NodeCatalog::Default &d : simple.defaults)
        defaults.push_back(make_pair(d.name, d.value));

    const string copy = thUtil::tempFile("editorcheck-random-");

    const auto read = [] (const string &path)
    {
        ifstream in(path.c_str(), std::ios::binary);

        return string((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
    };

    const double values[] = { 0, 0.25, 0.5, 1, 2, 440, 1e31 };
    const int STEPS = 24;
    int runs = 0, made = 0, refused = 0, diverged = 0;

    for (size_t f = 0; f < files.size(); f++)
    {
        const string orig = read(files[f]);

        {
            ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

            out << orig;
        }

        TestEditor *ed = Gtk::manage(new TestEditor(&synth));
        Gtk::Window *w = new Gtk::Window();

        w->set_child(*ed);
        w->set_default_size(1000, 600);
        w->present();

        pump(0.02);

        std::vector<NodeCanvasWidget *> canvases;

        collectWidgets(ed, canvases);

        if (canvases.empty() || !ed->open(copy))
        {
            ok(false, "the editor opens %s", files[f].c_str());
            delete w;
            continue;
        }

        NodeCanvas *canvas = canvases[0];
        std::mt19937 rng((unsigned)(f + 1));
        string want = orig;
        string why;
        bool ok_ = true;
        vector<string> past, future;
        string lastJoin;

        const auto pick = [&] (size_t n) { return (size_t)(rng() % n); };

        for (int step = 0; step < STEPS && ok_; step++)
        {
            const NodeGraph &g = ed->graph();
            const size_t nb = g.boxes().size();
            /* Now and then a few boxes held, one of them showing. */
            if (pick(3) == 0)
            {
                vector<int> free, held;

                for (size_t b = 0; b < nb; b++)
                    if (g.boxes()[b].attachedTo < 0)
                        free.push_back((int)b);

                for (size_t k = 1 + pick(3); k > 0 && !free.empty(); k--)
                    held.push_back(free[pick(free.size())]);

                if (!held.empty())
                    canvas->setSelection(held, held[pick(held.size())]);
            }

            const auto keys = [&] (std::set<string> &out)
            {
                out.clear();

                for (int b : canvas->selection())
                    if (b >= 0 && b < (int)ed->graph().boxes().size() &&
                        ed->graph().boxes()[b].attachedTo < 0)
                        out.insert(NodeLayout::keyFor(ed->graph(), b));

                return NodeLayout::keyFor(ed->graph(), canvas->selected());
            };

            std::set<string> held;
            const string shown = keys(held);
            const int op = (int)pick(11);
            const string prev = want;
            const string before = ed->text();
            string what, join;

            if (op == 0)
            {
                /* A value typed into the panel. */
                const int b = (int)pick(nb);
                const NodeGraph::Box &x = g.boxes()[b];
                vector<string> args;

                for (const NodeGraph::Param &p : x.params)
                    if (p.kind == NodeGraph::Param::VALUE && p.hasValue &&
                        !p.isOutput && !p.isExpr && !x.isControl &&
                        !x.isProbe && !x.isExpr)
                        args.push_back(p.name);

                if (args.empty())
                    continue;

                const string arg = args[pick(args.size())];
                const double v = values[pick(7)];
                const string node = x.name;

                what = "value " + node + "." + arg;
                join = node + "." + arg;

                if (NodeEdit::Text::setValue(want, node, arg, v, orig, why) !=
                    NodeEdit::OK)
                    refused++;

                ed->onParamEdited(b, arg, v);
            }
            else if (op == 1)
            {
                /* A slider pressed somewhere along its track. */
                vector<int> ctls;

                for (size_t b = 0; b < nb; b++)
                    if (g.boxes()[b].isControl)
                        ctls.push_back((int)b);

                if (ctls.empty())
                    continue;

                const int b = ctls[pick(ctls.size())];
                double x0, x1, y, hx;

                if (!g.sliderGeometry(b, x0, x1, y, hx))
                    continue;

                const double px = x0 + (x1 - x0) * (double)pick(9) / 8;

                /* Strips sit close: the slider pressed is whichever the
                   point is on. */
                const int hit = g.sliderAt(px, y);

                if (hit < 0)
                    continue;

                const string ctl = g.boxes()[hit].ctlArg;

                what = "slider @" + ctl;

                canvas->onPressed(1, px, y);

                const double v = g.boxes()[hit].ctlValue;

                canvas->onReleased(1, px, y);

                if (NodeEdit::Text::setChanArg(want, ctl, v, orig, why) !=
                    NodeEdit::OK)
                    refused++;
            }
            else if (op == 2)
            {
                /* A wire drawn from an output to an input. */
                const int a = (int)pick(nb), z = (int)pick(nb);
                const NodeGraph::Box &from = g.boxes()[a], &to = g.boxes()[z];

                if (from.ports.empty() || to.ports.empty())
                    continue;

                const int ap = (int)pick(from.ports.size());
                const int zp = (int)pick(to.ports.size());

                if (!g.canConnect(a, ap, z, zp, why))
                    continue;

                const string node = to.name, arg = to.ports[zp].name;

                what = "wire into " + node + "." + arg;

                const NodeEdit::Result r = from.isControl
                    ? NodeEdit::Text::connectControl(want, node, arg,
                                                     from.ctlArg, why)
                    : NodeEdit::Text::connect(want, node, arg, from.name,
                                              from.ports[ap].name, why);

                if (r != NodeEdit::OK)
                    refused++;

                ed->onConnect(a, ap, z, zp);
            }
            else if (op == 3)
            {
                /* A wire cut. */
                if (g.edges().empty())
                    continue;

                const int e = (int)pick(g.edges().size());
                const NodeGraph::Box &to = g.boxes()[g.edges()[e].toBox];

                if (to.isExpr)
                    continue;

                const string node = to.name;
                const string arg = to.ports[g.edges()[e].toPort].name;

                what = "cut " + node + "." + arg;

                if (NodeEdit::Text::disconnect(want, node, arg, 0, why) !=
                    NodeEdit::OK)
                    refused++;

                ed->onDisconnect(e);
            }
            else if (op == 4)
            {
                /* A node added from the palette, under the name the editor
                   will choose -- worked out here, so an add that quietly
                   does nothing is a difference and not a refusal. */
                vector<string> taken;

                for (const NodeGraph::Box &x : g.boxes())
                    if (!x.isControl)
                        taken.push_back(x.name);

                const string name = NodeCatalog::suggestName("simple", taken);

                what = "add osc::simple as " + name;

                const bool took =
                    NodeEdit::Text::addNode(want, name, "osc::simple",
                                            defaults, why) == NodeEdit::OK;

                ed->onPaletteAdd("osc::simple");

                if (!took)
                    refused++;
                else
                    NodeLayout::Text::write(want, ed->graph());
            }
            else if (op == 5)
            {
                /* A node or a control renamed: now and then onto a name
                   another has, which is refused. */
                vector<int> named;

                for (size_t b = 0; b < nb; b++)
                {
                    const NodeGraph::Box &x = g.boxes()[b];

                    if (!x.isExpr && !x.isProbe &&
                        x.name.find('[') == string::npos)
                        named.push_back((int)b);
                }

                if (named.empty())
                    continue;

                const int b = named[pick(named.size())];
                const int o = named[pick(named.size())];
                const bool control = g.boxes()[b].isControl;
                const string at = control ? "@" : "";
                const string from = control ? g.boxes()[b].ctlArg
                                            : g.boxes()[b].name;
                const string to =
                    pick(4) == 0 && g.boxes()[o].isControl == control
                        ? (control ? g.boxes()[o].ctlArg : g.boxes()[o].name)
                        : from + "r";

                what = "rename " + at + from + " to " + at + to;

                const NodeEdit::Result r =
                    control
                        ? NodeEdit::Text::renameControl(want, from, to, why)
                        : NodeEdit::Text::renameNode(want, from, to, why);

                if (r == NodeEdit::OK)
                    NodeLayout::Text::rename(want, at + from, at + to);
                else
                    refused++;

                ed->rename(b, to);
            }
            else if (op == 7)
            {
                /* An expression typed over: now and then with text that
                   will not parse. */
                vector<int> exprs;

                for (size_t b = 0; b < nb; b++)
                    if (g.boxes()[b].isExpr)
                        exprs.push_back((int)b);

                if (exprs.empty())
                    continue;

                const NodeGraph::Box &x = g.boxes()[exprs[pick(exprs.size())]];
                const string node = x.exprNode, arg = x.exprArg;
                const string text = pick(4) == 0 ? x.exprText + " *"
                                                 : "(" + x.exprText + ") * 2";

                what = "expression " + node + "." + arg;

                if (NodeEdit::Text::setExpression(want, node, arg, text,
                                                  why) != NodeEdit::OK)
                    refused++;

                ed->onExpressionEdited(node, arg, text);
            }
            else if (op == 10)
            {
                /* A use's parameter set here or given back. */
                vector<pair<int, string> > params;

                for (size_t b = 0; b < nb; b++)
                    for (const NodeGraph::Param &p : g.boxes()[b].params)
                        if (g.boxes()[b].isUse && p.defaulted)
                            params.push_back(make_pair((int)b, p.name));

                if (params.empty())
                    continue;

                const pair<int, string> &at = params[pick(params.size())];
                const string node = g.boxes()[at.first].name;
                const bool here = pick(2) == 0;

                what = "set here " + node + "." + at.second;

                if (NodeEdit::Text::setBound(want, node, at.second, here, 0.5,
                                             why) != NodeEdit::OK)
                    refused++;

                ed->onBound(node, at.second, here, 0.5);
            }
            else if (op >= 8)
            {
                vector<string> &from = op == 8 ? past : future;
                vector<string> &to = op == 8 ? future : past;

                if (from.empty())
                    continue;

                what = op == 8 ? "undo" : "redo";
                to.push_back(before);
                want = from.back();
                from.pop_back();
                lastJoin.clear();

                if (op == 8)
                    ed->onUndo();
                else
                    ed->onRedo();

                if (ed->text() != want)
                {
                    ok(false, "%s, seed %d, step %d (%s): the text is the "
                       "step's, exactly", files[f].c_str(), (int)f + 1, step,
                       what.c_str());
                    ok_ = false;
                }
            }
            else
            {
                /* A plain node selected and deleted. */
                vector<int> nodes;

                for (size_t b = 0; b < nb; b++)
                {
                    const NodeGraph::Box &x = g.boxes()[b];

                    if (!x.isIoSource && !x.isIoSink && !x.isControl &&
                        !x.isExpr && !x.isProbe && x.name.find('[') ==
                        string::npos)
                        nodes.push_back((int)b);
                }

                if (nodes.empty())
                    continue;

                const string node = g.boxes()[nodes[pick(nodes.size())]].name;
                int n = 0;

                what = "delete " + node;

                if (NodeEdit::Text::removeNode(want, node, n, why) !=
                    NodeEdit::OK)
                    refused++;

                canvas->setSelected(g.boxByName(node));
                ed->onDeleteNode();
            }

            made++;

            if (op == 0 || op == 2 || op == 3 || op >= 7)
            {
                std::set<string> left, now;
                const string showing = keys(now);

                /* A control the edit has put on a node is part of it now,
                   and the canvas does not select those. */
                for (size_t b = 0; b < ed->graph().boxes().size(); b++)
                    if (ed->graph().boxes()[b].attachedTo < 0 &&
                        held.count(NodeLayout::keyFor(ed->graph(), (int)b)))
                        left.insert(NodeLayout::keyFor(ed->graph(), (int)b));

                if (now != left || (left.count(shown) && showing != shown))
                {
                    ok(false, "%s, seed %d, step %d (%s): what was selected "
                       "still is", files[f].c_str(), (int)f + 1, step,
                       what.c_str());
                    ok_ = false;
                }
            }

            if ((op < 8 || op == 10) && ed->text() != before)
            {
                if (join.empty() || join != lastJoin)
                    past.push_back(before);

                lastJoin = join;
                future.clear();
            }

            /* An edit whose text will not parse is refused, the editor
               keeping the text it had. */
            if (want != prev)
            {
                thSynthTree *t = synth.parseTreeText(files[f], want);

                if (t == NULL)
                {
                    want = prev;
                    refused++;
                }

                delete t;
            }

            /* The drag-less edits leave positions alone, so the text is
               held without its layout block on both sides. */
            string have = ed->text(), mine = want;

            NodeLayout::Text::write(have, ed->graph());
            NodeLayout::Text::write(mine, ed->graph());

            NodeGraph fresh;
            thSynthTree *tree = synth.parseTreeText(files[f], ed->text());
            const bool built = tree != NULL && fresh.build(tree);

            delete tree;

            if (have != mine)
            {
                ok(false, "%s, seed %d, step %d (%s): the editor's text is "
                   "what NodeEdit makes of the same edits", files[f].c_str(),
                   (int)f + 1, step, what.c_str());
                ok_ = false;
            }
            else if (!built || !graphsAgree(fresh, ed->graph(), why))
            {
                ok(false, "%s, seed %d, step %d (%s): the canvas says what "
                   "the text does (%s)", files[f].c_str(), (int)f + 1, step,
                   what.c_str(), built ? why.c_str() : "it does not parse");
                ok_ = false;
            }
        }

        if (ok_)
        {
            const string last = ed->text();

            for (size_t i = past.size(); i > 0; i--)
                ed->onUndo();

            const bool back = ed->text() == (past.empty() ? last : orig);

            for (size_t i = past.size() + future.size(); i > 0; i--)
                ed->onRedo();

            if (!back || ed->text() != (future.empty() ? last
                                                       : future.front()))
            {
                ok(false, "%s: Undo all the way gives back the file, and "
                   "Redo all the way the last text", files[f].c_str());
                ok_ = false;
            }
        }

        if (ok_)
        {
            string mine = ed->text();

            NodeLayout::Text::write(mine, ed->graph());
            ed->onSave();

            if (read(copy) != mine)
            {
                ok(false, "%s: Save writes the text and its layout",
                   files[f].c_str());
                ok_ = false;
            }
        }

        diverged += !ok_;
        runs++;

        delete w;
    }

    ok(runs == (int)files.size() && diverged == 0 && made > runs * STEPS / 2 &&
       refused > 0,
       "%d random edits, undos and redos over %d files keep the text, the "
       "canvas and the file agreeing (%d refused by the writer, %d files "
       "diverged)", made, runs,
       refused, diverged);

    std::filesystem::remove(copy);
}

/* Opening a graph that will not parse changes nothing: the next Save still
   writes the graph on screen to where it came from. From a file and from a
   piece's text, since a piece's graph carries its own save. */
void checkFailedOpen (thSynth &synth, const char *file)
{
    const string good = thUtil::tempFile("editorcheck-open-");
    const string bad = thUtil::tempFile("editorcheck-open-bad-");

    std::filesystem::copy_file(file, good,
        std::filesystem::copy_options::overwrite_existing);

    {
        ofstream out(bad.c_str(), std::ios::binary | std::ios::trunc);

        out << "not a graph\n";
    }

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->present();

    pump(0.2);

    const auto read = [] (const string &path)
    {
        ifstream in(path.c_str(), std::ios::binary);

        return string((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
    };

    bool pieceSaved = false;

    ok(ed->open(good), "an editor opens a copy of %s", file);

    ed->onBoxMoved(0);

    ok(!ed->open(bad), "and refuses a file that does not parse");
    ok(!ed->openInline("bad#0.dsp", "not a graph\n", -1,
                       [&pieceSaved](const string &, string &, string &)
                       {
                           pieceSaved = true;
                           return true;
                       }),
       "and a piece's graph that does not parse");

    ed->onSave();

    ok(!pieceSaved && read(good).find("not a graph") == string::npos,
       "and Save after both still writes the graph it shows to its file, "
       "and nothing to the piece");

    w->set_visible(false);
    delete w;

    std::filesystem::remove(good);
    std::filesystem::remove(bad);
}

/* The toolbar fits the pane the editor opens in, at the window's default
   size, rather than scrolling Save and the view's buttons out of sight. */
void checkToolbarFits (thSynth &synth)
{
    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::ScrolledWindow *bar =
        dynamic_cast<Gtk::ScrolledWindow *>(ed->get_first_child());
    Gtk::Widget *row = bar != NULL ? bar->get_child() : NULL;

    if (row != NULL && dynamic_cast<Gtk::Viewport *>(row) != NULL)
        row = row->get_first_child();

    int min = 0, nat = 0, minB = 0, natB = 0;

    if (row != NULL)
        row->measure(Gtk::Orientation::HORIZONTAL, -1, min, nat, minB, natB);

    /* The Patch graph pane's width at the main window's default size. */
    const int PANE_PX = 660;

    ok(row != NULL && min > 0 && min <= PANE_PX,
       "the toolbar fits a %d-pixel pane (%d at its narrowest)", PANE_PX, min);

    delete ed;
}

/* With nothing selected, the parameter panel is the patch's header: the
   fields the file says, each typed into and entered one Undo step, the
   category offered from the list the shipped files keep to, and a value the
   format cannot hold refused with the file untouched. */
void checkHeader (thSynth &synth, const char *file)
{
    const string copy = thUtil::tempFile("editorcheck-header-");

    std::filesystem::copy_file(file, copy,
        std::filesystem::copy_options::overwrite_existing);

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(900, 600);
    w->present();

    pump(0.05);

    std::vector<NodeCanvasWidget *> canvases;
    std::vector<NodeParamsView *> panels;

    collectWidgets(ed, canvases);
    collectWidgets(ed, panels);

    if (canvases.empty() || panels.size() != 1 || !ed->open(copy))
    {
        ok(false, "an editor opens %s", file);
        delete w;
        return;
    }

    ed->showPanels(false, true);
    canvases[0]->setSelected(-1);
    pump(0.1);

    const auto entries = [&] ()
    {
        std::vector<Gtk::Entry *> out;

        collectWidgets(panels[0], out);

        return out;
    };

    const auto enter = [&] (size_t which, const string &text)
    {
        std::vector<Gtk::Entry *> e = entries();

        if (which >= e.size())
            return false;

        e[which]->set_text(text);
        g_signal_emit_by_name(e[which]->gobj(), "activate");

        return true;
    };

    std::vector<Gtk::Entry *> e = entries();

    ok(e.size() == 4 && e[0]->get_text().raw() == ed->header().name &&
       !ed->header().name.empty() &&
       e[1]->get_text().raw() == ed->header().author,
       "with nothing selected the panel shows the patch's header (%zu "
       "fields)", e.size());

    const string before = ed->text();

    enter(1, "Somebody Else");

    const bool set = ed->text().find("author \"Somebody Else\";") !=
                     string::npos;

    ed->onUndo();

    ok(set && ed->text() == before,
       "a field typed into and entered goes into the file, one Undo step");

    {
        std::vector<Gtk::MenuButton *> menus;
        Gtk::Button *keys = NULL;

        collectWidgets(panels[0], menus);

        if (menus.size() == 1 && menus[0]->get_popover() != NULL)
        {
            std::vector<Gtk::Button *> choices;

            collectWidgets(menus[0]->get_popover(), choices);

            for (Gtk::Button *b : choices)
                if (b->get_label() == "Experiments")
                    keys = b;
        }

        if (keys != NULL)
            g_signal_emit_by_name(keys->gobj(), "clicked");

        ok(keys != NULL &&
           ed->text().find("category \"Experiments\";") != string::npos,
           "the category is offered from the usual ones, and one chosen "
           "goes in");
    }

    const string held = ed->text();

    enter(1, "say \"hi\"");

    ok(ed->text() == held && ed->status().find("Cannot set the author") == 0 &&
       entries()[1]->get_text().raw() == ed->header().author,
       "a quote is refused, the file untouched and the field put back: %s",
       ed->status().c_str());

    delete w;
    std::filesystem::remove(copy);
}

/* A selected box's Name, typed into and entered, renames it: the block,
   what reads it, its place and its probe, one Undo step. A name the patch
   has is refused and the field put back. A control's dialog renames it too. */
void checkRename (thSynth &synth)
{
    const string copy = thUtil::tempFile("editorcheck-rename-");

    {
        ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

        out << "name \"Rename\";\n"
               "@lvl = 0.5;\n@lvl.widget = 1;\n@lvl.min = 0;\n@lvl.max = 1;\n"
               "@cut = 0.5;\n@cut.widget = 1;\n@cut.min = 0;\n@cut.max = 1;\n"
               "node ionode { channels = 1; out0 = osc->out; play = 1; };\n"
               "node osc osc::simple { freq = ionode->note; amp = @lvl; "
               "mul = @cut; };\n"
               "io ionode;\n";
    }

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(1000, 600);
    w->present();

    pump(0.2);

    std::vector<NodeCanvasWidget *> canvases;
    std::vector<NodeParamsView *> panels;

    collectWidgets(ed, canvases);
    collectWidgets(ed, panels);

    if (canvases.empty() || panels.size() != 1 || ed->visuals_.empty() ||
        !ed->open(copy))
    {
        ok(false, "an editor opens a patch to rename in");
        delete w;
        std::filesystem::remove(copy);
        return;
    }

    NodeCanvasWidget *canvas = canvases[0];

    ed->showPanels(false, true);

    const auto box = [&] (const string &name)
    {
        for (size_t b = 0; b < ed->graph().boxes().size(); b++)
            if (ed->graph().boxes()[b].name == name)
                return (int)b;

        return -1;
    };

    /* The selected box's Name field, `text' entered into it. */
    const auto rename = [&] (const string &name, const string &text)
    {
        canvas->setSelected(box(name));
        pump(0.05);

        std::vector<Gtk::Entry *> e;

        collectWidgets(panels[0], e);

        if (e.empty() || e[0]->get_text().raw() != name.substr(
                                                       name[0] == '@'))
            return false;

        e[0]->set_text(text);
        g_signal_emit_by_name(e[0]->gobj(), "activate");
        pump(0.05);

        return true;
    };

    ed->armProbe("osc", "out", ed->visuals_.begin()->first);
    ed->onProbeActivated(ed->firstPanel());

    {
        const NodeGraph::Box &b = ed->graph().boxes()[box("osc")];
        const double x = b.x + 6, y = b.y + 6;

        canvas->onPressed(1, x, y);
        canvas->onMotion(x + 40, y + 25);
        canvas->onReleased(1, x + 40, y + 25);
    }

    const double x0 = ed->graph().boxes()[box("osc")].x;
    const double y0 = ed->graph().boxes()[box("osc")].y;

    const string before = ed->text();
    const bool typed = rename("osc", "voice");
    const string after = ed->text();
    const int moved = box("voice");

    ok(typed && after.find("node voice osc::simple") != string::npos &&
       after.find("out0 = voice->out") != string::npos &&
       after.find("# @layout voice ") != string::npos &&
       after.find("# @probe voice out ") != string::npos &&
       box("osc") < 0 && moved >= 0 &&
       ed->graph().boxes()[moved].x == x0 &&
       ed->graph().boxes()[moved].y == y0 &&
       ed->probes_.size() == 1 && ed->probes_[0].node == "voice" &&
       ed->panels() == 1 && canvas->selected() == moved,
       "a node's Name entered renames it where it stands, its probe and "
       "selection with it: %s", ed->status().c_str());

    pump(0.1);

    ok(ed->enlarged_.size() == 1 && ed->enlarged_[0].node == "voice" &&
       ed->enlarged_[0].win->get_title().raw().compare(0, 10,
                                                       "voice.out ") == 0,
       "and its probe's big view goes on showing it");

    ed->onUndo();

    ok(ed->text() == before && box("osc") >= 0 && box("voice") < 0,
       "and one Undo puts the old name back");

    rename("osc", "ionode");

    std::vector<Gtk::Entry *> e;

    collectWidgets(panels[0], e);

    ok(ed->text() == before &&
       ed->status().find("Cannot rename osc") == 0 && !e.empty() &&
       e[0]->get_text().raw() == "osc",
       "a name the patch has is refused and the field put back: %s",
       ed->status().c_str());

    rename("@lvl", "level");

    ok(ed->text().find("@level = 0.5;") != string::npos &&
       ed->text().find("amp = @level;") != string::npos && box("@level") >= 0,
       "a control's Name renames it and what reads it");

    /* The dialog a control's right-click opens: a new name and Apply. The
       form is the open dialog with somewhere to type. */
    const auto form = [&] (Gtk::Entry *&name) -> Gtk::Dialog *
    {
        for (Gtk::Window *t : Gtk::Window::list_toplevels())
        {
            Gtk::Dialog *d = dynamic_cast<Gtk::Dialog *>(t);
            std::vector<Gtk::Entry *> fields;

            if (d != NULL && d->get_visible())
                collectWidgets(d, fields);

            if (!fields.empty())
            {
                name = fields[0];
                return d;
            }
        }

        return NULL;
    };

    ed->onEditControl(box("@level"));
    pump(0.05);

    Gtk::Entry *name = NULL;
    Gtk::Dialog *dlg = form(name);

    if (dlg != NULL)
    {
        const string held = ed->text();

        name->set_text("cut");
        dlg->response(Gtk::ResponseType::OK);
        pump(0.05);

        ok(ed->text() == held && form(name) == dlg,
           "a control's dialog keeps a name another has open, to correct");
    }

    if ((dlg = form(name)) != NULL)
    {
        name->set_text("gain");
        dlg->response(Gtk::ResponseType::OK);
        pump(0.05);
    }

    ok(ed->text().find("@gain = 0.5;") != string::npos &&
       ed->text().find("amp = @gain;") != string::npos && box("@gain") >= 0,
       "a control's dialog renames it on Apply");

    delete w;
    std::filesystem::remove(copy);
}

/* An expression typed over, in its own box's panel or its arg's row on
   its node: spliced in, the box redrawn from it, one Undo step. Text that
   does not parse or could not stand in a statement is refused, the field
   put back. */
void checkExpression (thSynth &synth)
{
    const string copy = thUtil::tempFile("editorcheck-expr-");

    {
        ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

        out << "name \"Expr\";\n"
               "@lvl = 0.5;\n@lvl.widget = 1;\n@lvl.min = 0;\n@lvl.max = 1;\n"
               "node ionode { channels = 1; out0 = osc->out; play = 1; };\n"
               "node osc osc::simple {\n"
               "    freq = ionode->note  # pitch\n"
               "        * 2;\n"
               "    amp = @lvl*0.5;\n"
               "};\n"
               "io ionode;\n";
    }

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(1000, 600);
    w->present();

    pump(0.2);

    std::vector<NodeCanvasWidget *> canvases;
    std::vector<NodeParamsView *> panels;

    collectWidgets(ed, canvases);
    collectWidgets(ed, panels);

    if (canvases.empty() || panels.size() != 1 || !ed->open(copy))
    {
        ok(false, "an editor opens a patch with expressions");
        delete w;
        std::filesystem::remove(copy);
        return;
    }

    NodeCanvasWidget *canvas = canvases[0];

    ed->showPanels(false, true);

    const auto box = [&] (const string &name)
    {
        for (size_t b = 0; b < ed->graph().boxes().size(); b++)
            if (ed->graph().boxes()[b].name == name)
                return (int)b;

        return -1;
    };

    /* The entry on `name''s panel holding `was', if there is one. */
    const auto field = [&] (const string &name, const string &was)
        -> Gtk::Entry *
    {
        canvas->setSelected(box(name));
        pump(0.05);

        std::vector<Gtk::Entry *> e;

        collectWidgets(panels[0], e);

        for (Gtk::Entry *x : e)
            if (x->get_text().raw() == was)
                return x;

        return NULL;
    };

    const auto enter = [&] (Gtk::Entry *e, const string &text)
    {
        if (e == NULL)
            return false;

        e->set_text(text);
        g_signal_emit_by_name(e->gobj(), "activate");
        pump(0.05);

        return true;
    };

    const auto agrees = [&] ()
    {
        NodeGraph fresh;
        thSynthTree *tree = synth.parseTreeText("expr", ed->text());
        string why;
        const bool good = tree != NULL && fresh.build(tree) &&
                          graphsAgree(fresh, ed->graph(), why);

        delete tree;

        return good;
    };

    const string before = ed->text();

    /* Shown as the file spells it, so entering it untouched is nothing. */
    const bool shown = enter(field("osc.amp", "@lvl*0.5"), "@lvl*0.5");

    ok(shown && ed->text() == before && !ed->undoBtn_.get_sensitive(),
       "an expression's field holds the file's own text, and entering it "
       "untouched changes nothing");

    const bool typed = enter(field("osc.amp", "@lvl*0.5"), "@lvl * 0.25");
    const int amp = box("osc.amp");

    ok(typed && ed->text().find("    amp = @lvl * 0.25;\n") != string::npos &&
       amp >= 0 && ed->graph().boxes()[amp].exprText == "@lvl * 0.25" &&
       canvas->selected() == amp && agrees(),
       "an expression's box takes typed arithmetic, and is drawn from it: %s",
       ed->status().c_str());

    ed->onUndo();

    ok(ed->text() == before, "and one Undo puts the old arithmetic back");

    const bool row = enter(field("osc", "ionode->note * 2"),
                           "ionode->note * 3");

    ok(row && ed->text().find("    # pitch\n    freq = ionode->note * 3;\n") !=
                  string::npos && agrees(),
       "the arg's row on its node takes it too, a statement over two lines "
       "joined onto one: %s", ed->status().c_str());

    const string held = ed->text();

    for (const char *bad : { "@lvl *", "@lvl; play = 0" })
    {
        enter(field("osc.amp", "@lvl*0.5"), bad);

        ok(ed->text() == held && ed->status().find("Cannot") == 0 &&
           field("osc.amp", "@lvl*0.5") != NULL,
           "\"%s\" is refused and the field put back: %s", bad,
           ed->status().c_str());
    }

    delete w;
    std::filesystem::remove(copy);
}

/* A control's strip has room for a few letters of its label and a value
   cut to five characters. Hovered, it says all of both: the label, and
   the value as the parameter panel spells it, with its range. */
void checkStripTip (thSynth &synth)
{
    const string copy = thUtil::tempFile("editorcheck-tip-");

    {
        ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

        out << "name \"Tip\";\n"
               "@rel = 14112;\n@rel.widget = 1;\n@rel.min = 0;\n"
               "@rel.max = 882000;\n"
               "@rel.label = \"Release of the long tail\";\n"
               "@wave = 3;\n@wave.widget = 1;\n@wave.min = 0;\n"
               "@wave.max = 5;\n"
               "node ionode { channels = 1; out0 = env->out; "
               "play = env->play; };\n"
               "node env env::adsr { trigger = ionode->trigger; r = @rel; };\n"
               "node o osc::simple { waveform = @wave; };\n"
               "io ionode;\n";
    }

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(800, 500);
    w->present();

    pump(0.05);

    if (!ed->open(copy))
    {
        ok(false, "an editor opens the tip patch");
        delete w;
        return;
    }

    pump(0.1);

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    /* At a zoom of one and unscrolled, the canvas's pixels are the
       graph's. */
    canvases[0]->setZoom(1);

    const auto tipOn = [&] (const string &ctl)
    {
        for (const NodeGraph::Box &s : ed->graph().boxes())
            if (s.isControl && s.ctlArg == ctl)
                return ed->tipAt(s.x + 4, s.y + s.h / 2);

        return string("no such control");
    };

    const string tip = tipOn("rel");

    ok(tip == "Release of the long tail (@rel): 14112, from 0 to 882000",
       "a strip hovered says its whole label and its value in full: %s",
       tip.c_str());

    const string wave = tipOn("wave");

    ok(wave == "wave (@wave): Triangle, from 0 to 5",
       "...and a value the plugin names, by its name: %s", wave.c_str());

    ok(ed->tipAt(-1, -1).empty(), "...and the background says nothing");

    delete w;
    std::filesystem::remove(copy);
}

/* A drag with the pan modifier -- the middle button, or Space held --
   moves the view with the pointer and changes nothing in the graph, on a
   box as on the background. */
void checkPan (thSynth &synth, const char *file)
{
    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(600, 400);
    w->present();

    pump(0.05);

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    Gtk::ScrolledWindow *sw = NULL;

    for (Gtk::Widget *a = canvases.empty() ? NULL : canvases[0];
         a != NULL && sw == NULL; a = a->get_parent())
        sw = dynamic_cast<Gtk::ScrolledWindow *>(a);

    if (sw == NULL || !ed->open(file))
    {
        ok(false, "an editor opens %s", file);
        delete w;
        return;
    }

    pump(0.1);

    NodeCanvasWidget *canvas = canvases[0];
    Glib::RefPtr<Gtk::Adjustment> h = sw->get_hadjustment();
    Glib::RefPtr<Gtk::Adjustment> v = sw->get_vadjustment();

    h->set_value(200);
    v->set_value(100);
    pump(0.05);

    const string text = ed->text();

    /* In the canvas's own pixels, which move with the scroll: the pointer
       held still on the screen is the drawing sliding under it. */
    const auto pan = [&] (double fromX, double fromY, double byX, double byY)
    {
        const double x0 = h->get_value() + fromX, y0 = v->get_value() + fromY;

        canvas->onPressed(1, x0, y0, CanvasContent::MOD_PAN);

        for (int i = 1; i <= 4; i++)
        {
            const double sx = h->get_value(), sy = v->get_value();

            canvas->onMotion(sx + fromX + byX * i / 4,
                             sy + fromY + byY * i / 4);
        }

        canvas->onReleased(1, h->get_value() + fromX + byX,
                           v->get_value() + fromY + byY);
    };

    pan(300, 200, -50, -30);

    ok(h->get_value() == 250 && v->get_value() == 130 &&
       ed->text() == text && canvas->selection().empty(),
       "a pan drag moves the view with the pointer (%g, %g) and nothing "
       "in the graph", h->get_value(), v->get_value());

    /* On a box, too: the pan, not a drag of the box. */
    {
        const NodeGraph::Box &b = ed->graph().boxes()[0];
        const double bx = b.x, by = b.y;
        const double fromX = b.x + 6 - h->get_value();
        const double fromY = b.y + 6 - v->get_value();

        pan(fromX, fromY, 40, 20);

        ok(ed->graph().boxes()[0].x == bx && ed->graph().boxes()[0].y == by &&
           ed->text() == text,
           "...and on a box it pans, and leaves the box where it was");
    }

    delete w;
}

/* A node from the palette arrives where it can be seen: in the middle of
   the view, scrolled or not, the next one beside it rather than on it; and
   one dropped on the canvas, centered where it was let go. */
void checkAddPlaced (thSynth &synth, const char *file)
{
    const string copy = thUtil::tempFile("editorcheck-place-");

    std::filesystem::copy_file(file, copy,
        std::filesystem::copy_options::overwrite_existing);

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(600, 400);
    w->present();

    pump(0.05);

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    if (canvases.empty() || !ed->open(copy))
    {
        ok(false, "an editor opens %s", file);
        delete w;
        return;
    }

    pump(0.1);

    NodeCanvasWidget *canvas = canvases[0];

    /* Scrolled into the graph a way, as somebody working on it would be. */
    {
        Gtk::ScrolledWindow *sw = NULL;

        for (Gtk::Widget *a = canvas; a != NULL && sw == NULL;
             a = a->get_parent())
            sw = dynamic_cast<Gtk::ScrolledWindow *>(a);

        if (sw != NULL)
        {
            sw->get_hadjustment()->set_value(200);
            sw->get_vadjustment()->set_value(100);
        }

        pump(0.05);
    }

    double vx, vy, vw, vh;

    canvas->visibleRect(vx, vy, vw, vh);

    const auto added = [&] () -> const NodeGraph::Box *
    {
        const int b = canvas->selected();

        return b >= 0 ? &ed->graph().boxes()[b] : NULL;
    };

    ed->onPaletteAdd("osc::simple");

    const NodeGraph::Box *one = added();
    const double ox = one ? one->x : -1, oy = one ? one->y : -1;

    ok(one != NULL && one->x >= vx && one->x + one->w <= vx + vw &&
       one->y >= vy && one->y + one->h <= vy + vh,
       "a node added from the palette lands in view (%g, %g in %g, %g "
       "%gx%g)", ox, oy, vx, vy, vw, vh);

    ed->onPaletteAdd("osc::simple");

    const NodeGraph::Box *two = added();

    ok(two != NULL && two != one &&
       (std::fabs(two->x - ox) >= 12 || std::fabs(two->y - oy) >= 12),
       "...and the next beside it, not on it");

    ed->onPaletteDrop("osc::simple", 100, 80);

    double gx, gy;

    canvas->toContent(100, 80, gx, gy);

    const NodeGraph::Box *dropped = added();

    ok(dropped != NULL &&
       std::fabs(dropped->x + dropped->w / 2 - gx) < 1 &&
       std::fabs(dropped->y + dropped->h / 2 - gy) < 1,
       "a plugin dropped on the canvas is centered where it was let go");

    delete w;
    std::filesystem::remove(copy);
}

/* Tab leaves the graph and the parameter panel, with a node selected as
   without: the keyboard's way through the editor is not a dead end. */
void checkTabLeaves (thSynth &synth, const char *file)
{
    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();
    Gtk::Button *after = Gtk::manage(new Gtk::Button("After"));
    Gtk::Box *row = Gtk::manage(new Gtk::Box(Gtk::Orientation::VERTICAL));

    row->append(*ed);
    row->append(*after);
    w->set_child(*row);
    w->set_default_size(1000, 700);
    w->present();

    pump(0.05);

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    const bool opened = !canvases.empty() && ed->open(file);

    if (opened)
        ed->showPanels(false, true);

    pump(0.1);

    const auto from = [&] (Gtk::Widget *start)
    {
        start->grab_focus();

        std::vector<string> seen;

        for (int i = 0; i < 80; i++)
        {
            w->child_focus(Gtk::DirectionType::TAB_FORWARD);

            Gtk::Widget *f = w->get_focus();

            seen.push_back(f ? G_OBJECT_TYPE_NAME(f->gobj()) : "none");

            if (f == after)
                return true;
        }

        string last;

        for (size_t i = seen.size() > 6 ? seen.size() - 6 : 0;
             i < seen.size(); i++)
            last += " " + seen[i];

        printf("     stuck at:%s\n", last.c_str());

        return false;
    };

    ok(opened && from(canvases[0]),
       "Tab from the graph, with nothing selected, gets past the editor");

    int node = -1;

    for (size_t b = 0; opened && b < ed->graph().boxes().size(); b++)
        if (!ed->graph().boxes()[b].isControl &&
            ed->graph().boxes()[b].params.size() > 2)
            node = (int)b;

    if (node >= 0)
        canvases[0]->setSelected(node);

    pump(0.1);

    ok(node >= 0 && from(canvases[0]),
       "...and with a node selected, its parameters showing");

    {
        std::vector<NodeParamsView *> panel;
        std::vector<Gtk::SpinButton *> fields;

        collectWidgets(ed, panel);

        /* A node whose panel has a number to type into. */
        for (size_t b = 0; panel.size() == 1 && fields.empty() &&
             b < ed->graph().boxes().size(); b++)
            if (!ed->graph().boxes()[b].isControl)
            {
                canvases[0]->setSelected((int)b);
                pump(0.02);
                collectWidgets(panel[0], fields);
            }

        ok(!fields.empty() && from(fields[0]),
           "...and from a field in the panel");
    }

    delete w;
}

/* A click on the graph gives it the focus, and a viewport scrolls to what
   has the focus -- which for a canvas the size of the graph is its top-left
   corner. The view stays where it was. */
void checkScrollKept (thSynth &synth, const char *file)
{
    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(500, 300);
    w->present();

    pump(0.05);

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    Gtk::ScrolledWindow *scroller = NULL;

    for (Gtk::Widget *a = canvases.empty() ? NULL : canvases[0]; a != NULL &&
         scroller == NULL; a = a->get_parent())
        scroller = dynamic_cast<Gtk::ScrolledWindow *>(a);

    const bool opened = scroller != NULL && ed->open(file);

    pump(0.2);

    Glib::RefPtr<Gtk::Adjustment> v =
        scroller != NULL ? scroller->get_vadjustment() : nullptr;
    const bool scrolls = opened && v->get_upper() - v->get_page_size() > 50;

    if (scrolls)
        v->set_value(v->get_upper() - v->get_page_size());

    pump(0.05);

    const double at = scrolls ? v->get_value() : 0;

    if (scrolls)
        canvases[0]->grab_focus();

    pump(0.2);

    ok(scrolls && at > 0 && v->get_value() == at,
       "the graph taking the focus leaves the view where it was (%g, %g)",
       at, scrolls ? v->get_value() : 0.0);

    delete w;
}

static bool key (NodeCanvas *c, CanvasContent::Key k, unsigned mods = 0)
{
    return c->keyPressed(k, mods);
}

/* Wires: a click selects one and changes nothing, Delete cuts it, Escape
   or a click on a box lets go of it. A right-click on a wire offers to cut
   it, and one on a box to delete that box -- not whatever was selected. */
void checkWires (thSynth &synth)
{
    const string copy = thUtil::tempFile("editorcheck-wires-");
    const string text =
        "name \"Wires\";\n"
        "@lvl = 0.5;\n@lvl.widget = 1;\n@lvl.min = 0;\n@lvl.max = 1;\n"
        "node ionode { channels = 1; out0 = mix->out; play = env->play; };\n"
        "node a osc::simple { freq = 1; mul = @lvl; };\n"
        "node b osc::simple { freq = 2; };\n"
        "node env env::adsr { trigger = ionode->trigger; };\n"
        "node mix mixer::mul { in0 = a->out; in1 = env->out; };\n"
        "io ionode;\n"
        "\n"
        "# @layout  Node editor positions.\n"
        "# @layout a 0 0\n# @layout b 0 300\n# @layout env 0 600\n"
        "# @layout mix 600 300\n"
        "# @layout ionode#in 300 900\n# @layout ionode#out 900 300\n";

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(1200, 900);
    w->present();

    pump(0.05);

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    const auto reopen = [&] ()
    {
        {
            ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

            out << text;
        }

        return !canvases.empty() && ed->open(copy);
    };

    if (!reopen())
    {
        ok(false, "an editor opens the wires patch");
        delete w;
        return;
    }

    pump(0.1);

    NodeCanvasWidget *canvas = canvases[0];
    using K = CanvasContent;

    /* By name, controls too, which boxByName does not look at. */
    const auto box = [&] (const string &name)
    {
        for (size_t b = 0; b < ed->graph().boxes().size(); b++)
            if (ed->graph().boxes()[b].name == name)
                return (int)b;

        return -1;
    };

    /* The wire into mix.in0, and the middle of its curve. */
    const auto wire = [&] (double &x, double &y)
    {
        const NodeGraph &g = ed->graph();

        for (int e = 0; e < (int)g.edges().size(); e++)
            if (g.boxes()[g.edges()[e].toBox].name == "mix" &&
                g.boxes()[g.edges()[e].toBox].ports[g.edges()[e].toPort]
                    .name == "in0")
            {
                double xs[4], ys[4];

                g.edgeCurve(e, xs, ys);
                x = (xs[0] + 3 * xs[1] + 3 * xs[2] + xs[3]) / 8;
                y = (ys[0] + 3 * ys[1] + 3 * ys[2] + ys[3]) / 8;

                return e;
            }

        return -1;
    };

    const auto menuButton = [&] (const string &starts)
    {
        std::vector<Gtk::Button *> buttons;

        if (ed->ctxPopover_.get_child() != NULL)
            collectWidgets(ed->ctxPopover_.get_child(), buttons);

        for (Gtk::Button *b : buttons)
            if (b->get_label().find(starts) == 0)
                return b;

        return (Gtk::Button *)NULL;
    };

    double x, y;

    /* ---- a click, Delete, Escape ---- */
    canvas->setSelected(box("a"));

    const int e = wire(x, y);

    canvas->onPressed(1, x, y);
    canvas->onReleased(1, x, y);

    ok(e >= 0 && canvas->selectedWire() == e && canvas->selection().empty() &&
       ed->text() == text,
       "a click on a wire selects it, lets go of the boxes, and changes "
       "nothing");

    ok(key(canvas, K::KEY_ESCAPE) && canvas->selectedWire() < 0,
       "Escape lets go of the wire");

    canvas->onPressed(1, x, y);
    canvas->onReleased(1, x, y);
    canvas->setSelected(box("b"));

    ok(canvas->selectedWire() < 0, "selecting a box lets go of the wire");

    canvas->onPressed(1, x, y);
    canvas->onReleased(1, x, y);

    ok(key(canvas, K::KEY_DELETE) && canvas->selectedWire() < 0 &&
       ed->text().find("in0 = a->out") == string::npos,
       "Delete cuts the selected wire");

    /* ---- the right-click menus ---- */
    reopen();
    pump(0.05);
    wire(x, y);
    canvas->onRightPressed(1, x, y);

    Gtk::Button *cut = menuButton("Disconnect a.out -> mix.in0");

    if (cut != NULL)
        g_signal_emit_by_name(cut->gobj(), "clicked");

    ok(cut != NULL && ed->text().find("in0 = a->out") == string::npos,
       "a right-click on a wire offers Disconnect, which cuts it");

    reopen();
    pump(0.05);
    canvas->setSelected(box("a"));

    {
        const NodeGraph::Box &bb = ed->graph().boxes()[box("b")];

        canvas->onRightPressed(1, bb.x + 20, bb.y + 20);
    }

    Gtk::Button *del = menuButton("Delete b");

    if (del != NULL)
        g_signal_emit_by_name(del->gobj(), "clicked");

    ok(del != NULL && box("b") < 0 && box("a") >= 0,
       "a right-click on a box offers to delete it, and deletes that box, "
       "not the one selected");

    /* A control drawn as a strip on its node: its menu's Delete too. */
    reopen();
    pump(0.05);

    {
        const NodeGraph::Box &strip = ed->graph().boxes()[box("@lvl")];

        canvas->onRightPressed(1, strip.x + 4, strip.y + 4);
    }

    Gtk::Button *delCtl = menuButton("Delete @lvl");

    if (delCtl != NULL)
        g_signal_emit_by_name(delCtl->gobj(), "clicked");

    ok(delCtl != NULL && box("@lvl") < 0,
       "...and a control on its node, its strip right-clicked");

    ed->ctxPopover_.popdown();
    delete w;
    std::filesystem::remove(copy);
}

/* The canvas from the keyboard: arrows between boxes by where they are,
   Shift+arrows moving the selection, Escape, Select All and Delete; Shift
   to add a box to the selection; keys held while a press is under way;
   Ctrl+S. Four boxes on the corners of a square, so which is nearest which
   way is plain. */
void checkCanvasKeys (thSynth &synth)
{
    const string copy = thUtil::tempFile("editorcheck-keys-");
    const string text =
        "name \"Keys\";\n"
        "node ionode { channels = 1; out0 = mix->out; play = env->play; };\n"
        "node a osc::simple { freq = 1; };\n"
        "node b osc::simple { freq = 2; };\n"
        "node c osc::simple { freq = 3; };\n"
        "node d osc::simple { freq = 4; };\n"
        "node env env::adsr { trigger = ionode->trigger; };\n"
        "node mix mixer::mul { in0 = a->out * 2; in1 = env->out; };\n"
        "io ionode;\n"
        "\n"
        "# @layout  Node editor positions.\n"
        "# @layout a 0 0\n# @layout b 400 0\n"
        "# @layout c 400 300\n# @layout d 0 300\n"
        "# @layout env 800 600\n# @layout mix 1400 900\n"
        "# @layout mix.in0 1000 900\n"
        "# @layout ionode#in 800 0\n# @layout ionode#out 1800 900\n";

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(500, 300);
    w->present();

    pump(0.05);

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    const auto reopen = [&] ()
    {
        {
            ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

            out << text;
        }

        return !canvases.empty() && ed->open(copy);
    };

    if (!reopen())
    {
        ok(false, "an editor opens the four-corner patch");
        delete w;
        return;
    }

    pump(0.1);

    NodeCanvasWidget *canvas = canvases[0];
    using K = CanvasContent;

    /* By name, expressions too, which boxByName does not look at. */
    const auto box = [&] (const string &name)
    {
        for (size_t b = 0; b < ed->graph().boxes().size(); b++)
            if (ed->graph().boxes()[b].name == name)
                return (int)b;

        return -1;
    };

    const auto shown = [&] ()
    {
        const int b = canvas->selected();

        return b >= 0 ? ed->graph().boxes()[b].name : string("");
    };

    const auto key = [&] (K::Key k, unsigned mods = 0)
    {
        return canvas->keyPressed(k, mods);
    };

    /* ---- arrows ---- */
    canvas->setSelected(-1);

    const bool first = key(K::KEY_RIGHT) && shown() == "a";

    key(K::KEY_RIGHT);
    const bool right = shown() == "b";
    key(K::KEY_DOWN);
    const bool down = shown() == "c";
    key(K::KEY_LEFT);
    const bool left = shown() == "d";
    key(K::KEY_UP);
    const bool up = shown() == "a";

    ok(first && right && down && left && up,
       "with nothing selected an arrow takes the top-left box, then each "
       "goes to the nearest box that way");

    ok(key(K::KEY_UP) && shown() == "a",
       "an arrow with no box that way is still taken, and stays put");

    ok(!key(K::KEY_DOWN, K::MOD_CTRL),
       "Ctrl+arrow is left to the scroller");

    /* The far box, off the view of a small window: scrolled to. */
    {
        canvas->setSelected(box("c"));
        key(K::KEY_DOWN);

        pump(0.05);

        double x, y, vw, vh;

        canvas->visibleRect(x, y, vw, vh);

        const NodeGraph::Box &e = ed->graph().boxes()[box("env")];

        ok(shown() == "env" && e.x >= x && e.x + e.w <= x + vw + 1 &&
           e.y >= y && e.y + e.h <= y + vh + 1,
           "a box arrowed to off the view is scrolled into it");
    }

    /* ---- Shift+arrows ---- */
    canvas->setSelected(box("a"));
    key(K::KEY_RIGHT, K::MOD_SHIFT);
    key(K::KEY_RIGHT, K::MOD_SHIFT | K::MOD_CTRL);

    const double nudged = ed->graph().boxes()[box("a")].x;

    ed->onUndo();

    ok(nudged == 11 && ed->graph().boxes()[box("a")].x == 0,
       "Shift+arrow moves the selection 10, with Ctrl 1, and a run of them "
       "is one step (%g)", nudged);

    const string before = ed->text();

    key(K::KEY_LEFT, K::MOD_SHIFT);

    ok(ed->text() == before,
       "a nudge into the edge moves nothing and is no edit");

    reopen();
    canvas->setSelected(box("a"));
    key(K::KEY_DOWN, K::MOD_SHIFT);
    canvas->setSelected(box("b"));
    key(K::KEY_DOWN, K::MOD_SHIFT);
    ed->onUndo();

    ok(ed->graph().boxes()[box("a")].y == 10 &&
       ed->graph().boxes()[box("b")].y == 0,
       "nudging another box is a step of its own");

    /* ---- a group ---- */
    reopen();

    std::vector<int> group = { box("a"), box("b") };

    canvas->setSelection(group, -1);
    key(K::KEY_RIGHT, K::MOD_SHIFT);

    ok(ed->graph().boxes()[box("a")].x == 10 &&
       ed->graph().boxes()[box("b")].x == 410,
       "Shift+arrow moves a group, none of it showing, together");

    /* ---- Escape, Select All ---- */
    ok(key(K::KEY_ESCAPE) && canvas->selection().empty() &&
       canvas->selected() < 0, "Escape lets go of the selection");
    ok(!key(K::KEY_ESCAPE), "...and with nothing held is not taken");

    {
        size_t free = 0;

        for (const NodeGraph::Box &b : ed->graph().boxes())
            free += b.attachedTo < 0;

        ok(key(K::KEY_SELECT_ALL) && canvas->selection().size() == free,
           "Select All takes every box not on another");
    }

    /* ---- Delete ---- */
    reopen();
    canvas->setSelection({ box("b"), box("mix.in0"), box("ionode") }, -1);

    ok(key(K::KEY_DELETE) && box("b") < 0 && box("mix.in0") >= 0 &&
       box("ionode") >= 0 && ed->status().find("Deleted b.") == 0,
       "Delete takes what it can of the selection, and leaves the io node "
       "and an expression without trying them (%s)", ed->status().c_str());

    canvas->setSelection({ box("mix.in0") }, -1);
    key(K::KEY_DELETE);

    ok(box("mix.in0") >= 0 &&
       ed->status().find("Expressions stay") != string::npos,
       "Delete on nothing that can go says why (%s)", ed->status().c_str());

    canvas->setSelection({}, -1);

    ok(!key(K::KEY_DELETE), "Delete with nothing selected is not taken");

    /* ---- keys while a press is under way ---- */
    reopen();
    {
        const NodeGraph::Box &a = ed->graph().boxes()[box("a")];
        const double ax = a.x + 6, ay = a.y + 6;

        canvas->onPressed(1, ax, ay);
        canvas->onMotion(ax + 30, ay);

        const bool held = key(K::KEY_ESCAPE) && key(K::KEY_RIGHT) &&
                          shown() == "a";

        canvas->onMotion(ax + 40, ay);
        canvas->onReleased(1, ax + 40, ay);

        ok(held && shown() == "a" &&
           ed->graph().boxes()[box("a")].x == 40,
           "keys during a drag are taken and wait: the drag goes on");
    }

    /* ---- Shift and the pointer ---- */
    reopen();
    {
        const auto at = [&] (const string &name, double &x, double &y)
        {
            x = ed->graph().boxes()[box(name)].x + 6;
            y = ed->graph().boxes()[box(name)].y + 6;
        };

        double x, y;

        canvas->setSelected(box("a"));
        at("b", x, y);
        canvas->onPressed(1, x, y, K::MOD_SHIFT);
        canvas->onMotion(x + 50, y);
        canvas->onReleased(1, x + 50, y);

        const bool added = canvas->selection().size() == 2 &&
                           shown() == "b" &&
                           ed->graph().boxes()[box("b")].x == 400;

        at("a", x, y);
        canvas->onPressed(1, x, y, K::MOD_SHIFT);
        canvas->onReleased(1, x, y);

        ok(added && canvas->selection().size() == 1 && shown() == "b",
           "Shift and a click adds a box to the selection or takes it out, "
           "and drags nothing");

        /* A quick second press is a double-click's, not a second toggle. */
        at("c", x, y);
        canvas->onPressed(1, x, y, K::MOD_SHIFT);
        canvas->onReleased(1, x, y);
        canvas->onPressed(2, x, y, K::MOD_SHIFT);
        canvas->onReleased(2, x, y);

        ok(canvas->isSelected(box("c")),
           "Shift with a double-click adds the box once");

        canvas->onPressed(1, x, y, K::MOD_SHIFT);
        canvas->onReleased(1, x, y);

        /* A band with Shift around d adds it. */
        const NodeGraph::Box &d = ed->graph().boxes()[box("d")];

        canvas->onPressed(1, d.x - 10, d.y - 10, K::MOD_SHIFT);
        canvas->onMotion(d.x + d.w + 10, d.y + d.h + 10);
        canvas->onReleased(1, d.x + d.w + 10, d.y + d.h + 10);

        std::set<string> names;

        for (int b : canvas->selection())
            names.insert(ed->graph().boxes()[b].name);

        ok(names == std::set<string>({ "b", "d" }),
           "a band drawn with Shift adds to the selection");
    }

    /* ---- Ctrl+S ---- */
    reopen();
    ed->onParamEdited(box("a"), "freq", 7);

    {
        const bool pressed = press(ed, "<Primary>s");
        ifstream in(copy.c_str(), std::ios::binary);
        const string saved((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());

        ok(pressed && saved.find("freq = 7") != string::npos &&
           !ed->dirty(), "Ctrl+S saves");
    }

    delete w;
    std::filesystem::remove(copy);
}

/* The boxes selected before an edit that parses the text again are the
   ones selected after it, by name, and the one whose parameters were showing
   still is -- for one box and for a group. Gone is unselected; a delete
   leaves nothing selected and an add the box added. */
void checkSelectionKept (thSynth &synth)
{
    const string copy = thUtil::tempFile("editorcheck-keep-");
    const string text =
        "name \"Keep\";\n"
        "@lvl = 0.5;\n@lvl.widget = 1;\n@lvl.min = 0;\n@lvl.max = 1;\n"
        "node ionode { channels = 1; out0 = mix->out; play = env->play; };\n"
        "node lfo osc::simple { freq = 2; };\n"
        "node osc osc::simple { freq = ionode->note; amp = 1; mul = @lvl; };\n"
        "node spare osc::simple { freq = 3; };\n"
        "node env env::adsr { trigger = ionode->trigger; };\n"
        "node mix mixer::mul { in0 = osc->out; in1 = env->out; };\n"
        "io ionode;\n";

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(1000, 600);
    w->present();

    pump(0.2);

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    if (canvases.empty())
    {
        ok(false, "an editor with a canvas");
        delete w;
        return;
    }

    NodeCanvas *canvas = canvases[0];

    const auto box = [&] (const string &name)
    {
        return ed->graph().boxByName(name);
    };

    const auto port = [&] (int b, const string &name, bool in)
    {
        for (size_t k = 0; b >= 0 && k < ed->graph().boxes()[b].ports.size();
             k++)
            if (ed->graph().boxes()[b].ports[k].name == name &&
                ed->graph().boxes()[b].ports[k].isInput == in)
                return (int)k;

        return -1;
    };

    const auto names = [&] ()
    {
        std::set<string> out;

        for (int b : canvas->selection())
            if (b >= 0 && b < (int)ed->graph().boxes().size())
                out.insert(ed->graph().boxes()[b].name);

        return out;
    };

    const auto shown = [&] ()
    {
        const int b = canvas->selected();

        return b >= 0 && b < (int)ed->graph().boxes().size()
               ? ed->graph().boxes()[b].name : string("");
    };

    /* A band around osc and env, then a press on env: env's parameters
       showing and both held. */
    const auto group = [&] ()
    {
        const NodeGraph::Box &o = ed->graph().boxes()[box("osc")];
        const NodeGraph::Box &e = ed->graph().boxes()[box("env")];
        const double x0 = std::min(o.x, e.x) - 4, y0 = std::min(o.y, e.y) - 4;
        const double x1 = std::max(o.x + o.w, e.x + e.w) + 4;
        const double y1 = std::max(o.y + o.h, e.y + e.h) + 4;

        canvas->onPressed(1, x0, y0);
        canvas->onMotion(x1, y1);
        canvas->onReleased(1, x1, y1);

        const double ex = ed->graph().boxes()[box("env")].x + 6;
        const double ey = ed->graph().boxes()[box("env")].y + 6;

        canvas->onPressed(1, ex, ey);
        canvas->onReleased(1, ex, ey);
    };

    struct Edit {
        const char *what;
        std::function<void ()> before, edit;
    };

    const std::function<void ()> none = [] { };

    const vector<Edit> edits = {
        { "a wire drawn", none, [&] {
              ed->onConnect(box("lfo"), port(box("lfo"), "out", false),
                            box("spare"), port(box("spare"), "freq", true)); } },
        { "a wire cut", none, [&] {
              for (size_t e = 0; e < ed->graph().edges().size(); e++)
                  if (ed->graph().boxes()[ed->graph().edges()[e].toBox].name ==
                      "mix")
                  {
                      ed->onDisconnect((int)e);
                      break;
                  } } },
        { "an Undo", [&] { ed->onParamEdited(box("lfo"), "freq", 4); },
          [&] { ed->onUndo(); } },
        { "a Redo", [&] { ed->onParamEdited(box("lfo"), "freq", 4);
                          ed->onUndo(); },
          [&] { ed->onRedo(); } },
        { "a Revert", [&] { ed->onParamEdited(box("lfo"), "freq", 4); },
          [&] { ed->onRevert(); } },
        { "an auto-arrange", none, [&] { ed->onArrange(); } },
    };

    const auto reopen = [&] ()
    {
        {
            ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

            out << text;
        }

        return ed->open(copy);
    };

    for (const Edit &e : edits)
        for (int kind = 0; kind < 2; kind++)
        {
            reopen();
            e.before();

            if (kind == 0)
                canvas->setSelected(box("env"));
            else
                group();

            const std::set<string> held = names();
            const string was = shown();

            e.edit();

            ok(names() == held && shown() == was && !held.empty(),
               "%s keeps %s selected", e.what,
               kind == 0 ? "a box" : "a group, and the one showing");
        }

    reopen();
    group();
    ed->onDeleteNode();

    ok(canvas->selection().empty() && canvas->selected() < 0,
       "a delete leaves nothing selected");

    reopen();
    group();
    ed->onPaletteAdd("osc::simple");

    ok(canvas->selection().size() == 1 && shown() == "simple",
       "an add selects the box added (%s)", shown().c_str());

    delete w;
    std::filesystem::remove(copy);
}

/* A save that takes a box out of the graph -- cutting the wire out of an
   expression removes the whole expression -- keeps the box that was selected
   selected, though the reparse moves every box after the one removed. */
void checkSelectionAfterSave (thSynth &synth)
{
    const string body =
        "name \"Sel\";\n"
        "node ionode { channels = 1; out0 = out->out; play = env->play; };\n"
        "node osc osc::simple { freq = ionode->note; };\n"
        "node env env::adsr { trigger = ionode->trigger; };\n"
        "node out mixer::mul {\n"
        "    in0 = osc->out;\n"
        "    in1 = env->out * ionode->velocity;\n"
        "};\n"
        "node tail math::min { in0 = osc->out * ionode->velocity; };\n"
        "io ionode;\n";

    TestEditor *ed = Gtk::manage(new TestEditor(&synth));
    Gtk::Window *w = new Gtk::Window();

    w->set_child(*ed);
    w->set_default_size(1000, 600);
    w->present();

    pump(0.2);

    const NodeEditor::InlineSave save =
        [](const string &, string &name, string &)
        {
            name = "sel#0.dsp";
            return true;
        };

    ok(ed->openInline("sel#0.dsp", body, -1, save),
       "an editor opens a graph with an expression in it");

    std::vector<NodeCanvasWidget *> canvases;

    collectWidgets(ed, canvases);

    NodeCanvas *canvas = canvases.empty() ? NULL : canvases[0];

    ok(canvas != NULL, "the editor has a canvas");

    if (canvas == NULL)
        return;

    const NodeGraph &g = ed->graph();
    int cut = -1;

    for (size_t e = 0; e < g.edges().size(); e++)
        if (g.boxes()[g.edges()[e].fromBox].name == "out.in1")
            cut = (int)e;

    std::vector<string> names;

    for (const NodeGraph::Box &b : g.boxes())
        names.push_back(b.name);

    ok(cut >= 0, "out.in1's expression has a wire out of it");

    for (const string &want : names)
    {
        if (want == "out.in1")
            continue;

        if (!ed->openInline("sel#0.dsp", body, -1, save))
            continue;

        int box = -1;

        for (size_t b = 0; b < ed->graph().boxes().size(); b++)
            if (ed->graph().boxes()[b].name == want)
                box = (int)b;

        canvas->setSelected(box);
        ed->onDisconnect(cut);
        ed->onSave();

        const int sel = canvas->selected();

        ok(sel >= 0 && ed->graph().boxes()[sel].name == want,
           "%s is still the box selected after a save takes the expression "
           "out (selected: %s)", want.c_str(),
           sel >= 0 ? ed->graph().boxes()[sel].name.c_str() : "nothing");
    }

    w->set_visible(false);
    delete w;
}

int run (const string &pluginPath, const char *file)
{
    thSynth synth(pluginPath, TH_DEFAULT_WINDOW_LENGTH, TH_DEFAULT_SAMPLES);

    if (synth.loadTree(file, 0, 100) == NULL)
    {
        printf("FAIL  could not load %s\n", file);
        return 1;
    }

    /* The editor is a widget, so it needs a window to live in -- and it needs
       to be realized before its canvas will draw. */
    Gtk::Window *window = new Gtk::Window();
    TestEditor *ed = Gtk::manage(new TestEditor(&synth));

    window->set_child(*ed);
    window->set_default_size(1000, 600);
    window->present();

    pump(0.3);

    ok(!ed->visuals_.empty(),
       "the editor found at least one visual module in %svisual/",
       pluginPath.c_str());

    ok(ed->open(file, 0), "the editor opens %s on channel 0", file);

    pump(0.2);

    /* The palette and the parameter panel start collapsed, the graph
       taking the pane, and each toggle opens its own and closes it
       again. */
    ok(!ed->paletteShown() && !ed->paramsShown(),
       "the palette and the parameter panel start collapsed");

    ed->showPanels(true, true);
    pump(0.2);

    ok(ed->paletteShown() && ed->paramsShown(),
       "...and their toggles open them");

    ed->showPanels(false, false);
    pump(0.2);

    ok(!ed->paletteShown() && !ed->paramsShown(),
       "...and close them again");

    /* The graph as a list: List shows it under the canvas, a row chosen is
       its box chosen, and the chosen one's wire is cut, made again from
       the Connect row, and the box deleted, each in the graph. */
    {
        ed->listBtn_.set_active(true);
        pump(0.2);

        /* A button under the list's wiring panel, by its label, in the row
           whose first label starts with `in' if there is one. */
        auto button = [&](const std::string &label,
                          const std::string &in = "") -> Gtk::Button *
        {
            std::vector<Gtk::Button *> all;

            collectWidgets<Gtk::Button>(&ed->wiring_, all);

            for (Gtk::Button *b : all)
            {
                Gtk::Label *first = dynamic_cast<Gtk::Label *>(
                    b->get_parent()->get_first_child());

                if (b->get_label().raw() == label &&
                    (in.empty() || (first != NULL &&
                                    first->get_text().raw().find(in) == 0)))
                    return b;
            }

            return NULL;
        };

        int row = -1;
        NodeGraph::Edge wire{};

        /* A node's, not an expression's, whose inputs are its text's. */
        for (size_t r = 0; r < ed->listed_.size() && row < 0; r++)
            for (const NodeGraph::Edge &e : ed->graph().edges())
                if (e.toBox == ed->listed_[r] &&
                    !ed->graph().boxes()[e.toBox].isExpr &&
                    !ed->graph().boxes()[e.toBox].isIoSink)
                {
                    row = (int)r;
                    wire = e;
                    break;
                }

        ok(row >= 0, "the list has a box with a wire into it");

        if (row >= 0)
        {
            const std::vector<NodeGraph::Box> &boxes = ed->graph().boxes();
            const std::string name = boxes[wire.toBox].name;
            const std::string input = boxes[wire.toBox].ports[wire.toPort].name;
            const std::string source = boxes[wire.fromBox].name + "." +
                boxes[wire.fromBox].ports[wire.fromPort].name;
            const size_t edges = ed->graph().edges().size();

            ed->boxList_.get_row_at_index(row)->activate();
            pump(0.1);

            Gtk::Button *cut = button("Disconnect", input + " from ");

            if (cut != NULL)
                g_signal_emit_by_name(cut->gobj(), "clicked");
            pump(0.2);

            const size_t cutTo = ed->graph().edges().size();

            /* The Connect row: its input menu, then its source menu. */
            Gtk::Widget *go = button("Connect");
            Gtk::DropDown *to = NULL, *from = NULL;

            for (Gtk::Widget *c = go == NULL ? NULL
                     : go->get_parent()->get_first_child();
                 c != NULL; c = c->get_next_sibling())
                if (Gtk::DropDown *d = dynamic_cast<Gtk::DropDown *>(c))
                    (to == NULL ? to : from) = d;

            auto pick = [](Gtk::DropDown *d, const std::string &what)
            {
                auto list = std::dynamic_pointer_cast<Gtk::StringList>(
                    d->get_model());

                for (guint i = 0; list && i < list->get_n_items(); i++)
                    if (list->get_string(i).raw() == what)
                        d->set_selected(i);
            };

            if (to != NULL && from != NULL)
            {
                pick(to, input);
                pick(from, source);
                g_signal_emit_by_name(go->gobj(), "clicked");
            }
            pump(0.2);

            bool back = false;

            for (const NodeGraph::Edge &e : ed->graph().edges())
                back |= e.toBox == wire.toBox && e.toPort == wire.toPort &&
                        e.fromBox == wire.fromBox && e.fromPort == wire.fromPort;

            ok(cut != NULL && cutTo == edges - 1 && back &&
               ed->graph().edges().size() == edges,
               "...whose wire %s.%s from %s is cut from the list and made "
               "again from its Connect row", name.c_str(), input.c_str(),
               source.c_str());

            Gtk::Button *gone = button("Delete " + name);

            if (gone != NULL)
                g_signal_emit_by_name(gone->gobj(), "clicked");
            pump(0.2);

            bool still = false;

            for (const NodeGraph::Box &b : ed->graph().boxes())
                still |= b.name == name;

            ok(gone != NULL && !still,
               "...and %s deleted from the list is gone from the graph",
               name.c_str());

            /* The file as it was: the delete is in the working copy, which
               a reload would read back. */
            ed->open(file, 0);
            pump(0.2);
        }

        ed->listBtn_.set_active(false);
        pump(0.1);
    }

    ok(ed->panels() == 0, "a freshly opened patch carries no panels");

    /* Somewhere to point it: the first output port of the first node box. */
    string node, arg;

    for (size_t b = 0; b < ed->graph().boxes().size() && node.empty(); b++)
    {
        const NodeGraph::Box &bx = ed->graph().boxes()[b];

        if (bx.isControl || bx.isProbe)
            continue;

        for (size_t p = 0; p < bx.ports.size(); p++)
            if (!bx.ports[p].isInput)
            {
                node = bx.name;
                arg = bx.ports[p].name;
                break;
            }
    }

    if (node.empty())
    {
        printf("FAIL  %s has no output port to probe\n", file);
        return failures + 1;
    }

    const string visual = ed->visuals_.begin()->first;

    ok(ed->armProbe(node, arg, visual),
       "arming %s on %s.%s", visual.c_str(), node.c_str(), arg.c_str());

    ok(ed->probes_.size() == 1, "one probe is armed (%d)",
       (int)ed->probes_.size());
    ok(ed->panels() == 1, "and one panel is on the canvas (%d)",
       ed->panels());

    if (ed->probes_.empty())
        return failures + 1;

    ok(ed->probes_[0].slot >= 0,
       "the engine gave it a tap slot (%d)", ed->probes_[0].slot);
    ok(ed->probes_[0].inst != NULL, "the module opened an instance");

    /* Arming the same point again must not stack a second panel. */
    ed->armProbe(node, arg, visual);
    ok(ed->probes_.size() == 1 && ed->panels() == 1,
       "arming the same point twice changes nothing (%d probes, %d panels)",
       (int)ed->probes_.size(), ed->panels());

    /* Now make a noise and let the frame tick run. process() is called here
       rather than by an audio thread: what is being tested is the drain and
       the feed, not the threading, which dspstress covers. */
    synth.addNote(0, 60, 110);
    synth.addNote(0, 64, 110);
    synth.addNote(0, 67, 110);

    for (int w = 0; w < 200; w++)
        synth.process();

    pump(0.4);   /* several frame ticks */

    ok(drewSomething(ed->probes_[0].module, ed->probes_[0].inst),
       "the module drew something it would not have drawn unfed -- samples "
       "reached the screen");

    /* A reload renumbers every box and drops every tap. The probe has to come
       back on both counts, which is the whole reason it is keyed on names. */
    const int slotBefore = ed->probes_[0].slot;

    ok(ed->reload(), "the file reloads");

    pump(0.2);

    ok(ed->probes_.size() == 1, "the probe survives a reload");
    ok(ed->panels() == 1, "and so does its panel (%d)", ed->panels());
    ok(ed->probes_[0].slot >= 0,
       "and it has a tap again (%d, was %d)", ed->probes_[0].slot, slotBefore);

    /* A probe whose tap the engine dropped gets another one.
     *
     * The engine disarms every probe on a channel when a patch is loaded onto
     * it -- the node ids a probe holds are only meaningful against the tree
     * they were measured on. The editor is supposed to notice and re-arm on
     * the next frame. It could not: the tick skipped anything with no slot
     * before it reached the code that would have asked for one, so a probe
     * that lost its tap was silent for good and only a reload of the *editor*
     * brought it back.
     *
     * Provoked directly rather than by loading a patch, because a reload also
     * rebuilds the graph and would hide the thing being tested behind the
     * re-arm that reapplyProbes does anyway. */
    {
        ok(!ed->probes_.empty(), "a probe to drop the tap of");

        if (!ed->probes_.empty() && ed->probes_[0].slot >= 0)
        {
            const int had = ed->probes_[0].slot;

            synth.disarmProbe(had);
            synth.process();      /* let the audio side apply it */

            ok(synth.probe(had) == NULL, "the engine dropped the tap");

            pump(0.3);            /* several frame ticks */

            ok(!ed->probes_.empty() && ed->probes_[0].slot >= 0,
               "and the editor asked for another one (slot %d)",
               ed->probes_.empty() ? -1 : ed->probes_[0].slot);
        }
    }

    /* The enlarged view: the same instance, drawn bigger. */
    {
        const int panel = ed->firstPanel();

        ok(panel >= 0, "there is a panel to enlarge");

        if (panel >= 0)
        {
            ed->onProbeActivated(panel);

            ok(ed->enlarged_.size() == 1, "double-clicking it opens a window "
               "(%d)", (int)ed->enlarged_.size());

            /* Twice must not open two windows on one signal: they would be
               two views of one instance with no way to tell them apart. */
            ed->onProbeActivated(panel);

            ok(ed->enlarged_.size() == 1,
               "and doing it again raises that one rather than opening a "
               "second (%d)", (int)ed->enlarged_.size());

            pump(0.2);

            /* It has to reach the module. paintEnlarged looks the probe up by
               name every frame, so what is being checked here is that lookup
               -- an index cached when the window opened would still work
               today and break after the next reload. */
            if (ed->enlarged_.size() == 1)
            {
                Cairo::RefPtr<Cairo::ImageSurface> big =
                    Cairo::ImageSurface::create(Cairo::Surface::Format::ARGB32,
                                                400, 200);
                Cairo::RefPtr<Cairo::ImageSurface> blank =
                    Cairo::ImageSurface::create(Cairo::Surface::Format::ARGB32,
                                                400, 200);

                {
                    Cairo::RefPtr<Cairo::Context> cr =
                        Cairo::Context::create(big);

                    ed->paintEnlarged(cr, 400, 200, node, arg);
                }

                big->flush();
                blank->flush();

                ok(memcmp(big->get_data(), blank->get_data(),
                          (size_t)big->get_stride() * 200) != 0,
                   "and it draws through the module rather than staying "
                   "blank");
            }

            /* The title bar's close button, which is what close() sends.
             *
             * The lifecycle, not a crash: closing a window must leave it in
             * the list until a tick reaps it, and reopening must then work.
             * Deliberately not claimed as a use-after-free guard -- removing
             * the close-request handler passes this and passes under ASan
             * too, because gtkmm's wrapper holds its own reference and the
             * window survives GTK destroying it. The handler is there so the
             * list decides when a window goes; see NodeEditor.cpp. */
            if (ed->enlarged_.size() == 1)
            {
                ed->enlarged_[0].win->close();

                ok(ed->enlarged_.size() == 1,
                   "the close button hides the window rather than destroying "
                   "it under us");

                pump(0.3);

                ok(ed->enlarged_.empty(),
                   "and the next tick reaps it (%d left)",
                   (int)ed->enlarged_.size());

                /* Reopened, so the checks after this still have one. */
                ed->onProbeActivated(panel);
                pump(0.1);
            }
        }
    }

    /* Save and reopen. This is the property anyone would actually notice:
     * a probe put on a patch is still there tomorrow.
     *
     * Against a copy, so the corpus is never written to -- the editor saves to
     * the file it was opened from, and dsp/ts1.dsp is not that file's to
     * change. */
    {
        const string copy = "/tmp/editorcheck-save.dsp";

        {
            ifstream in(file, std::ios::binary);
            ofstream out(copy.c_str(), std::ios::binary | std::ios::trunc);

            out << in.rdbuf();
        }

        TestEditor *ed2 = Gtk::manage(new TestEditor(&synth));
        Gtk::Window *w2 = new Gtk::Window();

        w2->set_child(*ed2);
        w2->set_default_size(1000, 600);
        w2->present();

        pump(0.2);

        ok(ed2->open(copy, -1), "a second editor opens the copy");
        ok(ed2->armProbe(node, arg, visual), "and arms a probe on it");
        ok(ed2->save(), "and saves");

        pump(0.2);

        TestEditor *ed3 = Gtk::manage(new TestEditor(&synth));
        Gtk::Window *w3 = new Gtk::Window();

        w3->set_child(*ed3);
        w3->set_default_size(1000, 600);
        w3->present();

        pump(0.2);

        ok(ed3->open(copy, -1), "a third editor opens the saved file");

        ok(ed3->probes_.size() == 1,
           "the probe came back from the file (%d)",
           (int)ed3->probes_.size());
        ok(ed3->panels() == 1, "and so did its panel (%d)", ed3->panels());

        if (ed3->probes_.size() == 1)
        {
            ok(ed3->probes_[0].node == node && ed3->probes_[0].arg == arg &&
               ed3->probes_[0].visual == visual,
               "pointing where it did: %s.%s/%s",
               ed3->probes_[0].node.c_str(), ed3->probes_[0].arg.c_str(),
               ed3->probes_[0].visual.c_str());

            /* Opened with no channel, so there is nothing to tap -- and the
               panel has to be there regardless, or a probe would silently
               vanish from any patch not currently playing. */
            ok(ed3->probes_[0].slot < 0,
               "and not tapping anything, since nothing is playing it");
        }

        w2->set_visible(false);
        w3->set_visible(false);
        delete w2;
        delete w3;

        ::remove(copy.c_str());
    }

    /* A graph written inside a piece: opened from its text, and saved back
       through the piece rather than to a file -- there is none, and the
       name it is loaded under is not a path anything may be written to. */
    {
        string body;

        {
            ifstream in(file, std::ios::binary);

            body.assign((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
        }

        string saved;
        TestEditor *ed4 = Gtk::manage(new TestEditor(&synth));
        Gtk::Window *w4 = new Gtk::Window();

        w4->set_child(*ed4);
        w4->set_default_size(1000, 600);
        w4->present();

        pump(0.2);

        ok(ed4->openInline("pad#0.dsp", body, -1,
                           [&saved](const string &text, string &name, string &)
                           {
                               saved = text;
                               name = "pad#1.dsp";
                               return true;
                           }),
           "an editor opens a graph from the text of a piece");
        ok(ed4->armProbe(node, arg, visual), "and arms a probe on it");

        ed4->onSave();

        ok(saved.find("@probe") != string::npos,
           "Save hands the piece the edited text");
        ok(ed4->sourceFile() == "pad#1.dsp",
           "and the editor takes the name the graph is loaded under now");
        ok(!std::filesystem::exists("pad#0.dsp") &&
           !std::filesystem::exists("pad#1.dsp"),
           "and writes no file under either name");

        /* A node marked as grown is drawn otherwise than when it is not. */
        NodeGraph shown = ed4->graph();
        NodeCanvas canvas;
        string plain;

        canvas.setGraph(&shown);
        canvas.setZoom(1.0);

        for (const NodeGraph::Box &b : shown.boxes())
            if (!b.isIoSource && !b.isIoSink && !b.isControl && !b.isExpr &&
                !b.isProbe && b.attachedTo < 0)
                plain = b.name;

        const auto picture = [&canvas] ()
        {
            Cairo::RefPtr<Cairo::ImageSurface> s =
                Cairo::ImageSurface::create(Cairo::Surface::Format::ARGB32,
                                            1000, 600);
            Cairo::RefPtr<Cairo::Context> cr = Cairo::Context::create(s);

            canvas.drawGraph(cr, 1000, 600);
            s->flush();

            return string((const char *)s->get_data(),
                          (size_t)s->get_stride() * 600);
        };
        const string unmarked = picture();

        canvas.setMarked({ plain });

        ok(!plain.empty() && picture() != unmarked,
           "a node marked as grown is drawn as one");

        w4->set_visible(false);
        delete w4;
    }

    /* And disarming really lets go of all three. */
    ed->disarmProbe(0);

    ok(ed->probes_.empty(), "disarming removes the probe");
    ok(ed->panels() == 0, "and its panel (%d)", ed->panels());

    /* And the window that was drawing it. The tick is what notices, so this
       has to let one run -- a window left open would keep calling into an
       instance that has been closed. */
    pump(0.3);

    ok(ed->enlarged_.empty(),
       "and the enlarged window that was showing it (%d left)",
       (int)ed->enlarged_.size());

    /* And nothing is left ticking. An editor with no probes and no windows
       should cost exactly what it did before probes existed. */
    ok(!ed->probeTick_.connected(),
       "with no probes and no windows, the frame tick has stopped");

    {
        int armed = 0;

        for (int s = 0; s < synth.probeCount(); s++)
            if (synth.probe(s))
                armed++;

        ok(armed == 0, "and gives the engine's slot back (%d still armed)",
           armed);
    }

    window->set_visible(false);

    /* Deliberately destroyed: the destructor's ordering -- stop the tick,
       close the instances, then unload the modules -- is a real thing to get
       wrong, and running it under ASan is the only way anyone would find out.
       Gtk::manage means the editor goes with the window. */
    delete window;

    checkSelectionAfterSave(synth);
    checkScrollKept(synth, file);
    checkTabLeaves(synth, file);
    checkToolbarFits(synth);
    checkAddPlaced(synth, file);
    checkPan(synth, file);
    checkStripTip(synth);
    checkHeader(synth, file);
    checkRename(synth);
    checkExpression(synth);
    checkSelectionKept(synth);
    checkCanvasKeys(synth);
    checkWires(synth);
    checkFailedOpen(synth, file);
    checkLayoutRestored(synth, file);
    checkNoScratchFile(synth, file);
    checkLayoutUndone(synth, file);
    checkControlCommit(synth);
    checkWireCommit(synth);
    checkValueCommit(synth);
    checkFailedReparse(synth, file);
    checkRandomEdits(synth, pluginPath);
    checkUndo(synth);
    checkUndoLive(synth);
    checkInside(synth, getenv("THINK_DSP_PATH") ? getenv("THINK_DSP_PATH") : "dsp");
    checkSaveCorpus(synth, pluginPath);
    checkNodePanel(synth, file);
    checkEffectPanel(synth, pluginPath);
    checkPanelViewRows();
    checkPanelViewKnobs();
    checkEnvelope();

    return failures;
}

} /* namespace */

int main (int argc, char **argv)
{
    string pluginPath = PLUGIN_PATH;
    const char *file = NULL;

    for (int i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "-p")) { if (++i >= argc) return 2; pluginPath = argv[i]; }
        else { file = argv[i]; break; }
    }

    if (file == NULL)
    {
        printf("usage: %s [-p PATH] file.dsp\n\nNeeds a display; run under "
               "xvfb-run on a headless box.\n", argv[0]);
        return 2;
    }

    if (pluginPath.empty() || pluginPath[pluginPath.size() - 1] != '/')
        pluginPath += '/';

    /* Skip rather than fail where there is no display.
     *
     * This is a gate, so it is in the ctest list, and ctest runs in places
     * that have no X server -- a CI container, someone's build over ssh. The
     * alternative to skipping is either a red suite everywhere it cannot run,
     * or leaving it out of the suite entirely and having it rot. Saying so on
     * stdout is what keeps the skip from being silent.
     *
     * Checked before Gtk::Application::create rather than after, because GTK's
     * response to no display is to abort the process, which reads as a crash
     * rather than as a machine without a screen. */
    if (getenv("DISPLAY") == NULL && getenv("WAYLAND_DISPLAY") == NULL)
    {
        printf("skipped: no display (run under xvfb-run to exercise this)\n");
        return 0;
    }

    Glib::RefPtr<Gtk::Application> app =
        Gtk::Application::create("org.metaphonic.thinksynth.editorcheck",
                                 Gio::Application::Flags::NON_UNIQUE);

    int rc = 0;

    app->signal_activate().connect([&]() { rc = run(pluginPath, file); });

    app->run();

    printf("\n%d checks, %d failed\n", checks, failures);

    return rc;
}
