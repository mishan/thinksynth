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

/* The colors a composer_draw picks for itself, on either ground: the
 * host's counterparts are in src/gui-util.h. Included after thcomposer.h
 * and <cairo.h>. */

#ifndef THC_DRAW_H
#define THC_DRAW_H

#ifndef THC_NO_DRAW

static bool thcLight = false;

extern "C" THINK_PLUGIN_API void
composer_light (int light)
{
    thcLight = light != 0;
}

static inline void
thcColor (cairo_t *cr, double r, double g, double b, double alpha,
          double lr, double lg, double lb, double lightAlpha = -1)
{
    if (!thcLight)
        cairo_set_source_rgba(cr, r, g, b, alpha);
    else
        cairo_set_source_rgba(cr, lr, lg, lb,
                              lightAlpha >= 0 ? lightAlpha
                              : alpha * 1.3 < 1 ? alpha * 1.3 : 1.0);
}

/* White on the dark ground. */
static inline void
thcInk (cairo_t *cr, double alpha, double lightAlpha = -1)
{
    thcColor(cr, 1, 1, 1, alpha, 0.10, 0.10, 0.13, lightAlpha);
}

/* Yellow on the dark ground, amber on a light one. */
static inline void
thcMark (cairo_t *cr, double alpha)
{
    thcColor(cr, 1.0, 0.85, 0.3, alpha, 0.60, 0.40, 0.0);
}

#endif /* THC_NO_DRAW */

#endif /* THC_DRAW_H */
