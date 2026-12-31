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

/*
 * envelope.js -- an envelope's shape, with a handle on each stage.
 *
 * The bars under it are its controls: a handle turns those, and the picture
 * is drawn from where they are.
 */

const SVG = 'http://www.w3.org/2000/svg';
const HANDLE = 4.5;
const REACH_PX = 28;
const SLOP_PX = 6;
const FINE = 0.1;

const clamp = (x) => Math.min(1, Math.max(0, x));

/* The corners of the shape in a box w by h, and where each handle is. `at' has
   how far along its own travel each stage is, so that 4 ms shows beside 5 s;
   one that is not there takes no room. */
export function outline (at, w, h)
{
    const has = (k) => at[k] !== undefined;
    const top = HANDLE + 2;
    const foot = h - HANDLE - 2;
    const level = has('s') ? at.s : has('d') ? 0 : 1;
    const flat = foot - (foot - top) * level;
    const held = has('r') ? w * 0.1 : 0;
    const legs = ['a', 'd', 'f', 'r'].filter(has).length;
    const unit = (w - 2 * (HANDLE + 2) - held) / legs;
    const corners = [];
    const handles = {};
    let x = HANDLE + 2;

    const leg = (k, y) =>
    {
        if (!has(k))
            return;
        x += unit * at[k];
        corners.push([x, y]);
        handles[k] = [x, y];
    };

    corners.push([x, has('a') ? foot : top]);
    leg('a', top);
    leg('d', flat);
    x += held;
    corners.push([x, flat]);
    leg('f', (flat + foot) / 2);
    leg('r', foot);
    corners.push([x, foot]);

    return { corners, handles, unit, tall: foot - top, foot };
}

/* `bars' has each stage's <turn-knob>. */
export function makeEnvelope (bars)
{
    const pic = document.createElement('div');
    const art = document.createElementNS(SVG, 'svg');
    const grip = document.createElement('span');
    let shape = null;
    let drag = null;

    pic.className = 'envelope';
    pic.ariaHidden = 'true';
    /* A finger drags decay both ways, and may scroll from the rest. */
    grip.className = 'envelopegrip';
    pic.append(art, grip);

    const draw = () =>
    {
        const { clientWidth: w, clientHeight: h } = pic;

        if (w === 0)
            return;

        const at = Object.fromEntries(
            Object.entries(bars).map(([k, bar]) => [k, bar.position]));

        shape = outline(at, w, h);

        const path = shape.corners.map((c) => c.join(' ')).join('L');

        art.innerHTML =
            `<path class="floor" d="M0 ${shape.foot}H${w}"/>` +
            `<path class="under" d="M${path}L${shape.corners[0][0]} ` +
            `${shape.foot}Z"/><path class="line" d="M${path}"/>` +
            Object.values(shape.handles).map(([x, y]) =>
                `<circle cx="${x}" cy="${y}" r="${HANDLE}"/>`).join('');

        grip.hidden = shape.handles.d === undefined;

        if (!grip.hidden)
            [grip.style.left, grip.style.top] =
                shape.handles.d.map((n) => `${n}px`);
    };

    /* A person's value: whoever listens to the bar hears of it. */
    const say = (bar, type) =>
        bar.dispatchEvent(new Event(type, { bubbles: true }));

    const end = () =>
    {
        const was = drag;

        drag = null;
        window.removeEventListener('keydown', escape, true);

        for (const { bar, from, moving } of was?.axes ?? [])
            if (moving && bar.value !== from)
                say(bar, 'change');
    };

    const undo = () =>
    {
        for (const { bar, from, moving } of drag.axes)
            if (moving && bar.value !== from)
            {
                bar.value = from;
                say(bar, 'input');
            }
        end();
    };

    function escape (e)
    {
        /* Drawn over in mid-drag, and the bars are no longer anybody's. */
        if (!pic.isConnected)
        {
            drag = null;
            window.removeEventListener('keydown', escape, true);
            return;
        }
        /* A number box open on a bar has the first Escape. */
        if (e.key !== 'Escape' || e.target.matches('.knob-box'))
            return;
        e.preventDefault();
        e.stopPropagation();
        undo();
    }

    pic.addEventListener('pointerdown', (e) =>
    {
        if (drag !== null || e.button !== 0 || shape === null)
            return;

        const box = pic.getBoundingClientRect();
        const far = ([x, y]) =>
            Math.hypot(e.clientX - box.left - x, e.clientY - box.top - y);
        /* Decay where it lies on the attack, as it alone can be pulled away. */
        const [near] = Object.entries(shape.handles)
            .sort((a, b) => far(a[1]) - far(b[1]) ||
                            (b[0] === 'd') - (a[0] === 'd'));

        if (far(near[1]) > REACH_PX)
            return;

        const axis = (stage, along, px) =>
            ({ bar: bars[stage], along, px, moved: 0, moving: false });

        e.preventDefault();
        /* A number being typed is kept, and its bar can then be turned. */
        document.activeElement?.blur();
        pic.setPointerCapture(e.pointerId);
        drag = { id: e.pointerId, x: e.clientX, y: e.clientY,
                 axes: [axis(near[0], 'x', shape.unit)] };
        if (near[0] === 'd' && bars.s)
            drag.axes.push(axis('s', 'y', -shape.tall));
        window.addEventListener('keydown', escape, true);
    });

    pic.addEventListener('pointermove', (e) =>
    {
        if (e.pointerId !== drag?.id)
            return;
        /* A release this page never saw. */
        if (e.pointerType !== 'touch' && !(e.buttons & 1))
        {
            end();
            return;
        }

        const by = { x: e.clientX - drag.x, y: e.clientY - drag.y };
        const fine = e.shiftKey || e.ctrlKey || e.metaKey;

        [drag.x, drag.y] = [e.clientX, e.clientY];

        /* Each way starts on its own, so that a drag along the decay is not
           also a change of the sustain. */
        for (const a of drag.axes)
        {
            let step = by[a.along];

            if (!a.moving)
            {
                a.moved += step;
                if (Math.abs(a.moved) <= SLOP_PX)
                    continue;
                Object.assign(a, { moving: true, from: a.bar.value,
                                   p: a.bar.position });
                step = a.moved - Math.sign(a.moved) * SLOP_PX;
            }

            const was = a.bar.value;

            a.p = clamp(a.p + step / a.px * (fine ? FINE : 1));
            a.bar.turnTo(a.p, fine);
            if (a.bar.value !== was)
                say(a.bar, 'input');
        }
    });

    pic.addEventListener('pointerup', (e) =>
    {
        if (e.pointerId === drag?.id)
            end();
    });
    /* The browser took the finger, to scroll with. */
    pic.addEventListener('pointercancel', (e) =>
    {
        if (e.pointerId === drag?.id)
            undo();
    });

    for (const bar of Object.values(bars))
        bar.addEventListener('input', draw);
    new ResizeObserver(draw).observe(pic);

    return { pic, draw, held: () => drag !== null };
}
