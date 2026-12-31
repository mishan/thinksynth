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

#include "Rules.h"

#include <glib.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace turnknob
{

static const double FULL_PX = 250;
static const double MOUSE_SLOP_PX = 2;
static const double TOUCH_SLOP_PX = 6;
static const double FINE = 0.1;
/* A finger this far to the side of its drag turns at full speed, and
   this far turns at a tenth. */
static const double NEAR_PX = 40;
static const double FAR_PX = 160;
static const double WHEEL_NOTCH_PX = 40;
static const double TAP_NEAR_PX = 30;

static int places (const Control &d)
{
    return std::clamp(d.decimals, 0, 12);
}

static int sign (double x)
{
    return (x > 0) - (x < 0);
}

/* Half goes up, as in JavaScript. */
static double roundUp (double x)
{
    const double low = std::floor(x);

    return x - low >= 0.5 ? low + 1 : low;
}

/* printf's rounding, but an exact half goes away from zero, as in
   JavaScript. `kind' is f for `digits' decimals, e for one digit more. Never
   the locale's decimal comma. */
static std::string rounded (double v, char kind, int digits)
{
    /* A half that is exact ends there: far more digits show it. */
    const int more = 40;
    char fmt[16], exact[400], out[400];

    g_snprintf(fmt, sizeof fmt, "%%.%d%c", digits + more, kind);
    g_ascii_formatd(exact, sizeof exact, fmt, v);

    const char *point = strchr(exact, '.');

    if (point != NULL && point[digits + 1] == '5' &&
        strspn(point + digits + 2, "0") >= (size_t)more - 1)
        v = std::nextafter(v, v < 0 ? -HUGE_VAL : HUGE_VAL);

    g_snprintf(fmt, sizeof fmt, "%%.%d%c", digits, kind);
    g_ascii_formatd(out, sizeof out, fmt, v);

    return out;
}

static double toDecimals (const Control &d, double v)
{
    const double r = std::isfinite(v)
        ? g_ascii_strtod(rounded(v, 'f', places(d)).c_str(), NULL) : v;

    return d.widens ? r : std::min(d.max, std::max(d.min, r));
}

static double held (const Control &d, double v)
{
    return std::min(d.max, std::max(d.min, v));
}

Travel travelOf (const Control &d)
{
    if ((d.travel == Travel::RATIO && d.min > 0) ||
        (d.travel == Travel::CUBED && d.min == 0))
        return d.travel;

    return Travel::EVEN;
}

double posOf (const Control &d, double v)
{
    if (!(d.max > d.min))
        return 0;

    const double x = held(d, v);
    const Travel travel = travelOf(d);

    if (travel == Travel::RATIO)
        return std::clamp(std::log(x / d.min) / std::log(d.max / d.min),
                          0.0, 1.0);

    const double even = (x - d.min) / (d.max - d.min);

    return travel == Travel::CUBED ? std::cbrt(even) : even;
}

double valueAt (const Control &d, double p)
{
    if (p <= 0)
        return d.min;
    if (p >= 1)
        return d.max;

    switch (travelOf(d))
    {
        case Travel::RATIO:
            return d.min * std::pow(d.max / d.min, p);
        case Travel::CUBED:
            return d.max * std::pow(p, 3);
        default:
            return d.min + (d.max - d.min) * p;
    }
}

double turn (const Control &d, double p, bool fine)
{
    if (p <= 0 || !(d.max > d.min))
        return d.min;
    if (p >= 1)
        return d.max;

    double v = valueAt(d, p);

    if (d.step != 0)
        v = d.min + roundUp((v - d.min) / d.step) * d.step;
    else if (travelOf(d) != Travel::EVEN)
        v = g_ascii_strtod(rounded(v, 'e', fine ? 3 : 2).c_str(), NULL);
    else
    {
        /* Part of the range, not of the value, so a range with a zero in
           it is as fine there as anywhere. The nudge keeps an exact power
           of ten from falling to the one below. */
        const double part = (d.max - d.min) / (fine ? 500 : 60);
        const double grid =
            std::pow(10, std::floor(std::log10(part) + 1e-9));

        v = roundUp(v / grid) * grid;
    }

    return toDecimals(d, v);
}

/* Rounding, a travel that is very flat here, or a step finer than what shows
   can swallow a key; it moves by the smallest change that shows. */
static double atLeast (const Control &d, double v, int dir, double next,
                       double step)
{
    const double smallest = std::pow(10, -places(d));

    return (next - v) * dir < std::min(step, smallest) * (1 - 1e-6)
         ? toDecimals(d, v + dir * smallest) : next;
}

double keyed (const Control &d, double v, Key key, bool shift)
{
    if (key == Key::HOME)
        return d.min;
    if (key == Key::END)
        return d.max;
    if (key == Key::RESET)
        return held(d, d.home);

    const int dir = key == Key::UP || key == Key::PAGE_UP ? 1 : -1;
    const bool page = key == Key::PAGE_UP || key == Key::PAGE_DOWN;

    if (d.step != 0)
    {
        const double steps = page
            ? std::max(1.0, roundUp((d.max - d.min) / 10 / d.step)) : 1;
        const double n = roundUp((v - d.min) / d.step + dir * steps);

        return atLeast(d, v, dir, toDecimals(d, d.min + n * d.step), d.step);
    }

    const double by = page ? 0.1 : shift ? 0.001 : 0.01;
    /* The hair more makes a step of exactly half the rounding grid go the
       way it was pressed, down as well as up. */
    const double next = turn(d, posOf(d, v) + dir * by * (1 + 1e-9), shift);

    return atLeast(d, v, dir, next, HUGE_VAL);
}

Drag dragStart (const Control &d, double v, double x, double y, bool touch,
                double up)
{
    Drag drag;

    drag.x = x;
    drag.y = y;
    drag.touch = touch;
    drag.up = up;
    drag.p = posOf(d, v);

    return drag;
}

std::optional<double> dragMove (const Control &d, Drag &drag, double x,
                                double y, bool fine)
{
    const double dx = x - drag.x;
    const double dy = y - drag.y;
    const double moved = drag.up != 0 ? -dy : drag.touch ? dx : dx - dy;
    const double across = std::fabs(drag.up != 0 ? dx : dy);
    const double slop = drag.touch ? TOUCH_SLOP_PX : MOUSE_SLOP_PX;

    /* A finger going more across than along is scrolling. */
    const double start = drag.touch ? std::max(slop, across) : slop;

    if (!drag.moving && std::fabs(moved) <= start)
        return std::nullopt;

    const double from = drag.moving ? drag.moved : sign(moved) * start;
    double speed = 1;

    if (drag.touch)
        speed = 1 - std::clamp((across - NEAR_PX) / (FAR_PX - NEAR_PX),
                               0.0, 1.0) * (1 - FINE);
    if (fine)
        speed = FINE;

    drag.p = std::clamp(drag.p + (moved - from) * speed /
                        (drag.up != 0 ? drag.up : FULL_PX), 0.0, 1.0);
    drag.moved = moved;
    drag.moving = true;

    return turn(d, drag.p, speed < 1);
}

/* A mouse's notch is one step however far the system says it went; a
   touchpad's small moves add up to one. */
int wheelStep (double &had, double pixels)
{
    const double sum = (had * pixels < 0 ? 0 : had) +
        std::clamp(pixels, -WHEEL_NOTCH_PX, WHEEL_NOTCH_PX);

    if (std::fabs(sum) < WHEEL_NOTCH_PX)
    {
        had = sum;
        return 0;
    }
    had = 0;

    return sign(sum);
}

static std::string lower (const std::string &s)
{
    char *low = g_utf8_strdown(s.c_str(), -1);
    const std::string got = low;

    g_free(low);

    return got;
}

static std::string trimmed (const std::string &s)
{
    const char *from = s.c_str(), *to = from + s.size();

    while (from < to && g_unichar_isspace(g_utf8_get_char(from)))
        from = g_utf8_next_char(from);
    while (to > from)
    {
        const char *last = g_utf8_prev_char(to);

        if (!g_unichar_isspace(g_utf8_get_char(last)))
            break;
        to = last;
    }

    return std::string(from, to);
}

/* A comma is a decimal point, as some keypads have no other, except in
   1,500, which could be either. */
std::optional<double> parse (const Control &d, const std::string &typed)
{
    if (!g_utf8_validate(typed.data(), (gssize)typed.size(), NULL))
        return std::nullopt;

    const std::string text = trimmed(typed);
    const char *const digits = "0123456789";
    const size_t start = text.find_first_of("+-") == 0 ? 1 : 0;
    const size_t whole = strspn(text.c_str() + start, digits);
    size_t at = start + whole, part = 0;
    const char mark = at < text.size() ? text[at] : '\0';

    if (mark == '.' || mark == ',')
    {
        part = strspn(text.c_str() + at + 1, digits);

        if (whole > 0 || part > 0)
            at += 1 + part;
    }
    if (whole + part == 0 ||
        (mark == ',' && part == 3 && whole >= 1 && whole <= 3 &&
         text[start] != '0'))
        return std::nullopt;

    std::string spelled = text.substr(0, at);

    std::replace(spelled.begin(), spelled.end(), ',', '.');

    const std::string said = lower(trimmed(text.substr(at)));
    const std::string unit = lower(d.unit);
    double times;

    if (said.empty() || said == unit || said == lower(d.unitLong))
        times = 1;
    else if (said == "k" || said == "k" + unit)
        times = 1000;
    else if (unit == "ms" && said == "s")
        times = 1000;
    else if ((unit == "s" && said == "ms") || (unit == "khz" && said == "hz"))
        times = 0.001;
    else
        return std::nullopt;

    const double v = g_ascii_strtod(spelled.c_str(), NULL) * times;

    return std::isfinite(v) ? std::optional<double>(toDecimals(d, v))
                            : std::nullopt;
}

/* Never with an exponent, however small. */
std::string number (const Control &d, double v)
{
    std::string s = rounded(v, 'f', places(d));

    if (s.find('.') != std::string::npos)
    {
        s.erase(s.find_last_not_of('0') + 1);
        if (s.back() == '.')
            s.pop_back();
    }

    return s == "-0" ? "0" : s;
}

std::string format (const Control &d, double v, bool spoken)
{
    const std::string &unit = spoken && !d.unitLong.empty() ? d.unitLong
                                                            : d.unit;

    return unit.empty() ? number(d, v) : number(d, v) + " " + unit;
}

Marks marks (const Control &d, double v)
{
    Marks m;
    const double steps = d.step != 0
        ? std::floor((d.max - d.min) / d.step + 1e-6) : 0;

    if (steps >= 1 && steps <= 24)
        for (int i = 0; i <= (int)steps; i++)
            m.ticks.push_back(posOf(d, d.min + i * d.step));

    m.p = posOf(d, v);
    m.p0 = d.min < 0 && d.max > 0 ? posOf(d, 0) : 0;
    m.pd = posOf(d, d.home);

    return m;
}

bool isSecondTap (const Tap &last, const Tap &now)
{
    return last.touch && now.touch && !last.moved && !now.moved &&
           now.at - last.at < TAP_AGAIN_MS &&
           std::hypot(now.x - last.x, now.y - last.y) < TAP_NEAR_PX;
}

/* The value as it was given, which may lie outside the range. */
static double heldOf (const Control &d, const State &s)
{
    return s.value.value_or(d.home);
}

double shown (const Control &d, const State &s)
{
    return d.widens ? heldOf(d, s) : held(d, heldOf(d, s));
}

Control rangeOf (const Control &d, const State &s)
{
    if (!d.widens)
        return d;

    const double now = heldOf(d, s);
    Control r = d;

    r.widens = false;
    r.min = std::min({ d.min, d.home, now, s.low.value_or(now) });
    r.max = std::max({ d.max, d.home, now, s.high.value_or(now) });

    /* Widening by whole steps keeps the detents where they were. */
    if (d.step != 0 && r.min < d.min)
        r.min = d.min - std::ceil((d.min - r.min) / d.step - 1e-9) * d.step;

    return r;
}

static void hold (State &s, std::optional<double> v)
{
    s.value = v;

    if (v)
    {
        s.low = std::min(*v, s.low.value_or(*v));
        s.high = std::max(*v, s.high.value_or(*v));
    }
}

Events begin (State &s, const Control &d, Act::Kind kind)
{
    const Events heard = end(s, d);

    if (!s.locked)
        s.act = Act{ kind, heldOf(d, s), s.value, false };

    return heard;
}

Events set (State &s, const Control &d, double v)
{
    const Control range = rangeOf(d, s);

    if (!s.act || s.act->dead || !(range.max >= range.min) ||
        v == heldOf(d, s) || v == shown(d, s))
        return {};

    hold(s, v);

    return { Event::INPUT };
}

Events undo (State &s, const Control &d)
{
    if (!s.act || s.act->dead)
        return {};

    const double before = shown(d, s);

    s.value = s.act->was;
    s.act->dead = true;

    return shown(d, s) == before ? Events() : Events{ Event::INPUT };
}

Events end (State &s, const Control &d)
{
    if (!s.act)
        return {};

    const bool changed = heldOf(d, s) != s.act->from;

    s.act.reset();

    return changed ? Events{ Event::CHANGE } : Events();
}

void code (State &s, std::optional<double> v)
{
    if (s.act && s.act->kind != Act::KEY && s.act->kind != Act::RESET)
        return;

    hold(s, v);
}

Events lock (State &s, const Control &d, bool locked)
{
    const Events heard = locked ? end(s, d) : Events();

    s.locked = locked;

    return heard;
}

Events wheel (State &s, const Control &d, double pixels, bool fine)
{
    if (s.locked || (s.act && s.act->kind != Act::WHEEL))
        return {};

    Events heard = s.act ? Events() : begin(s, d, Act::WHEEL);
    const int dir = wheelStep(s.wheel, pixels);

    if (dir != 0)
        for (Event e : set(s, d, keyed(rangeOf(d, s), shown(d, s),
                                       dir > 0 ? Key::UP : Key::DOWN, fine)))
            heard.push_back(e);

    return heard;
}

Events blur (State &s, const Control &d)
{
    const Events heard = s.act && s.act->kind == Act::WHEEL ? end(s, d)
                                                            : Events();

    s.wheel = 0;

    return heard;
}

}
