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

/* A struck membrane: a drumhead's ring. See modal.h for the bank.
 *
 * The ratios are an ideal circular membrane's: the zeros of the Bessel
 * functions, each over the first. An ideal membrane and not a timpani:
 * the air a kettle holds pulls a timpani's modes nearly harmonic, which
 * this does not model. What it is near is a tom's or a frame drum's ring,
 * dense and low, and gone in under a second.
 */

#include "think.h"

#include "materials.h"

std::atomic<int> args[MODAL_ARGS];

static const char desc[] = "A struck membrane: a drumhead's modes";
thPlugin::State    mystate = thPlugin::ACTIVE;

void module_cleanup (thPlugin *plugin)
{
}

int module_init (thPlugin *plugin)
{
    plugin->setDesc (desc);
    plugin->setState (mystate);
    thModalInit(plugin, args, thkMembrane);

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
    return thModalCallback(node, mod, windowlen, samples, args, thkMembrane);
}
