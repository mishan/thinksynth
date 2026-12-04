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

/* The materials the modal plugins strike, each its ratios over the mode
 * `freq' names and its defaults (thkModal::Material). filt::bar,
 * filt::bell, filt::plate and filt::membrane strike one each, and their
 * heads say where each table comes from; filt::modal strikes any of them
 * by name, and the glass and the tine besides.
 */

#ifndef TH_PLUGIN_MATERIALS_H
#define TH_PLUGIN_MATERIALS_H 1

#include "modal.h"

inline const double thkBarRatios[] = { 1, 2.756539, 5.403918, 8.932950,
                                       13.344287, 18.637888, 24.813756,
                                       31.871891, 39.812293, 48.634962,
                                       58.339898, 68.927100, 80.396570,
                                       92.748306, 105.982309, 120.098579 };

inline const thkModal::Material thkBar = {
    thkBarRatios, (int)(sizeof thkBarRatios / sizeof thkBarRatios[0]), 8, 1,
    1, -6, "The pitch heard: the bar's lowest mode"
};

inline const double thkBellRatios[] = { 0.5, 1, 1.2, 1.5, 2, 2.5, 8.0 / 3, 3,
                                        4, 16.0 / 3, 6, 8 };

inline const thkModal::Material thkBell = {
    thkBellRatios, (int)(sizeof thkBellRatios / sizeof thkBellRatios[0]), 12,
    8, 0.7f, -3, "The strike note: the bell's prime, an octave under its nominal"
};

inline const double thkPlateRatios[] = { 1, 2.5, 4, 5, 6.5, 8.5, 9, 10, 12.5,
                                         13, 14.5, 16, 17, 18.5, 20, 20.5 };

inline const thkModal::Material thkPlate = {
    thkPlateRatios, (int)(sizeof thkPlateRatios / sizeof thkPlateRatios[0]),
    16, 3, 0.5f, -3, "The pitch heard: the plate's lowest mode"
};

inline const double thkMembraneRatios[] = { 1, 1.5933, 2.1355, 2.2954,
                                            2.6531, 2.9173, 3.1555, 3.5001,
                                            3.5985, 3.6475, 4.0589, 4.1317,
                                            4.2304, 4.6010, 4.6101, 4.8319 };

inline const thkModal::Material thkMembrane = {
    thkMembraneRatios,
    (int)(sizeof thkMembraneRatios / sizeof thkMembraneRatios[0]), 10, 0.4f,
    1, -6, "The pitch heard: the membrane's lowest mode"
};

/* A thin ring's bending modes, which a wine glass's and a bowl's are
   near (Rossing, The Science of Percussion Instruments): n (n^2 - 1) /
   sqrt(n^2 + 1) for n from 2, over the first. Few and far apart, so it
   rings as a near-pure tone with a glint over it, and long. */
inline const double thkGlassRatios[] = { 1, 2.8284, 5.4233, 8.7706, 12.8663,
                                         17.7088, 23.2974, 29.6319, 36.7120,
                                         44.5377 };

inline const thkModal::Material thkGlass = {
    thkGlassRatios, (int)(sizeof thkGlassRatios / sizeof thkGlassRatios[0]),
    6, 6, 1, -6, "The pitch heard: the ring's lowest mode"
};

/* A bar clamped at one end, a kalimba's or a music box's tine:
   (beta_n / beta_1)^2, beta the roots of cos(b) cosh(b) = -1 --
   1.875104069, 4.694091133, 7.854757438, 10.995540735, 14.137168391, and
   (2n - 1) pi/2 after. The second mode is over two and a half octaves up,
   so it is heard as a click on a pure tone, and gone first. */
inline const double thkTineRatios[] = { 1, 6.266893, 17.547482, 34.386061,
                                        56.842623, 84.913036, 118.597547,
                                        157.896142 };

inline const thkModal::Material thkTine = {
    thkTineRatios, (int)(sizeof thkTineRatios / sizeof thkTineRatios[0]), 3,
    2, 0.5f, -6, "The pitch heard: the tine's lowest mode"
};

#endif /* TH_PLUGIN_MATERIALS_H */
