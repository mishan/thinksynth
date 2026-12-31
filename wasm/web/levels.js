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

import { spell } from './panel.js';
import './knob/knob.js';

/*
 * levels.js -- each channel's level, as a bar with the instrument's name on it.
 *
 * A strip is asked for by the place it goes in, `key', and is the same
 * element each time, so that a list drawn again keeps it. One taken away is
 * forgotten: what it showed is not what the next piece has there. `ask(channels)'
 * resolves to what host.js's levels() does; `move(channel, text)' is every
 * step of a drag and `commit(channel, value)' its end.
 */
const EVERY_MS = 250;
/* As the module rounds an `amp' it is sent. */
const DECIMALS = 1;
const clean = (v) => Number(spell(v, DECIMALS));

/* A level the piece is moving, and somebody watching it do so. */
const DRIVEN_EVERY_MS = 60;

export function createLevels ({ ask, move, commit })
{
    const strips = new Map();       /* key -> strip */
    let moves = 0;
    let asking = false;
    let askedAt = -EVERY_MS;

    const make = () =>
    {
        const el = document.createElement('span');
        const own = document.createElement('span');
        const knob = document.createElement('turn-knob');
        const s = { el, own, knob, channel: -1, driven: false };

        el.className = 'chanlevel';
        el.setAttribute('role', 'group');
        own.className = 'own';
        Object.assign(knob, { shape: 'bar', min: 0, max: 127, step: 1,
                              decimals: 0, travel: 'cubed' });
        knob.hidden = true;
        knob.addEventListener('input', () =>
        {
            moves++;
            move(s.channel, spell(knob.value, DECIMALS));

            for (const o of strips.values())
                if (o !== s && o.channel === s.channel)
                    o.knob.value = knob.value;
        });
        /* Taken away in mid-drag, it may be another piece's by now. */
        knob.addEventListener('change', () =>
        {
            if (knob.isConnected)
                commit(s.channel, clean(knob.value));
        });
        el.append(own, knob);
        return s;
    };

    const show = (s, level) =>
    {
        s.knob.hidden = level === null;
        s.own.hidden = level !== null;
        s.driven = level?.driven ?? false;

        if (level === null)
            return;

        s.knob.default = clean(level.home);
        s.knob.value = clean(level.value);
        s.knob.locked = s.driven;
        s.knob.title = s.driven ? 'The piece moves this level' : '';
    };

    const poll = async () =>
    {
        const seen = [...strips.values()].filter(
            (s) => s.el.isConnected && s.el.getClientRects().length > 0);

        if (asking || seen.length === 0)
            return;

        const channels = [...new Set(seen.map((s) => s.channel))];
        const at = moves;

        asking = true;

        try
        {
            const levels = await ask(channels);

            /* An answer from before the last move would put it back. */
            if (levels !== undefined && at === moves)
                for (const s of seen)
                    if (channels.includes(s.channel))
                        show(s, levels[channels.indexOf(s.channel)]);
        }
        finally
        {
            asking = false;
        }
    };

    return {
        /* The strip at `key', for `channel'. `named' where the place says
           the instrument's name itself. */
        strip (key, channel, name, named = false)
        {
            let s = strips.get(key);

            if (s === undefined)
                strips.set(key, s = make());

            if (s.channel !== channel)
            {
                s.channel = channel;
                show(s, null);
            }

            askedAt = -EVERY_MS;

            s.own.textContent = named ? '' : name;
            s.knob.label = named ? 'Level' : name;
            s.el.setAttribute('aria-label',
                              `Channel ${channel + 1} level`);

            return s.el;
        },

        /* Called every frame. */
        tick (t)
        {
            for (const [key, s] of strips)
                if (!s.el.isConnected)
                    strips.delete(key);

            const driven = [...strips.values()].some((s) => s.driven);

            if (t - askedAt < (driven ? DRIVEN_EVERY_MS : EVERY_MS))
                return;

            askedAt = t;
            poll();
        },

        poll,
    };
}
