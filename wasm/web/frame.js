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
 * The page says what goes where (`areas', `drawers', `modes') and this
 * moves the elements there; a person can resize and hide an area and
 * cannot move anything. The verbs are a tiler's, so a page can have either
 * one behind them. `onShow' is told exactly when an element comes into or
 * leaves view, so that its work can stop while nobody sees it.
 *
 * On a window too narrow for it the elements go back where the document
 * had them, and are then in view as far as the scroll says.
 */

const OFF = 'data-pane-off';

/* What the stage is never squeezed under by the columns beside it, and
   what an arrow key moves a border by. */
const STAGE_PX = 320;
const STEP_PX = 16;

/* How far outside the window an element in the document still counts as
   on the screen. */
const NEAR_PX = 100;

const make = (tag, className) =>
{
    const el = document.createElement(tag);

    el.className = className;
    return el;
};

export function createFrame ({ root, catalog, areas, drawers = [], modes,
                               mode, store, onShow = () => {}, on = false,
                               media = '(min-width: 58rem)', menu = null,
                               param = 'panes' })
{
    const items = new Map();
    const shown = new Map();
    const inView = new Map();
    const screen = matchMedia(media);
    const asked = new URLSearchParams(location.search).get(param);
    const wanted = asked === null ? on : asked !== '0';

    let where = mode;
    let tiled = false;
    let head = null;            /* the view the stage is showing */
    let raised = null;          /* put under it for somebody to read */
    let open = null;            /* the drawer that is up */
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
            slot: document.createElement('template'),
            host: null, wasOpen: true,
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
        const kept = { sizes: {}, hidden: new Set(), views: {} };
        let was = null;

        try
        {
            was = JSON.parse(localStorage.getItem(store));
        }
        catch
        {
            /* No storage, or not JSON: the defaults. */
        }

        for (const { id, min } of areas)
        {
            const px = was?.sizes?.[id];

            if (Number.isFinite(px) && px >= min && px < 10000)
                kept.sizes[id] = px;

            if (Array.isArray(was?.hidden) && was.hidden.includes(id))
                kept.hidden.add(id);
        }

        for (const [name, { views }] of Object.entries(modes))
        {
            const view = was?.views?.[name];

            if (views.some((v) => [v].flat()[0] === view))
                kept.views[name] = view;
        }

        return kept;
    }

    const keep = () =>
    {
        try
        {
            localStorage.setItem(store, JSON.stringify(
                { ...saved, hidden: [...saved.hidden] }));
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
        p.el.replaceWith(p.slot);
        body.append(p.el);
        p.host.append(body);

        /* The fold is the frame's to open while it has the element. */
        if (p.summary !== null)
        {
            p.wasOpen = p.el.open;
            p.el.open = true;
            p.summary.hidden = true;
        }

        return p.host;
    };

    const restore = (p) =>
    {
        if (p.host === null)
            return;

        if (p.summary !== null)
        {
            p.el.open = p.wasOpen;
            p.summary.hidden = false;
        }

        p.slot.replaceWith(p.el);
        p.host.remove();
        p.host = null;
    };

    /* ---- the areas ---- */

    const box = make('div', 'frame');
    const stage = make('div', 'framestage');
    const boxes = new Map();
    const seps = new Map();
    const trays = new Map();

    root.classList.add('frameroot');
    box.append(stage);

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
        drag(a, sep);
    }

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

    const areaOf = (id) => areas.find(
        (a) => a.holds.includes(id) && !modes[where]?.without?.includes(a.id));
    const drawerOf = (id) => drawers.find((d) => d.holds.includes(id));
    const onStage = (id) => areaOf(id) === undefined &&
                            drawerOf(id) === undefined;
    const views = () => (modes[where]?.views ?? []).map((v) => [v].flat());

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

    const measure = () =>
    {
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

    function resize (a, px)
    {
        saved.sizes[a.id] = Math.round(
            Math.max(a.min, Math.min(sizeOf(a).most, px)));
        keep();
        measure();
    }

    function drag (a, sep)
    {
        /* Toward the stage is bigger. */
        const sign = a.side === 'left' ? 1 : -1;
        const along = (e) => (a.side === 'bottom' ? e.clientY : e.clientX);
        let from = null;

        sep.addEventListener('pointerdown', (e) =>
        {
            if (e.button !== 0)
                return;

            e.preventDefault();
            sep.setPointerCapture(e.pointerId);
            from = { at: along(e), px: sizeOf(a).px };
        });
        sep.addEventListener('pointermove', (e) =>
        {
            if (from !== null)
                resize(a, from.px + sign * (along(e) - from.at));
        });
        sep.addEventListener('lostpointercapture', () => { from = null; });
        sep.addEventListener('dblclick', () =>
        {
            delete saved.sizes[a.id];
            keep();
            measure();
        });
        sep.addEventListener('keydown', (e) =>
        {
            const keys = a.side === 'bottom' ? ['ArrowUp', 'ArrowDown']
                                             : ['ArrowLeft', 'ArrowRight'];
            const way = keys.indexOf(e.key);

            if (way < 0)
                return;

            e.preventDefault();
            resize(a, sizeOf(a).px + sign * (way === 1 ? STEP_PX : -STEP_PX));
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
        /* Not kept: a view that is away for now comes back. */
        const front = [head, saved.views[where],
                       ...views().map((v) => v[0]), ...items.keys()]
            .find((id) => ok(id));
        const view = views().find((v) => v[0] === front) ?? [front];
        const up = view.filter(ok);

        if (raised !== null && ok(raised) && !up.includes(raised))
            up.push(raised);

        return up;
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
            const d = drawerOf(p.id);
            const host = adopt(p);

            put(a ? boxes.get(a.id) : d ? trays.get(d.id) : stage, host);
            host.hidden = !a && !d && !up.includes(p.id);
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

        for (const a of areas)
        {
            const gone = saved.hidden.has(a.id) || a.holds.every(
                (id) => !playable(id) || areaOf(id) !== a);

            boxes.get(a.id).hidden = seps.get(a.id).hidden = gone;

            if (!gone)
                a.holds.filter(playable).forEach((id) => onScreen.add(id));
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
        measure();
        list(up);
        settle();
    }

    /* ---- the menu: the areas as checks, then what is not in view ---- */

    function list (up)
    {
        if (menu === null)
            return;

        const checks = make('div', 'framechecks');
        const rest = make('div', 'panedrawer');
        const was = menu.contains(document.activeElement)
            ? document.activeElement.id : null;

        for (const a of areas)
        {
            const label = make('label', '');
            const check = make('input', '');

            check.type = 'checkbox';
            check.id = `frameshow-${a.id}`;
            check.checked = !saved.hidden.has(a.id);
            check.disabled = a.holds.every(
                (id) => !playable(id) || areaOf(id) !== a);
            check.addEventListener('change', () =>
            {
                saved.hidden[check.checked ? 'delete' : 'add'](a.id);
                keep();
                render();
            });
            label.append(check, ` ${a.name}`);
            checks.append(label);
        }

        const out = [...items.values()].filter((p) =>
        {
            const d = drawerOf(p.id);

            if (!playable(p.id) || areaOf(p.id) !== undefined)
                return false;

            if (d !== undefined)
                return open !== d.id && p.id === d.id;

            /* The view itself too, while something is under it. */
            return !up.includes(p.id) || (p.id === up[0] && raised !== null);
        });

        for (const p of out)
        {
            const b = make('button', 'paneclosed');

            b.type = 'button';
            b.id = `panereopen-${p.id}`;
            b.textContent = p.title;
            b.addEventListener('click', () => present(p.id));
            rest.append(b);
        }

        rest.hidden = out.length === 0;
        menu.querySelector(':scope > .framechecks')?.remove();
        menu.querySelector(':scope > .panedrawer')?.remove();
        menu.prepend(checks, rest);

        if (was)
            document.getElementById(was)?.focus();
    }

    /* ---- the verbs ---- */

    function present (id, { focus = true } = {})
    {
        if (!tiled || !playable(id))
            return;

        const a = areaOf(id);
        const d = drawerOf(id);

        if (a)
        {
            saved.hidden.delete(a.id);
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
        else
        {
            if (id === stack()[0] || !stack().includes(id))
            {
                head = id;
                raised = null;
            }

            if (views().some((v) => v[0] === id))
            {
                saved.views[where] = id;
                keep();
            }
        }

        render();

        if (focus)
            items.get(id).host.focus();
    }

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

    const apply = () =>
    {
        const want = wanted && screen.matches;

        if (want !== tiled)
        {
            tiled = want;
            document.body.classList.toggle('tiled', tiled);
            sight.disconnect();
            inView.clear();

            if (tiled)
                root.append(box);
            else
            {
                items.forEach(restore);
                box.remove();
                menu?.querySelector(':scope > .framechecks')?.remove();
                menu?.querySelector(':scope > .panedrawer')?.remove();
                open = raised = null;
                drawers.forEach(
                    (d) => d.opener?.setAttribute('aria-expanded', 'false'));
                items.forEach((p) => sight.observe(p.el));
            }
        }

        render();
    };

    screen.addEventListener('change', apply);
    document.addEventListener('visibilitychange', settle);
    new ResizeObserver(() => tiled && measure()).observe(box);

    /* apply() does nothing to a document that stays one. */
    if (!(wanted && screen.matches))
        items.forEach((p) => sight.observe(p.el));

    apply();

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

        mode: (name) =>
        {
            if (name === where)
                return;

            where = name;
            head = raised = open = null;
            render();
        },

        reset: () =>
        {
            saved = { sizes: {}, hidden: new Set(), views: {} };
            head = raised = open = null;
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
            mode: where, stage: stack(), drawer: open,
            sizes: { ...saved.sizes }, hidden: [...saved.hidden],
            views: { ...saved.views },
        }),
    };
}
