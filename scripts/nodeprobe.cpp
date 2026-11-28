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

/* nodeprobe -- one DSP node, played alone, its outputs written out.
 *
 *   nodeprobe -p PLUGINS --node osc::jet --set jet=0.32
 *             --ramp freq=220,440,1 --step pressure=0,0.85,0.1
 *             --watch out --rate 48000 --window 256 --seconds 2
 *             -o out.wav --json -
 *
 * What a model building a node wants to hear before it is in a patch: a
 * pitch held or swept, a breath stepped, a NaN put in. Each input is a
 * constant (--set, which may be nan or inf), a line from one value to
 * another over some seconds and held there (--ramp), or one value until
 * some seconds and another after (--step); the rest are held at their
 * default. Ramps and steps are written each window into a math::add the
 * input is wired from, so the input is a wire, as in a graph, and the
 * values are exact. The node is prepared as a voice is, so what a plugin
 * builds or reserves for a voice is there before its first window.
 *
 * The WAV is 32-bit float, one channel a watched output, so a NaN or a
 * value past full scale is written as it came. The JSON says what was
 * rendered, each arg's units, and how many samples of each output were
 * not finite. A refusal -- a node not in the plugin path, an arg it does
 * not have, a value that is not a number -- is `ok' false, exit 2.
 */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <cmath>
#include <regex>
#include <string>
#include <vector>

#include "think.h"

using std::string;
using std::vector;

namespace
{

/* At most this many samples an output, and this many outputs. */
const unsigned MOST_SAMPLES = 1u << 21;
const size_t MOST_WATCHES = 2;

struct Drive
{
    string arg;
    enum { RAMP, STEP } kind;
    float from, to, seconds;
};

string quote (const string &s)
{
    string out = "\"";

    for (char c : s)
    {
        if (c == '"' || c == '\\')
            out += '\\';
        if ((unsigned char)c < 0x20)
            out += ' ';
        else
            out += c;
    }

    return out + "\"";
}

void refuse (const string &why, FILE *json)
{
    if (json)
        fprintf(json, "{\"ok\":false,\"error\":%s}\n", quote(why).c_str());
    else
        fprintf(stderr, "nodeprobe: %s\n", why.c_str());

    exit(2);
}

/* A number the way --set takes one: nan and inf by name. */
bool number (const string &s, float &v)
{
    if (s == "nan")
        v = NAN;
    else if (s == "inf")
        v = INFINITY;
    else if (s == "-inf")
        v = -INFINITY;
    else
    {
        char *end = NULL;

        v = strtof(s.c_str(), &end);

        if (s.empty() || *end != '\0' || !std::isfinite(v))
            return false;
    }

    return true;
}

/* "arg=a,b,c" into the arg and its three numbers. */
bool triple (const string &s, string &arg, float v[3])
{
    const size_t eq = s.find('=');

    if (eq == string::npos)
        return false;

    arg = s.substr(0, eq);

    string rest = s.substr(eq + 1);

    for (int k = 0; k < 3; k++)
    {
        const size_t comma = rest.find(',');
        const string part = rest.substr(0, comma);

        if (!number(part, v[k]) || !std::isfinite(v[k]) || (k < 2) == (comma == string::npos))
            return false;

        rest = comma == string::npos ? "" : rest.substr(comma + 1);
    }

    return v[2] >= 0;
}

float driven (const Drive &d, double t)
{
    if (d.kind == Drive::STEP)
        return t < d.seconds ? d.from : d.to;

    const double f = d.seconds > 0 ? std::min(1.0, t / d.seconds) : 1;

    /* In double and weighted, so two ends near float's range do not
       overflow in their difference. */
    return f >= 1 ? d.to : (float)((1 - f) * (double)d.from + f * (double)d.to);
}

/* 32-bit float, one channel each, interleaved. */
bool writeFloatWav (const string &path, const vector< vector<float> > &ch,
                    unsigned rate)
{
    FILE *f = fopen(path.c_str(), "wb");

    if (!f)
        return false;

    const uint32_t n = ch.empty() ? 0 : (uint32_t)ch[0].size();
    const uint16_t channels = (uint16_t)ch.size();
    const uint32_t data = n * channels * 4;
    auto u32 = [&] (uint32_t v) { fwrite(&v, 4, 1, f); };
    auto u16 = [&] (uint16_t v) { fwrite(&v, 2, 1, f); };

    fwrite("RIFF", 1, 4, f);
    u32(36 + data);
    fwrite("WAVEfmt ", 1, 8, f);
    u32(16);
    u16(3);                     /* IEEE float */
    u16(channels);
    u32(rate);
    u32(rate * channels * 4);
    u16((uint16_t)(channels * 4));
    u16(32);
    fwrite("data", 1, 4, f);
    u32(data);

    for (uint32_t i = 0; i < n; i++)
        for (const auto &c : ch)
            fwrite(&c[i], 4, 1, f);

    return fclose(f) == 0;
}

}

int main (int argc, char **argv)
{
    string plugins, node, outPath, jsonPath;
    vector< std::pair<string, float> > sets;
    vector<Drive> drives;
    vector<string> watches;
    unsigned rate = TH_DEFAULT_SAMPLES, window = 256;
    double seconds = 1;
    FILE *json = NULL;

    /* The JSON goes where it is asked for before anything is refused. */
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--json"))
            jsonPath = argv[i + 1];

    if (!jsonPath.empty())
    {
        json = jsonPath == "-" ? stdout : fopen(jsonPath.c_str(), "w");

        if (!json)
            refuse("cannot write " + jsonPath, NULL);
    }

    for (int i = 1; i < argc; i++)
    {
        const string a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        auto next = [&] () -> string
        {
            if (!v)
                refuse(a + " wants a value", json);
            i++;
            return v;
        };

        if (a == "-p")
            plugins = next();
        else if (a == "--node")
            node = next();
        else if (a == "-o")
            outPath = next();
        else if (a == "--json")
            next();
        else if (a == "--watch")
            watches.push_back(next());
        else if (a == "--set")
        {
            const string s = next();
            const size_t eq = s.find('=');
            float x;

            if (eq == string::npos || !number(s.substr(eq + 1), x))
                refuse("--set " + s + ": want ARG=NUMBER (or nan, inf)", json);
            sets.push_back({ s.substr(0, eq), x });
        }
        else if (a == "--ramp" || a == "--step")
        {
            const string s = next();
            Drive d;
            float t[3];

            if (!triple(s, d.arg, t))
                refuse(a + " " + s + ": want ARG=FROM,TO,SECONDS", json);
            d.kind = a == "--ramp" ? Drive::RAMP : Drive::STEP;
            d.from = t[0];
            d.to = t[1];
            d.seconds = t[2];
            drives.push_back(d);
        }
        else if (a == "--rate" || a == "--window" || a == "--seconds")
        {
            const string s = next();
            char *end = NULL;
            const double x = strtod(s.c_str(), &end);

            if (s.empty() || *end != '\0' || !std::isfinite(x))
                refuse(a + " " + s + ": not a number", json);
            if (a == "--rate")
                rate = x >= 1000 && x <= 384000 ? (unsigned)x : 0;
            else if (a == "--window")
                window = x >= 1 && x <= 8192 ? (unsigned)x : 0;
            else
                seconds = x > 0 ? x : 0;
            if ((a == "--rate" && !rate) || (a == "--window" && !window) ||
                (a == "--seconds" && !seconds))
                refuse(a + " " + s + ": out of range", json);
        }
        else
            refuse("unknown argument " + a, json);
    }

    /* The plugin manager builds a path from the name, so a name is checked
       for its shape, and for being a plugin there is, before anything is
       loaded. */
    if (!std::regex_match(node, std::regex("[a-z0-9_]+::[a-z0-9_]+")))
        refuse("--node " + node + ": want a node's name, e.g. osc::simple", json);

    const unsigned samples = (unsigned)std::min<double>(seconds * rate, MOST_SAMPLES + 1.0);

    if (samples > MOST_SAMPLES)
        refuse("longer than " + std::to_string(MOST_SAMPLES) + " samples", json);
    if (outPath.empty())
        refuse("-o OUT.wav is wanted", json);
    if (watches.size() > MOST_WATCHES)
        refuse("at most " + std::to_string(MOST_WATCHES) + " outputs", json);

    string spelling = node;

    spelling.replace(spelling.find("::"), 2, "/");

    thSynth synth(plugins, (int)window, (int)rate);
    const vector<string> there = synth.getPluginManager()->available();

    if (std::find(there.begin(), there.end(), spelling) == there.end())
        refuse(node + " is not in the plugin path", json);

    thPlugin *p = synth.getPluginManager()->getOrLoadPlugin(spelling);
    thPlugin *adder = synth.getPluginManager()->getOrLoadPlugin("math/add");

    if (!p || p->state() == thPlugin::NOTLOADED)
        refuse(node + " does not load", json);
    if (!adder || adder->state() == thPlugin::NOTLOADED)
        refuse("math::add does not load, and drives every ramp and step", json);

    auto argOf = [&] (const string &name, thPlugin::ArgDir dir) -> int
    {
        for (int a = 0; a < p->argCount(); a++)
            if (p->getArgName(a) == name)
                return p->getArgDir(a) == dir ? a : -2;
        return -1;
    };

    for (const auto &s : sets)
        if (argOf(s.first, thPlugin::ARG_IN) < 0)
            refuse(node + " has no input " + s.first, json);
    for (const auto &d : drives)
        if (argOf(d.arg, thPlugin::ARG_IN) < 0)
            refuse(node + " has no input " + d.arg, json);
    for (const auto &w : watches)
        if (argOf(w, thPlugin::ARG_OUT) < 0)
            refuse(node + " has no output " + w, json);

    if (watches.empty())
        for (int a = 0; a < p->argCount() && watches.empty(); a++)
            if (p->getArgDir(a) == thPlugin::ARG_OUT)
                watches.push_back(p->getArgName(a));
    if (watches.empty())
        refuse(node + " has no output", json);

    thSynthTree tree("nodeprobe", &synth);
    thNode *n = new thNode("n", p);
    thNode *io = new thNode("ionode", NULL);
    vector<thNode *> sources;

    tree.newNode(n, true);
    tree.newNode(io, true);

    for (int a = 0; a < p->argCount(); a++)
        if (p->getArgDir(a) == thPlugin::ARG_IN && p->argHasDefault(a))
            n->setArg(p->getArgName(a), p->getArgDefault(a));
    for (const auto &s : sets)
        n->setArg(s.first, s.second);
    for (size_t k = 0; k < drives.size(); k++)
    {
        const string src = "src" + std::to_string(k);
        thNode *from = new thNode(src, adder);

        tree.newNode(from, true);
        from->setArg("in1", 0.0f);
        from->setArg("in0", 0.0f);
        n->setArg(drives[k].arg, src, "out");
        sources.push_back(from);
    }

    io->setArg("n", "n", watches[0]);
    tree.setIONode("ionode");
    tree.buildArgMap();
    tree.setPointers();
    tree.buildSynthTree();
    /* As a voice is started: what a plugin builds or reserves for one is
       there before the first window. */
    tree.prepare();
    tree.prepare(true);

    vector< vector<float> > out(watches.size());

    for (unsigned done = 0; done < samples; done += window)
    {
        for (size_t k = 0; k < drives.size(); k++)
        {
            float *buf = sources[k]->getArg("in0")->allocate(window);

            for (unsigned i = 0; i < window; i++)
                buf[i] = driven(drives[k], (double)(done + i) / rate);
        }

        tree.markAllNodes();
        tree.process(window);

        for (size_t w = 0; w < watches.size(); w++)
        {
            thArg *a = n->getArg(watches[w]);

            for (unsigned i = 0; i < window && done + i < samples; i++)
                out[w].push_back(i < a->len() ? (*a)[i] : (a->len() ? (*a)[0] : 0));
        }
    }

    if (!writeFloatWav(outPath, out, rate))
        refuse("could not write " + outPath, json);

    if (json)
    {
        string units, nonFinite, first, watched;

        for (int a = 0; a < p->argCount(); a++)
            if (p->argIsPort(a))
                units += (units.empty() ? "" : ",") + quote(p->getArgName(a)) + ":" +
                         quote(p->getArgUnits(a));

        for (size_t w = 0; w < out.size(); w++)
        {
            size_t bad = 0;
            long at = -1;

            for (size_t i = 0; i < out[w].size(); i++)
                if (!std::isfinite(out[w][i]))
                {
                    if (at < 0)
                        at = (long)i;
                    bad++;
                }

            const string sep = w ? "," : "";

            nonFinite += sep + std::to_string(bad);
            first += sep + (at < 0 ? string("null") : std::to_string(at));
            watched += sep + quote(watches[w]);
        }

        fprintf(json, "{\"ok\":true,\"node\":%s,\"rate\":%u,\"window\":%u,\"samples\":%u,"
                      "\"watch\":[%s],\"units\":{%s},\"nonFinite\":[%s],"
                      "\"firstNonFinite\":[%s]}\n",
                quote(node).c_str(), rate, window, samples, watched.c_str(),
                units.c_str(), nonFinite.c_str(), first.c_str());
    }

    return 0;
}
