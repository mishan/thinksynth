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

/* One color per MIDI channel, for a dark ground: twelve, and round again,
 * since more are not told apart. The piano roll's notes, the composer
 * canvas's sinks and a sequencer track's cells all wear it, and so does the
 * web page, whose own list (--ch1 on, wasm/web/style.css) is this one. */
inline void gthChannelColor (int chan, double &r, double &g, double &b)
{
    static const unsigned colors[] = {
        0xf98f82, 0x4ecb9d, 0xc29cf5, 0xdca743, 0x26c4e8, 0xf18db4,
        0x90c36a, 0x94acff, 0xf49665, 0x1bcbbd, 0xd994e1, 0xc4b345,
    };
    const int n = sizeof(colors) / sizeof(colors[0]);
    const unsigned c = colors[(chan % n + n) % n];

    r = ((c >> 16) & 0xff) / 255.0;
    g = ((c >> 8) & 0xff) / 255.0;
    b = (c & 0xff) / 255.0;
}

/* What a composer's own picture is drawn in (composer_draw): the color of
 * the channel its chain plays on, or a plain blue on none. */
inline void gthStageColor (int chan, double &r, double &g, double &b)
{
    r = 0.55, g = 0.78, b = 0.95;

    if (chan >= 0)
        gthChannelColor(chan, r, g, b);
}

#endif /* GUI_UTIL_H */
