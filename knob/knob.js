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
 * <turn-knob>: a knob over a real slider. rules.js says how it behaves and
 * draw.js what it looks like; this is the page's end of them.
 */

import * as rules from './rules.js';
import { knobOps, SIZES } from './draw.js';

const NUMBERS = ['min', 'max', 'step', 'decimals', 'default'];
const STRINGS = { label: '', unit: '', unitLong: '', travel: 'even', size: 'm' };
const SETTINGS = [...NUMBERS, ...Object.keys(STRINGS), 'value', 'locked'];
const NATIVE_MAX = 1000;
const WHEEL_SETTLES_MS = 300;
const TAP_AGAIN_MS = 400;
const LINE_PX = 100 / 3;

let ids = 0;

function make (tag, attrs = {})
{
    const e = document.createElement(tag);

    for (const [k, v] of Object.entries(attrs))
        e.setAttribute(k, v);
    return e;
}

function svg (ops)
{
    const paint = (o) =>
        `style="fill:${o.fill ? `var(--_${o.fill})` : 'none'};stroke:` +
        `${o.stroke ? `var(--_${o.stroke})` : 'none'};stroke-width:${o.w ?? 0}` +
        `${o.round ? ';stroke-linecap:round' : ''}" data-part="${o.part}"`;

    return ops.map((o) =>
    {
        if (o.op === 'circle')
            return `<circle cx="${o.x}" cy="${o.y}" r="${o.r}" ${paint(o)}/>`;
        if (o.op === 'line')
            return `<path d="M${o.x1} ${o.y1}L${o.x2} ${o.y2}" ${paint(o)}/>`;

        const at = (a) =>
            `${o.x + o.r * Math.cos(a)} ${o.y + o.r * Math.sin(a)}`;
        const large = o.a1 - o.a0 > Math.PI ? 1 : 0;

        return `<path d="M${at(o.a0)}A${o.r} ${o.r} 0 ${large} 1 ${at(o.a1)}" ` +
               `${paint(o)}/>`;
    }).join('');
}

/* What would cut off a box that hangs out of `el', left and right. */
function clipOf (el)
{
    for (let p = el.parentElement; p; p = p.parentElement)
        if (p !== document.documentElement &&
            getComputedStyle(p).overflowX !== 'visible')
        {
            const left = p.getBoundingClientRect().left + p.clientLeft;

            return { left, right: left + p.clientWidth };
        }
    return { left: 0, right: document.documentElement.clientWidth };
}

class TurnKnob extends HTMLElement
{
    static observedAttributes =
        [...SETTINGS.map((n) => n.toLowerCase()), 'aria-labelledby'];

    #set = {};
    #value;
    #drag = null;
    #edit = null;
    #wheel = null;
    #tap = null;
    #moved = false;
    #native = 0;
    #nativeOff = false;
    #name; #face; #input; #art; #button; #bubble;

    constructor ()
    {
        super();

        /* Properties set on the element before this class was defined. */
        for (const n of SETTINGS)
            if (Object.hasOwn(this, n))
            {
                const v = this[n];

                delete this[n];
                this[n] = v;
            }
    }

    static
    {
        const property = (name, get, set) =>
            Object.defineProperty(this.prototype, name, { get, set });

        for (const n of NUMBERS)
            property(n, function () { return this.#description()[n]; },
                     function (v) { this.#keep(n, Number(v)); });

        for (const n of Object.keys(STRINGS))
            property(n, function () { return this.#set[n] ?? STRINGS[n]; },
                     function (v) { this.#keep(n, String(v)); });

        property('locked', function () { return this.#set.locked ?? false; },
                 function (v) { this.#keep('locked', Boolean(v)); });

        property('value', function ()
        {
            const d = this.#description();

            return rules.clamp(this.#value ?? d.default, d.min, d.max);
        }, function (v)
        {
            /* The hand on it wins. */
            if (this.#drag || this.#edit || !Number.isFinite(Number(v)))
                return;
            this.#value = Number(v);
            this.#render();
        });
    }

    #keep (name, v)
    {
        if (Number.isNaN(v))
            return;
        this.#set[name] = v;
        this.#render();
    }

    #description ()
    {
        const s = this.#set;
        const min = s.min ?? 0;

        return { min, max: s.max ?? 1, step: s.step ?? 0,
                 decimals: s.decimals ?? 2, default: s.default ?? min,
                 unit: this.unit, unitLong: this.unitLong,
                 travel: this.travel };
    }

    attributeChangedCallback (attr, _, text)
    {
        if (attr === 'aria-labelledby')
            this.#render();
        else
        {
            const name = SETTINGS.find((n) => n.toLowerCase() === attr);

            if (name === 'locked')
                this.locked = text !== null;
            else if (text !== null)
                this[name] = text;
        }
    }

    connectedCallback ()
    {
        if (!this.#input)
            this.#build();
        this.#render();
    }

    disconnectedCallback ()
    {
        this.#endDrag();
        this.#close(false);
        this.#settle();
    }

    #build ()
    {
        const id = `turn-knob-${++ids}`;

        this.#name = make('span', { class: 'knob-name', id });
        this.#face = make('span', { class: 'knob-face' });
        this.#input = make('input', { type: 'range', min: 0, max: NATIVE_MAX,
                                      step: 1 });
        this.#art = document.createElementNS('http://www.w3.org/2000/svg',
                                             'svg');
        this.#art.setAttribute('aria-hidden', 'true');
        this.#button = make('button', { type: 'button', tabindex: -1,
                                        class: 'knob-number' });
        this.#bubble = make('span', { class: 'knob-bubble', popover: 'manual',
                                      'aria-hidden': 'true' });
        this.#face.append(this.#input, this.#art);

        const value = make('span', { class: 'knob-value' });

        value.append(this.#button);
        this.replaceChildren(this.#name, this.#face, value, this.#bubble);

        const face = this.#face;

        face.addEventListener('mousedown', (e) => e.preventDefault());
        face.addEventListener('pointerdown', (e) => this.#press(e));
        face.addEventListener('pointermove', (e) => this.#move(e));
        face.addEventListener('pointerup', (e) => this.#release(e));
        for (const type of ['pointercancel', 'lostpointercapture'])
            face.addEventListener(type, (e) =>
            {
                const drag = this.#drag;

                if (e.pointerId !== drag?.id)
                    return;
                /* The browser took the finger, to scroll with. */
                if (type === 'pointercancel' && drag.state.touch)
                    this.#person(drag.before);
                this.#endDrag();
            });
        face.addEventListener('dblclick', () =>
        {
            if (this.#tap?.type !== 'touch' && !this.#moved)
                this.#reset();
        });

        this.#input.addEventListener('keydown', (e) => this.#key(e));
        this.#input.addEventListener('keyup', () => this.#nativeOff = false);
        this.#input.addEventListener('blur', () =>
        {
            this.#nativeOff = false;
            this.#settle();
        });
        /* Ours are the only `input' and `change' to leave the element. */
        this.#input.addEventListener('change', (e) => e.stopPropagation());
        this.#input.addEventListener('input', (e) =>
        {
            e.stopPropagation();
            this.#swipe();
        });
        this.addEventListener('wheel', (e) => this.#turnWheel(e),
                              { passive: false });

        let by = '';

        this.#button.addEventListener('pointerdown',
                                      (e) => by = e.pointerType);
        this.#button.addEventListener('click', (e) =>
        {
            this.#open(e.detail > 0 && by === 'touch');
            by = '';
        });
    }

    /* A value a person made. */
    #person (v)
    {
        if (v === this.value)
            return;
        this.#value = v;
        this.#render();
        this.dispatchEvent(new Event('input', { bubbles: true }));
    }

    /* The end of an act that began at `before'. */
    #commit (before)
    {
        if (this.value !== before)
            this.dispatchEvent(new Event('change', { bubbles: true }));
    }

    #act (v)
    {
        const before = this.value;

        this.#person(v);
        this.#commit(before);
    }

    #reset ()
    {
        const d = this.#description();

        if (!this.locked)
            this.#act(rules.clamp(d.default, d.min, d.max));
    }

    #press (e)
    {
        if (this.#drag || e.button !== 0)
            return;
        this.#input.focus({ preventScroll: true, focusVisible: false });
        if (this.locked)
            return;
        this.#settle();
        this.#face.setPointerCapture(e.pointerId);
        this.#moved = false;

        const touch = e.pointerType === 'touch';
        const escape = (k) =>
        {
            const drag = this.#drag;

            if (k.key !== 'Escape' || drag.undone)
                return;
            k.preventDefault();
            k.stopPropagation();
            drag.undone = true;
            this.#bubbleOff();
            this.#person(drag.before);
        };

        this.#drag = { id: e.pointerId, before: this.value, escape,
                       state: rules.dragStart(this.#description(), this.value,
                           { x: e.clientX, y: e.clientY, touch }) };
        window.addEventListener('keydown', escape, true);
    }

    #move (e)
    {
        const drag = this.#drag;

        if (e.pointerId !== drag?.id || drag.undone)
            return;

        const next = rules.dragMove(this.#description(), drag.state,
            { x: e.clientX, y: e.clientY,
              fine: e.shiftKey || e.ctrlKey || e.metaKey });

        drag.state = next.drag;
        if (next.value === undefined)
            return;
        this.#moved = true;
        this.#person(next.value);
        if (drag.state.touch)
            this.#bubbleOn();
    }

    #release (e)
    {
        if (e.pointerId !== this.#drag?.id)
            return;

        const last = this.#tap;
        const now = { type: e.pointerType, at: e.timeStamp,
                      x: e.clientX, y: e.clientY, moved: this.#moved };

        this.#endDrag();
        this.#tap = now;

        /* Not every browser makes a dblclick of two taps. */
        if (now.type === 'touch' && !now.moved && last?.type === 'touch' &&
            !last.moved && now.at - last.at < TAP_AGAIN_MS &&
            Math.hypot(now.x - last.x, now.y - last.y) < 30)
        {
            this.#tap = { type: 'touch' };
            this.#reset();
        }
    }

    #endDrag ()
    {
        const drag = this.#drag;

        if (!drag)
            return;
        this.#drag = null;
        window.removeEventListener('keydown', drag.escape, true);
        this.#bubbleOff();
        this.#commit(drag.before);
    }

    #bubbleOn ()
    {
        const b = this.#bubble;

        if (!b.showPopover)
            return;
        if (!b.matches(':popover-open'))
            b.showPopover();

        const face = this.#face.getBoundingClientRect();
        const room = document.documentElement.clientWidth - b.offsetWidth;
        const left = face.left + face.width / 2 - b.offsetWidth / 2;

        b.style.left = `${rules.clamp(left, 0, room)}px`;
        b.style.top = `${Math.max(0, face.top - b.offsetHeight - 12)}px`;
    }

    #bubbleOff ()
    {
        if (this.#bubble.matches?.('[popover]:popover-open'))
            this.#bubble.hidePopover();
    }

    #key (e)
    {
        if (e.ctrlKey || e.altKey || e.metaKey)
        {
            /* Left to the page, but the slider must not move by it. */
            this.#nativeOff = true;
            return;
        }

        const action = rules.keyAction(this.#description(), this.value, e.key,
                                       e.shiftKey);

        if (!action)
            return;
        e.preventDefault();
        if (this.locked || this.#drag)
            return;
        this.#settle();
        if (action.type)
            this.#open(false);
        else
            this.#act(action.value);
    }

    /* A screen reader moves the slider itself; take only which way. */
    #swipe ()
    {
        const dir = Math.sign(this.#input.valueAsNumber - this.#native);

        if (dir && !this.locked && !this.#drag && !this.#nativeOff)
            this.#act(rules.keyAction(this.#description(), this.value,
                dir > 0 ? 'ArrowUp' : 'ArrowDown').value);
        this.#render();
    }

    #turnWheel (e)
    {
        if (document.activeElement !== this.#input || this.locked ||
            e.ctrlKey || e.altKey || e.metaKey)
            return;
        e.preventDefault();
        if (this.#drag)
            return;

        /* With Shift a browser may report a wheel as sideways. */
        const raw = e.shiftKey ? -(e.deltaY || e.deltaX)
            : Math.abs(e.deltaY) >= Math.abs(e.deltaX) ? -e.deltaY : e.deltaX;
        const wheel = this.#wheel ??= { before: this.value, held: 0 };
        const { held, dir } = rules.wheelStep(wheel.held,
            raw * (e.deltaMode ? LINE_PX : 1));

        wheel.held = held;
        if (dir)
            this.#person(rules.keyAction(this.#description(), this.value,
                dir > 0 ? 'ArrowUp' : 'ArrowDown', e.shiftKey).value);
        clearTimeout(wheel.timer);
        wheel.timer = setTimeout(() => this.#settle(), WHEEL_SETTLES_MS);
    }

    #settle ()
    {
        const wheel = this.#wheel;

        if (!wheel)
            return;
        this.#wheel = null;
        clearTimeout(wheel.timer);
        this.#commit(wheel.before);
    }

    #open (touch)
    {
        if (this.#edit || this.#drag || this.locked)
            return;
        this.#settle();

        const d = this.#description();
        const box = make('input', {
            type: 'text', inputmode: d.min < 0 ? 'text' : 'decimal',
            enterkeyhint: 'done', autocomplete: 'off', class: 'knob-box',
            'aria-label': `${this.#said()}, ${rules.format(d, d.min, true)} ` +
                          `to ${rules.format(d, d.max, true)}` });
        const row = make('span', { class: 'knob-edit' });
        const edit = this.#edit = { row, box };

        box.value = edit.was = rules.number(d, this.value);
        row.append(box);

        if (touch)
            for (const [sign, key, verb] of [['-', 'ArrowDown', 'Lower'],
                                             ['+', 'ArrowUp', 'Raise']])
            {
                const step = make('button', { type: 'button', tabindex: -1,
                    class: 'knob-step', 'aria-label': `${verb} ${this.#said()}` });

                step.textContent = sign;
                /* Pressing it must not take the focus from the box. */
                step.addEventListener('mousedown', (e) => e.preventDefault());
                step.addEventListener('click', () =>
                {
                    this.#keepTyped();
                    this.#act(rules.keyAction(this.#description(), this.value,
                                              key).value);
                    box.value = edit.was =
                        rules.number(this.#description(), this.value);
                });
                if (sign === '-')
                    row.prepend(step);
                else
                    row.append(step);
            }

        box.addEventListener('keydown', (e) =>
        {
            if (e.key !== 'Enter' && e.key !== 'Escape')
                return;
            e.preventDefault();
            e.stopPropagation();
            this.#close(e.key === 'Enter');
            this.#input.focus({ preventScroll: true });
        });
        for (const type of ['input', 'change'])
            box.addEventListener(type, (e) => e.stopPropagation());
        row.addEventListener('focusout', (e) =>
        {
            if (!row.contains(e.relatedTarget))
                this.#close(true);
        });

        this.#button.style.visibility = 'hidden';
        this.#button.parentElement.append(row);

        const clip = clipOf(this);
        const at = row.getBoundingClientRect();
        const off = Math.max(0, clip.left - at.left) -
                    Math.max(0, at.right - clip.right);

        row.style.marginLeft = `${off}px`;
        box.focus({ preventScroll: true });
        box.select();
    }

    #keepTyped ()
    {
        const { box, was } = this.#edit;
        const v = box.value === was ? null
            : rules.parse(this.#description(), box.value);

        if (v !== null)
            this.#act(v);
    }

    #close (keep)
    {
        const edit = this.#edit;

        if (!edit)
            return;
        if (keep)
            this.#keepTyped();
        /* Before the removal, whose focusout comes back here. */
        this.#edit = null;
        edit.row.remove();
        this.#button.style.visibility = '';
        this.#render();
    }

    #said ()
    {
        const ids = this.getAttribute('aria-labelledby')?.split(/\s+/) ?? [];

        return ids.map((id) => document.getElementById(id)?.textContent ?? '')
            .join(' ').trim() || this.label;
    }

    #render ()
    {
        if (!this.#input)
            return;

        const d = this.#description();
        const v = this.value;
        const size = Object.hasOwn(SIZES, this.size) ? this.size : 'm';
        const m = rules.marks(d, v);
        const text = rules.format(d, v);
        const input = this.#input;

        this.#name.textContent = this.label;
        input.setAttribute('aria-labelledby',
            this.getAttribute('aria-labelledby') ?? this.#name.id);
        input.setAttribute('aria-valuetext', rules.format(d, v, true));
        input.toggleAttribute('data-locked', this.locked);
        if (this.locked)
            input.setAttribute('aria-disabled', 'true');
        else
            input.removeAttribute('aria-disabled');

        /* Short of the ends unless the value is there, so that a swipe
           toward one still moves the slider. */
        this.#native = v <= d.min ? 0 : v >= d.max ? NATIVE_MAX
            : rules.clamp(Math.round(m.p * NATIVE_MAX), 1, NATIVE_MAX - 1);
        input.value = this.#native;

        this.#art.setAttribute('viewBox', `0 0 ${SIZES[size]} ${SIZES[size]}`);
        this.#art.dataset.size = size;
        this.#art.innerHTML = svg(knobOps(size, { ...m, locked: this.locked }));

        this.#button.textContent = text;
        this.#button.setAttribute('aria-label',
            this.locked ? `${this.#said()}, ${text}`
                        : `${text}, type a value for ${this.#said()}`);
        this.#button.setAttribute('aria-disabled', String(this.locked));
        this.#bubble.textContent = text;
    }
}

customElements.define('turn-knob', TurnKnob);
