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

#include <map>
#include <mutex>
#include <set>

#include "think.h"
#include "thCompiled.h"

const float *thCompiledGlide::prepare (float x, float ms, float rate, unsigned int n,
                                       bool inLoop)
{
    if (n == 0 || n > ramp.size())
        return NULL;
    thPrimeGlide(primed, y, x);
    if (y == x)
        return NULL;
    /* A finite step stays between its ends, so a sample at a time glides
       as a window does; one that overflows leaves `y' infinite, which the
       loop's next sample starts over from. */
    if (!inLoop || thkFinite(x - y))
    {
        thGlide(ramp.data(), n, y, x, ms, rate);
        return ramp.data();
    }
    for (unsigned int i = 0; i < n; i++)
    {
        thPrimeGlide(primed, y, x);
        if (y == x)
            ramp[i] = x;
        else
            thGlide(&ramp[i], 1, y, x, ms, rate);
    }
    return ramp.data();
}

static std::mutex registryLock;

static std::map<std::string, thCompiledMake> &
units (void)
{
    static std::map<std::string, thCompiledMake> u;

    return u;
}

void thCompiledAdd (const std::string &fingerprint, thCompiledMake make)
{
    std::lock_guard<std::mutex> hold(registryLock);

    units()[fingerprint] = make;
}

thCompiled *thCompiledFor (const std::string &fingerprint)
{
    std::lock_guard<std::mutex> hold(registryLock);
    const auto u = units().find(fingerprint);

    return u == units().end() ? NULL : u->second();
}

bool thCompiledWrites (thSynthTree &tree, const std::string &name)
{
    thNode *node = tree.IONode();
    thArg *a = node ? node->getArg(name) : NULL;

    while (a != NULL && a->type() == thArg::ARG_POINTER)
    {
        node = tree.nodeAt(a->nodePtrId());
        a = node ? node->getArg(a->argPtrId()) : NULL;
    }
    return a != NULL && a->type() == thArg::ARG_VALUE && node != tree.IONode() &&
           node->plugin() != NULL &&
           node->plugin()->getArgDir(a->index()) == thPlugin::ARG_OUT;
}

bool thCompiledNoise::bind (thSynthTree &tree, const std::vector<std::string> &names)
{
    std::map<thNode *, int> slots;

    for (const std::string &name : names)
    {
        thNode *node = tree.findNode(name);

        if (node == NULL || node->plugin() == NULL || node->getArg("out") == NULL)
            return false;
        slots.emplace(node, (int)slots.size());
    }
    if (slots.empty())
        return false;

    const thPlugin *noise = slots.begin()->first->plugin();
    std::set<thNode *> seen;

    nodes.clear();
    /* As process() runs them: each node after its children, in their
       order, and a loop after what it reads from outside, member by
       member (runLoop), wherever the walk enters it. */
    const auto walk = [&](const auto &self, thNode *node) -> bool {
        if (node == NULL || !seen.insert(node).second)
            return true;

        const auto *loop = tree.feedbackComponent(node);

        if (loop != NULL)
            seen.insert(loop->begin(), loop->end());
        for (thNode *member : loop != NULL ? *loop : std::vector<thNode *>{ node })
            for (thNode *child : member->children())
                if (!self(self, child))
                    return false;
        if (node->plugin() == noise)
        {
            const auto slot = slots.find(node);

            if (slot == slots.end())
                return false;
            nodes.push_back({ node->id(), node->getArg("out")->index(), slot->second });
        }
        return true;
    };

    return walk(walk, tree.IONode()) && nodes.size() == names.size();
}

void thCompiledNoise::render (thSynthTree &tree, unsigned int n, const float **windows) const
{
    for (const Node &at : nodes)
    {
        thNode *node = tree.nodeAt(at.node);

        node->plugin()->fire(node, &tree, n, tree.synth()->getSampleRate());
        windows[at.slot] = node->getArg(at.out)->values();
    }
}
