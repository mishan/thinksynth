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
 * panel.js -- a thPanel, as DOM.
 *
 * The page's half of the split src/PanelModel.h describes, and the other of
 * the two shells over it; the desktop's is src/gui/PanelView.cpp. What
 * arrives is the module's own description of a panel -- the rows, what each
 * is worth in the unit it was written in, how many decimals are worth
 * showing, which group it belongs to, whether it may be changed -- and what
 * is here is only what that looks like in a browser.
 *
 * None of the arithmetic is here, and that is the point. The rows used to be
 * built three times over in this directory, each from a different C ABI and
 * each guessing at the parts it had no access to: the knob strip rounded
 * with toPrecision(3), composerview.js rounds with toPrecision(4), and
 * neither of them has ever known that a duration is stored in samples. A row
 * now carries its own spelling and its own resolution, so there is nothing
 * left to guess.
 *
 * An edit does not write either. `onEdit(row, text)' is handed the row's id
 * and the authored spelling, and the caller sends that as a command: the
 * module validates it and every peer applies it, the page included, because
 * the page is the nearest peer and not a privileged one (docs/JAM.md).
 */

import { makeEnvelope } from './envelope.js';

/* thPanelRow::Kind. */
export const SLIDER = 0;
export const CHOICE = 1;
export const NUMBER = 2;
export const TEXT = 3;
export const READONLY = 4;
export const TOGGLE = 5;

/* A double's exact value, as a sign, a mantissa and a power of two.
 *
 * Every double is a dyadic rational and so has a finite decimal expansion.
 * This is the way to that expansion, and the reason for the BigInt below is
 * that the expansion runs to 767 digits at its longest and there is nothing
 * else here that can hold one. */
const BITS = new DataView(new ArrayBuffer(8));

function exactly (value)
{
    BITS.setFloat64(0, value);

    const hi = BITS.getUint32(0), lo = BITS.getUint32(4);
    const biased = (hi >>> 20) & 0x7ff;

    let mantissa = (BigInt(hi & 0xfffff) << 32n) | BigInt(lo);

    /* A subnormal has no implicit leading one and its exponent is the
       smallest there is rather than one less than that. */
    const exponent = biased === 0 ? -1074 : biased - 1075;

    if (biased !== 0)
        mantissa |= 1n << 52n;

    return { negative: (hi >>> 31) !== 0, mantissa, exponent };
}

/* The number a row would show, spelled the way the module spells it.
 *
 * thPanelSpell, in JavaScript, and it has to stay that: what leaves here as
 * an edit is compared against what the module has, and a page that wrote its
 * numbers its own way would make every one of those comparisons a near miss
 * -- so a slider dragged back to where it started would count as an edit.
 *
 * Which is why this is not toFixed. The module spells with %.*f, and the two
 * disagree on a value that falls exactly half way: printf rounds a tie to the
 * even digit and toFixed rounds it up, so 0.25 at one decimal is "0.2" in the
 * module and "0.3" on the page, and 500.5 ms is 500 against 501. Ties are not
 * a curiosity here -- a control's travel is powers of ten and its values land
 * on them. Nor is toFixed's disagreement always in that direction: it reads
 * the shortest decimal that names the double rather than the double, so any
 * rounding of a spelling is the wrong answer for a different reason.
 *
 * So the double is taken apart and the rounding done on its exact value, in
 * integers: value * 10^decimals as a fraction, rounded half to even. That is
 * what printf's default rounding mode does, digit for digit.
 */
export function spell (value, decimals)
{
    const places = Math.max(0, Math.min(12, Math.trunc(decimals) || 0));
    const v = Number(value);

    /* What %f prints for these, so that a row holding one reads the same in
       both shells rather than "Infinity" in one of them. */
    if (Number.isNaN(v))
        return 'nan';

    if (!Number.isFinite(v))
        return v < 0 ? '-inf' : 'inf';

    const { negative, mantissa, exponent } = exactly(v);

    const scaled = mantissa * 10n ** BigInt(places);

    let n;

    if (exponent >= 0)
        n = scaled << BigInt(exponent);         /* an integer already */
    else
    {
        const half = 1n << BigInt(-exponent);
        const whole = scaled / half;
        const rest = (scaled % half) * 2n;

        n = (rest > half || (rest === half && (whole & 1n) === 1n))
            ? whole + 1n : whole;
    }

    let digits = n.toString();

    if (places > 0)
    {
        while (digits.length <= places)
            digits = '0' + digits;

        digits = digits.slice(0, -places) + '.' + digits.slice(-places);
    }

    const text = (negative ? '-' : '') + digits;

    /* -0 is a value nothing means and every rounding of a small negative
       produces. */
    return /^-[0.]*$/.test(text) ? text.slice(1) : text;
}

/* True while somebody is using this control.
 *
 * A panel follows what is behind it, and what is behind it moves while a
 * person is typing into the box in front of it: a poll landing between the
 * `4' and the `000' of a number, or in the middle of a note set, replaces
 * what they have written with what the module still holds. So a value
 * arriving from behind the panel is not pushed into the one control that has
 * the focus -- which is also the right answer for a slider being dragged,
 * since the drag is the more recent statement of where it should be. */
const held = (el) => el === el.ownerDocument.activeElement;

/* The whole of `text' as a number, or null.
 *
 * thPanelNumberIn, in JavaScript, and it is here for the same reason spell()
 * is: Number('') is 0 and Number(' ') is 0, so a box someone emptied reads as
 * a perfectly good zero -- and 0 is outside the range of plenty of a piece's
 * knobs.
 */
export function numberIn (text)
{
    const s = String(text).trim();

    if (s === '' || !/^[-+]?(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?$/.test(s))
        return null;

    const v = Number(s);

    return Number.isFinite(v) ? v : null;
}

/* A spelling as it is shown: 0.35 for 0.3500. What is sent keeps every
   place. */
export const brief = (text) =>
    text.includes('.') ? text.replace(/\.?0+$/, '') : text;

/* What a row will accept, spelled: held inside its travel and rounded to its
 * resolution, or null for a text that is not a number at all.
 *
 * The same three rules ArgPanel::propose applies, applied before the edit
 * leaves the page rather than after it arrives.
 *
 * For a chanarg that is belt and braces -- the module does it again, and a
 * peer's intent is checked where it lands. For a knob it is the only place
 * there is: a knob is heard, so its delivery is a stamped command rather
 * than tw_panel_edit, and the command carries a number that nothing between
 * here and the write looks at. An empty box sent that path wrote 0, and a
 * number typed past the end of the range was applied unheld while the slider
 * beside it clamped.
 *
 * A row that is not `bounded' -- a composer's param -- is only rounded: its
 * range is the slider's travel, and a number past it is what was meant.
 */
export function hold (row, text)
{
    const v = numberIn(text);

    if (v === null)
        return null;

    const bounded = row.bounded !== false && row.hi >= row.lo;
    let inside = v;

    if (bounded)
        inside = Math.min(Math.max(inside, row.lo), row.hi);

    const spelled = spell(inside, row.decimals);
    const rounded = numberIn(spelled);

    if (rounded === null || !bounded)
        return spelled;

    /* Rounding can carry a value past an end whose own spelling is finer
       than the step, so the travel is checked once more after it. */
    return spell(Math.min(Math.max(rounded, row.lo), row.hi), row.decimals);
}

/* A number box's min and max, where the row holds a number to them. On one
   that does not, they would only mark a value past them invalid. */
function limit (input, row)
{
    if (row.bounded === false)
        return;

    input.min = row.lo;
    input.max = row.hi;
}

/* A slider's travel, out to `value' where the row lets a number past its
   ends: a range input pins its value to min..max, and would draw a param set
   to 12 as sitting at 8. */
function widen (input, row, value)
{
    if (row.bounded !== false || !Number.isFinite(value))
        return;

    if (value < Number(input.min))
        input.min = value;

    if (value > Number(input.max))
        input.max = value;
}

/* What a row is measured in: a duration's units, or what its label says, which
   is where a patch writes that a plain number is hertz. */
const IN_LABEL = /\s*\((ms|s|Hz|cents|semitones|dB)\)$/;
const unitOf = ({ units, label = '' }) =>
    units || (IN_LABEL.exec(label)?.[1] ?? '');

/* Where a time or a frequency sits along its slider, from 0 to 1, and the
 * value there; null for a row whose slider is even.
 *
 * Both are heard in ratios. On an even slider 4 ms of a 2 s attack is at the
 * wall, and half the travel of a cutoff is its top octave. A range from 0 has
 * no ratio to go by and is cubed. The value is rounded to three digits, which
 * is finer than a hand is.
 */
export function travel (row)
{
    const { lo, hi } = row;
    const unit = unitOf(row);

    if (!['ms', 's', 'Hz'].includes(unit) ||
        (unit === 's' ? hi * 1000 : hi) < 20)
        return null;

    const held = (v) => Math.min(Math.max(v, lo), hi);
    const near = (p, v) => p <= 0 ? lo : p >= 1 ? hi
        : held(Number(v.toPrecision(3)));

    if (lo > 0 && hi / lo >= 20)
        return { at: (v) => Math.log(held(v) / lo) / Math.log(hi / lo),
                 to: (p) => near(p, lo * (hi / lo) ** p) };

    if (lo === 0)
        return { at: (v) => Math.cbrt(held(v) / hi),
                 to: (p) => near(p, hi * p ** 3) };

    return null;
}

/* A range input over a row's value, through its travel(): put(v) shows a
   value, read() is the one it is at, and say() names it to a screen reader,
   which would otherwise read how far along it is. */
function ranged (input, row)
{
    let { lo, hi } = row;
    let way = travel(row);

    if (way === null)
    {
        input.min = lo;
        input.max = hi;
        input.step = row.step > 0 ? row.step : 'any';

        return { read: () => input.value, say: () => {},
                 put: (v) => { widen(input, row, Number(v)); input.value = v; } };
    }

    const read = () => way.to(Number(input.value));
    const say = (text) => input.setAttribute(
        'aria-valuetext', `${brief(text)} ${unitOf(row)}`);
    const put = (v) =>
    {
        const n = Number(v);

        if (row.bounded === false && Number.isFinite(n) && (n < lo || n > hi))
        {
            [lo, hi] = [Math.min(lo, n), Math.max(hi, n)];
            way = travel({ ...row, lo, hi }) ?? way;
        }

        input.value = way.at(n);
        say(spell(n, row.decimals));
    };

    input.min = 0;
    input.max = 1;
    input.step = 'any';

    /* A hundredth of the travel, and never less than the row can show: at
       the foot of a long one a hundredth rounds to no change at all. */
    input.addEventListener('keydown', (e) =>
    {
        const by = { ArrowRight: 1, ArrowUp: 1, ArrowLeft: -1, ArrowDown: -1,
                     PageUp: 10, PageDown: -10 }[e.key];

        if (by === undefined || e.ctrlKey || e.altKey || e.metaKey)
            return;

        e.preventDefault();

        const p = Number(input.value);
        const was = Number(spell(way.to(p), row.decimals));
        const least = row.step > 0 ? row.step : 0;
        const next = Number(spell(way.to(p + by / 100), row.decimals));

        put(Math.min(Math.max(
            Math.abs(next - was) < least ? was + Math.sign(by) * least : next,
            lo), hi));
        input.dispatchEvent(new Event('input', { bubbles: true }));
        input.dispatchEvent(new Event('change', { bubbles: true }));
    });

    return { read, put, say };
}

/* The control for one row, and how to put a value into it afterwards.
 *
 * Each returns the element to place and registers itself in `bound' under
 * the row's id, so that a value arriving from behind the panel -- a knob,
 * another peer, a MIDI controller -- can be pushed in without going looking
 * for it.
 */
function makeSlider (row, emit, bound)
{
    const box = document.createElement('span');
    const input = document.createElement('input');
    const shown = document.createElement('input');

    box.className = 'panelcontrol';

    input.type = 'range';

    const { read, put, say } = ranged(input, row);

    put(row.value);
    input.disabled = !row.editable;

    /* A number box beside the slider, not a label: a filter cutoff is
       something to type as well as to drag, and the desktop's panel has had
       both since there was one. Sized from the row's own valueChars, which
       is the width the widest value in this range needs. */
    shown.type = 'number';
    shown.className = 'value';
    limit(shown, row);
    shown.step = row.step > 0 ? row.step : 'any';
    shown.value = brief(spell(row.value, row.decimals));
    shown.disabled = !row.editable;
    shown.style.width = `${row.valueChars + 2}ch`;

    /* `input' rather than `change' on the range: a drag is a stream of
       edits and each of them is heard, which is what a slider is for. The
       number box waits for `change', since a half-typed number is not a
       value anybody meant. */
    input.addEventListener('input', () =>
    {
        const text = spell(read(), row.decimals);

        shown.value = brief(text);

        say(text);
        emit(text);
    });

    input.addEventListener('change', () =>
        emit.commit?.(spell(read(), row.decimals)));

    shown.addEventListener('change', () =>
    {
        const taken = hold(row, shown.value);

        /* A box holding something that is not a number has nothing to send.
           It is put back to what the row last showed rather than left
           saying it, since what is on the panel is what the module has. */
        if (taken === null)
        {
            shown.value = brief(spell(read(), row.decimals));
            return;
        }

        shown.value = brief(taken);
        put(taken);

        emit(taken);
        emit.commit?.(taken);
    });

    box.append(input, shown);

    /* Neither half while either has the focus. The module's value arrives
       four times a second whether or not this page asked for it, and half a
       typed number replaced by the value that is still there is a number
       that can never be finished -- and a slider being dragged is the more
       recent statement of where it should be. */
    bound.set(row.id, (value) =>
    {
        if (held(input) || held(shown))
            return;

        put(value);
        shown.value = brief(spell(value, row.decimals));
    });

    return box;
}

const SPOKEN = { ms: 'milliseconds', s: 'seconds', Hz: 'hertz',
                 dB: 'decibels' };

/* A label under its group's name, without the words the two begin with: Bark
   Decay in Bark is Decay, and Bark is Bark. */
function within (group, label)
{
    const words = label.split(' ');
    const said = group.split(' ');
    let n = 0;

    while (n < words.length - 1 && words[n] === said[n])
        n++;

    return /^\d/.test(words[n]) ? label : words.slice(n).join(' ');
}

/* A <turn-knob>, whose own label and number are the whole row; `home' is what
   it resets to. The page imports knob/knob.js, which defines it: this module
   is read by Node as well. */
function makeKnob (row, emit, bound, home, shape)
{
    const knob = document.createElement('turn-knob');
    const unit = unitOf(row);

    /* The module's numbers are floats: 0.7 arrives as 0.699999988. */
    const clean = (v) => Number(spell(v, row.decimals));

    Object.assign(knob, {
        shape,
        label: within(row.group, row.label.replace(IN_LABEL, '')),
        min: row.lo, max: row.hi, decimals: row.decimals,
        default: clean(home),
        /* A short range of whole numbers clicks from one to the next; over a
           long one that would be a thousand arrow presses. */
        step: row.decimals === 0 && row.hi - row.lo <= 255 ? 1 : 0,
        unit: unit === 'semitones' ? 'st' : unit, unitLong: SPOKEN[unit] ?? unit,
        travel: travel(row) === null ? 'even' : row.lo > 0 ? 'ratio' : 'cubed',
        widens: row.bounded === false, locked: !row.editable,
        value: clean(row.value),
    });

    const text = () => spell(knob.value, row.decimals);

    knob.addEventListener('input', () => emit(text()));
    /* One drawn over in mid-turn ends its turn as it goes, and by then the row
       may be another piece's. */
    knob.addEventListener('change', () =>
    {
        if (knob.isConnected)
            emit.commit?.(text());
    });
    bound.set(row.id, (value) => { knob.value = clean(value); });

    return knob;
}

function makeNumber (row, emit, bound)
{
    const input = document.createElement('input');

    input.type = 'number';
    input.className = 'value';
    limit(input, row);
    input.step = row.step > 0 ? row.step : 'any';
    input.value = brief(spell(row.value, row.decimals));
    input.disabled = !row.editable;
    input.style.width = `${row.valueChars + 2}ch`;

    input.addEventListener('change', () =>
    {
        const taken = hold(row, input.value);

        if (taken === null)
        {
            input.value = brief(spell(row.value, row.decimals));
            return;
        }

        input.value = brief(taken);

        emit(taken);
    });

    bound.set(row.id, (value) =>
    {
        if (!held(input))
            input.value = brief(spell(value, row.decimals));
    });

    return input;
}

/* Named values are a list, not a range. Six waveforms have no order worth
   dragging through, and five sixths of the travel between them means
   nothing. */
function makeChoice (row, emit, bound)
{
    const select = document.createElement('select');

    for (const c of row.choices)
        select.append(new Option(c.name, String(c.value)));

    /* A stored value the plugin does not implement has no option, and
       nothing is selected rather than the first one -- which would put
       "Sine" on screen beside an arg holding 4. */
    const pick = (value) =>
    {
        const want = String(Math.trunc(value));

        select.value = want;

        if (select.value !== want)
            select.selectedIndex = -1;
    };

    pick(row.value);

    select.disabled = !row.editable;
    select.addEventListener('change', () =>
    {
        if (select.selectedIndex >= 0)
            emit(select.options[select.selectedIndex].text);
    });

    bound.set(row.id, pick);

    return select;
}

function makeText (row, emit, bound)
{
    const input = document.createElement('input');

    input.type = 'text';
    input.value = row.text;
    input.disabled = !row.editable;

    /* On change rather than on every keystroke: half of a note set is a
       note set the module would refuse, and a refusal per character is not
       a thing to put in front of anyone. */
    input.addEventListener('change', () => emit(input.value));

    /* A number has nothing to say about this row. The value poll carries one
       for every row in the panel, and writing it here put the string
       "undefined" in the box -- a TEXT row holds words and follows only
       words, which is the same split PanelView::setText draws on the
       desktop. */
    bound.set(row.id, (value, text) =>
    {
        if (text !== undefined && !held(input))
            input.value = text;
    });

    return input;
}

/* Shown, not offered. Hiding an output outright would be worse: seeing what
   a patch produces is half of reading one. */
function makeReadonly (row, emit, bound)
{
    const span = document.createElement('span');

    /* Whether this row reads as its number or as words about it.
     *
     * Both are READONLY and they follow different things. An output the
     * plugin writes every window is a number and has to keep up with it; a
     * row standing in for a wire reads `driven by @cut' and would be
     * destroyed by having a number spelled over it. The module spells the
     * first kind itself, so a text that is exactly that spelling is the
     * number -- and the caller is left with nothing to know. */
    const words = row.text !== spell(row.value, row.decimals);

    span.className = 'paramwhat';
    span.textContent = words ? row.text : brief(row.text);

    bound.set(row.id, (value, text) =>
    {
        if (text !== undefined)
            span.textContent = text;
        else if (!words)
            span.textContent = brief(spell(value, row.decimals));
    });

    return span;
}

function makeToggle (row, emit, bound)
{
    const input = document.createElement('input');

    input.type = 'checkbox';
    input.checked = row.value !== 0;
    input.disabled = !row.editable;

    input.addEventListener('change', () => emit(input.checked ? '1' : '0'));

    bound.set(row.id, (value) => { input.checked = value !== 0; });

    return input;
}

const CONTROLS = {
    [SLIDER]: makeSlider,
    [CHOICE]: makeChoice,
    [NUMBER]: makeNumber,
    [TEXT]: makeText,
    [READONLY]: makeReadonly,
    [TOGGLE]: makeToggle,
};

/* Which of the units a number is written in.
 *
 * A menu and not a label, because on a composer's duration the unit is part
 * of what the author said: `period = 4 beats' follows the tempo and
 * `period = 2 s' does not, and the two are different pieces rather than two
 * spellings of one. Changing it keeps the number and changes what it means,
 * which is what somebody reaching for this menu is saying -- so what it
 * reports is the unit alone and the provider composes the line.
 */
function makeUnit (row, onEdit)
{
    const select = document.createElement('select');

    select.className = 'panelunit';
    select.ariaLabel = `${row.label} unit`;

    for (const unit of row.unitChoices)
        select.append(new Option(unit, unit));

    select.value = row.units;

    /* Offered even while the number is not. A bound duration carries no unit
       in the file and reads as seconds; picking one here is how the
       unbinding that follows knows what to write. */
    select.addEventListener('change', () => onEdit(row.id, select.value));

    return select;
}

/* The knob this value is read through, or none of them.
 *
 * `(value)' first, so that letting a binding go is one press rather than a
 * thing to work out. A bound row's number is shown and not offered -- what
 * moves it is the knob -- which makes this the only control on such a row
 * that does anything, and the reason it is drawn whether or not the number
 * beside it is greyed.
 *
 * `@name' to bind and a bare `@' to let go, which is the spelling
 * src/StagePanel.h documents; no knob has an empty name, so the second
 * cannot be mistaken for the first.
 */
function makeBind (row, panel, onEdit)
{
    const select = document.createElement('select');

    select.className = 'panelbind';
    select.ariaLabel = `${row.label} knob`;
    select.append(new Option('(value)', '@'));

    for (const knob of panel.knobs)
        select.append(new Option(`@${knob}`, `@${knob}`));

    select.value = row.knob === '' ? '@' : `@${row.knob}`;

    select.addEventListener('change', () => onEdit(row.id, select.value));

    return select;
}

/* For the ids that tie a row's label to its controls: there is more than
   one panel on a page. */
let labels = 0;

function makeRow (row, panel, onEdit, bound, onCommit, homes, shape = 'knob')
{
    const line = document.createElement('div');
    const label = document.createElement('label');

    line.className = 'panelrow';

    /* The row's identity, on the element.
     *
     * A closure holds it for `setValue', but anything looking at the page
     * from outside -- a harness, another script -- has only the DOM, and
     * "which knob is this slider" is not a question a label can answer:
     * the label is what the piece chose to call it. Both of the names a row
     * has go on, since a command names a knob by its number and a .gen
     * names it by its word. */
    line.dataset.row = row.id;

    if (row.knob !== '')
        line.dataset.knob = row.knob;

    /* The unit belongs with the name, not beside the number: it is a
       property of the parameter, the same on every row of it, and it costs
       no width in the value column here. */
    label.textContent = row.units === '' ? row.label
                                         : `${row.label} (${row.units})`;

    /* What the author said it is for, and failing that what the file calls
       it -- which is worth having when the label is something else. */
    line.title = row.desc === '' ? row.id : row.desc;

    const emit = (text) => onEdit(row.id, text);

    /* The end of an edit, where there is one to tell from its middle: a
       slider let go of, a box typed into. For a caller that keeps what
       is edited somewhere a stream of values would be too many writes. */
    emit.commit = (text) => onCommit?.(row.id, text);

    if (homes !== null && row.kind === SLIDER)
    {
        if (!homes.has(row.knob))
            homes.set(row.knob, row.value);

        line.classList.add('panelknob');
        line.append(makeKnob(row, emit, bound,
                             row.home ?? homes.get(row.knob), shape));

        return line;
    }

    const control = (CONTROLS[row.kind] ?? makeReadonly)(row, emit, bound);

    /* The label names every field of the control: a slider is a range and
       a box. */
    const FIELDS = 'input, select, textarea';

    label.id = `panellabel${++labels}`;

    for (const field of control.matches(FIELDS)
                            ? [control] : control.querySelectorAll(FIELDS))
        field.setAttribute('aria-labelledby', label.id);

    /* The menus that are about the value rather than being it, after the
     * control, because they qualify what is already there -- "4000,
     * milliseconds, read from no knob" is the order it is said in.
     *
     * In a box with it, so that the row stays the two cells the grid gives
     * it: the label's column and the value's. A third child would take the
     * next row's label column, which is a unit menu under somebody else's
     * name. */
    const menus = [];

    if (row.unitChoices.length > 0)
        menus.push(makeUnit(row, onEdit));

    if (row.bindable)
        menus.push(makeBind(row, panel, onEdit));

    if (menus.length === 0)
        line.append(label, control);
    else
    {
        const value = document.createElement('span');

        value.className = 'panelvalue';
        value.append(control, ...menus);
        line.append(label, value);
    }

    return line;
}

/* Rows under a heading that folds them away, open to begin with. */
function folding (name, rows)
{
    const block = document.createElement('details');
    const title = document.createElement('summary');

    block.open = true;
    block.className = 'panelgroup';
    block.setAttribute('aria-label', name);
    title.textContent = name;
    block.append(title, rows);

    return block;
}

/* A drawbar, or another like it: a few whole steps up from nothing. */
const isDrawbar = (row) => row.kind === SLIDER && row.decimals === 0 &&
    row.lo === 0 && row.hi > 3 && row.hi <= 24;

/* Per box, what each piece's knobs reset to. */
const knobHomes = new WeakMap();

/* The whole panel into `box', replacing whatever was there.
 *
 * Returns a function that puts a value into one row without calling back:
 * `setValue(id, value, text)'. The panel following the arg is not a person
 * editing it, and the two being told apart is what stops a page reporting an
 * edit nobody made. `text' is for the rows that hold words and is left out
 * for the rest -- a value poll carries numbers and nothing else, and which
 * rows have any use for one is decided here rather than by the caller.
 *
 * Grouped rows go in a <details> per group, in the order the panel lists
 * them, open to begin with -- a parameter you cannot see is a parameter you
 * will not remember the patch has. Which rows are grouped and which groups
 * survive is the model's, not this file's: a declared group beats an
 * inferred one and a group of one is not a group, and both of those are
 * settled before any of this runs.
 *
 * With `piece', a name for the piece whose knobs these are or '' for an
 * instrument's, its sliders are drawn as knobs, after the menus of their group.
 * An instrument's envelope is drawn as its shape, over a bar for each stage,
 * and a group of drawbars as faders.
 * An instrument's row says what it resets to. A piece's knob resets to the
 * value it had when its piece was first drawn in this box: letting go of one
 * writes it into the piece, so the value a later drawing brings is only where
 * it was last left.
 */
export function showPanel (box, panel, onEdit, onCommit, piece = null)
{
    if (!knobHomes.has(box))
        knobHomes.set(box, new Map());

    const pieces = knobHomes.get(box);

    if (piece !== null && !pieces.has(piece))
        pieces.set(piece, new Map());

    const homes = pieces.get(piece) ?? null;
    const bound = new Map();
    const all = homes === null ? panel.rows
              : [...panel.rows].sort((a, b) =>
                    (a.kind === SLIDER) - (b.kind === SLIDER));

    box.classList.toggle('asknobs', homes !== null);

    box.replaceChildren();

    const loose = document.createElement('div');

    loose.className = 'panelrows';

    for (const row of all)
        if (row.group === '')
            loose.append(makeRow(row, panel, onEdit, bound, onCommit, homes));

    if (loose.childElementCount > 0)
        box.append(loose);

    /* The groups panel.groups names, then any other group a row turns out to
       carry. That list is the order to draw them in and not the roll of which
       there are: drawing only what it names would leave a row off the page
       altogether, and off `bound' with it, so nothing would ever put a value
       in it and nothing would say why. The model keeps the two in step; this
       is the boundary where that stops being something to rely on. */
    const groups = [...panel.groups];

    for (const row of panel.rows)
        if (row.group !== '' && !groups.includes(row.group))
            groups.push(row.group);

    for (const group of groups)
    {
        const rows = document.createElement('div');

        const inside = all.filter((row) => row.group === group);
        const stages = piece === '' &&
            inside.every((row) => row.stage && row.kind === SLIDER);
        const faders = piece === '' && inside.length > 3 &&
                       inside.every(isDrawbar);

        rows.className = 'panelrows';

        for (const row of inside)
            rows.append(makeRow(row, panel, onEdit, bound, onCommit, homes,
                                stages ? 'bar' : faders ? 'fader' : 'knob'));

        if (stages)
        {
            const knobs = rows.querySelectorAll('turn-knob');
            const shape = makeEnvelope(Object.fromEntries(
                inside.map((row, i) => [row.stage, knobs[i]])));

            rows.prepend(shape.pic);

            /* A hand on the shape wins over what comes from behind it. */
            for (const [i, { id }] of inside.entries())
            {
                const put = bound.get(id);

                bound.set(id, (value) =>
                {
                    if (shape.held())
                        return;

                    const was = knobs[i].value;

                    put(value);
                    if (knobs[i].value !== was)
                        shape.draw();
                });
            }
        }

        box.append(folding(group, rows));
    }

    /* Among knobs under headings, what is in no group has one too, and is at
       the end. */
    if (homes !== null && groups.length > 0 && loose.isConnected)
        box.append(folding('General', loose));

    return (id, value, text) => bound.get(id)?.(value, text);
}
