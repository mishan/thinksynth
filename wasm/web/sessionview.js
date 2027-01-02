/*
 * Copyright (C) 2004-2026 The thinksynth authors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * You should have received a copy of the GNU General
 * Public License along with this program; if not, write to the
 * Free Software Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

/*
 * sessionview.js -- the piece's form as a grid: a column per section in
 * play order, a row per chain and then per knob, and in each cell what
 * the section writes there (SessionModel, read by the worklet from the
 * piece's text).
 *
 * A column's heading cues its section: for the end of the one playing,
 * with Shift for the next bar line, and stopped, it goes there. A chain's
 * cell turns the chain off and back on; Enter types a level, or a knob's
 * value, and Delete takes a knob's value out of the section. A row's
 * name makes its channel the current one.
 *
 * One grid for the keyboard (WAI-ARIA's grid pattern): the arrows move
 * between cells, Home and End along a row, and only the cell last moved
 * to is in the tab order.
 *
 * Above it, the section the keyboard is in, as written: its name, its
 * length and hold, added after, copied, taken out and moved, and how the
 * list ends. A piece whose `cue @knob' picks sections by number refuses
 * what would renumber them, and says so.
 */

import { freeName } from './bandideas.js';

/* thSessionEdit::Kind. */
export const LEVEL = 0;
const ADD = 1, DUPLICATE = 2, REMOVE = 3, RENAME = 4, LENGTH = 5, HOLD = 6,
      MOVE = 7, END = 8, LOOP = 9, DRIFT = 10;

/* Engine channels are 0-based; the page names them as the file does. */
const channelName = (c) => `channel ${c + 1}`;

const ENDING = {
    ends: (g) => `Ends after ${g.columns.at(-1)?.name ?? 'the last'}`,
    loops: (g) => `Loops to ${g.loopTo}`,
    cycles: () => 'Repeats from the first',
};

const shown = (v) => String(+v.toFixed(3));

export function createSessionView ({ root, said, form, onCue, onEdit,
                                     onToggle, onPick })
{
    const field = (id) => form.querySelector(`#${id}`);
    const name = field('sessionname');
    const length = field('sessionlength');
    const hold = field('sessionhold');
    const end = field('sessionend');

    /* The section an edit names after it is made, for the keyboard to go
       to once the grid comes back. */
    let follow = null;
    let toKnob = false;         /* and the row, of a knob to come */

    let grid = null;
    let current = -1;
    let part = null;            /* the name of the one picked */
    let running = false;
    let at = { r: 1, c: 1 };
    let cued = -1;
    let marks = '';

    /* What gives the pane the pointer back (open). */
    let untouched = null;

    /* A grid that came while a value was being typed, drawn after. */
    let typing = false;
    let waiting = null;

    const cellAt = (r, c) =>
        root.querySelector(`[data-r="${r}"][data-c="${c}"]`);

    /* Emptied a frame first, so the same words twice are said twice. */
    const say = (text) =>
    {
        said.textContent = '';
        requestAnimationFrame(() => { said.textContent = text; });
    };

    function go (r, c, focus = true)
    {
        const rows = grid === null ? 0 : grid.rows.length;
        const cols = grid === null ? 0 : grid.columns.length;

        r = Math.max(0, Math.min(rows, r));
        c = Math.max(0, Math.min(cols, c));

        if (r === 0 && c === 0)
            c = 1;

        const was = cellAt(at.r, at.c);
        const to = cellAt(r, c);

        if (to === null)
            return;

        was?.setAttribute('tabindex', '-1');
        to.setAttribute('tabindex', '0');
        at = { r, c };

        if (focus)
            to.focus();

        showForm();
    }

    /* The section the keyboard is in, or the first. */
    const index = () => Math.max(at.c, 1) - 1;
    const chosen = () => grid?.columns?.[index()] ?? null;

    /* The form drawn from the grid, but for a field somebody is in. */
    function showForm ()
    {
        const col = chosen();
        const busy = (el) => el === document.activeElement;

        form.setAttribute('aria-label',
            col === null ? 'The section' : `The section ${col.name}`);

        if (!busy(end))
        {
            end.replaceChildren(new Option('Repeats from the first', 'cycles'),
                ...(col === null ? [] : [
                    new Option('Ends after the last', 'ends'),
                    ...grid.columns.map((c) =>
                        new Option(`Loops to ${c.name}`, `loop:${c.name}`))]));
            end.value = grid?.ending === 'ends' ? 'ends'
                      : grid?.ending === 'loops' ? `loop:${grid.loopTo}`
                      : 'cycles';
        }

        if (!busy(name))
            name.value = col?.name ?? '';

        if (!busy(length))
            length.value = col?.length ?? '';

        hold.checked = col?.hold ?? false;

        for (const el of form.querySelectorAll('input, button, select'))
            el.disabled = grid === null || !grid.ok ||
                          (col === null && el.id !== 'sessionadd');

        field('sessiondrift').hidden = col === null || !grid.stillRings;
        field('sessionleft').disabled ||= index() === 0;
        field('sessionright').disabled ||= index() === grid.columns.length - 1;
    }

    /* `edit' to the section chosen, and the keyboard to `then' if it is
       made. */
    const change = (edit, then = chosen()?.name) =>
        onEdit({ section: chosen()?.name ?? '', ...edit }, then);

    const taken = () => new Set(grid.columns.map((c) => c.name));

    /* A field's text goes in on Enter; Escape or leaving puts it back. */
    const typed = (el, was, make) =>
    {
        el.addEventListener('keydown', (e) =>
        {
            const v = el.value.trim();

            if (e.isComposing)
                return;

            if (e.key === 'Enter' && v !== '' && v !== was())
                make(v);
            else if (e.key !== 'Enter' && e.key !== 'Escape')
                return;

            el.blur();
        });
        el.addEventListener('blur', showForm);
    };

    typed(name, () => chosen()?.name,
          (v) => change({ kind: RENAME, name: v }, v));
    typed(length, () => chosen()?.length,
          (v) => change({ kind: LENGTH, length: v }));
    hold.addEventListener('change',
        () => change({ kind: HOLD, set: hold.checked }));

    field('sessionadd').addEventListener('click', () =>
    {
        const added = freeName('part', taken());

        change({ kind: ADD, name: added }, added);
    });
    field('sessiondup').addEventListener('click', () =>
    {
        const copy = freeName(chosen().name, taken());

        change({ kind: DUPLICATE, name: copy }, copy);
    });
    field('sessiondrift').addEventListener('click', () =>
    {
        toKnob = true;
        change({ kind: DRIFT });
    });
    field('sessionremove').addEventListener('click', () =>
    {
        const i = index();

        change({ kind: REMOVE },
               (grid.columns[i + 1] ?? grid.columns[i - 1])?.name ?? null);
    });

    /* Earlier: after the one two before it, or first; later: after the
       one after it. */
    const move = (by) =>
    {
        const i = index();

        change({ kind: MOVE, after: by < 0 ? grid.columns[i - 2]?.name ?? ''
                                           : grid.columns[i + 1].name });
    };

    end.addEventListener('blur', showForm);
    field('sessionleft').addEventListener('click', () => move(-1));
    field('sessionright').addEventListener('click', () => move(1));

    end.addEventListener('change', () =>
    {
        const v = end.value;

        change(v === 'ends' ? { kind: END, set: true }
             : { kind: LOOP, section: v.startsWith('loop:') ? v.slice(5)
                                                            : '' });
    });

    /* A cell's value typed: Enter keeps it, Escape or leaving puts the
       cell back as it was. */
    function type (td, row, column)
    {
        const input = document.createElement('input');
        const cell = row.cells[column];
        const section = grid.columns[column].name;

        input.inputMode = 'decimal';
        input.value = cell === null ? '' : String(cell);
        input.setAttribute('aria-label',
            `${row.knob ? '@' : ''}${row.name} in ${section}`);

        let done = false;

        const finish = (keep, focus = true) =>
        {
            if (done)
                return;

            done = true;
            typing = false;

            const value = Number(input.value.trim());

            input.remove();
            draw(waiting ?? grid, current, focus);
            waiting = null;

            if (!keep || input.value.trim() === '')
                return;

            if (!Number.isFinite(value))
            {
                say(`${input.value} is not a number`);
                return;
            }

            onEdit({ kind: LEVEL, section,
                     row: (row.knob ? '@' : '') + row.name, value });
        };

        input.addEventListener('keydown', (e) =>
        {
            e.stopPropagation();

            if (e.isComposing)
                return;

            if (e.key === 'Enter')
                finish(true);
            else if (e.key === 'Escape')
                finish(false);
        });
        input.addEventListener('blur', () => finish(false, false));
        typing = true;
        td.replaceChildren(input);
        input.focus();
        input.select();
    }

    function act (r, c, e)
    {
        if (grid === null)
            return;

        if (r === 0)
        {
            if (c > 0)
                onCue(c - 1, e.shiftKey);
            return;
        }

        const row = grid.rows[r - 1];

        if (c === 0)
        {
            if (!row.knob)
                onPick(row.channel, row.name);
            if (row.channel < 0)
                say(row.knob ? `@${row.name} is a knob, not a channel`
                             : `${row.name} plays no channel`);
            return;
        }

        const section = grid.columns[c - 1].name;

        if (row.knob || e.key === 'Enter')
            type(cellAt(r, c), row, c - 1);
        else
            onToggle(section, row.name);
    }

    root.addEventListener('click', (e) =>
    {
        const td = e.target.closest('[data-r]');

        if (td === null || e.target.closest('input') !== null)
            return;

        go(+td.dataset.r, +td.dataset.c);
        act(+td.dataset.r, +td.dataset.c, e);
    });

    root.addEventListener('keydown', (e) =>
    {
        const td = e.target.closest('[data-r]');

        if (td === null || grid === null)
            return;

        const r = +td.dataset.r, c = +td.dataset.c;
        const last = grid.columns.length;

        switch (e.key)
        {
            case 'ArrowLeft': go(r, c - 1); break;
            case 'ArrowRight': go(r, c + 1); break;
            case 'ArrowUp': go(r - 1, c); break;
            case 'ArrowDown': go(r + 1, c); break;
            case 'Home': e.ctrlKey ? go(0, 1) : go(r, 0); break;
            case 'End': go(e.ctrlKey ? grid.rows.length : r, last); break;
            case 'Enter':
            case ' ':
                act(r, c, e);
                break;
            case 'Delete':
            case 'Backspace':
            {
                const row = grid.rows[r - 1];

                if (r > 0 && c > 0 && row.knob && row.cells[c - 1] !== null)
                    onEdit({ kind: LEVEL, section: grid.columns[c - 1].name,
                             row: '@' + row.name, set: false });
                break;
            }
            default:
                return;
        }

        e.preventDefault();
    });

    /* The grid drawn again: what the worklet read, and which channel is
       current. Where the keyboard was stays where it was. */
    /* A heading as playing and cued, in its class and in words. */
    function marked (th, col)
    {
        th.className = (col.playing ? 'playing ' : '') +
                       (col.cued ? 'cued' : '');
        th.setAttribute('aria-description',
            (col.playing ? running ? 'playing; ' : 'starts here; ' : '') +
            (col.cued ? 'cued; ' : '') +
            'Enter cues it, Shift+Enter for the next bar');
    }

    /* The part picked, which its channel's mark does not say: two may be on
       one, and one on none. */
    function markPart ()
    {
        for (const th of root.querySelectorAll('[data-part]'))
        {
            const on = th.dataset.part === part;

            th.classList.toggle('part', on);
            if (on)
                th.setAttribute('aria-current', 'true');
            else
                th.removeAttribute('aria-current');
        }
    }

    function draw (g, channel, focus = null)
    {
        current = channel;

        if (typing)
        {
            waiting = g;
            return;
        }

        /* A grid drawn again for a channel picked is not the one an
           edit is waiting for. */
        const fresh = g !== grid;

        /* The keyboard goes from the button, which goes, to the knob it
           made. */
        const knobs = (of) => (of?.rows ?? []).map((r) => r.knob && r.name);
        const made = fresh && toKnob
            ? knobs(g).findIndex((k) => k && !knobs(grid).includes(k)) : -1;

        grid = g;
        marks = '';

        const focused = focus ?? root.contains(document.activeElement);

        if (g === null || !g.ok || g.columns.length === 0)
        {
            root.replaceChildren();
            root.textContent = g === null ? 'No piece is loaded.'
                             : g.ok ? 'This piece has no sections.'
                             : `The piece did not read: ${g.why}`;
            at = { r: 1, c: 0 };
            follow = fresh ? null : follow;
            showForm();
            return;
        }

        const table = document.createElement('table');
        const caption = table.createCaption();
        const head = table.createTHead().insertRow();
        const body = table.createTBody();

        table.setAttribute('role', 'grid');
        table.setAttribute('aria-label', 'Session');
        caption.textContent = ENDING[g.ending](g) +
            (g.cueKnob === '' ? '' : `; @${g.cueKnob} cues the sections`);

        const corner = document.createElement('td');

        corner.dataset.r = '0';
        corner.dataset.c = '0';
        corner.setAttribute('role', 'columnheader');
        head.append(corner);

        g.columns.forEach((col, k) =>
        {
            const th = document.createElement('th');
            const name = document.createElement('span');
            const length = document.createElement('span');

            th.dataset.r = '0';
            th.dataset.c = String(k + 1);
            th.setAttribute('role', 'columnheader');
            marked(th, col);
            name.className = 'name';
            name.textContent = col.name;
            length.className = 'length';
            length.textContent = col.length + (col.hold ? ', hold' : '');
            th.append(name, length);
            head.append(th);
        });

        g.rows.forEach((row, i) =>
        {
            const tr = body.insertRow();
            const th = document.createElement('th');
            const mine = !row.knob && row.channel >= 0 && row.channel === channel;

            th.dataset.r = String(i + 1);
            th.dataset.c = '0';
            th.setAttribute('role', 'rowheader');
            if (!row.knob)
                th.dataset.part = row.name;
            th.className = (row.knob ? 'knob ' : '') +
                           (row.knob || row.notes ? '' : 'quiet ') +
                           (mine ? 'current' : '');
            if (mine)
            {
                const pointer = document.createElement('span');

                pointer.setAttribute('aria-hidden', 'true');
                pointer.textContent = '\u25b8 ';
                th.append(pointer);
            }

            th.append((row.knob ? '@' : '') + row.name);
            th.setAttribute('aria-description', [
                mine ? 'the current channel' : '',
                row.channel >= 0 ? channelName(row.channel) : '',
                !row.knob && !row.notes ? 'plays no notes' : '',
                row.cues ? `drives @${g.cueKnob}` : '',
            ].filter((s) => s !== '').join('; '));
            tr.append(th);

            row.cells.forEach((v, k) =>
            {
                const td = document.createElement('td');

                td.dataset.r = String(i + 1);
                td.dataset.c = String(k + 1);
                td.setAttribute('role', 'gridcell');
                td.className = (v === null ? 'unset ' : '') +
                               (!row.knob && v === 0 ? 'off' : '');
                td.textContent = v !== null ? shown(v) : row.knob ? '' : '1';
                td.setAttribute('aria-label',
                    v === null ? row.knob ? 'not set' : '1, not written'
                    : !row.knob && v === 0 ? '0, off' : shown(v));
                tr.append(td);
            });
        });

        for (const el of table.querySelectorAll('[data-r]'))
            el.setAttribute('tabindex', '-1');

        root.replaceChildren(table);
        markPart();

        const followed = fresh
            ? g.columns.findIndex((col) => col.name === follow) : -1;
        const r = made >= 0 ? made + 1
                            : Math.max(Math.min(at.r, g.rows.length), 0);
        const c = followed >= 0 ? followed + 1
                                : Math.max(Math.min(at.c, g.columns.length), 1);

        follow = fresh ? null : follow;
        at = { r: -1, c: -1 };
        toKnob = toKnob && !fresh;
        go(r, c, focused || made >= 0);
    }

    return {
        draw,
        pick: (name) =>
        {
            part = name;
            markPart();
        },

        /* The keyboard to a chain's cell in a section, both by number, from
           a press elsewhere. The pane may have come up under the pointer,
           where the rest of a double-click or a tap would edit it. */
        open: (section, chain) =>
        {
            const pane = root.parentElement;

            pane.style.pointerEvents = 'none';
            clearTimeout(untouched);
            untouched = setTimeout(() => { pane.style.pointerEvents = ''; },
                                   500);
            go(chain + 1, section + 1);
        },

        /* The section the keyboard goes to when the grid next comes. */
        follow: (section) => { follow = section ?? null; },

        /* The scheduler's sections, as the tape says, and whether it
           plays: the headings marked, and the one cued that starts said. */
        at (section, sectionCued, playing)
        {
            const now = `${section} ${sectionCued} ${playing}`;

            if (now === marks)
                return;

            marks = now;
            running = playing;

            grid?.columns?.forEach((col, k) =>
            {
                col.playing = k === section;
                col.cued = k === sectionCued;

                const th = cellAt(0, k + 1);

                if (th !== null)
                    marked(th, col);
            });

            if (cued >= 0 && section === cued && sectionCued !== cued)
                say(`${grid?.columns[section]?.name ?? 'The section'} starts`);

            cued = sectionCued;
        },

        say,
    };
}
