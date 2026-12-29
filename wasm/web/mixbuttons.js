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

/* A mute and solo pair. `name' is what is muted, for the buttons' names;
   a press shows what it asks for and tells `press'. `show' is what the
   mirror says. */
export function mixButtons (name, press)
{
    const el = document.createElement('span');
    const button = (text, verb, type) =>
    {
        const b = document.createElement('button');

        b.type = 'button';
        b.textContent = text;
        b.title = `${verb} ${name}`;
        b.setAttribute('aria-label', b.title);
        b.setAttribute('aria-pressed', 'false');
        b.addEventListener('click', () =>
        {
            const on = b.getAttribute('aria-pressed') !== 'true';

            b.setAttribute('aria-pressed', String(on));
            press(type, on);
        });
        el.append(b);
        return b;
    };

    el.className = 'mix';

    const mute = button('M', 'Mute', 'mute');
    const solo = button('S', 'Solo', 'solo');

    return {
        el,
        show ({ muted, soloed })
        {
            mute.setAttribute('aria-pressed', String(muted));
            solo.setAttribute('aria-pressed', String(soloed));
        },
    };
}
