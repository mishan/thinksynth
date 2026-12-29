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

/* The colors the visualizers share, on a dark ground and on a light one.
 * Included after thVisual.h. */

#ifndef THV_DRAW_H
#define THV_DRAW_H

static bool thvLight = false;

extern "C" THINK_PLUGIN_API void visual_light (int light)
{
    thvLight = light != 0;
}

static inline void thvColor (cairo_t *cr, double r, double g, double b,
                             double lr, double lg, double lb,
                             double alpha = 1, double lightAlpha = 1)
{
    if (thvLight)
        cairo_set_source_rgba(cr, lr, lg, lb, lightAlpha);
    else
        cairo_set_source_rgba(cr, r, g, b, alpha);
}

static inline void thvGround (cairo_t *cr)
{
    thvColor(cr, 0.11, 0.12, 0.14, 0.97, 0.97, 0.98);
}

static inline void thvDim (cairo_t *cr)
{
    thvColor(cr, 0.55, 0.57, 0.62, 0.34, 0.35, 0.39);
}

static inline void thvAlarm (cairo_t *cr)
{
    thvColor(cr, 0.95, 0.35, 0.35, 0.72, 0.14, 0.11);
}

#endif /* THV_DRAW_H */
