#ifndef GUI_UTIL_H
#define GUI_UTIL_H

inline void trim_leadspc (char *line)
{
    /* delete the leading white spaces from the string 'line' */
    char *line_strt;
    char *ptr1, *ptr2;

    /* find the first non-space and point to it with 'line_strt' */
    for (line_strt = line; *line_strt != '\0'; line_strt++)
    if (*line_strt != ' ' && *line_strt != '\t')
        break;

    /* copy the string beginning at 'line_strt' into 'line' */
    for (ptr1 = line, ptr2 = line_strt; *ptr2 != '\0'; ptr1++, ptr2++)
    *ptr1 = *ptr2;
    *ptr1 = '\0';
}

/* Whether the canvases draw on a light ground. Only the web page sets it;
 * drawing happens on one thread. */
inline bool &gthCanvasLight (void)
{
    static bool light = false;

    return light;
}

/* One color per MIDI channel: twelve, and round again,
 * since more are not told apart. The piano roll's notes, the composer
 * canvas's sinks and a sequencer track's cells all wear it, and so does the
 * web page, whose own lists (--ch1 on and --ink1 on, wasm/web/style.css) are
 * these. */
inline void gthChannelColor (int chan, double &r, double &g, double &b)
{
    static const unsigned colors[] = {
        0xf98f82, 0x4ecb9d, 0xc29cf5, 0xdca743, 0x26c4e8, 0xf18db4,
        0x90c36a, 0x94acff, 0xf49665, 0x1bcbbd, 0xd994e1, 0xc4b345,
    };
    static const unsigned inks[] = {
        0xb43e35, 0x0f7f5d, 0x7f50b4, 0x8b6408, 0x017890, 0xad3c6f,
        0x477c06, 0x4b62c4, 0xab4c03, 0x0b7d73, 0x95479f, 0x7a6d0b,
    };
    const int n = sizeof(colors) / sizeof(colors[0]);
    const int i = (chan % n + n) % n;
    const unsigned c = gthCanvasLight() ? inks[i] : colors[i];

    r = ((c >> 16) & 0xff) / 255.0;
    g = ((c >> 8) & 0xff) / 255.0;
    b = (c & 0xff) / 255.0;
}

inline void gthGround (double &r, double &g, double &b)
{
    const bool light = gthCanvasLight();

    r = light ? 0.97 : 0.09;
    g = light ? 0.97 : 0.09;
    b = light ? 0.98 : 0.11;
}

/* What is white on the dark ground. A light ground takes more of its ink to
 * read as well; `lightAlpha' says how much where 1.3 times is not enough. */
template <class Context>
inline void gthInk (const Context &cr, double alpha, double lightAlpha = -1)
{
    if (!gthCanvasLight())
        cr->set_source_rgba(1, 1, 1, alpha);
    else
        cr->set_source_rgba(0.10, 0.10, 0.13,
                            lightAlpha >= 0 ? lightAlpha
                            : alpha * 1.3 < 1 ? alpha * 1.3 : 1.0);
}

/* What is yellow on the dark ground, amber on a light one. `g' and `b' pick
 * the dark ground's yellow. */
template <class Context>
inline void gthMark (const Context &cr, double alpha, double lightAlpha = -1,
                     double g = 0.85, double b = 0.3)
{
    if (!gthCanvasLight())
        cr->set_source_rgba(1.0, g, b, alpha);
    else
        cr->set_source_rgba(0.60, 0.40, 0.0,
                            lightAlpha >= 0 ? lightAlpha : alpha);
}

/* What a composer's own picture is drawn in (composer_draw): the color of
 * the channel its chain plays on, or a plain blue on none. */
inline void gthStageColor (int chan, double &r, double &g, double &b)
{
    const bool light = gthCanvasLight();

    r = light ? 0.10 : 0.55;
    g = light ? 0.35 : 0.78;
    b = light ? 0.60 : 0.95;

    if (chan >= 0)
        gthChannelColor(chan, r, g, b);
}

#endif /* GUI_UTIL_H */
