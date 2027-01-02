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
 * ringsview.js -- a piece's loops in one picture, one ring inside another.
 *
 * The drawing and what a press on it means are RingsCanvas's, in the mirror,
 * as the canvas's and the roll's are. A drag comes back as the gesture the
 * ring's own picture on the canvas would have sent, so it is sent on, written
 * into the piece and undone in the same way.
 */

import { createCanvasView } from './canvasview.js';

/* The stages that are drawn as a ring (composer_ring). */
const LOOPS = new Set(['euclid', 'grid', 'eno_line']);

export const hasRings = (chains) =>
    (chains ?? []).some((c) => c.stages.some((s) => LOOPS.has(s.plugin)));

const ARROWS = ['ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown'];

export function createRingsView ({ root = document, toMirror, onGesture,
                                   onPick, onRings })
{
    const canvas = root.getElementById('ringscanvas');
    const send = (m) => toMirror({ ...m, canvas: 'rings' });
    const view = createCanvasView({
        scroller: root.getElementById('ringsview'),
        canvas, send, fitOnShow: false,
        takes: (e) => ARROWS.includes(e.key) && !e.ctrlKey && !e.metaKey &&
                      !e.altKey && !e.shiftKey,
    });

    let rings = [];
    let stepAsked = null;
    let picked = [-1, -1];

    /* The ring the arrows are on, and where its hits are written, for who
       cannot see it turn. */
    const say = () =>
    {
        const r = rings.find((o) => o.chain === picked[0] &&
                                    o.stage === picked[1]);
        const heard = root.getElementById('ringsheard');

        if (r === undefined || root.activeElement !== canvas)
            return;

        const on = [...new Set(r.hits.map(([, home]) => home + 1))]
            .sort((a, b) => a - b);
        const twin = rings.some((o) => o !== r && o.chainName === r.chainName);
        const text = r.chainName + (twin ? ` ${r.stageName}` : '') +
                     (r.steps === 1 ? ': at most one note each time round'
                         : `: ${r.steps} steps` + (on.length > 0
                             ? `, hits on ${on.join(', ')}` : ''));

        if (heard.textContent !== text)
            heard.textContent = text;
    };

    canvas.addEventListener('focus', say);

    const fromMirror = (m) =>
    {
        if (m.canvas !== 'rings')
            return false;

        switch (m.type)
        {
            case 'draw':
                view.frame(m);
                break;
            case 'rings':
                rings = m.rings;
                canvas.setAttribute('aria-label', rings.length === 0
                    ? 'Rings: this piece has none'
                    : `Rings: ${rings.map((r) => r.chainName).join(', ')}. ` +
                      'Up and down pick one; left and right turn a rhythm.');
                say();
                onRings(rings);
                break;
            case 'picked':
                onPick(m);
                break;
            case 'input':
                onGesture(m);
                break;
            case 'stepat':
                stepAsked?.(m);
                stepAsked = null;
                break;
        }

        return true;
    };

    return {
        fromMirror,
        show: (on) => view.show(on),
        pick: (chain, stage) =>
        {
            picked = [chain, stage];
            send({ type: 'pickring', chain, stage });
            say();
        },

        /* Every ring, as last said, and an ask for them anew. */
        rings: () => rings,
        ask: () => send({ type: 'rings' }),

        /* Where a step is drawn, in the element's pixels, for a harness. */
        stepAt: (chain, stage, step) => new Promise((resolve) =>
        {
            stepAsked = resolve;
            send({ type: 'stepat', chain, stage, step });
        }),
    };
}
