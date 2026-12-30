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
 * frame.js -- a window in fixed areas: columns and a strip around a stage.
 *
 * The page says what goes where (`areas', `strips', `drawers', `modes') and
 * this moves the elements there; a person can resize and hide an area and
 * cannot move anything. The stage shows one of the mode's views at a time,
 * or a guest: an element that is no view of the mode, up until Back. The
 * verbs are a tiler's, so a page can have either one behind them. `onShow'
 * is told exactly when an element comes into or leaves view, so that its
 * work can stop while nobody sees it.
 *
 * Where `fold' matches, the same table takes a small screen's shape: the
 * columns share one sheet over a row of buttons, the bottom strip is one of
 * them, and everything starts shut. A mode may have views of its own for
 * that shape, `folded', and is then left on one of each.
 *
 * Where the frame is not wanted the elements stay where the document has
 * them, and are in view as far as the scroll says.
 */

const OFF = 'data-pane-off';

/* What the stage is never squeezed under by the columns beside it, and
   what an arrow key moves a border by. */
const STAGE_PX = 320;
const STEP_PX = 16;

/* How far outside the window an element in the document still counts as
   on the screen. */
const NEAR_PX = 100;

/* A folded sheet at its least, and the stage's least share of the window,
   upright and `short', where the sheet and the keys shut each other. */
const SHEET_PX = 90;
const SHARE = 0.25;
const SHORT_SHARE = 0.4;
/* What upright keeps for the view, and for each open strip over it. */
const VIEW_PX = 90;
const STRIP_PX = 110;

/* Where Escape is the box's own. */
const TYPING = 'input:not([type="checkbox"], [type="radio"], ' +
    '[type="range"]), textarea, select, [contenteditable], source-box, dialog';

const make = (tag, className) =>
{
    const el = document.createElement(tag);

    el.className = className;
    return el;
};

export function createFrame ({ root, catalog, areas, strips = [],
                               drawers = [], modes, mode, store,
                               onShow = () => {}, onView = () => {},
                               onShape = () => {}, on = false,
                               fold = null, folded: forced = false,
                               short = '(max-height: 30em)', menu = null,
                               foldMenu = null, foldOpener = null,
                               param = 'panes' })
{
    const items = new Map();
    const shown = new Map();
    const inView = new Map();
    const narrow = fold === null ? null : matchMedia(fold);
    const low = matchMedia(short);
    const asked = new URLSearchParams(location.search).get(param);
    const wanted = asked === null ? on : asked !== '0';

    let where = mode;
    const tiled = wanted;       /* or the document, as it was written */
    let folded = false;
    let sheet = null;           /* the folded area that is up */
    let keys = false;           /* and whether the bottom strip is */
    let head = null;            /* the view chosen */
    let guest = null;           /* on the stage in its place */
    let raised = null;          /* put under either for somebody to read */
    let opener = null;          /* what Back gives the focus to */
    let front = null;           /* what onView was last told */
    let open = null;            /* the drawer that is up */
    let ready = false;          /* the page has what this returns */
    let onScreen = new Set();
    let above = null;
    let saved = read();

    for (const id of catalog)
    {
        const el = document.getElementById(id);

        if (el === null)
            continue;

        const summary = el.tagName === 'DETAILS'
            ? el.querySelector(':scope > summary') : null;
        const item = {
            id, el, summary,
            title: el.dataset.paneTitle ?? summary?.textContent.trim() ?? id,
            host: null,
        };

        summary && el.addEventListener('toggle', () => settle());
        items.set(id, item);
    }

    const playable = (id) =>
        items.has(id) && !items.get(id).el.hasAttribute(OFF);

    /* ---- what was kept ---- */

    /* Anybody can have written anything there, so each value is taken only
       if it is one this frame could have written. */
    function read ()
    {
        const kept = { sizes: {}, hidden: new Set(), open: new Set(),
                       views: {} };
        let was = null;

        try
        {
            was = JSON.parse(localStorage.getItem(store));
        }
        catch
        {
            /* No storage, or not JSON: the defaults. */
        }

        if (Number.isFinite(was?.sizes?.sheet) && was.sizes.sheet >= SHEET_PX &&
            was.sizes.sheet < 10000)
            kept.sizes.sheet = was.sizes.sheet;

        for (const { id, min } of areas)
        {
            const px = was?.sizes?.[id];

            if (Number.isFinite(px) && px >= min && px < 10000)
                kept.sizes[id] = px;

            if (Array.isArray(was?.hidden) && was.hidden.includes(id))
                kept.hidden.add(id);
        }

        for (const { id } of strips)
            if (Array.isArray(was?.open) && was.open.includes(id))
                kept.open.add(id);

        for (const [name, { views, folded }] of Object.entries(modes))
            for (const [slot, list] of [[name, views],
                                        [`${name} folded`, folded?.views]])
            {
                const view = was?.views?.[slot];

                if (list?.some((v) => v.id === view))
                    kept.views[slot] = view;
            }

        return kept;
    }

    const keep = () =>
    {
        try
        {
            localStorage.setItem(store, JSON.stringify(
                { ...saved, hidden: [...saved.hidden],
                  open: [...saved.open] }));
        }
        catch
        {
            /* None to spare: kept until the page goes. */
        }
    };

    /* ---- the document, when there is no frame ---- */

    const near = (el) =>
    {
        const r = el.getBoundingClientRect();

        return r.bottom >= -NEAR_PX && r.top <= innerHeight + NEAR_PX &&
               r.right >= -NEAR_PX && r.left <= innerWidth + NEAR_PX;
    };

    const sight = new IntersectionObserver((changes) =>
    {
        for (const e of changes)
            inView.set(e.target.id, e.isIntersecting);

        settle();
    }, { rootMargin: `${NEAR_PX}px` });

    const visible = (id) =>
    {
        const p = items.get(id);

        return p !== undefined && playable(id) && !document.hidden &&
            (tiled ? onScreen.has(id)
                   : (p.summary === null || p.el.open) &&
                     (inView.get(id) ?? near(p.el)));
    };

    function settle ()
    {
        for (const id of items.keys())
        {
            const now = visible(id);

            if (shown.get(id) !== now)
            {
                shown.set(id, now);
                onShow(id, now);
            }
        }
    }

    const adopt = (p) =>
    {
        if (p.host !== null)
            return p.host;

        const body = make('div', 'panebody');

        p.host = make('section', 'pane');
        p.host.id = `pane-${p.id}`;
        p.host.tabIndex = -1;
        p.host.setAttribute('aria-label', p.title);
        body.append(p.el);
        p.host.append(body);

        /* The fold is the frame's to open. */
        if (p.summary !== null)
        {
            p.el.open = true;
            p.summary.hidden = true;
        }

        return p.host;
    };

    /* ---- the areas ---- */

    const box = make('div', 'frame');
    const stage = make('div', 'framestage');
    const bar = make('div', 'framehead');
    const choices = make('fieldset', 'frameviews');
    const backTo = make('button', 'frameback');
    const body = make('div', 'framebody');
    const rows = new Map();
    const boxes = new Map();
    const seps = new Map();
    const trays = new Map();

    root.classList.add('frameroot');
    backTo.type = 'button';
    backTo.addEventListener('click', () => back());
    bar.append(choices, backTo);
    stage.append(bar, body);
    box.append(stage);

    for (const t of strips)
    {
        const row = make('div', 'framestrip');
        const toggle = make('button', 'framestripname');

        toggle.type = 'button';
        toggle.id = `framestrip-${t.id}`;
        toggle.textContent = t.name;
        toggle.addEventListener('click', () => unfold(t.id,
                                                     !saved.open.has(t.id)));
        row.append(toggle);
        rows.set(t.id, row);
        stage.append(row);
    }

    for (const a of areas)
    {
        const el = make('div', `framearea frame-${a.side}`);
        const sep = make('div', `framesep framesep-${a.side}`);
        const flat = a.side === 'bottom';

        el.id = `frame-${a.id}`;
        sep.id = `framesep-${a.id}`;
        sep.tabIndex = 0;
        sep.setAttribute('role', 'separator');
        sep.setAttribute('aria-label', `${a.name} ${flat ? 'height' : 'width'}`);
        sep.setAttribute('aria-orientation', flat ? 'horizontal' : 'vertical');
        sep.setAttribute('aria-controls', el.id);
        boxes.set(a.id, el);
        seps.set(a.id, sep);
        box.append(el, sep);
        drag(sep, {
            id: a.id, flat, sign: a.side === 'left' ? 1 : -1,
            size: () => sizeOf(a).px,
            resize: (px) => resize(a.id, a.min, sizeOf(a).most, px),
        });
    }

    /* Folded: the sheet's handle, and a button for each area. */
    const handle = make('div', 'framesep framesep-sheet');
    const buttons = make('div', 'framefolds');
    let sheetSize = { px: 0, most: 0 };

    handle.id = 'framesep-sheet';
    handle.tabIndex = 0;
    handle.setAttribute('role', 'separator');
    handle.setAttribute('aria-label', 'Sheet height');
    handle.setAttribute('aria-orientation', 'horizontal');
    drag(handle, {
        id: 'sheet', flat: true, sign: -1, size: () => sheetSize.px,
        resize: (px) => resize('sheet', SHEET_PX, sheetSize.most, px),
    });

    for (const a of areas)
    {
        const b = make('button', 'framefold');

        b.type = 'button';
        b.id = `framefold-${a.id}`;
        b.textContent = a.name;
        b.setAttribute('aria-controls', `frame-${a.id}`);
        b.addEventListener('click',
                           () => unfoldArea(a, b.ariaExpanded !== 'true'));
        buttons.append(b);
    }

    box.append(handle, buttons);

    for (const d of drawers)
    {
        const tray = make('div', 'framedrawer');
        const close = make('button', 'framedrawerclose');
        const name = d.name;

        tray.id = `frame-${d.id}`;
        tray.hidden = true;
        tray.setAttribute('role', 'group');
        tray.setAttribute('aria-label', name);
        close.type = 'button';
        close.textContent = 'Close';
        close.setAttribute('aria-label', `Close ${name}`);
        close.addEventListener('click', () => dismiss(d.id));
        tray.addEventListener('keydown', (e) =>
        {
            if (e.key === 'Escape' && !e.defaultPrevented)
            {
                e.preventDefault();
                dismiss(d.id);
            }
        });
        tray.append(close);
        trays.set(d.id, tray);
        box.append(tray);
        d.opener?.setAttribute('aria-expanded', 'false');
    }

    /* The mode as it is in this shape, and what its view is kept under. */
    const plan = () => (folded && modes[where]?.folded) || modes[where];
    const slot = (name) => folded && modes[name]?.folded ? `${name} folded`
                                                         : name;
    const areaOf = (id) => areas.find(
        (a) => a.holds.includes(id) && !plan()?.without?.includes(a.id));
    const empty = (a) => a.holds.every(
        (id) => !playable(id) || areaOf(id) !== a);
    const stripOf = (id) => strips.find((t) => t.holds.includes(id));
    const drawerOf = (id) => drawers.find((d) => d.holds.includes(id));
    const onStage = (id) => areaOf(id) === undefined &&
                            stripOf(id) === undefined &&
                            drawerOf(id) === undefined;
    const views = () => plan()?.views ?? [];
    const offered = () => views().filter(
        (v) => v.when?.() !== false && playable(v.id) && onStage(v.id));
    const isView = (id) => views().some((v) => v.id === id);
    const guests = () => [...items.keys()].filter(
        (id) => playable(id) && onStage(id) &&
                !views().some((v) => v.id === id || v.with?.includes(id)));

    /* The size asked for, or the default, held to what the window has. */
    const sizeOf = (a) =>
    {
        const flat = a.side === 'bottom';
        const others = areas.filter(
            (o) => o !== a && o.side !== 'bottom' && !boxes.get(o.id).hidden)
            .reduce((n, o) => n + (saved.sizes[o.id] ?? o.size) +
                             seps.get(o.id).offsetWidth, 0);
        const most = Math.max(a.min, Math.floor(
            flat ? box.clientHeight / 2
                 : box.clientWidth - others - seps.get(a.id).offsetWidth -
                   STAGE_PX));

        return { px: Math.min(most, saved.sizes[a.id] ?? a.size), most };
    };

    /* Folded, the keys and then the sheet take what the stage's share
       leaves. */
    const measureFolded = () =>
    {
        const keyed = areas.find((a) => a.side === 'bottom');
        const up = sheet !== null && !boxes.get(sheet).hidden;
        /* Upright, the stage also has room for what is in it: a strip that
           is open, and some of the view over it. */
        const needs = low.matches ? 0 : bar.offsetHeight + VIEW_PX +
            STRIP_PX * strips.filter((t) => saved.open.has(t.id) &&
                                            t.holds.some(playable)).length;
        /* What lies between the stage, the handle, the sheet, the keys
           and the buttons. */
        const gaps = (parseFloat(getComputedStyle(box).rowGap) || 0) *
                     (1 + (up ? 2 : 0) + (keys ? 1 : 0));
        const room = box.clientHeight - gaps - buttons.offsetHeight -
            Math.max(needs, Math.ceil(innerHeight *
                (low.matches ? SHORT_SHARE : SHARE)));
        const under = up ? handle.offsetHeight + SHEET_PX : 0;
        const strip = keys && keyed !== undefined
            ? Math.max(0, Math.min(keyed.size, room - under))
            : 0;
        const most = Math.max(SHEET_PX,
                              room - strip - handle.offsetHeight);
        const px = Math.min(most, saved.sizes.sheet ??
                                  Math.round(innerHeight * 0.4));

        sheetSize = { px: up ? px : 0, most };
        box.style.setProperty('--frame-keys', `${strip}px`);
        box.style.setProperty('--frame-sheet', `${sheetSize.px}px`);
        handle.setAttribute('aria-valuemin', String(SHEET_PX));
        handle.setAttribute('aria-valuemax', String(most));
        handle.setAttribute('aria-valuenow', String(px));
    };

    const measure = () =>
    {
        if (folded)
            return measureFolded();

        for (const a of areas)
        {
            const sep = seps.get(a.id);
            const { px, most } = sizeOf(a);

            box.style.setProperty(`--frame-${a.side}`,
                                  boxes.get(a.id).hidden ? '0px' : `${px}px`);
            sep.setAttribute('aria-valuemin', String(a.min));
            sep.setAttribute('aria-valuemax', String(most));
            sep.setAttribute('aria-valuenow', String(px));
        }
    };

    function resize (id, min, most, px)
    {
        saved.sizes[id] = Math.round(Math.max(min, Math.min(most, px)));
        keep();
        measure();
    }

    /* A separator's pointer and keys. `sign' is the way that makes what it
       sizes bigger. */
    function drag (sep, { id, flat, sign, size, resize })
    {
        const along = (e) => (flat ? e.clientY : e.clientX);
        let from = null;

        sep.addEventListener('pointerdown', (e) =>
        {
            if (e.button !== 0)
                return;

            e.preventDefault();
            sep.setPointerCapture(e.pointerId);
            from = { at: along(e), px: size() };
        });
        sep.addEventListener('pointermove', (e) =>
        {
            if (from !== null)
                resize(from.px + sign * (along(e) - from.at));
        });
        sep.addEventListener('lostpointercapture', () => { from = null; });
        sep.addEventListener('dblclick', () =>
        {
            delete saved.sizes[id];
            keep();
            measure();
        });
        sep.addEventListener('keydown', (e) =>
        {
            const way = (flat ? ['ArrowUp', 'ArrowDown']
                              : ['ArrowLeft', 'ArrowRight']).indexOf(e.key);

            if (way < 0)
                return;

            e.preventDefault();
            resize(size() + sign * (way === 1 ? STEP_PX : -STEP_PX));
        });
    }

    /* ---- what is where ---- */

    /* Moved only when it is somewhere else: a move drops the focus and
       the scroll. */
    const put = (parent, host) =>
    {
        if (host.parentNode !== parent)
            parent.append(host);
    };

    function stack ()
    {
        const ok = (id) => playable(id) && onStage(id);
        let up;

        if (guest !== null && ok(guest))
            up = [guest];
        else
        {
            /* Not kept: a view that is away for now comes back. */
            const here = offered();
            const view = [head, saved.views[slot(where)]].map(
                (id) => here.find((v) => v.id === id)).find(Boolean) ?? here[0];

            up = view === undefined ? []
                : [view.id, ...(view.with ?? []).filter(ok)];
        }

        if (raised !== null && ok(raised) && !up.includes(raised))
            up.push(raised);

        return up;
    }

    /* ---- over the stage: the views to choose, or the way back ---- */

    function drawHead (up)
    {
        const here = offered();
        const key = here.map((v) => v.id).join();
        const away = guest !== null && up[0] === guest;

        /* Made again only when the views are others: the arrows move
           through these, and a new radio has not the focus. */
        if (choices.dataset.views !== key)
        {
            const legend = make('legend', '');

            legend.textContent = 'View';
            choices.dataset.views = key;
            choices.replaceChildren(legend, ...here.map((v) =>
            {
                const label = make('label', '');
                const radio = make('input', '');

                radio.type = 'radio';
                radio.name = 'frameview';
                radio.value = v.id;
                radio.addEventListener('change', () => choose(v.id));
                label.append(radio, v.name);
                return label;
            }));
        }

        for (const radio of choices.querySelectorAll('input'))
            radio.checked = radio.value === up[0];

        choices.hidden = away || here.length < 2;
        backTo.hidden = !away && !up.includes(raised);
        backTo.textContent = `Back to ${modes[where]?.name}`;
        bar.hidden = choices.hidden && backTo.hidden;

        /* Where they scroll, the one chosen stays in sight. */
        const on = choices.querySelector(':checked')?.parentElement;

        if (on && choices.scrollWidth > choices.clientWidth)
        {
            const at = on.getBoundingClientRect();
            const of = choices.getBoundingClientRect();

            choices.scrollLeft += Math.min(0, at.left - of.left) +
                                  Math.max(0, at.right - of.right);
        }
    }

    function render ()
    {
        onScreen = new Set();

        if (!tiled)
            return settle();

        const up = stack();

        for (const p of items.values())
        {
            const a = areaOf(p.id);
            const t = stripOf(p.id);
            const d = drawerOf(p.id);
            const host = adopt(p);

            put(a ? boxes.get(a.id) : t ? rows.get(t.id)
                  : d ? trays.get(d.id) : body, host);
            host.hidden = t ? !saved.open.has(t.id)
                            : !a && !d && !up.includes(p.id);
            host.classList.toggle('raised', p.id === raised);
        }

        for (let i = 1; i < up.length; i++)
        {
            const host = items.get(up[i]).host;
            const before = items.get(up[i - 1]).host;

            if (host.compareDocumentPosition(before) &
                Node.DOCUMENT_POSITION_FOLLOWING)
                before.after(host);
        }

        box.classList.toggle('folded', folded);

        if (low.matches && keys && sheet !== null)
            sheet = null;

        for (const a of areas)
        {
            const flat = a.side === 'bottom';
            const wantedUp = folded ? (flat ? keys : sheet === a.id)
                                    : !saved.hidden.has(a.id);
            const gone = !wantedUp || empty(a);
            const button = buttons.querySelector(`#framefold-${a.id}`);

            boxes.get(a.id).hidden = gone;
            seps.get(a.id).hidden = folded || gone;
            button.hidden = empty(a);
            button.setAttribute('aria-expanded', String(!gone));

            if (!gone)
                a.holds.filter(playable).forEach((id) => onScreen.add(id));
        }

        buttons.hidden = !folded;
        handle.hidden = !folded || sheet === null || boxes.get(sheet).hidden;

        for (const t of strips)
        {
            const row = rows.get(t.id);
            const toggle = row.querySelector(':scope > button');
            const is = saved.open.has(t.id);

            /* Folded, a strip not asked for is only in the menu. */
            row.hidden = !t.holds.some(playable) || (folded && !is);
            toggle.setAttribute('aria-expanded', String(is));
            toggle.setAttribute('aria-controls', `pane-${t.holds[0]}`);

            if (is)
                t.holds.filter(playable).forEach((id) => onScreen.add(id));
        }

        for (const d of drawers)
        {
            const is = open === d.id;

            trays.get(d.id).hidden = !is;
            d.opener?.setAttribute('aria-expanded', String(is));

            if (is)
                d.holds.filter(playable).forEach((id) => onScreen.add(id));
        }

        up.forEach((id) => onScreen.add(id));
        drawHead(up);
        measure();
        list();

        /* A focus left in what has gone would act on nothing in sight. */
        if (stage.contains(document.activeElement) &&
            !document.activeElement.checkVisibility())
            document.activeElement.blur();

        settle();

        const now = `${where} ${up[0]}`;

        if (now !== front)
        {
            front = now;
            onView(where, up[0]);
        }
    }

    /* ---- the menu: what to show, then the mode's guests ---- */

    const menus = [menu, foldMenu].filter((m) => m !== null);
    const unlist = (m) =>
    {
        m.querySelector(':scope > .framechecks')?.remove();
        m.querySelector(':scope > .panedrawer')?.remove();
    };

    function list ()
    {
        const into = folded ? foldMenu : menu;

        menus.filter((m) => m !== into).forEach(unlist);

        if (into === null)
            return;

        const checks = make('div', 'framechecks');
        const rest = make('div', 'panedrawer');
        const was = into.contains(document.activeElement)
            ? document.activeElement.id : null;
        const add = (id, name, checked, disabled, set) =>
        {
            const label = make('label', '');
            const check = make('input', '');

            check.type = 'checkbox';
            check.id = `frameshow-${id}`;
            check.checked = checked;
            check.disabled = disabled;
            check.addEventListener('change', () => set(check.checked));
            label.append(check, ` ${name}`);
            checks.append(label);
        };

        /* Folded, the areas have their buttons. */
        for (const a of folded ? [] : areas)
            add(a.id, a.name, !saved.hidden.has(a.id), empty(a), (on) =>
            {
                saved.hidden[on ? 'delete' : 'add'](a.id);
                keep();
                render();
            });

        for (const t of strips)
            add(t.id, t.name, saved.open.has(t.id), !t.holds.some(playable),
                (on) => unfold(t.id, on));

        /* And a drawer, whose opener may be in an area that is shut. */
        for (const id of [...guests(), ...(folded ? drawers.map(
            (d) => d.holds[0]).filter(playable) : [])])
        {
            const b = make('button', 'paneclosed');

            b.type = 'button';
            b.id = `panereopen-${id}`;
            b.textContent = items.get(id).title;
            b.addEventListener('click', () => present(id));
            rest.append(b);
        }

        rest.hidden = rest.childElementCount === 0;
        unlist(into);
        into.prepend(checks, rest);

        if (was)
            document.getElementById(was)?.focus();
    }

    /* ---- the verbs ---- */

    function unfoldArea (a, on)
    {
        if (a.side === 'bottom')
            keys = on;
        else
            sheet = on ? a.id : null;

        if (on && low.matches)
        {
            if (a.side === 'bottom')
                sheet = null;
            else
                keys = false;
        }

        render();
    }

    function unfold (id, on)
    {
        saved.open[on ? 'add' : 'delete'](id);
        keep();
        render();
    }

    /* One of the mode's views, leaving the focus where it is. */
    function choose (id)
    {
        if (!isView(id))
            return;

        head = saved.views[slot(where)] = id;
        guest = raised = null;
        keep();
        render();
    }

    function present (id, { focus = true } = {})
    {
        if (!tiled || !playable(id))
            return;

        const a = areaOf(id);
        const t = stripOf(id);
        const d = drawerOf(id);

        if (a && folded)
            unfoldArea(a, true);
        else if (a)
        {
            saved.hidden.delete(a.id);
            keep();
        }
        else if (t)
        {
            saved.open.add(t.id);
            keep();
        }
        else if (d)
            open = d.id;
        else if (!focus)
        {
            /* Raised at somebody: under what they are in, never over it. */
            if (!stack().includes(id))
                raised = id;
        }
        else if (isView(id))
            choose(id);
        else
        {
            if (guest === null)
            {
                const at = document.activeElement;

                /* The menu shuts behind a pick, and the body is no place. */
                opener = at === document.body ||
                    menus.some((m) => m.contains(at))
                    ? (folded ? foldOpener
                              : menu?.closest('details')
                                    ?.querySelector('summary'))
                    : at;
            }

            guest = id;
            raised = null;
        }

        render();

        if (focus)
            items.get(id).host.focus();
    }

    function back ()
    {
        const to = guest === null ? null : opener;

        guest = raised = null;
        render();

        if (to?.isConnected && to.checkVisibility())
            to.focus();
        else
            items.get(stack()[0])?.host.focus();
    }

    /* Last to hear it, so that whatever wanted the key has had it. The
       drawer goes first, then the sheet, then what is on the stage. */
    document.addEventListener('keydown', (e) =>
    {
        const up = folded && sheet !== null && !handle.hidden;

        if (!tiled || e.key !== 'Escape' || e.defaultPrevented ||
            (open === null && !up && guest === null && raised === null) ||
            (e.target !== document.body && e.target !== foldOpener &&
             !drawers.some((d) => d.opener === e.target) &&
             !root.contains(e.target)) ||
            e.target.closest(TYPING))
            return;

        e.preventDefault();

        if (open !== null)
            return dismiss(open);

        if (!up)
            return back();

        const button = buttons.querySelector(`#framefold-${sheet}`);

        sheet = null;
        render();
        button.focus();
    });

    function dismiss (id)
    {
        if (open !== id)
            return false;

        const d = drawers.find((o) => o.id === id);
        const had = trays.get(id).contains(document.activeElement);

        open = null;
        render();

        if (had)
            d.opener?.focus();

        return true;
    }

    /* Wide or folded, as the window is now. */
    const shape = () =>
    {
        const small = tiled && (forced || (narrow?.matches ?? false));

        if (small === folded)
            return;

        /* Whoever is looking at something goes on looking at it. One that
           only the other shape has is left chosen for the way back. */
        if (guest === null && front !== null &&
            (head === null || offered().some((v) => v.id === head)))
            head = stack()[0] ?? null;

        folded = small;
        sheet = null;
        keys = false;
        document.body.classList.toggle('folded', folded);
        render();

        if (ready)
            onShape();
    };

    narrow?.addEventListener('change', shape);
    low.addEventListener('change', () => tiled && render());
    document.addEventListener('visibilitychange', settle);
    new ResizeObserver(() => tiled && measure()).observe(box);

    if (tiled)
    {
        document.body.classList.add('tiled');
        root.append(box);
        shape();
        render();
    }
    else
        items.forEach((p) => sight.observe(p.el));

    ready = true;

    return {
        visible,
        present,
        dismiss,

        available: (id, ok) =>
        {
            const p = items.get(id);

            if (p === undefined || playable(id) === ok)
                return;

            p.el.toggleAttribute(OFF, !ok);
            render();
        },

        choose,

        /* When what a view's `when' reads has changed. */
        refresh: () => render(),

        framed: () => tiled,
        folded: () => folded,

        /* The view kept for a mode. */
        viewOf: (name) => saved.views[slot(name)],

        /* What this mode has to be looked at, out of the table. */
        offers: () => ({
            modes: Object.keys(modes),
            views: offered().map((v) => v.id),
            guests: guests(),
            areas: areas.filter((a) => !empty(a)).map((a) => a.id),
            drawers: drawers.filter((d) => d.holds.some(playable))
                .map((d) => d.id),
            strips: strips.filter((t) => t.holds.some(playable))
                .map((t) => t.id),
        }),

        mode: (name) =>
        {
            if (name === where)
                return;

            where = name;
            head = guest = raised = open = null;
            render();
        },

        reset: () =>
        {
            saved = { sizes: {}, hidden: new Set(), open: new Set(),
                      views: {} };
            head = guest = raised = open = sheet = null;
            keys = false;
            keep();
            render();
        },

        /* One element over every area, for popovers placed in page
           coordinates. */
        overlay: () =>
        {
            if (above === null)
            {
                above = make('div', 'paneoverlay');
                document.body.append(above);
            }

            return above;
        },

        layout: () => (!tiled ? null : {
            mode: where, stage: stack(), drawer: open, folded, sheet, keys,
            sizes: { ...saved.sizes }, hidden: [...saved.hidden],
            open: [...saved.open], views: { ...saved.views },
        }),
    };
}
