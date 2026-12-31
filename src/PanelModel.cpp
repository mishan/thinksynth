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

#include "config.h"

#include <stdio.h>
#include <stdlib.h>

#include <cmath>

#include "think.h"
#include "thUnits.h"

#include "JsonOut.h"
#include "PanelModel.h"

int thPanel::indexOf (const string &id) const
{
    for (size_t i = 0; i < rows.size(); i++)
        if (rows[i].id == id)
            return (int)i;

    return -1;
}

const thPanelRow *thPanel::find (const string &id) const
{
    const int at = indexOf(id);

    return (at < 0) ? NULL : &rows[at];
}

thPanelResult thPanelResult::refuse (const string &why)
{
    thPanelResult r;

    r.ok = false;
    r.changed = false;
    r.why = why;

    return r;
}

thPanelResult thPanelResult::echo (void)
{
    thPanelResult r;

    r.changed = false;

    return r;
}

/* The rate the loader folded at. See the header. */
static long displayRate (void)
{
    thSynth *synth = thSynth::instance();

    return synth ? synth->getSampleRate() : TH_SAMPLE;
}

/* And the tempo `beats' are folded at. */
static double displayTempo (void)
{
    thSynth *synth = thSynth::instance();

    return synth ? synth->tempo() : 120;
}

double thPanelToDisplay (double raw, const string &units)
{
    return thUnfoldUnit(raw, units, displayRate(), displayTempo());
}

double thPanelFromDisplay (double shown, const string &units)
{
    return thFoldUnit(shown, units, displayRate(), displayTempo());
}

int thPanelDecimals (double hi)
{
    const double m = fabs(hi);

    if (m >= 1000) return 0;
    if (m >= 100)  return 1;
    if (m >= 10)   return 2;

    return 4;
}

/* Narrow enough to read as a column, wide enough for the widest value in
   the range. Six is the floor: a box sized to "0.50" beside one sized to
   "882000" reads as a mistake, and nothing useful fits in fewer. */
static const int PANEL_MIN_VALUE_CHARS = 6;

int thPanelValueChars (double hi, int decimals)
{
    const double m = fabs(hi);

    /* A range with no finite end has nothing to say about how wide a box
       should be, and asking it does not merely give a poor answer -- the
       count below never comes back from one, since inf / 10 is inf. Reachable
       from a file: `@x.max = inf' is a number a .dsp may write, and so is one
       big enough to have overflowed the float it was read into. */
    if (!std::isfinite(m))
        return PANEL_MIN_VALUE_CHARS;

    int intDigits = 1;

    for (double left = m; left >= 10; left /= 10)
        intDigits++;

    /* integer part, the point and its decimals, and one for a minus sign */
    const int chars = intDigits + (decimals ? decimals + 1 : 0) + 1;

    return chars < PANEL_MIN_VALUE_CHARS ? PANEL_MIN_VALUE_CHARS : chars;
}

bool thPanelNumberIn (const string &text, double &out)
{
    const char *s = text.c_str();
    char *end = NULL;

    const double v = strtod(s, &end);

    /* Before the blanks are skipped, not after: skipping first moves `end'
       off `s' whether or not a digit was read, so "" and "   " both come out
       as a good 0. */
    if (end == s)
        return false;

    while (*end == ' ' || *end == '\t')
        end++;

    if (*end != '\0' || !std::isfinite(v))
        return false;

    out = v;

    return true;
}

string thPanelSpell (double value, int decimals)
{
    char buf[64];

    if (decimals < 0)
        decimals = 0;
    else if (decimals > 12)
        decimals = 12;

    /* %f rather than %g: a panel's numbers line up in a column, and an
       exponent in the middle of one is unreadable. A range wide enough for
       %g to reach for one has no decimals by then anyway. */
    snprintf(buf, sizeof buf, "%.*f", decimals, value);

    /* -0 is a value nothing means and every rounding of a small negative
       produces. */
    if (buf[0] == '-' && strspn(buf + 1, "0.") == strlen(buf + 1))
        return buf + 1;

    return buf;
}

int thPanelChoiceIndex (const vector<pair<string, int> > &choices,
                        double value)
{
    const int want = (int)value;

    for (size_t i = 0; i < choices.size(); i++)
        if (choices[i].second == want)
            return (int)i;

    return -1;
}

thPanelBuilder::thPanelBuilder (void)
{
}

void thPanelBuilder::add (const thPanelRow &row, const string &declared,
                          const string &inferred)
{
    rows_.push_back(row);
    groups_.push_back(declared.empty() ? inferred : declared);
    declared_.push_back(!declared.empty());
}

/* ---- the readout ---------------------------------------------------- */

string thPanelToJson (const thPanel &panel)
{
    string out;

    out += "{\"kind\":";
    jsonInt(out, panel.kind);
    out += ",\"a\":";
    jsonInt(out, panel.a);
    out += ",\"b\":";
    jsonInt(out, panel.b);
    out += ",\"shape\":";
    jsonUnsigned(out, panel.shape);
    out += ",\"title\":";
    jsonString(out, panel.title);
    out += ",\"subtitle\":";
    jsonString(out, panel.subtitle);

    out += ",\"groups\":[";

    for (size_t i = 0; i < panel.groupOrder.size(); i++)
    {
        if (i)
            out += ',';

        jsonString(out, panel.groupOrder[i]);
    }

    out += "],\"named\":";
    out += panel.named ? "true" : "false";
    out += ",\"knobs\":[";

    for (size_t i = 0; i < panel.knobs.size(); i++)
    {
        if (i)
            out += ',';

        jsonString(out, panel.knobs[i]);
    }

    out += "],\"rows\":[";

    for (size_t i = 0; i < panel.rows.size(); i++)
    {
        const thPanelRow &row = panel.rows[i];

        if (i)
            out += ',';

        out += "{\"kind\":";
        jsonInt(out, row.kind);
        out += ",\"id\":";
        jsonString(out, row.id);
        out += ",\"label\":";
        jsonString(out, row.label);
        out += ",\"desc\":";
        jsonString(out, row.desc);
        out += ",\"group\":";
        jsonString(out, row.group);
        out += ",\"units\":";
        jsonString(out, row.units);
        out += ",\"stage\":";
        jsonString(out, row.stage);
        out += ",\"value\":";
        jsonNumber(out, row.value);

        if (std::isfinite(row.home))
        {
            out += ",\"home\":";
            jsonNumber(out, row.home);
        }

        out += ",\"text\":";
        jsonString(out, row.text);
        out += ",\"lo\":";
        jsonNumber(out, row.lo);
        out += ",\"hi\":";
        jsonNumber(out, row.hi);
        out += ",\"step\":";
        jsonNumber(out, row.step);
        out += ",\"decimals\":";
        jsonInt(out, row.decimals);
        out += ",\"valueChars\":";
        jsonInt(out, row.valueChars);
        out += ",\"knob\":";
        jsonString(out, row.knob);
        out += ",\"editable\":";
        out += row.editable ? "true" : "false";
        out += ",\"bindable\":";
        out += row.bindable ? "true" : "false";
        out += ",\"bounded\":";
        out += row.bounded ? "true" : "false";

        out += ",\"unitChoices\":[";

        for (size_t u = 0; u < row.unitChoices.size(); u++)
        {
            if (u)
                out += ',';

            jsonString(out, row.unitChoices[u]);
        }

        out += "],\"choices\":[";

        for (size_t c = 0; c < row.choices.size(); c++)
        {
            if (c)
                out += ',';

            out += "{\"name\":";
            jsonString(out, row.choices[c].first);
            out += ",\"value\":";
            jsonInt(out, row.choices[c].second);
            out += '}';
        }

        out += "]}";
    }

    out += "],\"actions\":[";

    for (size_t i = 0; i < panel.actions.size(); i++)
    {
        if (i)
            out += ',';

        out += "{\"id\":";
        jsonString(out, panel.actions[i].id);
        out += ",\"label\":";
        jsonString(out, panel.actions[i].label);
        out += ",\"enabled\":";
        out += panel.actions[i].enabled ? "true" : "false";
        out += '}';
    }

    out += "]}";

    return out;
}

/* Structure, hashed: what a shell has to rebuild its widgets for.
 *
 * Everything a row *holds* is left out on purpose -- a value, a spelling, a
 * selected choice. Those move constantly and pushing them into the widgets
 * that already exist is the whole reason this number is separate from the
 * panel. What is in it is what a widget is made of: which rows there are, in
 * what order, drawn how, whether each is offered or only shown, and the
 * numbers a control is built out of.
 *
 * That last is easy to leave out and wrong to: a slider's travel, its step
 * and the width of its value box are all cut into the widget when it is
 * made, and none of them can be pushed into one afterwards. Two patches
 * whose rows have the same names and differ only in `.max' are two different
 * panels, and a shell told they were the same would leave a 0..1 four-decimal
 * slider standing in front of a parameter that runs to 2000. */
static void hashInto (unsigned &h, const string &s)
{
    for (size_t i = 0; i < s.size(); i++)
    {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }

    h ^= '\n';
    h *= 16777619u;
}

static void hashInto (unsigned &h, int n)
{
    hashInto(h, to_string(n));
}

/* Spelled at full precision rather than hashed as bytes. %.17g is the same
   seventeen digits for the same double under either toolchain and tells two
   different doubles apart, which the layout of one's bytes is not something
   to assume about a second compiler. */
static void hashInto (unsigned &h, double v)
{
    char buf[40];

    snprintf(buf, sizeof(buf), "%.17g", v);

    hashInto(h, string(buf));
}

void thPanelBuilder::finish (thPanel &panel) const
{
    vector<string> order;   /* groups, in the order they were first seen */
    vector<int> count;      /* how many rows each has */

    for (size_t i = 0; i < rows_.size(); i++)
    {
        if (groups_[i].empty())
            continue;

        size_t g = 0;

        while (g < order.size() && order[g] != groups_[i])
            g++;

        if (g == order.size())
        {
            order.push_back(groups_[i]);
            count.push_back(0);
        }

        count[g]++;
    }

    /* Each row's group after the groups of one have been dissolved, which is
       what the rest of this works from. */
    vector<string> kept(rows_.size());

    for (size_t i = 0; i < rows_.size(); i++)
        for (size_t g = 0; g < order.size(); g++)
            if (order[g] == groups_[i] && count[g] > 1)
                kept[i] = groups_[i];

    panel.named = false;

    for (size_t i = 0; i < rows_.size(); i++)
        if (declared_[i] && !kept[i].empty())
            panel.named = true;

    panel.groupOrder.clear();
    panel.rows.clear();

    for (size_t g = 0; g < order.size(); g++)
        if (count[g] > 1)
            panel.groupOrder.push_back(order[g]);

    /* Loose first, then each surviving group's rows together. A row whose
       group was dissolved keeps its place among the loose ones rather than
       being appended after them, so a group of one does not reorder the
       panel around it. */
    for (int pass = -1; pass < (int)panel.groupOrder.size(); pass++)
    {
        const string want = (pass < 0) ? string() : panel.groupOrder[pass];

        for (size_t i = 0; i < rows_.size(); i++)
        {
            if (kept[i] != want)
                continue;

            thPanelRow row = rows_[i];

            row.group = want;

            panel.rows.push_back(row);
        }
    }

    unsigned h = 2166136261u;

    for (size_t i = 0; i < panel.rows.size(); i++)
    {
        const thPanelRow &row = panel.rows[i];

        hashInto(h, row.id);
        hashInto(h, (int)row.kind);
        hashInto(h, row.group);
        hashInto(h, row.label);
        hashInto(h, row.units);
        hashInto(h, row.stage);
        hashInto(h, row.editable ? 1 : 0);
        hashInto(h, row.bindable ? 1 : 0);
        hashInto(h, row.bounded ? 1 : 0);
        hashInto(h, row.knob);
        hashInto(h, row.lo);
        hashInto(h, row.hi);
        hashInto(h, row.step);
        hashInto(h, row.decimals);
        hashInto(h, row.valueChars);
        hashInto(h, (int)row.choices.size());

        for (size_t c = 0; c < row.choices.size(); c++)
        {
            hashInto(h, row.choices[c].first);
            hashInto(h, row.choices[c].second);
        }

        for (size_t u = 0; u < row.unitChoices.size(); u++)
            hashInto(h, row.unitChoices[u]);
    }

    /* The knobs, because a row's binding menu is made of them: declaring one
       while a stage panel is open is a widget the panel does not have yet,
       and a shell that did not rebuild would go on offering the old list. */
    for (size_t i = 0; i < panel.knobs.size(); i++)
        hashInto(h, panel.knobs[i]);

    for (size_t i = 0; i < panel.actions.size(); i++)
    {
        hashInto(h, panel.actions[i].id);
        hashInto(h, panel.actions[i].enabled ? 1 : 0);
    }

    panel.shape = h;
}
