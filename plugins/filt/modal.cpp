/*
 * Copyright (C) 2026 The thinksynth authors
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

/* A struck material named by a string: any of filt::bar's, filt::bell's,
 * filt::plate's and filt::membrane's, a glass or a tine. See modal.h for
 * the bank and materials.h for the tables.
 *
 * `material' is a name and not a number so that a template can take it
 * as a string parameter, `material = "bell"', and a patch reads as what
 * it strikes. `modes' and `decay' at 0 are the material's own.
 */

#include <string.h>

#include "think.h"

#include "materials.h"

enum { MODAL_MATERIAL = MODAL_ARGS };

std::atomic<int> args[MODAL_ARGS + 1];

static const struct { const char *name; const thkModal::Material *m; }
materials[] = {
    { "bar", &thkBar }, { "bell", &thkBell }, { "plate", &thkPlate },
    { "membrane", &thkMembrane }, { "glass", &thkGlass }, { "tine", &thkTine }
};

/* What registers the args: no material's defaults, since the name picks
   them. */
static const thkModal::Material named = {
    thkBarRatios, thkModal::MODES_MAX, 0, 0, 0, 0,
    "The pitch heard: the material's lowest mode, or the bell's prime"
};

static const char desc[] = "A struck material, chosen by name: bar, bell, "
                           "plate, membrane, glass or tine";
thPlugin::State    mystate = thPlugin::ACTIVE;

void module_cleanup (thPlugin *plugin)
{
}

int module_init (thPlugin *plugin)
{
    plugin->setDesc (desc);
    plugin->setState (mystate);
    thModalInit(plugin, args, named);
    plugin->setArgRange(args[MODAL_MODES], 0, thkModal::MODES_MAX);
    plugin->setArgDesc(args[MODAL_MODES], "How many modes ring, lowest "
                       "first; 0 is the material's own");
    plugin->setArgRange(args[MODAL_DECAY], 0, thkModal::DECAY_MAX);
    plugin->setArgDesc(args[MODAL_DECAY], "Seconds for the `freq' mode to "
                       "fall 60 dB, as a bare number; 0 is the material's own");

    args[MODAL_MATERIAL] = plugin->regArg("material", thPlugin::ARG_IN);
    plugin->setArgDesc(args[MODAL_MATERIAL],
                       "What is struck, by name: bar, bell, plate, membrane, "
                       "glass or tine. None is a bar; any other name rings "
                       "nothing");

    return 0;
}

void module_prepare (thNode *node, thSynthTree *mod, unsigned int samples,
                     int voice)
{
    thModalPrepare(node, mod, voice, args);
}

int module_callback (thNode *node, thSynthTree *mod, unsigned int windowlen,
                     unsigned int samples)
{
    const thArg *in_material = mod->getArg(node, args[MODAL_MATERIAL]);
    const char *name = in_material == NULL || in_material->text().empty()
                     ? "bar" : in_material->text().c_str();

    for (const auto &k : materials)
        if (!strcmp(name, k.name))
            return thModalCallback(node, mod, windowlen, samples, args, *k.m);

    memset(mod->getArg(node, args[MODAL_OUT])->allocate(windowlen), 0,
           windowlen * sizeof(float));
    memset(mod->getArg(node, args[MODAL_PLAY])->allocate(windowlen), 0,
           windowlen * sizeof(float));

    return 0;
}
