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
 * Answers what knob/gtkcheck.mjs asks of the rules and the drawing, a line
 * for a line. Fields are parted by tabs; text is percent-encoded.
 */

#include "Draw.h"

#include <glib.h>

#include <cstdio>
#include <iostream>
#include <stdexcept>

using namespace turnknob;

static std::vector<std::string> fields;
static size_t at;

static std::string text (void)
{
    if (at >= fields.size())
        throw std::runtime_error("too few fields");

    char *plain = g_uri_unescape_string(fields[at++].c_str(), NULL);

    if (plain == NULL)
        throw std::runtime_error("bad text");

    const std::string got = plain;

    g_free(plain);

    return got;
}

static double num (void)
{
    const std::string s = text();
    char *end = NULL;
    const double v = g_ascii_strtod(s.c_str(), &end);

    if (s.empty() || *end != '\0')
        throw std::runtime_error("not a number: " + s);

    return v;
}

static Control control (void)
{
    Control d;

    d.min = num();
    d.max = num();
    d.step = num();
    d.decimals = (int)num();
    d.home = num();

    const std::string travel = text();

    d.travel = travel == "ratio" ? Travel::RATIO
             : travel == "cubed" ? Travel::CUBED : Travel::EVEN;
    d.widens = num() != 0;
    d.unit = text();
    d.unitLong = text();

    return d;
}

static std::string spelled (double v)
{
    char buf[G_ASCII_DTOSTR_BUF_SIZE];

    return g_ascii_dtostr(buf, sizeof buf, v);
}

static std::string encoded (const std::string &s)
{
    char *out = g_uri_escape_string(s.c_str(), NULL, FALSE);
    const std::string got = out;

    g_free(out);

    return got;
}

static Key keyNamed (const std::string &name)
{
    static const char *const names[] = { "ArrowUp", "ArrowDown", "PageUp",
                                         "PageDown", "Home", "End",
                                         "Delete" };

    for (int i = 0; i < 7; i++)
        if (name == names[i])
            return (Key)i;

    throw std::runtime_error("no key " + name);
}

static std::string acts (void)
{
    static const char *const kinds[] = { "drag", "wheel", "typing", "key",
                                         "reset" };
    Control d = control();
    State s;
    std::string out;

    while (at < fields.size())
    {
        const std::string op = text();
        const std::string arg = text();
        const double v = g_ascii_strtod(arg.c_str(), NULL);
        Events heard;

        if (op == "begin")
        {
            int kind = 0;

            while (arg != kinds[kind])
                if (++kind == 5)
                    throw std::runtime_error("no act " + arg);
            heard = begin(s, d, (Act::Kind)kind);
        }
        else if (op == "set")
            heard = set(s, d, v);
        else if (op == "code")
            code(s, arg == "none" ? std::nullopt : std::optional<double>(v));
        else if (op == "lock")
            heard = lock(s, d, v != 0);
        else if (op == "wheel")
            heard = wheel(s, d, v);
        else if (op == "undo")
            heard = undo(s, d);
        else if (op == "end")
            heard = end(s, d);
        else if (op == "blur")
            heard = blur(s, d);
        else if (op == "min")
            d.min = v;
        else if (op == "max")
            d.max = v;
        else if (op != "range")
            throw std::runtime_error("no op " + op);

        const Control r = rangeOf(d, s);

        out += (out.empty() ? "" : "\t") + spelled(shown(d, s)) + "\t" +
               spelled(r.min) + "\t" + spelled(r.max) + "\t";
        for (Event e : heard)
            out += e == Event::INPUT ? "i" : "c";
        out += ".";
    }

    return out;
}

static std::string drawing (void)
{
    static const char *const colors[] = { "none", "cap", "low", "high",
                                          "edge", "ink", "val" };
    const std::string shape = text();
    const bool locked = num() != 0;
    Marks m;
    std::string out;

    m.p = num();
    m.p0 = num();
    m.pd = num();
    while (at < fields.size())
        m.ticks.push_back(num());

    for (const Op &o : shape == "fader" ? faderOps(m, locked)
             : shape == "bar" ? barOps(m)
             : knobOps(shape == "l" ? Size::L : shape == "s" ? Size::S
                                              : Size::M, m, locked))
    {
        static const char *const shapes[] = { "circle", "arc", "line" };

        out += (out.empty() ? "" : "\t") + std::string(shapes[o.shape]) +
               "\t" + colors[(int)o.fill] + "\t" + colors[(int)o.stroke] +
               "\t" + (o.round ? "1" : "0");
        for (double v : { o.x, o.y, o.r, o.a0, o.a1, o.x2, o.y2, o.w })
            out += "\t" + spelled(v);
    }

    return out;
}

static std::string answer (void)
{
    const std::string what = text();

    if (what == "acts")
        return acts();
    if (what == "draw")
        return drawing();
    if (what == "tap")
    {
        Tap tap[2];

        for (Tap &t : tap)
        {
            t.touch = num() != 0;
            t.at = num();
            t.x = num();
            t.y = num();
            t.moved = num() != 0;
        }

        return isSecondTap(tap[0], tap[1]) ? "1" : "0";
    }
    if (what == "wheelstep")
    {
        double held = num();
        const int dir = wheelStep(held, num());

        return spelled(held) + "\t" + spelled(dir);
    }

    const Control d = control();

    if (what == "parse")
    {
        const std::optional<double> v = parse(d, text());

        return v ? spelled(*v) : "none";
    }

    const double v = num();

    if (what == "pos")
        return spelled(posOf(d, v));
    if (what == "at")
        return spelled(valueAt(d, v));
    if (what == "turn")
        return spelled(turn(d, v, num() != 0));
    if (what == "text")
        return encoded(format(d, v)) + "\t" + encoded(format(d, v, true));
    if (what == "key")
    {
        const Key key = keyNamed(text());

        return spelled(keyed(d, v, key, num() != 0));
    }
    if (what == "marks")
    {
        const Marks m = marks(d, v);
        std::string out = spelled(m.p) + "\t" + spelled(m.p0) + "\t" +
                          spelled(m.pd);

        for (double t : m.ticks)
            out += "\t" + spelled(t);

        return out;
    }
    if (what == "drag")
    {
        const bool touch = num() != 0;
        Drag drag = dragStart(d, v, 0, 0, touch, num());
        std::string out;

        while (at < fields.size())
        {
            const double x = num(), y = num();
            const std::optional<double> got =
                dragMove(d, drag, x, y, num() != 0);

            out += (out.empty() ? "" : "\t") + (got ? spelled(*got) : "none");
        }

        return out;
    }

    throw std::runtime_error("no question " + what);
}

int main (void)
{
    std::string line;

    try
    {
        while (std::getline(std::cin, line))
        {
            fields.clear();
            at = 0;
            for (size_t from = 0, to = 0; to != std::string::npos;
                 from = to + 1)
            {
                to = line.find('\t', from);
                fields.push_back(line.substr(from, to - from));
            }
            puts(answer().c_str());
        }
    }
    catch (const std::exception &e)
    {
        fprintf(stderr, "%s: %s\n", e.what(), line.c_str());
        return 1;
    }

    return 0;
}
