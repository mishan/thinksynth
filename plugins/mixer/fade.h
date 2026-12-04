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

#ifndef TH_KERNEL_MIXER_FADE_H
#define TH_KERNEL_MIXER_FADE_H 1

/* mixer::fade's kernel (libthink/thKernel.h): linear and unclamped, so a
 * fade outside 0 to 1 extrapolates past either input. See fade.cpp. */

static inline float thkFade (float in0, float in1, float fade)
{
    return in0 * (1 - fade) + in1 * fade;
}

#endif /* TH_KERNEL_MIXER_FADE_H */
