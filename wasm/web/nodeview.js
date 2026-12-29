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
 * nodeview.js -- the .dsp canvas, over the room's document.
 *
 * The page's half of the node editor. The canvas, the graph, the layout
 * and every edit are the desktop's C++ compiled to wasm and run in the
 * page's own instance of the module (thinknode.cpp); what is here is the
 * element, the pointer, the two forms -- the palette and the params panel
 * -- and the one thing that is genuinely a room's business: an edit is a
 * splice into the shared document.
 *
 * WHAT AN EDIT IS. The canvas decides what a gesture meant and says so;
 * this asks the module for the patch that gesture implies, and hands the
 * new text to whoever owns the file.
 *
 * WHO THAT IS is the one thing that differs between the two pages, so it
 * is a parameter: `files' reads a .dsp by name, writes one back, and says
 * when one changed under it. In a room that is the shared document -- the
 * write is a splice into a Y.Text, nobody's copy is authoritative and
 * there is no save, and the piece plays the new text at the next Apply.
 * On the solo page it is the patch in the source box, or one of the pieces'
 * instruments, and the write reloads what is playing. The canvas, the
 * graph and every edit are the same on both.
 *
 * The forms are HTML for the same reason they are gtkmm on the desktop: a
 * form is the platform's. What is in them -- which args a node has, what a
 * plugin's ports are, why an edit was refused -- comes from the model, on
 * both.
 */

import { createCanvasView, modsOf } from './canvasview.js';
import { placePopover } from './popover.js';
import { replay } from './replay.js';
import { READONLY, numberIn, showPanel } from './panel.js';
import { librariesOf } from './uses.js';

/* NodeEdit::Result::OK, and the signal kinds thinknode.cpp queues. */
const OK = 0;

/* thPanel::Kind, for the panel over the selected box. */
const NODE_VALUE = 3;

/* The least zoom a file opens fitted at (fitOpened). */
const FIT_FLOOR = 0.85;

/* What tw_node_propose says an edit of a node panel's row is:
   thPanelEdit::Kind, or text typed back as it stands. */
const EDIT_VALUE = 3, EDIT_INFO = 4, EDIT_RENAME = 5, EDIT_EXPRESSION = 6,
    EDIT_BIND = 7;
const ECHO = -2;

const SIG = {
    BOX_MOVED: 0,
    SELECTED: 1,
    SELECTION: 2,
    CONNECT: 3,
    DISCONNECT: 4,
    REFUSED: 5,
    CONTROL: 6,
    CONTEXT: 7,
    PROBE: 8,
    NUDGED: 9,
    DELETE: 10,
    WIRE_SELECTED: 11,
    WIRE_CONTEXT: 12,
    SCROLL: 13,
    USE_OPENED: 14,
};

/* What the canvas asks of the editor that would write the patch, which
   inside a use is taken no further: the view's boxes are not the
   patch's. */
const WRITES = new Set([SIG.BOX_MOVED, SIG.CONNECT, SIG.DISCONNECT,
                        SIG.CONTROL, SIG.CONTEXT, SIG.NUDGED, SIG.DELETE,
                        SIG.WIRE_SELECTED, SIG.WIRE_CONTEXT, SIG.PROBE]);

/* CanvasContent::Key, by a keydown's key, and Ctrl+A by its key code, so
   it is the A key on any layout. */
const KEYS = { Escape: 1, ArrowLeft: 2, ArrowRight: 3, ArrowUp: 4,
               ArrowDown: 5, Delete: 6, Backspace: 6, Enter: 8 };
const KEY_SELECT_ALL = 7;

const keyOf = ({ key, code, mods }) => (mods & 2) && code === 'KeyA'
    ? KEY_SELECT_ALL : KEYS[key] ?? 0;


/* NodeGraph::Box kinds, as tw_graph_box_kind reports them. */
const BOX = { NODE: 0, CONTROL: 1, IO_IN: 2, IO_OUT: 3, PROBE: 4 };

/* The page's own instance of the module, one per page. The worklet's is
   playing and the mirror's is composing; this one only ever reads and
   edits text, and it fetches its own wasm because a page can. A room asks
   for it at the join, before there is a view, to say what parses. */
let model = null;

export function loadModel ()
{
    model ??= import('./thinkweb.js').then(async ({ default: create }) =>
    {
        const M = await create({ print: () => {}, printErr: () => {} });

        M._tw_catalog_take();

        const dark = matchMedia('(prefers-color-scheme: dark)');
        const theme = () => M._tw_canvas_light(dark.matches ? 0 : 1);

        theme();
        dark.addEventListener('change', theme);
        return M;
    });

    return model;
}

/* Each open view's: a library installed or changed, by name. */
const libraryChanged = new Set();

/* A template library, for the graphs that use one: they do not parse
   without it, and one open draws its uses again as it now is. */
export const library = (name, text) => loadModel().then((M) =>
{
    M.ccall('tw_instrument', 'number', ['string', 'string'], [name, text]);
    for (const changed of libraryChanged)
        changed(name);
});

export const parsesIn = (M, text) =>
    M.ccall('tw_graph_parses', 'number', ['string'], [text]) === 1;

export async function createNodeView ({ files, history = null,
                                        root = document,
                                        onStatus = () => {},
                                        probe = null, unprobe = null,
                                        sampleRate = 48000 })
{
    const $ = (id) => root.getElementById(id);

    /* What this view says goes in its own line as well as the page's: the
       page's is the reload's a moment after an edit. */
    const say = (text, id = 'nodesay') =>
    {
        const line = $(id);

        if (line !== null)
            line.textContent = text;
    };

    const pageStatus = onStatus;

    onStatus = (text) =>
    {
        pageStatus(text);
        say(text);
    };

    const M = await loadModel();

    let file = null;            /* the .dsp this is showing */
    let fitting = false;        /* it opened, and fitOpened() is owed */
    let watching = null;        /* how to stop watching it change */
    let hearing = null;         /* and its Undo's steps */
    let selected = -1;

    /* The use looked inside, read-only (`player.wind'), or "" at the
       patch. */
    let inside = '';
    const looking = () => inside !== '';

    /* The probes the file's `# @probe' lines name: what each watches, the
       display this page opened for it, the panel it is drawn in, and the
       tap the worklet gave back -- -1 until one has answered. The lines
       are the record, as on the desktop, so a peer's editor shows the
       ones armed here; syncProbes() brings this list into line with them
       after every rebuild. */
    const probes = [];

    /* Which channel the piece put this instrument on, and so which one a
       tap is armed on. Set by the page when it knows. */
    let channel = -1;

    const text = () => (file === null ? '' : files.read(file) ?? '');

    const call = (name, types, args) =>
        M.UTF8ToString(M.ccall(name, 'number', types, args));

    /* Every edit is the same three steps: ask the module what the patch
       becomes, splice the difference into the document, and say why if it
       would not. The rebuild comes back round through the observer, since
       an edit of anyone else's arrives that way too. */
    const edit = (name, types, args) =>
    {
        const r = M.ccall(name, 'number', types, [text(), ...args]);

        if (r !== OK)
        {
            onStatus(`${call('tw_edit_result_text', ['number'], [r])}: ` +
                     M.UTF8ToString(M._tw_edit_why()));
            return false;
        }

        files.write(file, M.UTF8ToString(M._tw_edit_text()));

        return true;
    };

    /* The positions back into the file's own layout block, which is where
       the desktop keeps them. */
    const writeLayout = () =>
    {
        if (M.ccall('tw_layout_write', 'number', ['string'], [text()]))
            files.write(file, M.UTF8ToString(M._tw_edit_text()));
    };

    /* One gesture, one step of Undo: all `fn' writes, under the name the
       desktop gives it. One begun inside another is part of it. */
    let stepping = false;

    const step = (what, join, fn) =>
    {
        if (history === null || file === null || stepping)
            return fn();

        stepping = true;

        try
        {
            return history.step(file, what, join, fn);
        }
        finally
        {
            stepping = false;

            /* The rebuild inside drew them before the step was taken. */
            showSteps();
        }
    };

    const boxName = (b) => call('tw_graph_box_name', ['number'], [b]);

    /* What a nudge moved: the selection, which the keys move whole. */
    const moved = () =>
    {
        const b = M._tw_node_canvas_selected();

        return `move ${b >= 0 ? boxName(b) : 'boxes'}`;
    };

    /* Boxes moved by keys and not written yet. A rebuild drops them: the
       graph they were moved in is gone, and writing its positions into the
       text that replaced it would undo whatever that text changed. */
    let nudged = false;

    const writeNudged = () =>
    {
        if (!nudged)
            return;

        nudged = false;

        /* A drag under way writes them with its own move, and a write now
           would rebuild the graph out from under it. */
        if (!M._tw_node_canvas_busy())
            step(moved(), `nudge ${moved()}`, writeLayout);
    };

    /* Delete on the canvas: everything selected that can go, as the
       desktop's does -- not the io node, and not an expression, which is
       an arg's text. One write for the lot, so a room gets one splice and
       a patch one reload: each removal is spliced into the text the last
       one left. */
    function deleteSelection ()
    {
        if (looking())
            return;

        const victims = [];
        let ioStays = false, exprStays = false;

        for (let i = 0; i < M._tw_node_canvas_selection_count(); i++)
        {
            const b = M._tw_node_canvas_selection_at(i);
            const kind = M._tw_graph_box_kind(b);

            if ((kind === BOX.NODE && !isExpr(b)) || kind === BOX.CONTROL)
                victims.push(kind === BOX.CONTROL
                    ? { control: call('tw_graph_box_control', ['number'],
                                      [b]) }
                    : { node: call('tw_graph_box_name', ['number'], [b]) });
            else if (kind === BOX.IO_IN || kind === BOX.IO_OUT)
                ioStays = true;
            else
                exprStays = true;
        }

        const stays = ioStays && exprStays
            ? '  The io node and expressions stay.'
            : ioStays ? '  The io node stays.'
            : exprStays ? '  Expressions stay; cutting a wire into one ' +
                          'removes it.'
            : '';

        if (victims.length === 0)
        {
            if (stays)
                onStatus(`Nothing to delete.${stays}`);

            return;
        }

        let next = text();

        for (const v of victims)
        {
            const r = v.control !== undefined
                ? M.ccall('tw_edit_remove_control', 'number',
                          ['string', 'string'], [next, v.control])
                : M.ccall('tw_edit_remove_node', 'number',
                          ['string', 'string'], [next, v.node]);

            if (r !== OK)
            {
                onStatus(`${call('tw_edit_result_text', ['number'], [r])}: ` +
                         M.UTF8ToString(M._tw_edit_why()));
                return;
            }

            next = M.UTF8ToString(M._tw_edit_text());
        }

        /* What watched them goes with them, line and all: left in, it
           would watch a node of the same name added later. */
        next = unwatched(next, victims.filter((v) => v.node !== undefined)
                                     .map((v) => v.node));
        selected = -1;
        step(`delete ${v0(victims[0])}` +
             (victims.length > 1 ? ' and the rest' : ''),
             null, () => files.write(file, next));
        onStatus(victims.length === 1
            ? `Deleted ${v0(victims[0])}.${stays}`
            : `Deleted ${victims.length} nodes.${stays}`);
    }

    const v0 = (v) => v.node ?? `@${v.control}`;

    /* `text' without the probe lines watching any of `nodes'. */
    const unwatched = (text, nodes) => text.split('\n').filter((l) =>
        !nodes.some((n) => l.startsWith(`# @probe ${n} `))).join('\n');

    /* ---- the canvas ---- */

    const view = createCanvasView({
        scroller: $('nodescroll'),
        canvas: $('nodecanvas'),
        send: (m) => toModule(m),
        takes: (e) => keyOf({ key: e.key, code: e.code,
                              mods: modsOf(e) }) !== 0,

        /* At 1:1, and Fit for the whole graph: see canvasview.js. On a
           phone the other way round -- 1:1 there is a strip of one box at
           a time out of a graph six screens wide, and the whole graph
           small is at least a map of it. */
        fitOnShow: matchMedia('(max-width: 40em)').matches,

        /* The middle button and Space drag the view, and on a touch screen
           a finger on nothing does. */
        pans: true,
        hit: (x, y) => M._tw_node_canvas_hit(x, y) !== 0,
    });

    /* The shell speaks messages so that the composer view's shell and this
       one are the same file; here they are answered in the same tick
       rather than by a worker. */
    function toModule (m)
    {
        switch (m.type)
        {
            case 'view':
                M._tw_node_canvas_viewport(m.x, m.y, m.w, m.h);

                if (m.fit)
                    M._tw_node_canvas_zoom_to_fit();

                fitOpened();
                break;

            case 'press':
                M._tw_node_canvas_press(m.x, m.y, m.button ?? 1,
                                        m.nPress ?? 1, m.mods ?? 0);
                break;

            case 'motion':
                M._tw_node_canvas_motion(m.x, m.y);
                break;

            case 'release':
                M._tw_node_canvas_release(m.x, m.y, m.button ?? 1);
                break;

            case 'key':
            {
                const took = M._tw_node_canvas_key(keyOf(m),
                                                   m.mods ?? 0) !== 0;

                drain();

                return took;
            }

            case 'zoomBy':
                M._tw_node_canvas_set_zoom(M._tw_node_canvas_zoom() * m.by);
                break;

            case 'draw':
                paint();
                return;
        }

        drain();
    }

    /* One frame, straight out of the heap: the same three tables the
       composer view's worker posts over, read here without a hop. */
    function paint ()
    {
        const w = M._tw_node_canvas_width();
        const h = M._tw_node_canvas_height();

        if (w <= 0 || h <= 0)
            return;

        const words = M._tw_node_canvas_draw(w, h);

        if (words <= 0)
            return;

        const at = M._tw_draw_ops();
        const ops = M.HEAPF32.subarray(at >> 2, (at >> 2) + words);
        const strings = [];

        for (let i = 0; i < M._tw_draw_string_count(); i++)
            strings.push(M.UTF8ToString(M._tw_draw_string(i)));

        view.frame({ ops, strings, surfaces: [], w, h,
                     width: w, height: h });
    }

    /* ---- what the canvas decided ----
     *
     * The desktop's NodeEditor answers these with an edit, a rebuild or a
     * line in the status bar. So does this.
     */
    function drain ()
    {
        const many = M._tw_node_signal_count();

        /* Read out and cleared before a single one is acted on, because
           acting on one re-enters this function: an edit writes the file,
           the document's observer fires, and the rebuild that follows
           drains again. Cleared afterwards, that second drain found the
           same signals still queued and applied them a second time --
           against a graph whose edges the first edit had just renumbered,
           so a cut wire took an unrelated one with it on every peer. */
        const queue = [];

        for (let i = 0; i < many; i++)
            queue.push({
                kind: M._tw_node_signal_kind(i),
                a: M._tw_node_signal_a(i),
                b: M._tw_node_signal_b(i),
                c: M._tw_node_signal_c(i),
                d: M._tw_node_signal_d(i),
                value: M._tw_node_signal_value(i),
                x: M._tw_node_signal_x(i),
                y: M._tw_node_signal_y(i),
                text: M.UTF8ToString(M._tw_node_signal_text(i)),
            });

        if (many > 0)
            M._tw_node_signals_clear();

        for (const sig of queue)
        {
            const kind = sig.kind;
            const a = sig.a;

            if (looking() && WRITES.has(kind))
                continue;

            switch (kind)
            {
                case SIG.SELECTED:
                    selected = a;
                    showParams();

                    /* One of a group is shown, and the group is what was
                       chosen: SELECTION says that. */
                    if (a >= 0 && M._tw_node_canvas_selection_count() <= 1)
                        say(`${call('tw_graph_box_name', ['number'], [a])}, ` +
                            call('tw_graph_box_plugin', ['number'], [a]),
                            'nodeheard');
                    break;

                case SIG.SELECTION:
                    if (a > 1)
                        say(`${a} nodes selected.`, 'nodeheard');
                    break;

                /* Written when the key comes up: a held arrow repeats,
                   and every write reloads a patch or goes to every peer. */
                case SIG.NUDGED:
                    nudged = true;
                    paint();
                    break;

                case SIG.DELETE:
                    deleteSelection();
                    break;

                case SIG.WIRE_SELECTED:
                    if (a >= 0)
                        onStatus(`The wire ${wireName(a)}.  Delete cuts it.`);
                    break;

                case SIG.WIRE_CONTEXT:
                    offerWire(a, sig.x, sig.y);
                    break;

                /* A probe's panel double-clicked: drawn large. */
                case SIG.PROBE:
                {
                    const p = probes.find((q) => q.box === a);

                    if (p !== undefined)
                        openBig(p);
                    break;
                }

                case SIG.USE_OPENED:
                    showInside(boxName(a));
                    break;

                /* What an arrow moved to, kept in view. */
                case SIG.SCROLL:
                    $('nodescroll').scrollTo(sig.x, sig.y);
                    break;

                /* A wire: from a box's port to another's. The graph knows
                   which end is which; the names are what the file wants. */
                case SIG.CONNECT:
                    connect(a, sig.b, sig.c, sig.d);
                    break;

                /* A wire cut. What the file needs is the input it
                   arrived at: `in = 0;' and no line at all are the same
                   thing to the engine, and keeping the line preserves its
                   comment and makes a reconnect restore the file exactly
                   (NodeEdit::disconnect). */
                case SIG.DISCONNECT:
                    disconnect(a);
                    break;

                /* A right-click: what can be done here. Probing is the
                   one thing the canvas does not know about, since the
                   modules and the channel are somebody else's -- so the
                   answer is here, as it is in NodeEditor. */
                case SIG.CONTEXT:
                    offerProbe(a, sig.b, sig.x, sig.y);
                    break;

                case SIG.REFUSED:
                    onStatus(sig.text);
                    break;

                /* A control's slider: live while it is dragged, spliced
                   once when it is let go, so a drag across the track is
                   one edit and not fifty. */
                case SIG.CONTROL:
                    if (sig.b === 1)
                    {
                        const ctl = call('tw_graph_box_control', ['number'],
                                         [a]);

                        step(`set @${ctl}`, null, () =>
                            edit('tw_edit_set_chanarg',
                                 ['string', 'string', 'number'],
                                 [ctl, sig.value]));
                    }
                    break;

                /* A box was dragged: the positions go back into the file's
                   own layout block, which is where the desktop keeps
                   them. */
                case SIG.BOX_MOVED:
                    step(`move ${boxName(a)}`, null, writeLayout);
                    break;
            }
        }

        offerDelete();
    }

    /* Where the pointer rests over the canvas, in its pixels, so a rebuild
       -- somebody's edit to the strip under it -- says it again. */
    let hovered = null;

    function retip ()
    {
        $('nodecanvas').title = hovered === null ? '' :
            call('tw_node_canvas_tip', ['number', 'number'],
                 [hovered.x, hovered.y]);
    }

    /* The toolbar's Delete, for whatever is selected: there is nothing to
       take without a selection. */
    function offerDelete ()
    {
        $('nodedelete').disabled = looking() ||
                                   M._tw_node_canvas_selection_count() === 0;
    }

    /* ---- inside a use ----
     *
     * A use opened shows its template's own nodes, read-only, as the
     * desktop's editor does: the module's queries answer for that view
     * (thinknode.cpp), and nothing in it is written. */
    const templateOf = (path) =>
        call('tw_graph_use_template', ['string'], [path]);

    function showInside (path)
    {
        if (M.ccall('tw_graph_enter', 'number', ['string'], [path]) === 0)
            return;

        const held = $('nodepath').contains(document.activeElement);

        inside = path;
        looked();
        drain();
        view.viewport();
        paint();

        /* The bar's buttons were made again, the one pressed with them. */
        if (held)
            $('nodecanvas').focus({ preventScroll: true });

        onStatus(looking() ? `Inside ${inside}, template ` +
                             `${templateOf(inside)}: read-only.  Escape ` +
                             'goes back.'
                           : 'The patch.');
    }

    const goBack = () =>
        showInside(call('tw_graph_use_parent', ['string'], [inside]));

    /* `Patch > player > wind (breath)': each level a button back to it,
       the last the one shown. Hidden at the patch. And what edits the
       patch, off while it is not what is shown. */
    function looked ()
    {
        const bar = $('nodepath');
        const levels = [''];

        for (let at = inside.indexOf('.'); at >= 0;
             at = inside.indexOf('.', at + 1))
            levels.push(inside.slice(0, at));

        levels.push(inside);

        /* Made again only when it would say something else: a peer's edit
           rebuilds, and would take the focus off a button in it. */
        const says = looking() ? levels.map(templateOf).join() + inside : '';

        bar.hidden = !looking();

        if (bar.dataset.says !== says)
        {
            bar.dataset.says = says;
            bar.replaceChildren(...(!looking() ? [] : levels.flatMap((to, i) =>
            {
                const name = to === '' ? 'Patch'
                                       : to.slice(to.lastIndexOf('.') + 1);
                const level = i + 1 === levels.length
                    ? el('span', { textContent: `${name} (${templateOf(to)})`,
                                   ariaCurrent: 'location' })
                    : el('button', { type: 'button', textContent: name,
                                     ariaLabel: to === '' ? 'Back to the patch'
                                                          : `Back to ${to}`,
                                     onclick: () => showInside(to) });

                return i === 0 ? [level] : [el('span', { textContent: '>',
                                                         ariaHidden: 'true' }),
                                            level];
            })));
        }

        for (const id of ['nodeadd', 'nodeaddcontrol', 'nodearrange'])
            $(id).disabled = looking();

        offerDelete();
        showSteps();
    }

    /* The wire at `edge', cut. The lookup is the desktop's
       (NodeEditor::onDisconnect): an edge names two ports, and the one
       the file has a line for is the input end. */
    function disconnect (edge)
    {
        const box = M._tw_graph_edge_to_box(edge);
        const port = M._tw_graph_edge_to_port(edge);

        if (box < 0 || port < 0)
            return;

        cut(call('tw_graph_box_name', ['number'], [box]),
            call('tw_graph_port_name', ['number', 'number'], [box, port]));
    }

    function cut (node, arg)
    {
        if (step(`cut ${node}.${arg}`, null, () =>
                edit('tw_edit_disconnect',
                     ['string', 'string', 'string', 'number'],
                     [node, arg, 0])))
            onStatus(`Disconnected ${node}.${arg}.`);
    }

    const end = (box, port) =>
        `${call('tw_graph_box_name', ['number'], [box])}.` +
        call('tw_graph_port_name', ['number', 'number'], [box, port]);

    /* `from.out -> to.in', as the desktop's status bar and menu name one. */
    const wireName = (e) =>
        `${end(M._tw_graph_edge_from_box(e), M._tw_graph_edge_from_port(e))}` +
        ` -> ${end(M._tw_graph_edge_to_box(e), M._tw_graph_edge_to_port(e))}`;

    /* A wire the canvas asked for, in the names the file uses. */
    function connect (fromBox, fromPort, toBox, toPort)
    {
        const toName = call('tw_graph_box_name', ['number'], [toBox]);
        const toArg = call('tw_graph_port_name', ['number', 'number'],
                           [toBox, toPort]);

        /* A control is spelled `@name' and a node `node->port'; the
           writer has one call for each, because guessing from a name that
           happens to start with an @ is the kind of cleverness that fails
           on one .dsp. */
        step(`wire into ${toName}.${toArg}`, null, () =>
            M._tw_graph_box_kind(fromBox) === BOX.CONTROL
                ? edit('tw_edit_connect_control',
                       ['string', 'string', 'string', 'string'],
                       [toName, toArg,
                        call('tw_graph_box_control', ['number'], [fromBox])])
                : edit('tw_edit_connect',
                       ['string', 'string', 'string', 'string', 'string'],
                       [toName, toArg,
                        call('tw_graph_box_name', ['number'], [fromBox]),
                        call('tw_graph_port_name', ['number', 'number'],
                             [fromBox, fromPort])]));
    }

    /* ---- probes ----
     *
     * Three things at once, in three places: a tap in the worklet on the
     * channel this instrument is loaded on, a display in this instance,
     * and a panel on the canvas. The samples come back with the tape.
     */

    /* A right-click on an output port: which display to watch it with,
       or stop watching it. The canvas says where the pointer was and on
       what, and nothing about the menu itself -- what can be done to a
       port is the editor's business on the desktop too. */
    /* The menu's parts: an item, a title, and showing it beside the
       pointer -- or hiding it, with nothing in it to offer. */
    function menuAt (x, y)
    {
        const menu = $('nodemenu');

        menu.replaceChildren();

        /* Closed by an item or Escape, it gives the focus back to the
           canvas it was asked for on, not to the page. */
        const close = () =>
        {
            menu.hidden = true;
            $('nodecanvas').focus({ preventScroll: true });
        };

        const item = (label, go) =>
        {
            const b = document.createElement('button');

            b.textContent = label;
            b.addEventListener('click', () =>
            {
                close();
                go();
            });
            menu.append(b);
        };

        const title = (text) =>
        {
            const t = document.createElement('span');

            t.className = 'menutitle';
            t.textContent = text;
            menu.ariaLabel = text;
            menu.append(t);
        };

        menu.onkeydown = (e) =>
        {
            if (e.key !== 'Escape')
                return;

            close();
            e.preventDefault();
            e.stopPropagation();
        };

        /* Tabbed out of, it is done with, and not left open behind. */
        menu.onfocusout = (e) =>
        {
            if (!menu.contains(e.relatedTarget))
                menu.hidden = true;
        };

        /* Beside the pointer, in the page's own coordinates: the canvas
           said where in its own pixels, and the element says where it
           is. Held inside the window by placePopover, since a pane can
           be narrower than this menu is. */
        const show = () =>
        {
            if (!menu.querySelector('button'))
            {
                menu.hidden = true;
                return;
            }

            const at = $('nodecanvas').getBoundingClientRect();

            placePopover(menu, at.left + window.scrollX + x,
                         at.top + window.scrollY + y);
            menu.querySelector('button')?.focus();
        };

        return { item, title, show };
    }

    function offerWire (edge, x, y)
    {
        if (edge < 0)
            return;

        /* By name, resolved when clicked: a peer's edit in between
           renumbers the wires. */
        const { item, title, show } = menuAt(x, y);
        const to = end(M._tw_graph_edge_to_box(edge),
                       M._tw_graph_edge_to_port(edge));

        title(wireName(edge));
        item('Disconnect', () =>
        {
            const dot = to.lastIndexOf('.');

            cut(to.slice(0, dot), to.slice(dot + 1));
        });
        show();
    }

    function offerProbe (box, port, x, y)
    {
        if (box < 0)
        {
            $('nodemenu').hidden = true;
            return;
        }

        const { item, title, show } = menuAt(x, y);
        const node = call('tw_graph_box_name', ['number'], [box]);
        const onPort = port >= 0 && !M._tw_graph_port_is_input(box, port);

        if (onPort)
        {
            /* A port: watch it, or stop if it is already watched. */
            const arg = call('tw_graph_port_name', ['number', 'number'],
                             [box, port]);
            const already = probes.findIndex((p) => p.node === node &&
                                                    p.arg === arg);

            title(`${node}.${arg}`);

            if (probe !== null && channel < 0)
                item('nothing is playing this instrument', () => {});
            else if (probe !== null && already >= 0)
                item('Stop watching', () => stopProbe(probes[already]));
            else if (probe !== null)
                for (let i = 0; i < M._tw_visual_count(); i++)
                {
                    const visual = call('tw_visual_name', ['number'], [i]);

                    item(`Watch with a ${visual}`,
                         () => armProbe(node, arg, visual));
                }
        }
        else
        {
            /* Not on a port: whatever this node is being watched with, to
               take it away. A panel sits on its host and their rectangles
               overlap, so the box under the pointer is the host as often
               as the panel -- and either is somebody saying "this one".
               Worth having its own way in: arming a probe makes the host
               taller and moves everything below it, so finding the same
               port a second time is not the easy thing it sounds like. */
            const mine = [];

            probes.forEach((p, i) =>
            {
                if (p.box === box || p.node === node)
                    mine.push(i);
            });

            title(node);

            for (const i of mine)
            {
                const p = probes[i];

                item(`Stop watching ${p.node}.${p.arg}`, () => stopProbe(p));
            }
        }

        /* The box itself, as Delete would take it: the selection when the
           box is in it, else the box alone -- a right-click does not
           select, and taking whatever was would take the wrong thing. */
        const kind = M._tw_graph_box_kind(box);

        if (kind === BOX.CONTROL)
        {
            const ctl = call('tw_graph_box_control', ['number'], [box]);

            item(`Name, range, label and group of @${ctl}\u2026`,
                 () => editControl(ctl));
        }

        if ((kind === BOX.NODE && !isExpr(box)) || kind === BOX.CONTROL)
            item(`Delete ${node}`, () =>
            {
                for (let b = 0; b < M._tw_graph_box_count(); b++)
                    if (call('tw_graph_box_name', ['number'], [b]) === node &&
                        M._tw_graph_box_kind(b) === kind)
                    {
                        let held = false;

                        for (let i = 0;
                             i < M._tw_node_canvas_selection_count(); i++)
                            held ||= M._tw_node_canvas_selection_at(i) === b;

                        if (!held)
                            M._tw_node_canvas_select(b);

                        drain();
                        deleteSelection();
                        return;
                    }
            });

        show();
    }

    /* Watching is an edit: the panel goes on the graph and the layout
       block, which keeps probes, is written with it. The rebuild that
       follows opens the display and arms the tap (syncProbes). */
    function armProbe (node, arg, visual)
    {
        if (M.ccall('tw_probe_panel', 'number',
                    ['string', 'string', 'string', 'number'],
                    [node, arg, visual, 0]) < 0)
            return;

        step(`watch ${node}.${arg}`, null, writeLayout);
        onStatus(`Watching ${node}.${arg} with a ${visual}.`);
    }

    /* And stopping, the same the other way: the panel off the graph, and
       the block written without its line. By what it watches and not by
       its place in the list, which a peer's edit since the menu opened
       may have moved another probe into. */
    function stopProbe (which)
    {
        const at = probes.findIndex((p) => p.node === which.node &&
                                            p.arg === which.arg);

        if (at < 0)
            return;

        const p = probes[at];

        if (p.box >= 0)
            M._tw_probe_unpanel(p.box);

        retire(p);
        probes.splice(at, 1);
        step(`stop watching ${p.node}.${p.arg}`, null, writeLayout);
        onStatus(`Stopped watching ${p.node}.${p.arg}.`);
    }

    function retire (p)
    {
        p.gone = true;

        if (p.slot >= 0)
            unprobe?.(p.slot);

        if (p.display >= 0)
            M._tw_probe_close(p.display);

        if (big?.p === p)
            big.dlg.close();
    }

    /* The list made what the text says, in its order, against the graph
       just built: a display for each line whose node is there, and none
       for any other. One watch to an output -- the graph hangs one panel
       there and the synth one tap -- so a second line on the same one is
       passed over. A line whose module this build has not got keeps its
       place, panel and all, so a layout written here does not take it out
       of the file for a peer that has the module. */
    function syncProbes ()
    {
        const wanted = [];
        const lines = M.ccall('tw_layout_probe_count', 'number', ['string'],
                              [text()]);

        for (let i = 0; i < lines; i++)
        {
            const w = {
                node: call('tw_layout_probe_node', ['number'], [i]),
                arg: call('tw_layout_probe_arg', ['number'], [i]),
                visual: call('tw_layout_probe_visual', ['number'], [i]),
            };

            if (M.ccall('tw_graph_patch_has', 'number', ['string'],
                        [w.node]) === 1 &&
                !wanted.some((v) => v.node === w.node && v.arg === w.arg))
                wanted.push(w);
        }

        const same = (p, w) => p.node === w.node && p.arg === w.arg &&
                               p.visual === w.visual;
        const kept = wanted.map((w) =>
        {
            const p = probes.find((q) => same(q, w));

            if (p !== undefined)
                return p;

            const display = M.ccall('tw_probe_open', 'number',
                                    ['string', 'string', 'string', 'number',
                                     'number'],
                                    [w.visual, w.node, w.arg, -1, sampleRate]);

            if (display < 0)
                onStatus(`No ${w.visual} display for the probe on ` +
                         `${w.node}.${w.arg} here.`);

            const made = { ...w, display, slot: -1, box: -1, asking: false,
                           again: false, gone: false };

            ask(made);
            return made;
        });

        for (const p of probes)
            if (!kept.includes(p))
                retire(p);

        probes.splice(0, probes.length, ...kept);
    }

    /* Every tap asked again of the patch as it is loaded now: a load
       disarms them all. */
    function tap ()
    {
        for (const p of probes)
            ask(p);
    }

    /* One ask in flight for a probe, so two answers can never be handed
       the same slot and the older one release it from under the newer.
       Asked again while one is out, it asks again when that one answers;
       a reply for a channel that is not this one any more, or a probe
       that has gone, is let go. */
    function ask (p)
    {
        if (p.asking)
        {
            p.again = true;
            return;
        }

        if (p.slot >= 0)
            unprobe?.(p.slot);

        p.slot = -1;

        if (probe === null || channel < 0 || p.display < 0)
            return;

        const on = channel;

        p.asking = true;
        probe(on, p.node, p.arg).then(({ slot, why }) =>
        {
            p.asking = false;

            if (p.gone || channel !== on)
            {
                if (slot >= 0)
                    unprobe?.(slot);

                if (!p.gone && p.again)
                {
                    p.again = false;
                    ask(p);
                }

                return;
            }

            if (slot < 0)
                onStatus(`${p.node}.${p.arg} cannot be probed: ${why}`);
            else
                p.slot = slot;

            if (p.again)
            {
                p.again = false;
                ask(p);
            }
        });
    }

    /* Each probe's panel on the graph just built. */
    function showProbes ()
    {
        for (const p of probes)
        {
            p.box = M.ccall('tw_probe_panel', 'number',
                            ['string', 'string', 'string', 'number'],
                            [p.node, p.arg, p.visual, 0]);

            if (p.display >= 0)
                M._tw_probe_box(p.display, p.box);
        }
    }

    /* ---- a probe drawn large ----
     *
     * A double-click on a panel: the same display at a size a spectrogram
     * reads at, in a dialog beside the graph rather than over it, so the
     * patch can go on being edited while it is watched. */
    let big = null;

    function openBig (p)
    {
        big?.dlg.close();

        const dlg = document.createElement('dialog');
        const heading = document.createElement('h3');
        const canvas = document.createElement('canvas');
        const done = document.createElement('button');

        dlg.id = 'nodeprobebig';
        dlg.className = 'probebig';
        heading.textContent = `${p.node}.${p.arg} \u2014 ${p.visual}`;
        dlg.ariaLabel = heading.textContent;
        done.type = 'button';
        done.textContent = 'Close';
        done.onclick = () => dlg.close();
        dlg.onkeydown = (e) =>
        {
            if (e.key === 'Escape')
                dlg.close();
        };
        /* A dialog another replaced closes after that one has opened, and
           leaves it the focus. */
        dlg.onclose = () =>
        {
            dlg.remove();

            if (big?.dlg !== dlg)
                return;

            big = null;
            $('nodecanvas').focus({ preventScroll: true });
        };

        dlg.append(heading, canvas, done);
        (root.body ?? document.body).append(dlg);
        dlg.show();
        done.focus({ preventScroll: true });
        big = { p, dlg, canvas };
        drawBig();
    }

    function drawBig ()
    {
        if (big === null)
            return;

        const { p, canvas } = big;
        const dpr = globalThis.devicePixelRatio || 1;
        const w = canvas.clientWidth, h = canvas.clientHeight;

        if (canvas.width !== Math.round(w * dpr))
        {
            canvas.width = Math.round(w * dpr);
            canvas.height = Math.round(h * dpr);
        }

        const words = M._tw_probe_draw(p.display, w, h);

        if (words <= 0)
            return;

        const at = M._tw_draw_ops();
        const strings = [];

        for (let i = 0; i < M._tw_draw_string_count(); i++)
            strings.push(M.UTF8ToString(M._tw_draw_string(i)));

        replay(canvas.getContext('2d'),
               M.HEAPF32.subarray(at >> 2, (at >> 2) + words), strings, [],
               { width: w, height: h, dpr });
    }

    /* Samples from the worklet, by slot: into the display, and a frame. */
    let fed = 0;            /* how many, for a harness asking whether any */
    const feed = (taps) =>
    {
        let any = false;

        for (const tap of taps ?? [])
        {
            const p = probes.find((q) => q.slot === tap.slot);

            if (p === undefined || tap.samples.length === 0)
                continue;

            const at = M._tw_probe_buffer();
            const room = M._tw_probe_buffer_size();

            /* The newest, if more than a bufferful arrived: a display
               shows what is happening now. */
            const many = Math.min(tap.samples.length, room);
            const from = tap.samples.length - many;

            M.HEAPF32.set(tap.samples.subarray(from), at >> 2);
            M._tw_probe_feed(p.display, at, many);
            fed += many;
            any = true;
        }

        if (any)
        {
            paint();
            drawBig();
        }
    };

    /* ---- the forms ---- */

    /* The palette: every plugin this module was built with, by category,
       to type into and choose from, opening on the one used last. Adding
       one is an edit like any other -- a node with the plugin's own
       declared defaults in it. */
    let lastPlugin = null;

    const filterBox = () => $('nodepickfilter');
    const offered = () => [...$('nodepicklist').querySelectorAll(
        '[role="option"]:not([hidden])')];
    const chosen = () => $('nodepicklist').querySelector(
        '[aria-selected="true"]:not([hidden])');

    function showPalette ()
    {
        const list = $('nodepicklist');

        list.replaceChildren();

        for (let c = 0; c < M._tw_catalog_category_count(); c++)
        {
            const category = call('tw_catalog_category', ['number'], [c]);
            const group = document.createElement('div');
            const title = document.createElement('div');

            title.className = 'menutitle';
            title.id = `nodepickgroup${c}`;
            title.textContent = category;
            group.setAttribute('role', 'group');
            group.setAttribute('aria-labelledby', title.id);
            group.append(title);

            const many = M.ccall('tw_catalog_in_category', 'number',
                                 ['string'], [category]);

            for (let i = 0; i < many; i++)
            {
                const option = document.createElement('div');

                option.setAttribute('role', 'option');
                option.id = `nodepick${c}-${i}`;
                option.dataset.plugin = call('tw_catalog_spelling',
                                             ['string', 'number'],
                                             [category, i]);
                option.textContent = option.dataset.plugin;
                group.append(option);
            }

            list.append(group);
        }
    }

    function pickPlugin (option)
    {
        for (const o of $('nodepicklist').querySelectorAll('[role="option"]'))
            o.setAttribute('aria-selected', String(o === option));

        if (option === undefined || option === null)
            filterBox().removeAttribute('aria-activedescendant');
        else
        {
            filterBox().setAttribute('aria-activedescendant', option.id);
            option.scrollIntoView({ block: 'nearest' });
        }
    }

    /* What is typed is found anywhere in the spelling: `oog' finds
       filt::moog. A category with nothing left in it goes too. */
    function filterPalette ()
    {
        const typed = filterBox().value.trim().toLowerCase();

        for (const group of $('nodepicklist').children)
        {
            let any = false;

            for (const option of group.querySelectorAll('[role="option"]'))
            {
                option.hidden =
                    !option.dataset.plugin.toLowerCase().includes(typed);
                any ||= !option.hidden;
            }

            group.hidden = !any;
        }

        pickPlugin(chosen() ?? offered()[0]);
    }

    function closePalette (refocus = true)
    {
        $('nodepick').hidden = true;
        $('nodeadd').setAttribute('aria-expanded', 'false');

        if (refocus)
            $('nodeadd').focus();
    }

    function openPalette ()
    {
        if (file === null || looking())
            return;

        const at = $('nodeadd').getBoundingClientRect();

        filterBox().value = '';
        filterPalette();
        placePopover($('nodepick'), at.left + window.scrollX,
                     at.bottom + window.scrollY);

        /* Shown first, so that the row can be scrolled to. */
        pickPlugin(offered().find((o) => o.dataset.plugin === lastPlugin) ??
                   offered()[0]);
        $('nodeadd').setAttribute('aria-expanded', 'true');
        filterBox().focus();
    }

    function addNode (plugin)
    {
        if (plugin === undefined || looking())
            return;

        closePalette();

        if (file === null)
            return;

        lastPlugin = plugin;

        const name = call('tw_catalog_suggest', ['string'],
                          [plugin.replace(/^.*::/, '')]);

        /* Where the view is, beside a box already there, and selected --
           its parameters the ones showing, as on the desktop. */
        step(`add ${name}`, null, () =>
        {
            if (edit('tw_edit_add_node', ['string', 'string', 'string'],
                     [name, plugin]))
            {
                M.ccall('tw_graph_place', 'number', ['string'], [name]);
                drain();
                writeLayout();
                onStatus(`Added ${name} (${plugin}).`);
            }
        });
    }

    /* ---- a control's form ----
     *
     * The desktop's New control and right-click dialogs, as one <dialog>: a
     * name, a value when adding, a range, a label and a group. The answer is
     * tried against the text before anything is written, and a refusal is
     * said in the form, which stays open to be put right -- a name the lexer
     * would not read back, one another control has, a quote in a label. */
    function controlForm (setup, apply)
    {
        $('nodecontrol')?.remove();

        /* For this file and no other: in a room the one shown can change
           under an open form, and that closes it (showFile). */
        const on = file;

        const dlg = document.createElement('dialog');
        const form = document.createElement('form');
        const heading = document.createElement('h3');
        const why = document.createElement('p');
        const hint = document.createElement('p');
        const fields = {};

        dlg.id = 'nodecontrol';
        dlg.ariaLabel = setup.title;
        heading.textContent = setup.title;
        form.append(heading);

        const field = (key, text, type, value, placeholder = '') =>
        {
            const label = document.createElement('label');
            const input = document.createElement('input');

            input.type = type;
            input.name = key;
            input.value = value;
            input.placeholder = placeholder;

            if (type === 'number')
                input.step = 'any';

            label.append(`${text} `, input);
            form.append(label);
            fields[key] = input;
        };

        field('name', 'Name', 'text', setup.name);

        if (setup.value !== undefined)
            field('value', 'Value', 'number', setup.value);

        field('min', 'Minimum', 'number', setup.min);
        field('max', 'Maximum', 'number', setup.max);
        field('label', 'Label', 'text', setup.label, 'optional');
        field('group', 'Group', 'text', setup.group, 'optional');

        hint.textContent = 'The name is what nodes read as @name.  Sliders ' +
                           'sharing a group are drawn as one titled block.';
        why.setAttribute('role', 'alert');

        const cancel = document.createElement('button');
        const ok = document.createElement('button');

        cancel.type = 'button';
        cancel.textContent = 'Cancel';
        cancel.onclick = () => dlg.close();
        ok.type = 'submit';
        ok.textContent = setup.ok;
        form.append(hint, why, cancel, ok);

        form.onsubmit = (e) =>
        {
            e.preventDefault();

            const got = {
                name: fields.name.value.trim(),
                value: fields.value ? numberIn(fields.value.value) : 0,
                min: numberIn(fields.min.value),
                max: numberIn(fields.max.value),
                label: fields.label.value,
                group: fields.group.value,
            };

            if (file !== on)
                why.textContent = `This was for ${on}, which is not the ` +
                                  'file shown now.';
            else if ([got.value, got.min, got.max].some((n) => n === null))
                why.textContent = 'Each of the numbers wants a number.';
            else if (!(got.max > got.min))
                why.textContent = 'The maximum must be above the minimum.';
            else
            {
                const refused = apply(got);

                if (refused === null)
                    dlg.close();
                else
                    why.textContent = refused;
            }
        };

        dlg.onclose = () =>
        {
            dlg.remove();
            $('nodecanvas').focus();
        };

        dlg.append(form);
        (root.body ?? document.body).append(dlg);
        dlg.showModal();
        fields.name.select();
    }

    /* Edits in a row over one text, written once: null, or the sentence
       the first refused one came with. */
    function chain (steps)
    {
        let next = text();

        for (const [name, types, args] of steps)
        {
            const r = M.ccall(name, 'number', ['string', ...types],
                              [next, ...args]);

            if (r !== OK)
                return `${call('tw_edit_result_text', ['number'], [r])}: ` +
                       M.UTF8ToString(M._tw_edit_why());

            next = M.UTF8ToString(M._tw_edit_text());
        }

        files.write(file, next);
        return null;
    }

    const boxNamed = (name) =>
    {
        for (let b = 0; b < M._tw_graph_box_count(); b++)
            if (call('tw_graph_box_name', ['number'], [b]) === name)
                return b;

        return -1;
    };

    const META = ['string', 'number', 'number', 'string', 'string'];

    function addControl ()
    {
        if (file === null || looking())
            return;

        /* A name nothing else uses, offered as a starting point, as the
           palette names a node: ctl, then ctl2. */
        const taken = new Set();

        for (let b = 0; b < M._tw_graph_box_count(); b++)
            if (M._tw_graph_box_kind(b) === BOX.CONTROL)
                taken.add(call('tw_graph_box_control', ['number'], [b]));

        let name = 'ctl';

        for (let n = 2; taken.has(name); n++)
            name = `ctl${n}`;

        controlForm({ title: 'New control', ok: 'Add', name, value: 0.5,
                      min: 0, max: 1, label: '', group: '' }, (c) =>
        {
            const refused = step(`add @${c.name}`, null, () =>
                chain([['tw_edit_add_control',
                        ['string', 'number', ...META.slice(1)],
                        [c.name, c.value, c.min, c.max, c.label,
                         c.group]]]));

            if (refused === null)
            {
                M._tw_node_canvas_select(boxNamed(`@${c.name}`));
                drain();
                onStatus(`Added @${c.name}.  Drag from its output to a ` +
                         'parameter to use it.');
            }

            return refused;
        });
    }

    /* A control's name, range, label and group, from its right-click. The
       range first and the name last, so the text written is the rename's,
       which is what carries the selection across. */
    function editControl (was)
    {
        const box = boxNamed(`@${was}`);

        if (box < 0)
            return;

        const meta = (b) => ({
            min: M._tw_graph_box_control_min(b),
            max: M._tw_graph_box_control_max(b),
            label: call('tw_graph_box_control_label', ['number'], [b]),
            group: call('tw_graph_box_control_group', ['number'], [b]),
        });
        const opened = meta(box);

        controlForm({ title: `Control @${was}`, ok: 'Apply', name: was,
                      ...opened }, (c) =>
        {
            /* What is there now, for each field not typed into: in a room
               a peer may have changed one since the form opened, and
               writing the form's copy back would undo them. */
            const at = boxNamed(`@${was}`);

            if (at < 0)
                return `@${was} is not in the patch any more.`;

            const now = meta(at);
            const pick = (k) => (c[k] === opened[k] ? now[k] : c[k]);
            const steps = [['tw_edit_set_control_meta', META,
                            [was, pick('min'), pick('max'), pick('label'),
                             pick('group')]]];

            if (c.name !== was)
                steps.push(['tw_edit_rename', ['number', 'string', 'string'],
                            [1, was, c.name]]);

            const watched = probes.filter((p) => p.node === `@${was}`);

            for (const p of watched)
                p.node = `@${c.name}`;

            const refused = step(
                `${c.name === was ? 'retype' : 'rename'} @${was}`, null,
                () => chain(steps));

            if (refused !== null)
                for (const p of watched)
                    p.node = `@${was}`;
            else
                onStatus(`@${c.name} now runs ${pick('min')} to ` +
                         `${pick('max')}.`);

            return refused;
        });
    }

    /* The patch's header, folded until asked for: the graph over it wants
       the room. One element, so it stays as it was left. */
    const about = document.createElement('details');

    about.id = 'nodeabout';
    about.append(document.createElement('summary'),
                 document.createElement('div'));
    about.firstElementChild.textContent = 'About this patch';

    /* The params panel: the selected box's args, described by the module
     * (src/NodePanel.cpp) and drawn by the renderer the knobs and the
     * channel's parameters use.
     *
     * What each parameter is -- offered or only shown, a number or a list of
     * the plugin's own names, and what a wired one says instead of a value
     * -- is the panel's answer and not this file's. This used to be a
     * thinner version of the desktop's answer to the same question, built
     * from six C accessors, with no labels, no tooltips, no value names and
     * no ranges in it.
     *
     * An edit is a splice, which is why there is no delivery in the module
     * for one: what the panel says it means -- a value, a header field, a
     * name or arithmetic -- is a rewrite of the `.dsp', and the new text goes
     * to whoever owns the file. See commit().
     */
    function showParams ()
    {
        outline();

        const box = $('nodeparams');

        box.replaceChildren();

        /* Nothing selected is the patch's header, once there is a patch. */
        const node = selected < 0
            ? '' : call('tw_graph_box_name', ['number'], [selected]);

        if (text() === '' || M._tw_panel_open(NODE_VALUE, selected, 0) === 0)
        {
            $('nodeselected').textContent = node;
            return;
        }

        const panel = JSON.parse(M.UTF8ToString(M._tw_panel_json()));

        $('nodeselected').textContent = `${panel.title} — ${panel.subtitle}`;

        const at = selected;

        if (at < 0)
            box.append(about);

        showPanel(at < 0 ? about.lastElementChild : box, panel,
                  (row, typed) => commit(at, row, typed, node));

        /* A wired row names the box its value comes from -- `lfo->out',
           `@cut = 0.5' -- and is a way there. Only a row that is all one
           wire: arithmetic not spliced into the text is shown whole, and
           its first name is not where its value comes from. The io node is
           two boxes of one name, and a wire is from its MIDI half. */
        for (const row of panel.rows)
        {
            const from = row.kind !== READONLY ? undefined
                : /^(?:([\w.]+)->\w+|(@\w+)(?: = \S+)?)$/.exec(row.text)
                    ?.slice(1).find((x) => x !== undefined);
            const to = from === undefined ? -1
                : [...Array(M._tw_graph_box_count()).keys()].find((b) =>
                    M._tw_graph_box_kind(b) !== BOX.IO_OUT &&
                    call('tw_graph_box_name', ['number'], [b]) === from) ?? -1;
            const what = box.querySelector(
                `.panelrow[data-row="${CSS.escape(row.id)}"] .paramwhat`);

            if (to < 0 || what === null)
                continue;

            const go = document.createElement('button');

            go.className = 'linkish';
            go.textContent = row.text;
            go.title = `Select ${from}`;
            go.addEventListener('click', () => choose(to));
            what.replaceChildren(go);
        }
    }

    /* What an edit of a panel's row means is the panel's to say -- the one
     * the desktop draws (src/NodePanel.cpp) -- and this splices it.
     *
     * By the box the panel was drawn for, which is the one `node' names.
     * A refusal is a panel catching up or a box emptied, and goes unsaid, as
     * it does on the desktop; a splice refused is said by edit(). Either way
     * the panel is put back to what the file says. */
    function commit (box, row, typed, node)
    {
        const kind = M.ccall('tw_node_propose', 'number',
                             ['number', 'string', 'string', 'string'],
                             [box, row, typed, text()]);
        const target = M.UTF8ToString(M._tw_node_intent_node());
        const arg = M.UTF8ToString(M._tw_node_intent_row());

        if (kind === ECHO || looking())
            return;

        const named = {
            [EDIT_VALUE]: [`set ${node}.${arg}`, `${node}.${arg}`],
            [EDIT_INFO]: [`set the ${arg}`, null],
            [EDIT_RENAME]: [`rename ${node}`, null],
            [EDIT_EXPRESSION]: [`edit ${target}.${arg}`, null],
            [EDIT_BIND]: [`${typed === '1' ? 'set' : 'give back'} ${target}.${arg}`, null],
        }[kind];

        if (named === undefined)
        {
            showParams();
            return;
        }

        const done = step(...named, () =>
            kind === EDIT_VALUE
                ? edit('tw_edit_set_value',
                       ['string', 'string', 'string', 'number'],
                       [node, arg, M._tw_node_intent_value()])
            : kind === EDIT_INFO
                ? edit('tw_edit_set_info', ['string', 'string', 'string'],
                       [arg, typed])
            : kind === EDIT_RENAME ? rename(box, typed)
            : kind === EDIT_BIND
                ? edit('tw_edit_set_bound',
                       ['string', 'string', 'string', 'number', 'number'],
                       [target, arg, typed === '1' ? 1 : 0,
                        M._tw_node_intent_value()])
            : edit('tw_edit_set_expression',
                   ['string', 'string', 'string', 'string'],
                   [target, arg, typed]));

        if (!done)
            showParams();
    }

    /* A node or a control called `to': every reference, its layout and its
       probes. The build that follows keeps it selected. */
    function rename (box, to)
    {
        const control = M._tw_graph_box_kind(box) === 1;
        const at = control ? '@' : '';
        const from = control
            ? call('tw_graph_box_control', ['number'], [box])
            : call('tw_graph_box_name', ['number'], [box]);

        /* Before the edit, whose write rebuilds and puts the panels back. */
        for (const p of probes)
            if (p.node === at + from)
                p.node = at + to;

        if (!edit('tw_edit_rename', ['string', 'number', 'string', 'string'],
                  [control ? 1 : 0, from, to]))
        {
            for (const p of probes)
                if (p.node === at + to)
                    p.node = at + from;

            return false;
        }

        onStatus(`Renamed ${at}${from} to ${at}${to}.`);
        return true;
    }

    /* ---- the outline ----
     *
     * The graph for a keyboard and a screen reader: every box, to choose
     * as a click on it chooses (and so to edit in the panel), and the
     * chosen one's wires -- each input and what feeds it, to cut; a new
     * one from any output, refused for the reason the canvas would give
     * (tw_graph_can_connect); an output to watch; and the node itself to
     * delete. Each is the call the canvas's gesture makes.
     */
    /* What a box is called in the list: its name and what it is, which is
       its plugin, the io halves' included, or a control. */
    const named = (b) =>
    {
        const what = call('tw_graph_box_plugin', ['number'], [b]) ||
                     (M._tw_graph_box_kind(b) === BOX.CONTROL ? 'control'
                                                              : '');

        return call('tw_graph_box_name', ['number'], [b]) +
               (what && ` (${what})`);
    };

    /* An expression's box (`osc.freq = ...'): its inputs are its text's,
       and it is a node's arg rather than a node to delete. */
    const isExpr = (b) =>
        call('tw_graph_box_plugin', ['number'], [b]) === 'expression';

    const portName = (b, p) =>
        call('tw_graph_port_name', ['number', 'number'], [b, p]);

    /* An output as the list names it: `lfo.out', and a control or an
       expression by its name alone, `@cut', `filt.cutoff', each having the
       one. */
    const outName = (b, p) =>
        call('tw_graph_box_name', ['number'], [b]) +
        (M._tw_graph_box_kind(b) === BOX.CONTROL || isExpr(b)
            ? '' : `.${portName(b, p)}`);

    const el = (tag, props = {}, ...kids) =>
    {
        const e = Object.assign(document.createElement(tag), props);

        e.append(...kids);
        return e;
    };

    /* Chosen from the list: the canvas's selection and the panel, as a
       click, and the box brought into view. */
    function choose (b)
    {
        selected = b;
        M._tw_node_canvas_select(b);
        offerDelete();

        const zoom = M._tw_node_canvas_zoom();

        $('nodescroll').scrollTo({
            left: Math.max(0, M._tw_graph_box_x(b) * zoom - 40),
            top: Math.max(0, M._tw_graph_box_y(b) * zoom - 40) });
        showParams();
        paint();
    }

    $('nodeoutline').addEventListener('toggle', () => outline());

    function outline ()
    {
        /* Nothing to keep up to date while it is shut: it is made again
           when it opens. */
        if (!$('nodeoutline').open)
            return;

        const list = $('nodelist');
        const count = file === null ? 0 : M._tw_graph_box_count();
        const shown = [];

        for (let b = 0; b < count; b++)
            if (M._tw_graph_box_kind(b) !== BOX.PROBE)
                shown.push(b);

        /* Under a heading each, nodes first: a patch's controls and its
           arithmetic outnumber its nodes, and a list in the graph's own
           order mixes the three. */
        const group = (b) => (M._tw_graph_box_kind(b) === BOX.CONTROL ? 1
                              : isExpr(b) ? 2 : 0);
        const titles = ['Nodes', 'Controls', 'Expressions'];

        shown.sort((x, y) => group(x) - group(y));

        /* The same boxes as last drawn keep their buttons, so the one a
           person is on keeps the focus; only which is chosen moves. In a
           group named for what they are, a control or an expression is
           its name alone. */
        const names = shown.map((b) => (group(b) === 0 ? named(b)
            : call('tw_graph_box_name', ['number'], [b])));

        if (names.join('\n') !== list.dataset.names)
        {
            list.dataset.names = names.join('\n');
            list.replaceChildren(...titles.flatMap((title, g) =>
            {
                const mine = shown.filter((b) => group(b) === g);

                if (mine.length === 0)
                    return [];

                const rows = el('ul', {}, ...mine.map((b) =>
                    el('li', {}, el('button', {
                        type: 'button',
                        textContent: names[shown.indexOf(b)],
                        onclick: () => choose(b) }))));

                rows.setAttribute('aria-labelledby', `nodelist${g}`);

                return [el('li', {},
                    el('h4', { textContent: title, id: `nodelist${g}` }),
                    rows)];
            }));
        }

        list.querySelectorAll('button').forEach((button, i) =>
        {
            button.ariaCurrent = shown[i] === selected ? 'true' : null;
        });

        wiring();
    }

    function wiring ()
    {
        const box = $('nodewiring');
        const b = selected;

        if (!$('nodeoutline').open)
            return;

        if (file === null || b < 0 || M._tw_graph_box_kind(b) === BOX.PROBE)
        {
            box.replaceChildren();
            box.dataset.made = '';
            return;
        }

        const name = call('tw_graph_box_name', ['number'], [b]);
        const ports = M._tw_graph_port_count(b);
        const edges = [];

        for (let e = 0; e < M._tw_graph_edge_count(); e++)
            edges.push({ e, fromBox: M._tw_graph_edge_from_box(e),
                         fromPort: M._tw_graph_edge_from_port(e),
                         toBox: M._tw_graph_edge_to_box(e),
                         toPort: M._tw_graph_edge_to_port(e) });

        const ins = [];
        const outs = [];

        for (let p = 0; p < ports; p++)
            (M._tw_graph_port_is_input(b, p) ? ins : outs).push(p);

        /* Made again only when what it shows has changed: an edit
           elsewhere -- a peer's, a keystroke in the source -- would
           otherwise take the focus and a half-made choice out of a menu
           somebody is in. */
        const made = JSON.stringify([
            named(b), channel, probes.map((p) => `${p.node}.${p.arg}`),
            edges.filter((x) => x.toBox === b).map((x) =>
                [x.toPort, call('tw_graph_box_name', ['number'],
                                [x.fromBox]), x.fromPort]),
            M._tw_graph_box_count(), inside]);

        if (made === box.dataset.made)
            return;

        box.dataset.made = made;
        const expr = isExpr(b);

        /* After an action the panel is made again; the focus goes back to
           the chosen box in the list rather than to the page. */
        const home = () => [...$('nodelist').querySelectorAll('button')]
            .find((x) => x.ariaCurrent === 'true')?.focus();

        const rows = ins.map((p) =>
        {
            const from = edges.find((x) => x.toBox === b && x.toPort === p);
            const li = el('li', {}, from === undefined
                ? `${portName(b, p)}: not wired`
                : `${portName(b, p)} from ` +
                  outName(from.fromBox, from.fromPort));

            if (from !== undefined && !expr && !looking())
                li.append(' ', el('button', {
                    type: 'button', textContent: 'Disconnect',
                    ariaLabel: `Disconnect ${name}.${portName(b, p)}`,
                    onclick: () => { disconnect(from.e); home(); } }));

            return li;
        });

        const parts = [el('h3', { textContent: `${name}'s wires` }),
                       el('ul', { ariaLabel: `${name}'s inputs` }, ...rows)];

        if (M._tw_graph_box_is_use(b))
            parts.push(el('button', { type: 'button',
                                      textContent: `Open ${name}`,
                                      onclick: () => showInside(name) }));

        /* Inside a use, its wires are shown and nothing is done to them. */
        if (looking())
        {
            box.replaceChildren(...parts);
            return;
        }

        /* A wire into one of its inputs, from any output of another box. */
        if (ins.length > 0 && !expr)
        {
            const to = el('select', { ariaLabel: 'Input' },
                          ...ins.map((p) => new Option(portName(b, p), p)));
            const from = el('select', { ariaLabel: 'From' });

            for (let o = 0; o < M._tw_graph_box_count(); o++)
                for (let p = 0; o !== b && p < M._tw_graph_port_count(o); p++)
                    if (!M._tw_graph_port_is_input(o, p))
                        from.append(new Option(outName(o, p), `${o}:${p}`));

            parts.push(el('div', { className: 'row' },
                el('label', {}, 'Connect ', to),
                el('label', {}, ' from ', from),
                el('button', { type: 'button', textContent: 'Connect',
                    onclick: () =>
                    {
                        const [o, p] = from.value.split(':').map(Number);
                        const t = Number(to.value);

                        if (M._tw_graph_can_connect(o, p, b, t) === 0)
                            onStatus(`No wire: ${M.UTF8ToString(
                                M._tw_graph_why())}`);
                        else
                        {
                            connect(o, p, b, t);
                            home();
                        }
                    } })));
        }

        /* An output to watch, as the probe menu offers, and the ones being
           watched to stop. */
        if (probe !== null && outs.length > 0 && M._tw_visual_count() > 0)
        {
            const port = el('select', { ariaLabel: 'Output' },
                            ...outs.map((p) => new Option(portName(b, p), p)));
            const visual = el('select', { ariaLabel: 'With' });

            for (let v = 0; v < M._tw_visual_count(); v++)
            {
                const n = call('tw_visual_name', ['number'], [v]);

                visual.append(new Option(n, n));
            }

            parts.push(el('div', { className: 'row' },
                el('label', {}, 'Watch ', port),
                el('label', {}, ' with a ', visual),
                el('button', { type: 'button', textContent: 'Watch',
                    disabled: channel < 0,
                    title: channel < 0 ? 'Nothing is playing this ' +
                                         'instrument' : '',
                    onclick: async () =>
                    {
                        const arg = portName(b, Number(port.value));

                        /* One watch to a port, as the probe menu has it. */
                        if (probes.some((p) => p.node === name &&
                                               p.arg === arg))
                            onStatus(`Already watching ${name}.${arg}.`);
                        else
                            await armProbe(name, arg, visual.value);

                        home();
                    } })));
        }

        for (const p of probes)
            if (p.node === name)
                parts.push(el('button', {
                    type: 'button',
                    textContent: `Stop watching ${p.node}.${p.arg}`,
                    onclick: () => { stopProbe(p); home(); } }));

        /* The box itself, but for the io halves, which are the patch's
           ends rather than a node in it. */
        const kind = M._tw_graph_box_kind(b);

        if ((kind === BOX.NODE && !expr) || kind === BOX.CONTROL)
            parts.push(el('button', {
                type: 'button', textContent: `Delete ${name}`,
                onclick: () =>
                {
                    /* As the canvas's menu does it: the box alone, and
                       Delete's way out, which takes what watched it. */
                    const before = text();

                    M._tw_node_canvas_select(b);
                    drain();
                    deleteSelection();

                    if (text() !== before)
                        $('nodelist').querySelector('button')?.focus();
                } }));

        box.replaceChildren(...parts);
    }

    /* ---- the file ---- */

    /* Built, laid out, and drawn. Called on opening a file and whenever
       the document's text for it changes -- which is both this page's
       edits and everybody else's. */
    libraryChanged.add((name) =>
    {
        if (file !== null &&
            librariesOf(text(), (n) => files.read(n) ?? null).includes(name))
            rebuild();
    });

    function rebuild ()
    {
        nudged = false;
        showSteps();

        const source = text();

        /* Nothing to watch in no patch. */
        if (source === '')
        {
            syncProbes();
            return;
        }

        const boxes = M.ccall('tw_graph_build', 'number', ['string'],
                              [source]);

        if (boxes <= 0)
        {
            onStatus(`${file} does not parse; the canvas is showing what ` +
                     'last did.');
            return;
        }

        /* A peer's edit that took the use looked inside away. */
        const was = inside;

        inside = call('tw_graph_inside', [], []);
        looked();

        if (was !== inside)
            onStatus(`${was} is not in the patch any more: back at the ` +
                     'patch.');

        M.ccall('tw_graph_apply_layout', 'number', ['string'], [source]);
        syncProbes();
        showProbes();

        /* The build kept the selection by name. */
        selected = M._tw_node_canvas_selected();
        view.viewport();
        showParams();
        offerDelete();
        retip();
        paint();
    }

    /* Whether the page wants this view at all, which is not the same
     * question as whether its box is open -- composerview.js has the
     * same pair and says why.
     *
     * With the page tiled the box is always open, because the pane's
     * header is its disclosure, and what says whether anybody is looking
     * at it is the layout: a background tab, a collapsed leaf, the mode
     * that is not up. Read as a yes, that is a graph's worth of drawing
     * per animation frame for nobody.
     */
    let wanted = true;

    /* And whether there is a file to draw: with none (offer, below) the
       canvas is hidden, and drawing into it would be for nobody too. */
    let hasFile = true;

    const refit = () => view.show(wanted && hasFile && $('nodeview').open);

    const show = (on) =>
    {
        wanted = on;
        refit();
    };

    /* A file opened fits the view if it can do it without shrinking much:
       below FIT_FLOOR, labels are too small to work on, and it opens at
       1:1 for the Fit button to answer the other question. Waits for a
       view with a size, which a closed pane has not. */
    function fitOpened ()
    {
        if (!fitting || $('nodescroll').clientWidth < 100 ||
            $('nodescroll').clientHeight < 100)
            return;

        /* Cleared first: telling the module the view's size now -- it can
           be a frame behind the page's -- comes back through here. */
        fitting = false;
        view.viewport();
        M._tw_node_canvas_zoom_to_fit();

        if (M._tw_node_canvas_zoom() < FIT_FLOOR)
        {
            M._tw_node_canvas_set_zoom(1);
            $('nodescroll').scrollTo(0, 0);
        }

        paint();
    }

    /* Which .dsp this is over. */
    const showFile = (name) =>
    {
        if (name !== null && name !== file)
        {
            watching?.();
            file = name;
            $('nodecontrol')?.close();

            /* Somebody else's edit to this file -- another peer's, or the
               text editor's on this page -- is a rebuild like our own. */
            watching = files.watch?.(name, rebuild) ?? null;
            hearing?.();
            hearing = history?.onChange?.(name, showSteps) ?? null;

            /* Or the build would keep a box of the same name selected, in
               a file where nobody chose it, one key from Delete. */
            selected = -1;
            M._tw_node_canvas_select(-1);

            /* Opened at its patch, whatever use the last was inside. */
            inside = '';
            M.ccall('tw_graph_enter', 'number', ['string'], ['']);
            looked();
            rebuild();

            /* On the next frame: the page can name a file before its
               text has come, and a fit now would fit the last one. */
            fitting = true;
            requestAnimationFrame(fitOpened);
        }

        refit();
    };

    showPalette();

    /* A control's strip has room for a few letters of its label and a
       value cut to five characters; hovered, it says all of both, as the
       desktop's tooltip does. Not during a drag, which is changing it. */
    $('nodecanvas').addEventListener('pointermove', (e) =>
    {
        if (e.buttons !== 0 || e.pointerType === 'touch')
            return;

        const r = $('nodecanvas').getBoundingClientRect();

        hovered = { x: e.clientX - r.left, y: e.clientY - r.top };
        retip();
    });
    $('nodecanvas').addEventListener('pointerleave', () => { hovered = null; });

    $('nodeadd').addEventListener('click', () =>
        ($('nodepick').hidden ? openPalette() : closePalette()));
    filterBox().addEventListener('input', filterPalette);
    filterBox().addEventListener('keydown', (e) =>
    {
        const all = offered();
        const at = all.indexOf(chosen());
        const move = { ArrowDown: 1, ArrowUp: -1, PageDown: 8, PageUp: -8 }[e.key];
        const plain = !(e.ctrlKey || e.metaKey || e.altKey || e.shiftKey);

        if (e.isComposing)
            return;

        if (move !== undefined && all.length > 0)
            pickPlugin(all[Math.max(0, Math.min(all.length - 1, at + move))]);
        else if (e.key === 'Enter' && plain)
            addNode(chosen()?.dataset.plugin);
        /* Tab goes back to where the palette was asked for, which the page
           has a long way off at its end. */
        else if (e.key === 'Escape' || e.key === 'Tab')
            closePalette();
        else
            return;

        e.preventDefault();
        e.stopPropagation();
    });
    /* The focus stays in the field a click on a row would take it from,
       which would close the palette before the click came. */
    $('nodepicklist').addEventListener('mousedown', (e) => e.preventDefault());
    $('nodepicklist').addEventListener('click', (e) =>
    {
        const option = e.target.closest('[role="option"]');

        if (option !== null)
            addNode(option.dataset.plugin);
    });
    /* Not for the button, whose click closes it: closed here first, the
       click would open it again. */
    $('nodepick').addEventListener('focusout', (e) =>
    {
        if (!$('nodepick').contains(e.relatedTarget) &&
            e.relatedTarget !== $('nodeadd'))
            closePalette(false);
    });
    $('nodeaddcontrol').addEventListener('click', addControl);
    $('nodefile').addEventListener('change',
                                   () => showFile($('nodefile').value));
    $('nodefit').addEventListener('click', () =>
    {
        M._tw_node_canvas_zoom_to_fit();
        paint();
    });

    /* The desktop's steps. */
    const zoomTo = (z) =>
    {
        M._tw_node_canvas_set_zoom(z);
        paint();
    };

    $('nodezoomin').addEventListener('click',
        () => zoomTo(M._tw_node_canvas_zoom() * 1.25));
    $('nodezoomout').addEventListener('click',
        () => zoomTo(M._tw_node_canvas_zoom() / 1.25));
    $('nodezoom1').addEventListener('click', () => zoomTo(1));

    /* Hand placement discarded, so it is an edit: the layout block is
       written again from the arranged graph. */
    $('nodearrange').addEventListener('click', () =>
    {
        if (file === null || looking())
            return;

        step('auto-arrange', null, () =>
        {
            M._tw_graph_arrange();
            writeLayout();
        });
        onStatus('Arranged.');
    });

    $('nodedelete').addEventListener('click', () =>
    {
        deleteSelection();
        offerDelete();
    });
    $('nodeview').addEventListener('toggle', refit);

    /* A menu closes when something else is pressed, which on a canvas is
       most of the time: the next gesture is the answer to it. */
    window.addEventListener('pointerdown', (e) =>
    {
        const menu = $('nodemenu');

        if (!menu.hidden && !menu.contains(e.target))
            menu.hidden = true;

        if (!$('nodepick').hidden && !$('nodepick').contains(e.target) &&
            !$('nodeadd').contains(e.target))
            closePalette(false);
    }, true);

    $('nodecanvas').addEventListener('keyup', writeNudged);
    $('nodecanvas').addEventListener('blur', writeNudged);

    /* Save as the desktop's graph has it, said rather than left to the
       browser, whose Ctrl+S saves the page. */
    $('nodecanvas').addEventListener('keydown', (e) =>
    {
        if (!(e.ctrlKey || e.metaKey) || e.code !== 'KeyS')
            return;

        e.preventDefault();
        e.stopPropagation();
        onStatus('The graph has nothing to save: its edits are in the ' +
                 'patch as they are made.');
    });

    function showSteps ()
    {
        const names = history !== null && file !== null
            ? history.names(file) : null;

        for (const [id, verb, name] of [['nodeundo', 'Undo', names?.undo],
                                        ['noderedo', 'Redo', names?.redo]])
        {
            const button = $(id);

            if (button === null)
                continue;

            button.disabled = name == null || looking();
            button.title = name == null ? verb : `${verb} ${name}`;
        }
    }

    const undo = (back) =>
    {
        if (history === null || file === null || looking() ||
            M._tw_node_canvas_busy())
            return;

        writeNudged();

        const pane = $('nodeview');
        const held = pane.contains(document.activeElement);
        const step = history.go(file, back);

        /* A box undone takes its row in the list, and the focus with it,
           out to the page, whose Ctrl+Z undoes the piece. */
        if (held && !pane.contains(document.activeElement))
            ($('nodelist').querySelector('[aria-current="true"]') ??
             $('nodecanvas')).focus({ preventScroll: true });

        if (step !== null)
            onStatus(step.said ?? `${back ? 'Undid' : 'Redid'} ${step.what}.`);

        showSteps();
    };

    $('nodeundo')?.addEventListener('click', () => undo(true));
    $('noderedo')?.addEventListener('click', () => undo(false));

    /* Anywhere in the graph's pane but a box being typed in, which has an
       Undo of its own -- and never the page's, which undoes the piece. */
    $('nodeview').addEventListener('keydown', (e) =>
    {
        const key = e.key.toLowerCase();

        /* By the key and not its place, as the page's own Undo is: a
           layout that put them apart would undo the piece from here. */
        if (!(e.ctrlKey || e.metaKey) || !['z', 'y'].includes(key) ||
            e.target.closest?.('input:not([type=range]):not([type=checkbox]),' +
                               ' textarea, [contenteditable]'))
            return;

        e.preventDefault();
        e.stopPropagation();

        undo(key === 'z' && !e.shiftKey);
    });

    /* Escape nothing else took, inside a use: up a level. The canvas takes
       it while it has a selection to let go of. */
    $('nodeview').addEventListener('keydown', (e) =>
    {
        if (e.key !== 'Escape' || !looking() || e.defaultPrevented ||
            e.target.closest?.('input, select, textarea, dialog'))
            return;

        e.preventDefault();
        goBack();
    });

    /* And the browser's own menu stays out of the way: a right-click here
       is asking the canvas, not the page. */
    $('nodecanvas').addEventListener('contextmenu', (e) =>
        e.preventDefault());

    /* The .dsp files in the document, for the selector. */
    const offer = (names) =>
    {
        const select = $('nodefile');
        const was = select.value;

        select.replaceChildren();

        for (const name of names.filter((n) => n.endsWith('.dsp')))
        {
            const option = document.createElement('option');

            option.value = name;
            option.textContent = name;
            select.append(option);
        }

        /* Nothing to edit is said, rather than shown as a menu with
           nothing in it over a canvas with nothing on it. Only where the
           page has the words for it: the room page has no #nodeempty,
           and its graph is whatever the room is playing. */
        const none = select.options.length === 0;
        const empty = $('nodeempty');

        /* And the file it was over let go of: a selection and its panel
           left up would still take edits, and an edit writes the file. */
        if (none && file !== null)
        {
            watching?.();
            watching = null;
            hearing?.();
            hearing = null;
            file = null;
            nudged = false;
            selected = -1;
            M._tw_node_canvas_select(-1);
            inside = '';
            M.ccall('tw_graph_enter', 'number', ['string'], ['']);
            looked();
            syncProbes();
            showParams();
            showSteps();
        }

        hasFile = !none;
        refit();

        /* No toolbar over no graph, on either page: until there is one,
           its menus are empty and its buttons do nothing. */
        select.closest('.row').hidden = none;

        if (empty !== null)
        {
            $('nodescroll').hidden = none;
            empty.hidden = !none;
        }

        if (none)
            return;

        select.value = names.includes(was) ? was : select.options[0].value;
        showFile(select.value);
    };

    /* Where a box is, in the shell pixels a pointer arrives in: the zoom
       applied to what the graph says. The page has no other way to know --
       the layout is the module's -- and a harness that clicked at a guess
       would be testing its guess. */
    const boxAt = (i) =>
    {
        /* Whether anything on it is a plain number somebody could type
           into, which is what makes it worth clicking on for a test and
           for a person. */
        /* Asked of the module rather than worked out here, and asked
           without opening a panel: the page has one open for the selected
           box, and a scan over every box that opened one per box would
           throw it away. */
        const settable = M._tw_graph_box_settable(i) !== 0;

        /* Its ports, where they sit: a port is where a wire starts and
           where a probe is armed, and only the layout knows where one
           is. In shell pixels, like the box. */
        const zoom = M._tw_node_canvas_zoom();
        const ports = [];

        for (let p = 0; p < M._tw_graph_port_count(i); p++)
            ports.push({
                name: call('tw_graph_port_name', ['number', 'number'],
                           [i, p]),
                isInput: M._tw_graph_port_is_input(i, p) !== 0,
                x: (M._tw_graph_box_x(i) + M._tw_graph_port_x(i, p)) * zoom,
                y: (M._tw_graph_box_y(i) + M._tw_graph_port_y(i, p)) * zoom,
            });

        return { name: call('tw_graph_box_name', ['number'], [i]),
                 kind: M._tw_graph_box_kind(i),
                 use: M._tw_graph_box_is_use(i) !== 0,
                 settable,
                 ports,
                 x: M._tw_graph_box_x(i) * zoom,
                 y: M._tw_graph_box_y(i) * zoom };
    };

    return { offer, show, showFile, rebuild, boxAt, feed,
             /* Whether the frame loop is running: a pane nobody is
                looking at is a graph's worth of drawing for nobody, and
                this is how a harness holds that claim to it. */
             visible: () => view.visible(),
             /* Which channel this instrument is on, for arming a tap. */
             /* The channel loaded again: every tap asked again. */
             rearm: () => tap(),
             onChannel: (c) =>
             {
                 channel = c;
                 tap();
                 wiring();
             },
             boxes: () => M._tw_graph_box_count(),
             probes: () => probes.length,
             fed: () => fed,
             zoom: () => M._tw_node_canvas_zoom(),
             held: () => M._tw_node_canvas_selection_count(),
             hit: (x, y) => M._tw_node_canvas_hit(x, y) !== 0,
             selected: () => selected,
             channel: () => channel };
}
