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
 * <turn-knob>: a knob, a fader or a bar over a real slider. rules.js says how
 * it behaves and draw.js what it looks like; this is the page's end of them.
 */

import * as rules from './rules.js';
import { BAR, barOps, FADER, faderOps, knobOps, SIZES } from './draw.js';

const NUMBERS = ['min', 'max', 'step', 'decimals', 'default'];
const STRINGS = { label: '', unit: '', unitLong: '', travel: 'even', size: 'm',
                  shape: 'knob' };
const SETTINGS = [...NUMBERS, ...Object.keys(STRINGS), 'value', 'locked',
                  'widens'];
const NATIVE_MAX = 1000;
const MODIFIERS = ['Shift', 'Control', 'Alt', 'Meta'];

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

function write (e, text)
{
    if (e.textContent !== text)
        e.textContent = text;
}

/* null takes it away. */
function attribute (e, name, v)
{
    if (e.getAttribute(name) === v)
        return;
    if (v === null)
        e.removeAttribute(name);
    else
        e.setAttribute(name, v);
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
    #state = rules.newState();
    #drag = null;
    #edit = null;
    #settling;
    #tap = null;
    #lastTap = null;
    #native = 0;
    #nativeOff = false;
    #still;
    #name; #face; #input; #art; #grip; #button; #bubble;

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

        property('widens',
                 function () { return this.#set.widens ?? false; },
                 function (v) { this.#keep('widens', Boolean(v)); });

        property('locked', function () { return this.#state.locked; },
                 function (v) { this.#lock(Boolean(v)); });

        property('value', function ()
        {
            return rules.shown(this.#description(), this.#state);
        }, function (v)
        {
            if (Number.isFinite(Number(v)))
                this.#do(rules.code(this.#state, Number(v)));
        });
    }

    /* How far along its travel the value is, 0 to 1. */
    get position ()
    {
        return rules.posOf(rules.rangeOf(this.#description(), this.#state),
                           this.value);
    }

    /* To where a turn that far along would land. Like `value', it fires
       nothing. */
    turnTo (p, fine = false)
    {
        this.value = rules.turn(
            rules.rangeOf(this.#description(), this.#state), p, fine);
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
                 decimals: rules.places({ decimals: s.decimals ?? 2 }),
                 default: s.default ?? min, unit: this.unit,
                 unitLong: this.unitLong, travel: this.travel,
                 widens: this.widens };
    }

    attributeChangedCallback (attr, _, text)
    {
        const name = SETTINGS.find((n) => n.toLowerCase() === attr);

        if (name === 'locked' || name === 'widens')
            this[name] = text !== null;
        else if (name === 'value' && text === null)
            this.#do(rules.code(this.#state, undefined));
        else if (name && text !== null)
            this[name] = text;
        else
        {
            delete this.#set[name];
            this.#render();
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
        /* A browser with no popovers would show it where it lies. */
        this.#bubble.hidden = !this.#bubble.showPopover;
        /* Where a finger takes hold of a fader. The cap's drawing is made
           anew as it moves, and would go from under the finger. */
        this.#grip = make('span', { class: 'knob-grip' });
        this.#face.append(this.#input, this.#art, this.#grip);

        const value = make('span', { class: 'knob-value' });

        value.append(this.#button);
        this.replaceChildren(this.#name, this.#face, value, this.#bubble);

        const face = this.#face;

        face.addEventListener('mousedown', (e) => e.preventDefault());
        face.addEventListener('contextmenu', (e) =>
        {
            if (this.#drag)
                e.preventDefault();
        });
        face.addEventListener('pointerdown', (e) => this.#press(e));
        face.addEventListener('pointermove', (e) => this.#move(e));
        face.addEventListener('pointerup', (e) => this.#release(e));
        for (const type of ['pointercancel', 'lostpointercapture'])
            face.addEventListener(type, (e) =>
            {
                if (e.pointerId !== this.#drag?.id)
                    return;
                /* The browser took the finger, to scroll with. */
                if (type === 'pointercancel' && this.#drag.state.touch)
                    this.#do(rules.undo(this.#state, this.#description()));
                this.#endDrag();
            });
        /* A bar's number lets a drag through to the bar. */
        face.addEventListener('click', (e) =>
        {
            const r = this.#button.getBoundingClientRect();

            if (this.#shape() === 'bar' && !this.#tap?.moved &&
                e.clientX >= r.left && e.clientX <= r.right &&
                e.clientY >= r.top && e.clientY <= r.bottom)
                this.#open(this.#tap?.type === 'touch');
        });
        face.addEventListener('dblclick', () =>
        {
            if (this.#tap?.type !== 'touch' && !this.#tap?.moved)
                this.#reset();
        });

        this.#input.addEventListener('keydown', (e) => this.#key(e));
        this.#input.addEventListener('keyup', () => this.#nativeOff = false);
        this.#input.addEventListener('blur', () =>
        {
            this.#nativeOff = false;
            this.#input.removeAttribute('data-pointed');
            this.#do(rules.blur(this.#state, this.#description()));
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

    /* Takes on what an act left, then says what there is to hear. */
    #do ({ state, events })
    {
        if (state !== this.#state)
        {
            this.#state = state;
            this.#render();
        }
        for (const type of events)
            this.dispatchEvent(new Event(type, { bubbles: true }));
    }

    /* An act still open ends, and is heard, before the next one begins, so
       that whoever hears it can still set the value, or remove the knob. */
    #begin (kind)
    {
        this.#do(rules.end(this.#state, this.#description()));
        if (this.isConnected)
            this.#do(rules.begin(this.#state, this.#description(), kind));
    }

    /* A whole act that makes one value. */
    #act (kind, v)
    {
        this.#begin(kind);
        this.#do(rules.set(this.#state, this.#description(), v));
        this.#do(rules.end(this.#state, this.#description()));
    }

    /* What a key would make of the value. */
    #keyed (key, shift)
    {
        return rules.keyAction(
            rules.rangeOf(this.#description(), this.#state), this.value, key,
            shift);
    }

    #reset ()
    {
        this.#act('reset', this.#keyed('Delete').value);
    }

    #lock (locked)
    {
        const done = rules.lock(this.#state, this.#description(), locked);
        const typing = this.#edit?.row.contains(document.activeElement);

        if (locked)
        {
            this.#dropDrag();
            this.#shut();
        }
        this.#do(done);
        if (locked && typing)
            this.#input.focus({ preventScroll: true });
    }

    #shape ()
    {
        return ['fader', 'bar'].includes(this.shape) ? this.shape : 'knob';
    }

    #press (e)
    {
        if (this.#drag || e.button !== 0)
            return;
        this.#close(true);
        this.#input.setAttribute('data-pointed', '');
        this.#input.focus({ preventScroll: true });
        if (this.locked)
            return;
        /* A finger on a fader's track is scrolling. */
        if (this.#shape() === 'fader' && e.pointerType === 'touch' &&
            e.target !== this.#grip)
            return;
        this.#begin('drag');
        if (!this.isConnected)
            return;
        this.#face.setPointerCapture(e.pointerId);
        this.#tap = null;

        const escape = (k) =>
        {
            if (k.key !== 'Escape' || this.#state.act?.dead)
                return;
            k.preventDefault();
            k.stopPropagation();
            this.#bubbleOff();
            this.#do(rules.undo(this.#state, this.#description()));
        };

        const up = this.#shape() !== 'fader' ? 0
            : this.#art.getBoundingClientRect().height *
              (1 - 2 * FADER.end / FADER.h);

        this.#drag = { id: e.pointerId, escape, moved: false,
                       state: rules.dragStart(
                           rules.rangeOf(this.#description(), this.#state),
                           this.value, { x: e.clientX, y: e.clientY, up,
                                         touch: e.pointerType === 'touch' }) };
        window.addEventListener('keydown', escape, true);
    }

    #move (e)
    {
        const drag = this.#drag;

        if (e.pointerId !== drag?.id)
            return;
        /* A release this page never saw. */
        if (e.pointerType !== 'touch' && !(e.buttons & 1))
        {
            this.#endDrag();
            return;
        }

        const next = rules.dragMove(
            rules.rangeOf(this.#description(), this.#state), drag.state,
            { x: e.clientX, y: e.clientY,
              fine: e.shiftKey || e.ctrlKey || e.metaKey });

        drag.state = next.drag;
        if (next.value === undefined || this.#state.act?.dead)
            return;
        drag.moved = true;
        this.#do(rules.set(this.#state, this.#description(), next.value));
        /* Whoever heard that may have moved or removed the knob. */
        if (drag.state.touch && this.#drag === drag)
            this.#bubbleOn();
    }

    #release (e)
    {
        if (e.pointerId !== this.#drag?.id)
            return;

        const last = this.#lastTap;
        const now = { type: e.pointerType, at: e.timeStamp, x: e.clientX,
                      y: e.clientY, moved: this.#drag.moved };

        this.#endDrag();
        this.#tap = this.#lastTap = now;

        /* Not every browser makes a dblclick of two taps. */
        if (rules.isSecondTap(last, now))
        {
            this.#lastTap = null;
            this.#reset();
        }
    }

    /* Lets go of the pointer, leaving the act to whoever ends it. */
    #dropDrag ()
    {
        const drag = this.#drag;

        if (!drag)
            return;
        this.#drag = null;
        window.removeEventListener('keydown', drag.escape, true);
        this.#bubbleOff();
    }

    #endDrag ()
    {
        if (!this.#drag)
            return;
        this.#dropDrag();
        this.#do(rules.end(this.#state, this.#description()));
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
        const b = this.#bubble;

        if (b.showPopover && b.matches(':popover-open'))
            b.hidePopover();
    }

    #key (e)
    {
        if (!MODIFIERS.includes(e.key))
            this.#input.removeAttribute('data-pointed');
        if (e.ctrlKey || e.altKey || e.metaKey)
        {
            /* Left to the page, but the slider must not move by it. */
            this.#nativeOff = true;
            return;
        }

        const action = this.#keyed(e.key, e.shiftKey);

        if (!action)
            return;
        e.preventDefault();
        if (this.locked || this.#drag || (action.type && e.repeat))
            return;
        if (action.type)
            this.#open(false);
        else
            this.#act('key', action.value);
    }

    /* A screen reader moves the slider itself; take only which way. */
    #swipe ()
    {
        const dir = Math.sign(this.#input.valueAsNumber - this.#native);

        if (dir && !this.locked && !this.#drag && !this.#nativeOff)
            this.#act('key',
                      this.#keyed(dir > 0 ? 'ArrowUp' : 'ArrowDown').value);
        this.#input.value = this.#native;
    }

    #turnWheel (e)
    {
        if (document.activeElement !== this.#input || this.locked ||
            e.ctrlKey || e.altKey || e.metaKey)
            return;
        e.preventDefault();
        if (this.#drag)
            return;

        clearTimeout(this.#settling);
        this.#settling = setTimeout(() => this.#settle(),
                                    rules.WHEEL_SETTLES_MS);
        this.#do(rules.wheel(this.#state, this.#description(),
            rules.wheelPixels({ x: e.deltaX, y: e.deltaY, shift: e.shiftKey,
                                mode: e.deltaMode }), e.shiftKey));
    }

    #settle ()
    {
        clearTimeout(this.#settling);
        if (this.#state.act?.kind === 'wheel')
            this.#do(rules.end(this.#state, this.#description()));
    }

    #open (touch)
    {
        if (this.#edit || this.#drag || this.locked)
            return;
        this.#begin('typing');
        if (!this.isConnected)
            return;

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
                step.addEventListener('click', () => this.#stepBox(key));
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
            if (e.repeat)
                return;
            if (e.key === 'Enter' && rules.typed(this.#description(), edit.was,
                                                 box.value) === null)
            {
                box.setAttribute('aria-invalid', 'true');
                box.select();
                return;
            }
            this.#close(e.key === 'Enter');
            this.#input.focus({ preventScroll: true });
        });
        box.addEventListener('input', (e) =>
        {
            e.stopPropagation();
            box.removeAttribute('aria-invalid');
        });
        box.addEventListener('change', (e) => e.stopPropagation());
        row.addEventListener('focusout', (e) =>
        {
            /* Chromium says this of a box being removed with its knob, which
               only shows once the removal is over. */
            if (!row.contains(e.relatedTarget))
                queueMicrotask(() =>
                {
                    if (this.#edit === edit && this.isConnected)
                        this.#close(true);
                });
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

    /* Minus or plus: what was typed, then one arrow step, each an act of its
       own, with the box still open after. */
    #stepBox (key)
    {
        const edit = this.#edit;
        const v = rules.typed(this.#description(), edit.was, edit.box.value);

        if (typeof v === 'number')
            this.#act('key', v);
        this.#act('key', this.#keyed(key).value);
        if (this.#edit !== edit)
            return;
        this.#begin('typing');
        edit.box.removeAttribute('aria-invalid');
        edit.box.value = edit.was =
            rules.number(this.#description(), this.value);
    }

    #shut ()
    {
        const edit = this.#edit;

        if (!edit)
            return;
        /* Before the removal, whose focusout asks. */
        this.#edit = null;
        edit.row.remove();
        this.#button.style.visibility = '';
    }

    #close (keep)
    {
        const edit = this.#edit;

        if (!edit)
            return;

        const v = keep
            ? rules.typed(this.#description(), edit.was, edit.box.value) : null;

        this.#shut();
        if (typeof v === 'number')
            this.#do(rules.set(this.#state, this.#description(), v));
        this.#do(rules.end(this.#state, this.#description()));
    }

    #said ()
    {
        const ids = this.getAttribute('aria-labelledby')?.split(/\s+/) ?? [];

        return ids.map((id) => document.getElementById(id)?.textContent ?? '')
            .join(' ').trim() || this.label;
    }

    /* Writes only what differs: a program may set many values many times a
       second. */
    #render ()
    {
        if (!this.#input)
            return;

        const d = this.#description();
        const v = this.value;
        const size = Object.hasOwn(SIZES, this.size) ? this.size : 'm';
        const m = rules.marks(rules.rangeOf(d, this.#state), v);
        const text = rules.format(d, v);
        const input = this.#input;

        write(this.#name, this.label);
        attribute(input, 'aria-labelledby',
                  this.getAttribute('aria-labelledby') ?? this.#name.id);
        attribute(input, 'aria-valuetext', rules.format(d, v, true));
        attribute(input, 'data-locked', this.locked ? '' : null);
        attribute(input, 'aria-disabled', this.locked ? 'true' : null);

        /* Short of the ends unless the value is there, so that a swipe
           toward one still moves the slider. */
        this.#native = m.p <= 0 ? 0 : m.p >= 1 ? NATIVE_MAX
            : rules.clamp(Math.round(m.p * NATIVE_MAX), 1, NATIVE_MAX - 1);
        if (input.valueAsNumber !== this.#native)
            input.value = this.#native;

        const shape = this.#shape();

        attribute(input, 'aria-orientation',
                  shape === 'fader' ? 'vertical' : null);
        this.#draw(shape, size, m);
        attribute(this, 'data-size', size);
        attribute(this, 'data-shape', shape);

        write(this.#button, text);
        attribute(this.#button, 'aria-label',
            this.locked ? `${this.#said()}, ${text}`
                        : `${text}, type a value for ${this.#said()}`);
        attribute(this.#button, 'aria-disabled', String(this.locked));
        write(this.#bubble, text);
    }

    /* Only the value's arc and the pointer are drawn again as it turns. */
    #draw (shape, size, m)
    {
        const spec = { ...m, locked: this.locked };
        const ops = shape === 'fader' ? faderOps(spec)
            : shape === 'bar' ? barOps(spec) : knobOps(size, spec);
        const { w, h } = shape === 'fader' ? FADER : shape === 'bar' ? BAR
            : { w: SIZES[size], h: SIZES[size] };
        const key = JSON.stringify([shape, size, this.locked, m.p0, m.pd,
                                    m.ticks]);
        const art = this.#art;

        if (key !== this.#still)
        {
            const of = (test) => svg(ops.filter((o) => test(o.part)));

            this.#still = key;
            attribute(art, 'viewBox', `0 0 ${w} ${h}`);
            attribute(art, 'preserveAspectRatio',
                      shape === 'bar' ? 'none' : null);
            art.innerHTML = of((p) => p === 'track') + '<g></g>' +
                of((p) => !['track', 'value', 'pointer'].includes(p)) +
                '<g></g>';
        }

        if (shape === 'fader')
            this.#grip.style.top =
                `${100 * (1 - FADER.end / h - m.p * (1 - 2 * FADER.end / h))}%`;

        const slots = art.querySelectorAll('g');

        ['value', 'pointer'].forEach((part, i) =>
        {
            const marks = svg(ops.filter((o) => o.part === part));

            if (slots[i].drawn !== marks)
                slots[i].innerHTML = slots[i].drawn = marks;
        });
    }
}

customElements.define('turn-knob', TurnKnob);
