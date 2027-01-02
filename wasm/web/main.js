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
 * main.js -- the page.
 *
 * Two things to play. A patch is one .dsp, played from the keyboard. A piece
 * is a .gen: the scheduler in the worklet composes it, the knobs it declared
 * are sliders, what it delivers comes back as the tape, and a second
 * scheduler in the mirror draws the piano roll -- the past it has played and
 * the future it has already decided, which is the half a tape cannot say.
 *
 * They are modes and not two panels side by side, because a piece takes the
 * channels it asks for and the first of those is channel 0, where the
 * keyboard's patch was -- thinkweb.cpp, tw_piece_load, says why that is
 * deliberate. In piece mode the keyboard still plays: into the piece,
 * through `input midi', which is the path a peer's keyboard will take. It
 * arrives on a channel the page picks, because that is what a chain's
 * `input midi' is matched against.
 *
 * WHAT A CHANNEL SOUNDS LIKE is the piece's to say, and where the piece is
 * silent on it, the defaults' -- never what the page did before. A piece
 * whose sinks name channels is asking the reader to aim them, which nine of
 * the shipped seventeen do, and a page that aimed nothing played them
 * through whatever the last mode had left lying there, or through nothing
 * at all. So a load is followed by the aiming and never preceded by it, and
 * the aiming is a function of the piece and of what somebody chose by hand.
 * patch.js holds the rule and the defaults; what a .patch means is the
 * module's (src/PatchFile.h).
 *
 * TWO KINDS OF FINGER, ONE PATH. There is an on-screen keyboard
 * (keyboard.js) and there is the computer keyboard, and both go through
 * press() and release() below rather than reaching the synth themselves.
 * That is not tidiness: a note pressed on screen and then also from the
 * keys is one note, and a note released has to be released the way it was
 * pressed -- in piece mode, on the channel it arrived on, even if the
 * selector has moved since. So what is held is a map with a count and the
 * route each note went out by, and it is also what paints the keys.
 *
 * The computer keyboard's two rows are laid out by position rather than by
 * letter, so a non-QWERTY keyboard plays the same shape: Z to / is an
 * octave and a bit from C, Q to P the octave above, with the black keys on
 * the row above each. - and = move both down and up an octave, and move
 * the on-screen keyboard with them. That layout, and a piece's
 * knobs, are keyboard.js's and panel.js's: the room page
 * wants them identical, and two copies of a thing two pages have to agree
 * on is how they stop agreeing.
 */

import { NEW_BAND, PHRASE, addOps, freeName, ideaNamed }
    from './bandideas.js';
import { createBand, playersOf } from './bandview.js';
import { createTakes } from './takes.js';
import { colorBy } from './channelcolor.js';
import { createComposerView } from './composerview.js';
import { createEvolve } from './evolveui.js';
import { createGrow } from './growui.js';
import { createSeqView } from './seqview.js';
import { keyOf, keySelects, nearNotes } from './bandkey.js';
import { nextBar } from './commands.js';
import { createLevels } from './levels.js';
import { mixButtons } from './mixbuttons.js';
import { LEVEL, createSessionView } from './sessionview.js';
import { createRingsView, hasRings } from './ringsview.js';
import { createPartView } from './partview.js';
import { createSynth } from './host.js';
import { TextHistory } from './history.js';
import * as share from './share.js';
import { micAvailable, openMic } from './mic.js';
import { MidiRoutes, midiAvailable, midiToggle } from './midi.js';
import { midiMapView } from './midimap.js';
import { routesTable } from './midiroutesui.js';
import { cameraAvailable, cameraToggle } from './camera.js';
import { createCameraView } from './cameraview.js';
import { hidToggle } from './hid.js';
import { phoneToggle } from './phonepane.js';
import { createVideoView } from './videoview.js';
import { MidiOutControls } from './midioutui.js';
import { createNodeView, library } from './nodeview.js';
import { TapeDiff } from './tapediff.js';
import { Keyboard, TypingKeys, noteName, showRange } from './keyboard.js';
import { createKeyFocus } from './keyfocus.js';
import { createFrame } from './frame.js';
import { CHOICE, SLIDER, numberIn, showPanel } from './panel.js';
import './knob/knob.js';
import { keepOffline, offerInstall } from './offline.js';
import * as packs from './packs.js';
import * as patch from './patch.js';
import { createRollView, showClock } from './rollview.js';
import './sourcebox.js';

const $ = (id) => document.getElementById(id);

/* Line numbers in the two source boxes: one setting for both, kept across
   visits, with a checkbox under each. */
const LINE_NUMBERS = 'thinksynth:linenumbers';

function showLineNumbers (on)
{
    for (const id of ['dsp', 'gen'])
        $(id).toggleAttribute('numbered', on);

    for (const box of document.querySelectorAll('.numbered input'))
        box.checked = on;
}

/* The level of the whole mix, this browser's and no piece's. 100 is the mix
   as it is, which is the desktop's scale too. */
const MASTER = 'thinksynth:master';
const MASTER_UNITY = 100;

function followMaster ()
{
    const master = $('master');
    let saved = null;

    try { saved = localStorage.getItem(MASTER); }
    catch { /* not kept */ }

    const v = numberIn(saved ?? '');

    if (v !== null)
        master.value = Math.min(Math.max(v, master.min), master.max);

    master.addEventListener('input',
                            () => synth?.masterGain(master.value / MASTER_UNITY));
    master.addEventListener('change', () =>
    {
        try { localStorage.setItem(MASTER, String(master.value)); }
        catch { /* not kept */ }
    });
}

/* Storage can be refused outright (all cookies blocked, a sandboxed
   frame), and then the setting just is not kept. */
function savedLineNumbers ()
{
    try
    {
        return localStorage.getItem(LINE_NUMBERS) === '1';
    }
    catch
    {
        return false;
    }
}

function saveLineNumbers (on)
{
    try
    {
        localStorage.setItem(LINE_NUMBERS, on ? '1' : '0');
    }
    catch
    {
    }
}

/* The instruments whose parameters somebody has asked to see the other way:
   { "organ0.dsp": "knobs" }. */
const PARAMS_AS = 'thinksynth:paramsas';

const paramsAs = (() =>
{
    try
    {
        return new Map(Object.entries(
            JSON.parse(localStorage.getItem(PARAMS_AS)) ?? {}));
    }
    catch
    {
        return new Map();
    }
})();

function saveParamsAs (dsp, as)
{
    paramsAs.set(dsp, as);

    try
    {
        localStorage.setItem(PARAMS_AS,
                             JSON.stringify(Object.fromEntries(paramsAs)));
    }
    catch
    {
    }
}

const VELOCITY = 100;

/* The mod wheel and expression controllers (TH_MIDI_CC_MODWHEEL and
   TH_MIDI_CC_EXPRESSION). */
const CC_MODWHEEL = 1;
const CC_EXPRESSION = 11;

/* The panels of this page, in the order the document has them.
 *
 * A list of ids and nothing else: what each one is called and which element
 * it is are the markup's answers (`data-pane' in index.html), so this does
 * not describe the page twice. The room page keeps a list of its own, and
 * catalogcheck.mjs holds each against its markup.
 */
const PANES = ['roll', 'bandview', 'seqview', 'composerview', 'ringsview',
               'partview', 'sessionview',
               'knobs', 'channelbox', 'paramview', 'nodeview', 'keyboard',
               'devices', 'patchsource', 'growview', 'piecesource', 'detail', 'packs',
               'videoview', 'cameraview'];

/* Which of them belong to which mode. Everything not named here is in
   all of them -- the keys, the parameters, the graph, the numbers.

   A sequence is a piece the page wrote, so its panes are a subset of the
   piece's: the tracks, the roll, the channels they are heard on, and the
   .gen it came out as. What it deliberately has not got is the composer
   canvas -- somebody laying down a pattern does not need to be shown
   that it is a chain of stages, and the mode exists to not tell them. */
const PIECE_PANES = ['roll', 'seqview', 'composerview', 'ringsview',
                     'partview', 'sessionview',
                     'knobs', 'channelbox', 'piecesource'];
const SEQ_PANES = ['roll', 'seqview', 'channelbox', 'piecesource'];

/* The band is a piece as its players: their pane, and what is playing. */
const BAND_PANES = ['roll', 'bandview', 'sessionview', 'knobs', 'channelbox',
                    'piecesource'];
const PATCH_PANES = ['patchsource'];
const GROW_PANES = ['patchsource', 'growview'];

/* What each mode makes unavailable: every pane of the others that is not
   also one of its own. */
const modePanes = {
    seq: SEQ_PANES, piece: PIECE_PANES, patch: PATCH_PANES, grow: GROW_PANES,
    band: BAND_PANES,
};

/* The window with room for it: what sits beside the stage and under it,
   and what each mode's stage can show, its own view first. A sequence has
   no rail, as each of its tracks heads its own channel. Growing is a view
   of a patch (enterGrow). */
const AREAS = [
    { id: 'rail', name: 'Channels', side: 'left',
      holds: ['knobs', 'channelbox'], size: 260, min: 200 },
    { id: 'side', name: 'Instrument', side: 'right',
      holds: ['partview', 'paramview'], size: 340, min: 260 },
    { id: 'foot', name: 'Keys', side: 'bottom',
      holds: ['keyboard'], size: 170, min: 150 },
];

const STRIPS = [{ id: 'roll', name: 'Piano roll', holds: ['roll'] }];

const VIEWS = {
    seq: { name: 'Sequence', views: [{ id: 'seqview', name: 'Steps' }],
           without: ['rail'] },
    band: { name: 'Band', views: [{ id: 'bandview', name: 'Band' }] },
    piece: { name: 'Piece', views: [
        { id: 'ringsview', name: 'Rings',
          when: () => hasRings(piece?.chains) },
        { id: 'composerview', name: 'Canvas' },
        { id: 'sessionview', name: 'Session' },
        { id: 'piecesource', name: 'Text' },
        { id: 'videoview', name: 'Video' },
        { id: 'seqview', name: 'Steps',
          when: () => gridsOf(piece?.chains).length > 0 }] },
    patch: { name: 'Patch', views: [
        { id: 'nodeview', name: 'Graph' },
        { id: 'patchsource', name: 'Text' },
        { id: 'growview', name: 'Grow', with: ['nodeview'] }],
             /* A small screen has not the room for a graph and the controls
                together, and the controls are what a finger can use. */
             folded: { views: [
                 { id: 'paramview', name: 'Controls' },
                 { id: 'nodeview', name: 'Graph' },
                 { id: 'patchsource', name: 'Text' },
                 { id: 'growview', name: 'Grow', with: ['nodeview'] }],
                       without: ['side'] } },
};

/* A phone: a finger, on a screen that is narrow or held sideways with no
 * height -- the same two shapes style.css calls small. It folds the frame
 * whatever its width, as a narrow window does.
 *
 * `?phone=1' asks for the phone's layout anywhere, for trying it on a
 * desktop.
 */
const PHONE = '(pointer: coarse) and (max-width: 40em), ' +
              '(pointer: coarse) and (max-height: 30em)';
const FOLDED = `not all and (min-width: 58rem), ${PHONE}`;

/* The fixed frame, wide or folded. */
function makeFrame (forced)
{
    /* An element out of view is one whose work can stop. */
    const onShow = (id, on) =>
    {
        if (id === 'composerview')
            showComposer(on && mode() === 'piece');
        else if (id === 'ringsview')
            rings?.show(on && mode() === 'piece');
        else if (id === 'seqview')
            showSeq(on && composing());
        else if (id === 'bandview')
        {
            band.show(on && mode() === 'band');

            if (on)
                band.draw();
        }
        else if (id === 'roll')
            showRoll(on && composing());
        else if (id === 'nodeview')
            nodes?.show(on);
        else if (id === 'paramview' && on)
            pollParams();
        else if (id === 'videoview')
            video.show(on);
    };

    panes = createFrame({
        root: $('panes'), catalog: PANES, areas: AREAS, strips: STRIPS,
        modes: VIEWS,
        drawers: [{ id: 'devices', name: 'Devices',
                    holds: ['devices', 'cameraview'],
                    opener: $('showdevices') }],
        mode: frameMode(mode()), on: true, store: 'thinksynth:frame',
        fold: FOLDED, folded: forced, menu: $('closedpanes'),
        foldMenu: $('menupanes'), foldOpener: $('menubutton'), onShow,
        onView: (_, view) =>
        {
            if (view === 'growview' && mode() === 'patch')
                enterGrow();
        },
        onShape: () =>
        {
            panesFor(mode());
            showModeTab();
            shapeChrome();
            showInstrumentName();
        },
    });
    /* A guest in every mode, so of no mode's list (modePanes). */
    panes.available('packs', true);
    shapeChrome();
}

/* What a folded header has no row for, and the menu has. */
const FOLDED_AWAY = [
    ['piecemode', 'menuplay'],
    ['rewind', 'menutransport'], ['tempolabel', 'menutransport'],
    ['speedlabel', 'menutransport'], ['clock', 'menutransport'],
    ['livein', 'menuplay'], ['packneed', 'menuplay'], ['redo', 'menuplay'],
    ['mastergroup', 'menuplay'],
];

/* Where each element moved into the menu came from. */
const movedFrom = new Map();

function moveTo (id, into)
{
    const el = $(id);

    if (into === null)
    {
        movedFrom.get(id)?.replaceWith(el);
        movedFrom.delete(id);
        return;
    }

    if (!movedFrom.has(id))
    {
        const slot = document.createElement('template');

        el.before(slot);
        movedFrom.set(id, slot);
    }

    $(into).append(el);
}

/* The header for the shape there is: one row and the menu where folded, and
   on a phone reading the page as a document. */
function shapeChrome ()
{
    const folded = panes.folded();
    const small = folded || (onPhone && !panes.framed());

    $('modes').hidden = small;
    $('modemenu').hidden = !small;
    $('mode').hidden = folded;
    $('modefold').hidden = !folded;
    $('panesmenu').hidden = small;
    $('menubutton').hidden = !small;

    moveTo('files', small ? 'menufiles' : null);
    moveTo('site', small ? 'menusite' : null);

    for (const [id, into] of FOLDED_AWAY)
        moveTo(id, folded ? into : null);

    if (!small && $('menu').open)
        $('menu').close();
}

/* The instrument the panel shows, on the folded button that opens it. */
function showInstrumentName ()
{
    const button = $('framefold-side');

    if (button === null)
        return;

    const channel = synth === null ? -1 : controlChannel();
    const here = placed.get(channel);
    const file = here?.patch || here?.dsp;
    const inst = piece?.instruments.find((i) => i.channel === channel);
    /* A sequence's are named for their tracks: what is on one is what
       the track's menu says. */
    const own = mode() !== 'seq' ? inst?.name
        : dspGroups.flatMap((g) => g.entries)
              .find((e) => e.file === placed.get(channel)?.dsp)?.name;
    const name = channel < 0 ? undefined
        : playsPatch() ? $('patch').selectedOptions[0]?.textContent
        : (mode() === 'seq' ? own : holding[channel] || own) ||
          file?.split('/').pop().replace(/\.(dsp|patch)$/, '');

    button.textContent = name || 'Instrument';
    button.setAttribute('aria-label', name ? `Instrument: ${name}`
                                           : 'Instrument');
    colorBy(button, channel);
}

/* The layouts the solo page's tiler kept, which nothing reads. */
function dropTiledLayouts ()
{
    try
    {
        for (const key of Object.keys(localStorage))
            if (/^(thinksynth:)?panes:(solo|touch)/.test(key))
                localStorage.removeItem(key);
    }
    catch
    {
        /* No storage, so none kept. */
    }
}

/* The wide header's View menu and its reset. */
function showPanesMenu ()
{
    const menu = $('panesmenu');
    const box = menu.querySelector('.panesmenubox');

    /* The header's lines can leave the button too near the window's edge
       for a box hung from its left. */
    menu.addEventListener('toggle', () =>
    {
        box.style.left = '';

        const over = box.getBoundingClientRect().right -
                     document.documentElement.clientWidth;

        if (menu.open && over > 0)
            box.style.left = `${-Math.ceil(over) - 8}px`;
    });
    const close = () =>
    {
        menu.open = false;
        menu.querySelector('summary').focus();
    };

    menu.addEventListener('keydown', (e) =>
    {
        if (e.key === 'Escape' && menu.open)
        {
            e.stopPropagation();
            close();
        }
    });
    document.addEventListener('pointerdown', (e) =>
    {
        if (!menu.contains(e.target))
            menu.open = false;
    });

    $('closedpanes').addEventListener('click', (e) =>
    {
        if (e.target instanceof Element && e.target.closest('button'))
            menu.open = false;
    });
    $('panesreset').addEventListener('click', () =>
    {
        panes.reset();
        close();
    });
}

/* The folded header's menu, from its ☰: what to show, the reset, and what
 * the header has no row for (shapeChrome). The ☰ carries a dot while
 * Install or Update is on offer, since a new version behind a menu is one
 * nobody takes.
 */
function showMenu ()
{
    const menu = $('menu');
    const button = $('menubutton');

    const open = (on) =>
    {
        if (on && !menu.open)
            menu.showModal();
        else if (!on && menu.open)
            menu.close();
    };

    button.addEventListener('click', () => open(true));
    $('menuclose').addEventListener('click', () => open(false));

    /* Something brought up, or a button pressed, is somebody done with the
       menu: it closes, and they see what they did. */
    for (const id of ['menupanes', 'menuplay', 'files'])
    {
        $(id).addEventListener('click', (e) =>
        {
            if (e.target instanceof Element &&
                e.target.closest('button, input[type="checkbox"]'))
                open(false);
        });
    }

    for (const id of ['patch', 'piece'])
        $(id).addEventListener('change', () => open(false));

    $('menureset').addEventListener('click', () =>
    {
        panes.reset();
        open(false);
    });

    /* A tap on the backdrop, which is the dialog's own box outside the
       sheet's. */
    menu.addEventListener('click', (e) =>
    {
        const r = menu.getBoundingClientRect();

        if (e.target === menu &&
            (e.clientX > r.right || e.clientX < r.left ||
             e.clientY > r.bottom || e.clientY < r.top))
            open(false);
    });

    const dot = () =>
        button.classList.toggle('offer',
                                !$('install').hidden || !$('update').hidden);

    new MutationObserver(dot).observe($('site'),
        { attributes: true, attributeFilter: ['hidden'], subtree: true });
    dot();
}

/* The layout. Made at the end of init(), because what it adopts has to be
   in the document and the folds the page opens by hand have to be set. */
let panes = null;

/* Where patch mode puts its one .dsp. thinkweb.cpp's tw_piece_load says
   why a piece takes this channel first, and why the two are modes. */
const PATCH_CHANNEL = 0;

let ctx = null;
let synth = null;

/* MIDI out's button, delay and pickers (midioutui.js). */
let midiOutUI = null;
let mic = null;                  /* what openMic returned, or null */
let midiIn = null;               /* the MIDI in button (midi.js)    */
let midiMap = null;              /* its knobs' mappings (midimap.js) */

/* Where MIDI in's notes go: the key channel unless a layer is set, and
   nothing sets one yet but a harness. */
const midiRoutes = new MidiRoutes();

/* `channel note' -> how many routed MIDI keys hold that note there; and
   the channels a routed pedal holds down. */
const routed = new Map();

/* A harness's: while set, a load waits here between the piece going in
   and its aiming. */
let aimHold = null;
const routedPedal = new Set();

/* `channel note' -> how many holds a note has on an engine channel in
   piece mode, the page's keys and routed MIDI keys alike: one voice, on
   with the first and off with the last. */
const engineHolds = new Map();
let cameraIn = null;             /* the camera button (camera.js)   */
let hidIn = null;                /* the controller button (hid.js)  */
let phoneIn = null;              /* the phone button (phonepane.js) */
let video = null;                /* the picture (videoview.js)      */
let micPeak = 0;                 /* the loudest capture frame the worklet saw */
let micDropped = 0;
let keyboard = null;
let keys = null;                 /* the computer keyboard as a musical one */
let keyfocus = null;             /* and who has it, the page or the keys  */

/* note -> { count, midi, camera, hid, velocity, piece, channel }: how many
   fingers are on it, how many of those are a device's, and the route it
   went out by, which is the route its release has to take. */
const sounding = new Map();

/* The channel a MIDI sustain pedal is down on, or null. */
let pedalChannel = null;

/* The piece, as it stands: what the worklet said when it loaded, and the
   roll the mirror draws of it -- the past it has played and the future it
   has already decided (rollview.js). */
let piece = null;
let roll = null;

/* The last tape message, kept for its clock: where transport zero is, how
   fast the clock is turned and where the output has got to. For
   window.solo, at the bottom. */
let lastTape = null;

/* What Play or Stop last asked for, until a tape says it: the next press is
   the other one, however soon it comes. Given up on after a while, for a
   start that was refused. */
let pressed = null;
const ASKED_FOR_MS = 1000;

const isPlaying = () => pressed?.running ?? lastTape?.running === true;

function setPlaying (running)
{
    playedLoading ||= running && loading > 0;
    pressed = { running, at: performance.now() };
    synth.transport(running ? 'start' : 'stop');
    showPlaying();
}

function showPlaying ()
{
    $('play').textContent = isPlaying() ? 'Stop' : 'Play';
    $('play').classList.toggle('lead', !isPlaying());
}

/* The button, and where the transport is: "chorus 5.2", counted from the top
   of the piece as Next bar counts. */
function showTransport (m)
{
    if (pressed !== null && (pressed.running === m.running ||
                             performance.now() - pressed.at > ASKED_FOR_MS))
        pressed = null;

    showPlaying();

    const name = (i) => sessionGrid?.columns[i]?.name;
    const beat = Math.max(0, Math.floor(m.beat + 1e-6));
    const next = m.sectionCued >= 0 ? name(m.sectionCued) : undefined;

    const [section, bar, then] = $('position').children;

    section.textContent = name(m.section) ? `${name(m.section)} ` : '';
    bar.textContent =
        `${Math.floor(beat / m.meter) + 1}.${Math.floor(beat % m.meter) + 1}`;
    then.textContent = next === undefined ? '' : ` then ${next}`;
}

/* And the notes off that tape, for window.solo as well.
 *
 * Kept here rather than asked of the roll, which is the shape this was in
 * when the page drew its own roll by hand and held the notes to do it.
 * The roll is the mirror's now (rollview.js) and keeps nothing on this
 * side -- and it is made only when somebody opens the pane, so a harness
 * reading it was reading a pane's state for an answer about the piece.
 * The tape is where the notes were coming from either way.
 *
 * Emptied on an epoch, which is what a rewind or a load bumps: notes
 * stamped in the old run's seconds are a different piece's, and a beat
 * measured across the two is neither's. */
let tapeNotes = [];
let tapeEpoch = 0;

/* How much of it to keep. The window the hand-drawn roll showed, for no
   better reason than that nothing has since asked for more: this is a
   harness's window on the recent past, not a history. */
const TAPE_NOTE_SECONDS = 30;

/* The composer view: the piece's own picture, drawn by the mirror -- a
   second scheduler in a worker, fed the messages the worklet is fed, with
   real composer instances in it. The page's half of it is an element and
   a pointer; everything else is the same C++ the desktop draws with. */
let composer = null;

/* The same piece as tracks: the pane somebody clicks patterns into. */
let seq = null;

/* The instrument as a graph: the desktop's node editor over whichever
   .dsp this page is playing. Made with the synth, since it is another
   instance of the module. */
let nodes = null;

/* The worklet's tape against the mirror's. Two instances of one module on
   one stream of messages have to compose one piece, and this is that claim
   checked continuously while somebody plays -- for nothing, since both
   tapes are already being posted. */
const diff = new TapeDiff();

/* The channels somebody has aimed by hand in this session, as channel ->
   the .patch or .dsp they chose. A piece that loads afterwards keeps
   their aiming and fills only the rest from the defaults, which is what
   makes the aiming a choice rather than a thing to redo after every
   Load. The engine's numbering, as everything held here is. */
const aimed = new Map();

/* The piece a link brought, until the visitor leaves it: its mode, text,
   seed and the shipped piece it was made from, the aiming that is not in `aimed' just now -- the link's or
   the visitor's own -- and what it named that the site has not. */
let linked = null;

/* While a link changes the mode, unless another piece is chosen: what that
   mode had in the box is loaded on the way, and is nobody's session. */
let linkOpening = false;

/* Counts the pieces chosen here, for a link that waited to see that one
   was. */
let piecesChosen = 0;

/* The link's aiming into `aimed' and the visitor's out, or back. */
function linkVoices ()
{
    const was = new Map(aimed);

    aimed.clear();

    for (const [c, name] of linked.voices)
        aimed.set(c, name);

    linked.voices = was;
}

/* Another piece in the box: a piece from a link is left. A sequence from
   one stays in its own mode's text. */
function leaveLink ()
{
    piecesChosen++;
    linkOpening = false;

    if (linked?.mode !== 'piece')
        return;

    if (textMode === 'piece')
        linkVoices();

    linked = null;
}

/* What is on each channel now, as patch.js reported putting it there:
   channel -> { patch, dsp, title }, or the piece's own instrument by
   name. Only to draw the row; nothing is decided from it, because
   deciding from what the page did before is the bug. */
let placed = new Map();

/* What the engine has on each channel, by graph name, "" for nothing
   (tw_loaded): the answer `placed' cannot give, since a mode switch
   leaves the last mode's instruments where they were. Read again after
   every load; empty until the first. */
let loaded = [];

/* And which of the piece's instruments each channel holds now, which a
   swap changes while it plays (tw_holding). */
let holding = [];

/* The modes somebody chose the key channel in this session, which a
   piece's load then leaves alone. */
const keysChosen = new Set();

async function readLoaded ()
{
    if (synth !== null)
        ({ names: loaded, holding } = await synth.loaded());
}

/* Whether keys on `channel' reach nothing. While a piece plays, a key
   is played by a chain that takes `input midi' on its channel and by
   nothing else (CMD_MIDI_ON), whatever instrument is on it. */
function silentOn (channel)
{
    return composing() && piece !== null &&
           !(piece.listens ?? []).includes(channel);
}

/* A piece loaded under a key channel nobody chose in this mode, and that
   it does not listen on, moves the keys to where it does. */
function keysWhereTheySound ()
{
    const to = piece?.listens?.[0];

    if (keysChosen.has(keysMode) || to === undefined ||
        !silentOn(keyChannel()))
        return;

    pickChannel(to);
}

function log (text)
{
    $('log').textContent += text + '\n';
    $('log').scrollTop = $('log').scrollHeight;
}

/* The box the status line means by "see below", brought to where it can
 * be seen.
 *
 * Two answers, because there are two layouts and each is quiet about the
 * other. In the document the box is a fold and opening it is the whole
 * of it. Framed, the fold is open already and held that way, and what
 * is in front of the box instead is another view. A
 * page that says see below and shows nothing is worse than one that
 * says nothing.
 *
 * Without the focus, which is the difference between raising a pane for
 * somebody and raising one at them: a .dsp that did not parse is read by
 * whoever was editing it, and taking the cursor out of the text box to
 * point at the reason costs them their place in it.
 */
function seeBelow ()
{
    $('detail').open = true;
    panes?.present('detail', { focus: false });
}

function ms (seconds)
{
    return seconds === undefined ? 'not reported'
                                 : `${(seconds * 1000).toFixed(1)} ms`;
}

/* The status line. `alert' is for what somebody must see -- a file that
   did not parse, a synth that did not load -- and is the only kind a phone
   shows: there the line is a row of the little height there is, and
   "Loaded ladder.dsp. Play." is what the screen already says. */
function status (text, alert = false)
{
    /* What changed a borrowed sequence has something to say as well. */
    if (!alert && borrowedAt !== null &&
        performance.now() - borrowedAt < BORROWED_MS)
        return;

    $('status').textContent = text;
    $('status').toggleAttribute('data-alert', alert);
}

/* "Press Play." taken off the status line once it is playing. */
function playing ()
{
    const line = $('status');
    const said = line.textContent.replace(/ Press Play\.$/, '');

    if (said !== line.textContent)
        line.textContent = said;
}

/* What a finger does to a control, in what the page says. */
const TAP = matchMedia('(pointer: coarse)').matches ? 'Tap' : 'Click';

function mode ()
{
    return $('mode').value;
}

/* A patch on its own channel, growing or not: everything patch mode does,
   a growing patch does too. */
function playsPatch ()
{
    return mode() === 'patch' || mode() === 'grow';
}

/* The piece menu's piece, as its picture or as its players: the two share
   the piece and its text. */
function playsPiece ()
{
    return mode() === 'piece' || mode() === 'band';
}

/* What the piece says about itself: shown when a piece is what is
   playing and it says anything at all.
 *
 * It used to sit inside the piece section and go away with it. Out in
 * the strip it has to be told, and it is worth telling: an empty
 * paragraph across the top of the frame is a line charged to everything
 * under it for nothing. */
function showAbout ()
{
    $('about').hidden = !composing() || $('about').textContent === '';
}

/* Counted on every pick, mode change and piece replaced: what a canvas
   press answered later is checked against. */
let pickSerial = 0;

function keyChannel ()
{
    return Number($('keychan').value);
}

/* The current channel: what the keys play and Patch params shows. The
 * one place it is set, so the two selectors, the tracks and the panel
 * cannot disagree. `chosen' when a person picked it, which a piece's load
 * then leaves where it is. A patch, played or growing, is on channel 1
 * and stays there.
 *
 * The panel's redraws are one chain, which settled() waits for, so two
 * picks in a row draw in the order they were made. */
function pickChannel (c, { chosen = false, canvas = false } = {})
{
    /* A canvas answer counts no picks: two presses before the first is
       answered both stand, the later one last. */
    if (!canvas)
        pickSerial++;

    if (playsPatch())
        return;

    if (chosen)
        keysChosen.add(keysMode);

    /* Against what the panel shows, not the selectors: a mode's restore
       moves the keys' selector without drawing the panel. A person's pick
       of it still brings its graph back. */
    if (c === keyChannel() && params?.channel === c && paramsWanted === c)
    {
        if (!canvas)
            followPart();
        if (chosen)
            nodesFollow(true);

        return;
    }

    showKeyChannels(c);
    showChannels({ tracks: false });
    session.draw(sessionGrid, c);
    /* The canvas has said which part was pressed. */
    if (!canvas)
        followPart();
    nodesFollow(chosen);
    paramsWanted = c;
    paramsDrawn = paramsDrawn.catch(() => {}).then(() => showParams());
}

/* Where a controller's values go: a patch's own channel, else the keys'. */
function controlChannel ()
{
    return playsPatch() ? PATCH_CHANNEL : keyChannel();
}

/* The channel a note sounds on that a controller can bend, or null where
   none can: a piece's keys go in as its input, where no voice of theirs is
   a note to bend. */
function bendChannel (note)
{
    const held = sounding.get(note);

    return held === undefined || held.piece ? null : held.channel;
}

/* A MIDI knob, onto each control it is mapped to. */
function midiKnob (channel, controller, value, targets)
{
    const args = midiMap.control(channel, controller, value);

    for (const arg of args)
    {
        synth?.control(controlChannel(), arg, value / 127);
        pollSoon();
    }

    /* Unmapped, the mod wheel and expression go on the key channel's
       chanargs of their names, as thSynth::handleMidiController puts
       them natively. */
    if (args.length === 0 && (controller === CC_MODWHEEL || controller === CC_EXPRESSION))
        keyChanarg(controller === CC_MODWHEEL ? 'ModWheel' : 'Expression', value,
                   targets);
}

/* `value', 0..127, on the chanarg `name' of each engine channel in
   `targets', where routes sent a MIDI channel's notes, or of the channel
   the keys play when it is null. */
function keyChanarg (name, value, targets)
{
    const channels = targets ?? [composing() ? keyChannel() : PATCH_CHANNEL];

    for (const channel of channels)
        if (synth !== null && channel !== null)
            synth.chanarg(channel, name, value);
}

/* Whether what is playing is composed: a sequence and a piece are the
   same scheduler on the same clock, and everything that is not about
   choosing one is about that rather than about which it is. */
function composing ()
{
    return !playsPatch();
}

/* ---- what is sounding ---- */

/* Every way of pressing a note comes here. A second press of a note
   already down is counted and nothing else: one note, however many things
   are holding it. `from' names a device holding it -- 'midi', 'camera',
   'hid' or 'phone' -- whose presses are counted apart as well
   (releaseKeys). */

function press (note, velocity = VELOCITY, from = null)
{
    if (synth === null)
        return;

    const already = sounding.get(note);

    if (already !== undefined)
    {
        already.count++;

        if (from !== null)
            already[from]++;

        return;
    }

    /* Into the piece where it listens on the channel; anywhere else the
       keys play the channel's instrument, so they are never silent where
       something is. */
    const channel = playsPatch() ? PATCH_CHANNEL : keyChannel();
    const piecing = composing() && !silentOn(channel);

    sounding.set(note, { count: 1, midi: from === 'midi' ? 1 : 0,
                         camera: from === 'camera' ? 1 : 0,
                         hid: from === 'hid' ? 1 : 0,
                         phone: from === 'phone' ? 1 : 0, velocity,
                         piece: piecing, channel,
                         unheard: ctx.state !== 'running' && !hushed });

    if (piecing)
        holdOn(channel, note, velocity);
    else
        synth.noteOn(note, velocity, -1, channel);

    keyboard?.hold(note, true);
}

/* And every way of letting go. The route is the one the press took, not
   the one the page is in now: a mode or a channel changed under a held
   note must not leave it sounding for ever. */
function release (note, from = null)
{
    const held = sounding.get(note);

    if (held === undefined)
        return;

    /* A device's note off for a note releaseAll already let go of. */
    if (from !== null)
    {
        if (held[from] === 0)
            return;

        held[from]--;
    }

    if (--held.count > 0)
        return;

    sounding.delete(note);

    const off = () =>
    {
        if (held.piece)
            holdOff(held.channel, note);
        else
            synth?.noteOff(note, -1, held.channel);
    };

    /* A page's first press turns the sound on, a finger's only as it lifts:
       the note is let go once there has been time to hear it. */
    if (!held.unheard)
        off();
    else if (ctx.state === 'running')
        setTimeout(off, soundFrom + FIRST_MS - performance.now());
    else
        ctx.addEventListener('statechange', () => setTimeout(off, FIRST_MS),
                             { once: true });

    keyboard?.hold(note, false);
}

/* A MIDI key the routes sent to engine channels of their own: played on
   each, past the key channel and the piece's listening alike. */
function holdOn (channel, note, velocity)
{
    const key = `${channel} ${note}`;
    const count = engineHolds.get(key) ?? 0;

    engineHolds.set(key, count + 1);

    if (count === 0)
        synth.midiOn(note, velocity, -1, channel);
}

function holdOff (channel, note)
{
    const key = `${channel} ${note}`;
    const count = engineHolds.get(key);

    if (count === undefined)
        return;

    if (count > 1)
        engineHolds.set(key, count - 1);
    else
    {
        engineHolds.delete(key);
        synth?.midiOff(note, -1, channel);
    }
}

function routedPress (note, velocity, targets)
{
    if (synth === null)
        return;

    for (const c of targets)
    {
        const key = `${c} ${note}`;

        routed.set(key, (routed.get(key) ?? 0) + 1);
        holdOn(c, note, velocity);
    }
}

function routedRelease (note, targets)
{
    for (const c of targets)
    {
        const key = `${c} ${note}`;
        const count = routed.get(key);

        if (count === undefined)
            continue;

        if (count > 1)
            routed.set(key, count - 1);
        else
            routed.delete(key);

        holdOff(c, note);
    }
}

function routedPedalTo (value, targets)
{
    for (const c of targets)
    {
        synth?.chanarg(c, 'SusPedal', value);

        if (value >= 64)
            routedPedal.add(c);
        else
            routedPedal.delete(c);
    }
}

/* Everything, whoever is holding it, and the pedal: a mode change is about
   to make the routes wrong. */
function releaseAll ()
{
    midiIn?.forget();

    for (const [key, count] of [...routed])
    {
        const [c, note] = key.split(' ').map(Number);

        routed.delete(key);

        for (let i = 0; i < count; i++)
            holdOff(c, note);
    }

    routedPedalTo(0, [...routedPedal]);

    cameraIn?.forget();
    hidIn?.forget();
    phoneIn?.forget();
    pedal(0);

    for (const held of sounding.values())
        held.midi = held.camera = held.hid = held.phone = 0;

    releaseKeys();
}

/* A MIDI sustain pedal, 0..127, onto SusPedal on the channel the keys play:
 * thMidiChan holds a released note while it reads 64 or more, as
 * thSynth::handleMidiController routes controller 64 natively.
 *
 * Solo page only. A chanarg command lands whenever it arrives, and a pedal
 * in a room would have to land at the same transport time on every peer.
 * The channel it went down on is the one it comes up on, whatever the page
 * has switched to since.
 */
function pedal (value)
{
    if (synth === null)
        return;

    const channel = value >= 64 ? (composing() ? keyChannel() : PATCH_CHANNEL)
                                : pedalChannel;

    if (channel === null)
        return;

    if (pedalChannel !== null && pedalChannel !== channel)
        synth.chanarg(pedalChannel, 'SusPedal', 0);

    synth.chanarg(channel, 'SusPedal', value);
    pedalChannel = value >= 64 ? channel : null;
}

/* Everything the pointer and the computer keyboard hold: a key released
   while the page was not looking never sends its keyup. A MIDI key's, the
   camera's or a controller's note off arrives wherever the focus is, so
   what they hold stays down. */
function releaseKeys ()
{
    keyboard?.releaseAll();
    keys?.forget();

    for (const [note, held] of [...sounding])
    {
        const devices = held.midi + held.camera + held.hid + held.phone;

        if (devices > 0)
            held.count = devices;
        else
        {
            held.count = 1;
            release(note);
        }
    }
}

/* ---- the keyboard, on screen and off ---- */

/* What the octave keys and the two buttons do: let go of everything, move
   the keys under the hands, and say where they are now and what they will
   cost. */
function shifted (lowest)
{
    releaseKeys();
    keyboard?.setLowest(lowest);
    showRange($('range'), keyboard);
    showLatency();
}

/* ---- the live input ---- */

/* What a live graph hears late at the window in use. gthSynthSource's header
   has the arithmetic. */
function captureLatency ()
{
    if (ctx === null || synth === null)
        return 0;

    /* One window from the source running a window ahead, and a second where
       the quantum is smaller than the window, because then the accumulation
       is never ready in time. */
    const windows = synth.windowlen > 128 ? 2 : 1;

    return windows * synth.windowlen / ctx.sampleRate;
}

/* The level, as a bar and a number, for the one job it has: a microphone with
 * no automatic gain control arrives at whatever the room gives it, so the
 * vocoder's Mic gain has to be set by hand and this is what to set it by. Talk
 * and watch it move.
 *
 * dBFS rather than the raw float, because the useful range is the quiet end --
 * 0.03 and 0.15 are both "speech" and are 14 dB apart, and as decimals they
 * look like the same small number. */
function showMicLevel ()
{
    if (mic === null)
        return;

    /* A floor rather than -Infinity on silence, and it is the floor the bar is
       drawn against too. */
    const db = micPeak > 0.0001 ? 20 * Math.log10(micPeak) : -80;
    const filled = Math.max(0, Math.min(10, Math.round((db + 60) / 6)));

    $('miclevel').textContent =
        `${'#'.repeat(filled)}${'.'.repeat(10 - filled)} ` +
        `${db <= -80 ? '--' : db.toFixed(0)} dB` +
        (micDropped > 0 ? `  ${micDropped} dropped` : '');
}

async function toggleMic ()
{
    if (synth === null)
        return;

    if (mic !== null)
    {
        mic.close();
        mic = null;
        micPeak = 0;
        $('mic').textContent = 'Live in';
        $('micstatus').textContent = '';
        $('miclevel').textContent = '';
        showLatency();
        showLiveIn();
        return;
    }

    $('mic').disabled = true;
    $('micstatus').textContent = 'asking...';

    try
    {
        mic = await openMic(ctx, synth.node);
    }
    catch (e)
    {
        $('micstatus').textContent = e.message;
        $('mic').disabled = false;
        return;
    }

    $('mic').textContent = 'Live in: on';
    $('mic').disabled = false;

    /* The device, what it costs, and anything the browser would not switch
       off -- which is worth saying out loud, because a vocoder through an
       automatic gain control sounds broken rather than absent. */
    const warnings = mic.warnings();

    $('micstatus').textContent =
        `${mic.label}, ${ms(captureLatency())} late` +
        (warnings.length > 0 ? `; ${warnings.join('; ')}` : '');

    showLatency();
}

/* ---- whether anything is listening ----
 *
 * Live in is for a graph that reads the live input, and one that does
 * names it `ionode->live0' (docs/DSP_FORMAT.md). Only fx/vocoder-mic.dsp
 * does today, so everywhere but Voice it would be a control that did
 * nothing, on the strip a phone has least room in.
 *
 * So it is offered when what is in play listens: the patch box's text
 * in patch mode, and in the other two the graphs on the piece's channels
 * -- the ones it names, instrument and effect alike, and the ones the page
 * aimed. It stays while the input is on, so it can be switched off.
 */
const LIVE = /\bionode->live\d/;

/* The text of every graph in play: the patch box's in patch mode, and in
   the other two the ones the page aimed and the ones the piece names. */
async function textsInPlay ()
{
    if (playsPatch())
        return [$('dsp').value];

    const names = new Set();

    for (const p of placed.values())
        if (p?.dsp)
            names.add(p.dsp);

    /* The piece's own names, as doc.js reads them for the room: the
       `dsp' of an instrument block and each `effect' in one. */
    if (playsPiece())
        for (const m of $('gen').value.matchAll(
                 /\b(?:dsp|effect)\s+"([^"]+)"/g))
            names.add(m[1]);

    return Promise.all([...names].map(
        (n) => dspTexts[n] ?? patch.graphText(n).catch(() => '')));
}

async function listens ()
{
    return (await textsInPlay()).some((t) => LIVE.test(t));
}

/* Asked after anything that changes what is in play; only the latest
   answer is drawn. */
let liveAsked = 0;

async function showLiveIn ()
{
    const asked = ++liveAsked;
    const on = mic !== null || await listens().catch(() => false);

    if (asked !== liveAsked)
        return;

    $('livein').hidden = !on;

    showPackNeed();
}

/* ---- sample packs ----
 *
 * Recorded instruments the site offers and the page keeps once asked
 * (packs.js). A sampled instrument with its pack missing plays silence,
 * so whatever is in play is checked whenever it changes, and a missing
 * pack is offered right there rather than in a pane somebody has to know
 * to open. The pane lists them all, to download ahead of time or remove.
 */
let packsOffered = [];
let packsHave = new Map();
let packsAsked = 0;

const packTitle = (id) => packsOffered.find((p) => p.id === id)?.title ?? id;

/* Downloaded, and the version the site offers now. */
const packCurrent = (p) => packsHave.has(p.id) &&
                           packsHave.get(p.id).version === p.version;
const megabytes = (bytes) => `${(bytes / 1e6).toFixed(1)} MB`;

async function showPackNeed ()
{
    const asked = ++packsAsked;
    const texts = packsOffered.length > 0
        ? await textsInPlay().catch(() => []) : [];
    const missing = [...packs.needed(texts, packsOffered)]
        .filter((id) => !packCurrent(packsOffered.find((p) => p.id === id)));

    if (asked !== packsAsked)
        return;

    $('packneed').hidden = missing.length === 0;
    $('packneed').dataset.packs = missing.join(' ');
    $('packneedtext').textContent = missing.length === 0 ? '' :
        'Needs ' + missing.map((id) => {
            const p = packsOffered.find((q) => q.id === id);

            return `${p.title} (${megabytes(p.bytes)})`;
        }).join(', ');
}

async function getPacks (ids)
{
    $('packget').disabled = true;

    for (const id of ids)
    {
        const title = packTitle(id);

        try
        {
            const m = await packs.download(id, (done, total) =>
                status(`Downloading ${title}: ` +
                       `${Math.round(100 * done / total)}%`));

            packsHave.set(id, m);

            /* Into the synth there is now, which may have started while
               this was downloading. */
            if (synth !== null)
                await packs.load(m, synth);

            status(`${title} downloaded.`);
        }
        catch (e)
        {
            status(`Could not download ${title}: ${e.message}`, true);
            break;
        }
    }

    $('packget').disabled = false;
    drawPacks();
    showPackNeed();
}

function drawPacks ()
{
    const list = $('packlist');

    list.replaceChildren();
    $('packsnone').hidden = packsOffered.length > 0;

    for (const p of packsOffered)
    {
        const row = document.createElement('li');
        const have = packCurrent(p);
        const button = document.createElement('button');

        row.append(`${p.title}, ${megabytes(p.bytes)} · ${p.credit} `);
        button.textContent = have ? 'Remove'
            : packsHave.has(p.id) ? 'Update' : 'Download';
        button.setAttribute('aria-label', `${button.textContent} ${p.title}`);
        button.dataset.pack = p.id;
        button.addEventListener('click', async () =>
        {
            button.disabled = true;

            if (have)
            {
                await packs.remove(p.id);
                packsHave.delete(p.id);
                status(`${p.title} removed.`);
                drawPacks();
                showPackNeed();
            }
            else
            {
                await getPacks([p.id]);
            }
        });

        row.append(button);
        list.append(row);
    }
}

/* ---- what the browser admits to ---- */

function showLatency ()
{
    if (synth === null)
        return;

    const rate = ctx.sampleRate;

    $('latency').textContent =
        `sample rate      ${rate} Hz\n` +
        `base latency     ${ms(ctx.baseLatency)}\n` +
        `output latency   ${ms(ctx.outputLatency)}\n` +
        `synth window     ${synth.windowlen} frames, ` +
        `${ms(synth.windowlen / rate)}\n` +
        `worklet quantum  128 frames, ${ms(128 / rate)}\n` +
        `live in          ${mic === null ? 'off'
                                        : `${ms(captureLatency())} late`}\n` +
        `octave           Z = ${noteName(keys.lowest)}\n` +
        `tape v mirror    ${diff.summary()}`;
}

/* ---- the patch ---- */

/* The .dsp patch mode last put on its channel: where a list begins, as the
   box may hold an edit nobody has loaded. */
let onChannel = null;

/* `keep': the text box's graph again -- Load, an edit on the canvas, a
   grown graph -- whose tuning is the channel's and goes on. A patch chosen
   from the menu, or patch mode entered, starts in 12-TET. */
async function loadPatch (keep = false)
{
    if (synth === null)
        return;

    /* As it is now: typing while an earlier load finishes is not loaded. */
    const text = $('dsp').value;
    const logged = $('log').textContent.length;
    const ok = await quietly(() => synth.load(text, PATCH_CHANNEL, keep));

    /* Patch mode has taken PATCH_CHANNEL, whatever was aimed there. So the
       aiming for it is forgotten rather than left to be shown as still
       true: a row that said PhatRip over a channel holding the text box's
       .dsp would be the page reporting what it did two modes ago, which is
       the thing this whole file is against.
     *
       Only when the load worked. tw_load leaves the channel alone when the
       parse fails (thSynth::loadTree returns before the swap), so what was
       aimed there is still there. */
    if (ok)
    {
        aimed.delete(PATCH_CHANNEL);
        placed.delete(PATCH_CHANNEL);

        /* A load disarms every tap on the channel, and the graph asked for
           its taps before this one was sent. */
        nodes?.rearm();
    }

    /* The parser's first complaint, which it made before the answer. */
    const why = /line \d+, col \d+: .*/.exec(
        $('log').textContent.slice(logged))?.[0];

    status(ok ? `Loaded ${$('patch').value}. Play.`
              : `That .dsp did not parse${why ? `: ${why}` : '; see below.'}`,
           !ok);

    /* A list, if there is one, records what the channel was given. */
    if (ok)
    {
        onChannel = text;
        grow.loaded(text);
    }

    showLiveIn();

    if (!ok)
        seeBelow();

    await showParams();
}

/* The same fetch before the same kind of load, so the same `picking' --
   see pickPiece. */
async function pickPatch ()
{
    const run = (async () =>
    {
        $('dsp').value =
            await (await fetch(`dsp/${$('patch').value}`)).text();

        grow.reset($('dsp').value);
        showNodes();

        /* Before the synth too: a pack can be downloaded ahead of playing. */
        showPackNeed();

        await loadPatch();
    })();

    picking = run.catch(() => {});

    await run;
}

/* A patch, growing (growui.js). The row chosen is the patch source's
   text, loaded as the box's Load edits loads it. */
const grow = createGrow({
    synth: () => synth,
    name: () => $('patch').value,
    setGraph: async (text) =>
    {
        $('dsp').value = text;
        await loadPatch(true);
        nodeFileChanged($('patch').value);
    },
    hear: (text) => quietly(() => synth.load(text, PATCH_CHANNEL, true)),
    targets: () => playableDsps(),
    targetText: async (name) =>
        dspTexts[name] ?? (await fetch(`dsp/${name}`)).text(),
    status,
});

/* ---- the tempo ---- */

/* The text the box held when the piece playing now was loaded.
 *
 * A tempo change is two things -- what is heard, and what a reload comes
 * back at -- and the second writes the `tempo' statement into the
 * document. The document is a box somebody may have been typing in, so
 * the write happens only while the box still holds what was loaded.
 * Anything else and the tempo is live and the text is theirs, which is
 * the pair of answers that loses nobody's work. */
let loadedText = '';

/* ---- undo ----
 *
 * Every text the piece has been, a history per mode for the text each mode
 * keeps (holdText): what a load took, what a control wrote into it. A run
 * of param edits close together -- a slider dragged, a pad moved -- is one
 * step rather than a step per position it passed through.
 */
const histories = { seq: new TextHistory(), piece: new TextHistory() };
let undoing = false;

function history ()
{
    return histories[textMode] ?? null;
}

/* What the piece is now, and the one before it unless this continues the
   edit that made that one: the same `join', a second or less later. */
function setLoaded (text, join = null, amend = false)
{
    loadedText = text;
    showShare();

    const h = history();

    /* Kept once it is somebody's: edited, or opened or made here. A
       shipped piece only listened to, or one from a link, is not, or it
       would put the last session's piece out of reach before it could be
       chosen. The same text loaded again is no edit. */
    if (h !== null && !linkOpening && (h.text === null
            ? textMode === 'piece' && $('piece').value.startsWith('#') &&
              text !== linked?.text
            : undoing || text !== h.text))
    {
        if (textMode === 'seq' && borrowed)
            sayBorrowed();
        else
            keepSession(textMode, text);
    }

    if (h === null || undoing)
        return;

    if (amend)
        h.amend(text);
    else
        h.record(text, '', join);

    showUndo();
}

/* Counts the texts opened in each mode, whose knobs reset to what each was
   opened with. */
const opened = { seq: 0, piece: 0 };

/* Another document: nothing before it to go back to. */
function forgetHistory ()
{
    const h = history();

    opened[textMode]++;
    h?.clear();
    switching = patternStep = null;

    /* And the session grid's remembered levels. */
    synth?.sessionForget();

    /* And the graph's, for the instruments of the piece that went. */
    for (const [key, graph] of nodeHistories)
        if (key.startsWith('piece:'))
            graph.clear();

    showUndo();
}

function showUndo ()
{
    const h = history();

    $('undo').disabled = synth === null || !h?.canUndo;
    $('redo').disabled = synth === null || !h?.canRedo;
}

async function undo (back)
{
    const h = history();

    if (h === null || playsPatch() || undoing || loading > 0 ||
        !(back ? h.canUndo : h.canRedo))
        return;

    /* What was typed and never loaded is in no list, and would be lost. */
    if ($('gen').value !== loadedText)
    {
        status('The text has changes that are not loaded; load them ' +
               'before undoing.', true);
        return;
    }

    const { text } = back ? h.undo() : h.redo();

    undoing = true;

    try
    {
        if (!(await applyText(text)))
        {
            if (back)
                h.redo();
            else
                h.undo();
        }
    }
    finally
    {
        undoing = false;
        showUndo();
    }
}

/* ---- a text, made the piece ----
 *
 * While it plays, as an edit at the next window: what did not change goes
 * on playing where it is (thcGenDiff), so moving a stage or going back a
 * step is not a restart from the top. Stopped, as a load, but for a track's
 * instrument.
 */
let editTie = 0;
const editsWaiting = new Map();      /* tie -> { text, was, resolve } */
let editing = Promise.resolve(true); /* the latest, for settled() */
let following = Promise.resolve();   /* what an answered one set going */

/* Every edit still waiting, given up: a load replaces the piece it was
   for, and the module drops what it had queued with it (tw_piece_load). */
function dropEdits ()
{
    for (const e of editsWaiting.values())
        e.resolve(false);

    editsWaiting.clear();
}

/* Resolves to whether the text went in. `live' makes it an edit stopped as
   well, which leaves what it does not change as it was set. */
async function applyText (text, live = false)
{
    $('gen').value = text;

    if ((lastTape?.running !== true && !live) || piece === null ||
        loading > 0)
    {
        const was = loadedText;

        await loadPiece();

        /* A text made here that does not load is not left as the piece. */
        if (piece === null && was !== text)
        {
            $('gen').value = was;
            await loadPiece();
            status('That change did not load, so the piece is as it was; ' +
                   'see below.', true);
            return false;
        }

        return piece !== null;
    }

    const tie = ++editTie;
    const was = loadedText;

    /* The piece's from now, so that a control writing into it meanwhile
       writes into this text; put back if the edit is refused. */
    loadedText = text;
    editing = new Promise((resolve) =>
        editsWaiting.set(tie, { text, was, resolve }));
    synth.edit(-1, text, {}, tie);
    markPlayed();

    return editing;
}

/* An edit has gone in, or been refused: the piece is what it now says.
   Not while a load is replacing it -- this would be about the old one. */
async function edited (m)
{
    if (loading > 0)
        return;

    for (const { tie, went } of m.results ?? [])
    {
        const e = editsWaiting.get(tie);

        if (e === undefined)
            continue;

        editsWaiting.delete(tie);

        if (went)
            setLoaded(e.text);
        else
        {
            loadedText = e.was;

            if ($('gen').value === e.text)
                $('gen').value = e.was;

            status('That edit did not go in; the piece is as it was.', true);
        }

        e.resolve(went);
    }

    if (m.errors.length > 0)
    {
        m.errors.forEach(log);
        seeBelow();
    }

    const were = piece;

    piece = m;
    piece.text = loadedText;
    panes.refresh?.();
    pickSerial++;
    ownVoices(m);
    followRoutes();

    /* A sink the edit added may name a channel nothing is on yet. In a
       sequence, only what changed: its other tracks go on sounding. */
    const chosen = aimedFor(m);
    const had = placedNames();
    const aiming = await aimPiece(m, had, (c) =>
        mode() === 'seq' && had.has(c) && had.get(c) === chosen.get(c) &&
        voiceBlock(were, c) === voiceBlock(m, c));

    placed = aiming.placed;
    aiming.failed.forEach(log);
    await followPiece();
}

/* ---- the file ---- */

function savePiece ()
{
    const name = (piece?.name || (mode() === 'seq' ? 'sequence' : 'piece'))
        .toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-|-$/g, '');
    const a = document.createElement('a');

    a.href = URL.createObjectURL(new Blob([$('gen').value],
                                          { type: 'text/plain' }));
    a.download = `${name || 'piece'}.gen`;
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 10000);
}

/* A .gen from disk, as a piece: the piece menu says which file it was
   until another is chosen. A choice in flight, as pickPiece's is. */
function openPiece ()
{
    const file = $('openfile').files[0];

    $('openfile').value = '';

    if (file !== undefined)
        picking = openFile(file).catch(() => {});
}

async function openFile (file)
{
    const text = await file.text();

    /* Bytes that are no text, or a text with nothing in it to play. */
    if (/[\0\ufffd]/.test(text) || !/\bchain\s+\w+\s*\{/.test(text))
    {
        status(`${file.name} is not a piece, so it was not opened.`, true);
        return;
    }

    await (text.includes(SEQ_MARK) ? putSequence(text)
                                   : openText(file.name, text));
}

/* A text as the piece, named `label' in the piece menu until another is
   chosen: a file opened, a band started, the last session's piece. */
async function openText (label, text, menuValue = '#opened')
{
    if (!playsPiece())
    {
        $('mode').value = 'piece';
        await pickMode();
    }

    let mine = $('piece').querySelector(`option[value="${menuValue}"]`);

    if (mine === null)
    {
        mine = new Option('', menuValue);
        $('piece').prepend(mine);
    }

    if (text !== linked?.text)
        leaveLink();

    mine.textContent = label;
    $('piece').value = menuValue;
    band.forget();
    forgetHistory();
    $('gen').value = text;
    await loadPiece();
    fromTheTop();
}

/* Another piece, chosen or opened, is played from its top. A load is
   made over the transport where it stood, which is right for an edit to
   the piece playing and not for a different one; and it drops what was
   asked before it, so the rewind comes after. A Play pressed while it
   loaded is made again after the rewind, which would stop it. */
let playedLoading = false;

function fromTheTop ()
{
    if (synth === null)
        return;

    synth.transport('rewind');

    if (playedLoading && piece !== null)
        synth.transport('start');

    playedLoading = false;
}

/* ---- the last session ----
 *
 * The piece's text and the sequence's, kept in the browser as they change,
 * so that a reload or a closed tab does not lose them. The next time the
 * page opens the piece is offered back in the piece menu, and the sequence,
 * which has no menu, is what its mode opens on.
 */
const SESSION_KEYS = { piece: 'thinksynth:piece',
                       seq: 'thinksynth:sequence' };
const SESSION_EVERY_MS = 1000;

const sessions = new Map();     /* mode -> { name, text }, to be written */
let sessionTimer = null;

/* A sequence from a link is not kept over the visitor's own, which nothing
   else holds; they are told once it is changed. */
const BORROWED = 'Press Save to keep this sequence: your own is the one ' +
                 'that opens next time.';
const BORROWED_MS = 5000;
let borrowed = false;
let borrowedAt = null;

function sayBorrowed ()
{
    if (borrowedAt !== null)
        return;

    status(BORROWED, true);
    borrowedAt = performance.now();
}

/* Written a second after the last change rather than on each -- a pad
   dragged is a change a tenth of a second -- and when the page goes. */
function keepSession (which, text)
{
    const name = which === 'seq' ? ''
        : $('piece').value === '#saved' ? lastSession?.name ?? ''
        : $('piece').selectedOptions[0]?.textContent ?? '';

    sessions.set(which, { name, text });
    sessionTimer ??= setTimeout(writeSessions, SESSION_EVERY_MS);
}

function writeSessions ()
{
    clearTimeout(sessionTimer);
    sessionTimer = null;

    for (const [which, session] of sessions)
        try
        {
            localStorage.setItem(SESSION_KEYS[which],
                                 JSON.stringify(session));
        }
        catch
        {
            /* Too big, or no storage: rather nothing offered next time than
               an older piece offered as the last. */
            try
            {
                localStorage.removeItem(SESSION_KEYS[which]);
            }
            catch
            {
            }
        }

    sessions.clear();
}

/* What the last visit left of `which', or null. */
function readSession (which)
{
    try
    {
        const it = JSON.parse(localStorage.getItem(SESSION_KEYS[which]));

        return typeof it?.text === 'string' && it.text !== '' ? it : null;
    }
    catch
    {
        return null;
    }
}

addEventListener('pagehide', writeSessions);
addEventListener('visibilitychange', () =>
{
    if (document.visibilityState === 'hidden')
        writeSessions();
});

/* The last session's piece, read once at start: what is kept from here on
   is this session's. */
let lastSession = null;

function offerLastSession ()
{
    lastSession = readSession('piece');

    if (lastSession === null)
        return;

    const o = new Option(`Last session: ${lastSession.name || 'a piece'}`,
                         '#saved');

    $('piece').prepend(o);
}

/* ---- a link ----
 *
 * The piece in the address's fragment (share.js), which no server is sent.
 */
const LINK_HASH = '#share=';

/* The link is made ahead, so that a press is still a press when it comes
   to the clipboard and the share sheet: { url }, or { why } it cannot be,
   or null while Share is off. */
let sharing = Promise.resolve();
let shareLink = null;

function showShare ()
{
    sharing = sharing.then(makeLink);
}

/* The shipped pieces' texts, fetched once each: what a short link is
   made against and opened against. Null for one that will not fetch. */
const shippedTexts = new Map();

function shippedText (name)
{
    if (!genNames.includes(name))
        return Promise.resolve(null);

    if (!shippedTexts.has(name))
        shippedTexts.set(name, fetch(`gen/${name}`)
            .then((r) => (r.ok ? r.text() : null))
            .catch(() => null)
            .then((text) =>
            {
                if (text === null)
                    shippedTexts.delete(name);

                return text;
            }));

    return shippedTexts.get(name);
}

/* What the piece in the box was made from: the shipped piece chosen, or
   the one a link's was. */
async function shippedBase ()
{
    if (textMode !== 'piece')
        return null;

    const name = genNames.includes($('piece').value) ? $('piece').value
        : linked?.mode === 'piece' ? linked.base?.name : undefined;
    const text = name === undefined ? null : await shippedText(name);

    return text === null ? null : { name, text };
}

/* Why the piece cannot be shared as it sounds, or "". */
function unshared ()
{
    if (synth === null || piece === null || loading > 0)
        return 'Load a piece first';

    if ($('gen').value !== loadedText)
        return 'Load the changes to the text first';

    /* A .dsp a menu put on a channel is the site's file, whatever was
       edited here (patch.js, place); a .patch's graph and an instrument
       of the piece's are the edited one. */
    const edited = [...(piece.instruments ?? []), ...(piece.voices ?? []),
                    ...(piece.sinks ?? []).map((c) => placed.get(c))
                        .filter((p) => p?.patch)]
        .map(({ dsp }) => dsp)
        .find((dsp) => dspEdited(dsp) || playedEdited.has(dsp));

    return edited === undefined ? ''
        : dspEdited(edited)
            ? `${edited} was edited here, and a link cannot carry that. ` +
              'Save the piece, then reload the page to share.'
            : `${edited} still plays as it was edited. Load the piece ` +
              'again to share.';
}

async function makeLink ()
{
    const why = unshared();

    $('share').disabled = why !== '';
    $('share').title = why || 'Copy a link that opens this piece';

    let link = null;

    if (why === '')
    {
        /* A text without the mark opens as a piece, where the sequence's
           own voices have to be named. */
        const seq = textMode === 'seq';
        const marked = loadedText.includes(SEQ_MARK);
        const it = {
            mode: seq && marked ? 'seq' : 'piece',
            text: loadedText,
            voices: Object.fromEntries(
                [...(seq && !marked ? sequenceVoices() : []), ...aimed]
                    .filter(([c]) => piece.sinks.includes(c))),
            seed: piece.seeded ? undefined : piece.seed,
        };

        try
        {
            link = { url: await share.encode(
                it, `${location.origin}${location.pathname}${LINK_HASH}`,
                await shippedBase()) };
        }
        catch (e)
        {
            link = { why: e.message };
        }
    }

    if (link?.url !== shareLink?.url)
        $('sharelink').hidden = true;

    shareLink = link;
}

async function shareIt ()
{
    await sharing;

    if (shareLink?.url === undefined)
    {
        if (shareLink !== null)
            status(shareLink.why, true);

        return;
    }

    const { url } = shareLink;

    if (onPhone && navigator.share !== undefined)
    {
        try
        {
            await navigator.share({ url });
            return;
        }
        catch (e)
        {
            if (e.name === 'AbortError')
                return;
        }
    }

    try
    {
        await navigator.clipboard.writeText(url);
    }
    catch
    {
        /* Refused, or no clipboard over plain http: the link, selected,
           for whoever is there to copy it by hand. */
        $('sharelink').value = url;
        $('sharelink').hidden = false;
        $('sharelink').select();
        status('Copy the link from the box.', true);
        return;
    }

    status('Link copied.', true);
}

/* The fragment being opened. It stays in the address until the piece has
   loaded, since an update may reload the page before, and only it is
   taken out: another link may have arrived. */
let linkInAddress = null;

function dropLink ()
{
    if (location.hash === linkInAddress)
        window.history.replaceState(null, '',
                                    location.pathname + location.search);

    linkInAddress = null;
}

/* Why the link the page opened with would not open, to say again over what
   the synth's loading says. */
let linkTrouble = null;

/* The piece in `hash', or null: none, or one that will not open,
   which is said and left in the address for a reload. */
async function readLink (hash)
{
    if (!hash.startsWith(LINK_HASH))
        return null;

    try
    {
        return await share.decode(hash.slice(LINK_HASH.length), shippedText);
    }
    catch (e)
    {
        status(e.message, true);
        log(e.message);

        if (synth === null)
            linkTrouble = e.message;

        return null;
    }
}

async function openLink (it, which, hash)
{
    if (linked !== null && textMode === linked.mode)
        linkVoices();

    linked = null;
    composer?.forgetMix();

    linkOpening = true;

    try
    {
        /* Again if the mode was changed back meanwhile. */
        while (linkOpening && mode() !== which)
        {
            $('mode').value = which;
            await pickMode();
        }

        if (!linkOpening)
        {
            linkInAddress = hash;
            dropLink();
            return;
        }
    }
    finally
    {
        linkOpening = false;
    }

    holdText(which);

    const names = new Set([...playableDsps(), ...patchNames]);
    const voices = Object.entries(it.voices).map(([c, name]) => [+c, name]);

    linked = {
        mode: which, text: it.text, seed: it.seed, base: it.base ?? null,
        voices: new Map(voices.filter(([, name]) => names.has(name))),
        unknown: voices.filter(([, name]) => !names.has(name)).map(
            ([c, name]) => `channel ${c + 1}: no instrument called ` +
                           `${name} here; the default plays`),
    };
    linkVoices();
    linkInAddress = hash;

    if (which === 'piece')
        await openText('A piece from a link', it.text);
    else
    {
        borrowed ||= sessions.has('seq') || readSession('seq') !== null;
        borrowedAt = null;
        forgetHistory();
        $('gen').value = it.text;
        await loadPiece();
        fromTheTop();
    }

    if (synth === null)
        status('A piece from a link', true);
}

/* The synth's loading (start), while it runs. */
let starting = Promise.resolve();

/* Whether anything has been pressed on the page. */
let pressedOnce = false;

/* Whether quietly() is holding the sound off. */
let hushed = false;

/* When the sound last came on, by performance.now(), and how long after it
   a note pressed before it is held. */
let soundFrom = 0;
const FIRST_MS = 250;

/* A browser may hold a page's sound until somebody presses something, and
 * takes the asking only from inside the press. Which part of one counts is
 * the browser's to say -- a finger going down is not enough, and it lifting
 * is -- so every part asks. Left listening once it has worked, since a phone
 * call takes the sound away again.
 */
function wake (e)
{
    pressedOnce = true;

    if (ctx === null || ctx.state === 'running' || hushed)
        return;

    ctx.resume().catch(() => {});

    if (e.type !== 'pointerdown' && e.type !== 'touchend')
        setTimeout(() =>
        {
            if (ctx !== null && ctx.state !== 'running' && !hushed)
                status('The browser is holding the sound: press anywhere ' +
                       'on the page.', true);
        }, 1000);
}

for (const type of ['pointerdown', 'pointerup', 'touchend', 'click',
                    'keydown'])
    addEventListener(type, wake, { capture: true });

/* The link in the address: the one the page opened with, or one followed
   in it since. */
function followLink ()
{
    const { hash } = location;
    const before = picking;
    const loading = starting;
    const chosen = piecesChosen;
    const run = (async () =>
    {
        await before;

        /* The synth loads whatever is in the box, typed or not. */
        const typed = $('gen').value !== loadedText;

        await loading;

        const it = await readLink(hash);

        if (it === null)
            return;

        /* A piece chosen since the link was followed is the later wish. */
        if (piecesChosen !== chosen)
        {
            linkInAddress = hash;
            dropLink();
            return;
        }

        const which = it.mode === 'seq' && it.text.includes(SEQ_MARK)
            ? 'seq' : 'piece';

        if ((histories[which].canUndo || typed ||
             $('gen').value !== loadedText ||
             (textMode !== which && modeText[which] !== modeLoaded[which])) &&
            !confirm('Open the piece from the link? The changes you have ' +
                     'made will be lost.'))
        {
            linkInAddress = hash;
            dropLink();
            return;
        }

        await openLink(it, which, hash);
    })();

    picking = run.catch(() => {});
}

/* The control, put where the piece that is playing leaves it.
 *
 * Offered only where it means something. The tempo scales beat-valued
 * durations and nothing else, so on a piece written entirely in seconds it
 * is a control that does nothing -- which is most of the corpus, and which
 * the desktop's spinner has said for as long as it has been dimmed
 * (src/gui/Composer.cpp). The sequence this page writes is in beats
 * throughout, which is what makes it the one mode where this is the
 * control somebody reaches for first.
 */
function showTempo ()
{
    const box = $('tempo');
    const live = piece !== null && composing() && piece.beats;

    box.disabled = !live;
    $('tempolabel').title = live
        ? 'Beats per minute. This piece writes durations in beats, so ' +
          'everything moves together.'
        : piece === null
            ? 'Load a piece to set its tempo.'
            : 'This piece writes every duration in seconds, which the ' +
              'tempo does not scale. Speed, beside this, turns the clock ' +
              'itself and moves it; or write a duration as `4 beats\' to ' +
              'put a stage on the tempo.';

    /* Not while it is being typed in: a box that rewrote itself under the
       caret would make 90 unreachable on the way to 900. */
    if (piece !== null && document.activeElement !== box)
        box.value = String(Math.round(piece.tempo));

    showSpeed();
}

/* And the clock's own speed, which every piece has.
 *
 * The tempo above is the musical control and it cannot reach a piece that
 * writes `period = 0.25 s' -- which is most of the corpus. This one turns
 * the transport itself, so everything moves whatever it is written in.
 * Offered wherever there is a piece to play rather than only where the
 * tempo means something, which is the whole point of having it.
 *
 * It is not a property of the piece and there is no statement for it: a
 * tempo is something a piece *is*, a speed is something a listener is
 * doing. So nothing is written back, and it stays across a load the way
 * the channels somebody aimed do. */
function showSpeed ()
{
    const box = $('speed');
    const live = piece !== null && composing();

    box.disabled = !live;
    $('speedlabel').title = live
        ? 'How fast the clock runs, as a multiple of real time. Every ' +
          'duration moves with it, in seconds or in beats.'
        : 'Load a piece to change how fast it plays.';

    if (piece !== null && document.activeElement !== box)
        box.value = String(piece.speed);

    saySpeed();
}

/* The reading beside the slider. Two decimals, because the step is 0.05
   and a slider you cannot read a number off is one you cannot put back. */
function saySpeed ()
{
    $('speedis').textContent = `${Number($('speed').value).toFixed(2)}\u00d7`;
}

/* Somebody dragged it.
 *
 * On `input' rather than `change', unlike the tempo box: a slider's whole
 * point is that it is heard while it moves, and a drag reports every
 * position. Each one is a stamped command, which is the same traffic a
 * knob drag already makes.
 */
function setSpeed ()
{
    const box = $('speed');
    const value = Number(box.value);

    saySpeed();

    if (synth === null || piece === null || !Number.isFinite(value) ||
        value <= 0)
        return;

    synth.speed(value);
    piece.speed = value;
}

/* Somebody moved it.
 *
 * Both halves, in the order they matter: what is playing first, because
 * that is what was asked for and it is a stamped command that lands at its
 * time on every peer; then the text, which is what a reload -- a mode
 * switch, a Load, a piece chosen and gone back on -- would come back at.
 */
async function setTempo ()
{
    const box = $('tempo');

    if (synth === null || piece === null || !piece.beats)
        return;

    /* An empty box is not an instruction, and it reads as zero rather
       than as nothing: a number input hands back "" both for a box
       somebody cleared and for one they typed letters into, and Number("")
       is 0, which would clamp to 20 and set a tempo nobody asked for. */
    const typed = box.value.trim() === '' ? NaN : Number(box.value);

    if (!Number.isFinite(typed))
    {
        box.value = String(Math.round(piece.tempo));
        return;
    }

    /* Into the range rather than ignored, which is what the desktop's
       spinner does with the same number. A box left holding 500 while the
       piece goes on at 112 is a control saying something that is not so,
       and nothing else on the strip would have said which of the two was
       true. Whole beats, because that is the step the box offers. */
    const bpm = Math.round(Math.min(Number(box.max),
                                    Math.max(Number(box.min), typed)));

    box.value = String(bpm);

    synth.transportAt('tempo', -1, bpm);
    piece.tempo = bpm;

    /* The statement, written by the .gen writer the Composer edits with
       rather than by a regular expression here: one speller of this
       format, and it puts the line where that writer's rules put it in a
       piece that never had one. */
    const was = $('gen').value;
    const { text } = await synth.pieceSetTempo(bpm);

    /* The document this edit was made against, and not `loadedText'
       alone: a load begun while the answer was in flight has already
       moved loadedText on to the piece it is loading, and the text coming
       back is the piece before it. Both, so the one thing that can be
       written here is the document that was asked about. */
    if (text === '' || $('gen').value !== was || was !== loadedText)
        return;

    $('gen').value = text;
    setLoaded(text);
}

/* A stage's params, set from the popover and written into the worklet's
 * copy of the piece: into the box as well, which is what a Load, a mode
 * switch and a Save read. On the tempo's terms -- only while the box still
 * holds what was loaded, or the edit is live and the text is theirs. */
function paramsEdited ({ piece: text, edits })
{
    /* Nor during a load, when it can only be the piece before. */
    if (text === '' || $('gen').value !== loadedText || loading > 0)
        return;

    $('gen').value = text;

    if (piece !== null)
        piece.text = text;

    /* The switch a new pattern's setup was made for is one step with it. */
    const amend = patternStep !== null && history()?.text === patternStep &&
        (edits ?? []).some((e) => e.knob >= 0 && e.param === 'pattern');

    setLoaded(text, (edits ?? []).map((e) =>
        `${e.chainName}/${e.docStage}/${e.row}`).join(' '), amend);

    if (amend)
        patternStep = text;

    showSeqPattern();

    /* What the band reads a player's notes from, as they are now. */
    if (mode() === 'band')
        synth.pieceChains().then(({ chains, sections }) =>
        {
            if (piece !== null && loadedText === text)
            {
                const moved = JSON.stringify(sections) !==
                              JSON.stringify(piece.sections);

                piece.chains = chains;
                piece.sections = sections;

                /* A level in a scene: a pad's edits leave them be. */
                if (moved)
                    band.draw();
            }
        });
}

/* A stage box dropped elsewhere in its chain on the canvas: the box's text
 * spliced by the module and made the piece (applyText). Refused
 * while the box holds text that was never loaded: the canvas draws the
 * loaded piece, and its numbering need not be the box's. */
async function moveStage (chainName, from, to)
{
    if (synth === null)
        return;

    /* A load in flight has moved loadedText on to a piece the canvas
       is not drawing yet, and the drop's numbering is the old one's. */
    const was = $('gen').value;

    if (was !== loadedText || loading > 0)
    {
        status('The text has changes that are not loaded; load them ' +
               'before moving a stage.', true);
        return;
    }

    const { text } = await synth.genMoveStage(was, chainName, from, to);

    if (text === '')
    {
        status(`Could not move that stage in ${chainName}.`, true);
        return;
    }

    /* And again, for what happened during the round trip: a param edit
       written back, a mode switch, a load. Any of them is the text this
       move was not made to. */
    if ($('gen').value !== was || loadedText !== was || loading > 0)
    {
        status('The piece changed while that stage was being moved; ' +
               'try it again.', true);
        return;
    }

    await applyText(text);
}

/* The loaded piece's `effect' statement as the menu shows it, read the way
   the engine reads the text; a piece that did not load has none to show. */
function showPieceEffect ()
{
    const menu = $('pieceeffect');
    const now = piece?.effect ?? '';
    const names = textDsps().filter((n) => n.startsWith('fx/'));

    if (now !== '' && !names.includes(now))
        names.unshift(now);

    menu.replaceChildren(new Option('None', ''),
                         ...names.map((n) => new Option(n, n)));
    menu.value = now;
    menu.disabled = synth === null || piece === null;
}

/* On moveStage's terms about text that was never loaded. */
async function choosePieceEffect ()
{
    const was = $('gen').value;

    if (was !== loadedText || loading > 0)
    {
        status('The text has changes that are not loaded; load them ' +
               'before choosing an effect.', true);
        showPieceEffect();
        return;
    }

    const { text } = await synth.genSetEffect(was, $('pieceeffect').value);

    if (text === '' || $('gen').value !== was || loadedText !== was ||
        loading > 0)
    {
        status('Could not put that effect on the piece.', true);
        showPieceEffect();
        return;
    }

    await applyText(text);
}

/* A chain's F on the canvas: what it just played, as a new chain with a
 * grid, written into the box by the worklet, which heard it; the piece
 * loaded again with the frozen chain's original muted, and playing again
 * if it was. On moveStage's terms about text that was never loaded. */
async function freezeChain (chain, chainName, bars = 2)
{
    if (synth === null)
        return false;

    const was = $('gen').value;

    if (was !== loadedText || loading > 0)
    {
        status('The piece\'s source has edits that are not loaded; ' +
               'load them first.', true);
        return false;
    }

    const wasRunning = lastTape?.running === true;
    const { text, why } = await synth.genFreeze(was, chain, bars);

    if (text === '')
    {
        status(`Could not keep what ${chainName.replace(/_/g, ' ')} ` +
               `played: ${why}.`, true);
        return false;
    }

    if ($('gen').value !== was || loadedText !== was || loading > 0)
    {
        status('The piece changed meanwhile; try it again.', true);
        return false;
    }

    /* The band rests the original itself, and brings it back too. */
    if (mode() === 'band')
        band.restOnLoad(chainName);
    else
        composer?.muteOnLoad(chainName);
    $('gen').value = text;
    await loadPiece();

    if (wasRunning && piece !== null)
        synth.transport('start');

    return piece !== null;
}

/* The band's Record and its takes (takes.js). */
const takes = createTakes({
    button: $('bandrecord'), list: $('bandtakes'), synth: () => synth,
    play: () =>
    {
        if (!isPlaying())
            setPlaying(true);
    },
    about: () => ({
        name: piece?.name ?? '',
        tempo: lastTape?.tempo ?? piece?.tempo ?? 120,
        meter: lastTape?.meter ?? 4,
        names: new Map(piece === null ? [] : playersOf(piece).map((p) =>
            [p.channel, p.name.replace(/_/g, ' ')])),
    }),
    say: (text) => status(text),
});

/* tw_gen_ops' edits made to the piece as one. Resolves to whether they went
   in. */
async function edit (ops)
{
    const was = $('gen').value;

    if (synth === null || was !== loadedText || loading > 0)
    {
        status('The piece\'s source has edits that are not loaded; ' +
               'load them first.', true);
        return false;
    }

    const { text, why } = await synth.genOps(was, ops);

    if (text === '' || $('gen').value !== was)
    {
        status('Could not make that change: ' +
               `${why || 'the piece changed meanwhile'}.`, true);
        return false;
    }

    return applyText(text);
}

/* ---- the sequence's key ---- */

/* The scale every grid of the piece names, or undefined where they do not
   share one. */
function gridScale ()
{
    const named = new Set((piece?.chains ?? []).flatMap((c) => c.stages)
        .filter((s) => s.plugin === 'grid')
        .map((s) => s.params.find((p) => p.name === 'notes')?.valueText
            .trim()));

    return named.size === 1
        ? piece.scales.find((s) => named.has(s.name)) : undefined;
}

/* ---- the sequence's edits ---- */

/* One at a time, the last asked of each kind winning. */
const seqWanted = new Map();      /* kind -> an edit, resolving to went */
let seqBusy = false;
let seqGoingIn = false;           /* an edit past its wait, loads and all */
let seqEditing = Promise.resolve();   /* for settled() */

function seqDo (kind, job)
{
    seqWanted.delete(kind);
    seqWanted.set(kind, job);

    if (!seqBusy)
        seqEditing = seqRun();
}

async function seqRun ()
{
    seqBusy = true;

    try
    {
        while (seqWanted.size > 0)
        {
            await switchClear();

            if (seqWanted.size === 0)
                break;

            const [kind, job] = seqWanted.entries().next().value;

            seqWanted.delete(kind);
            seqGoingIn = true;

            if (!await job())
                seqWanted.clear();

            seqGoingIn = false;
        }
    }
    finally
    {
        seqWanted.clear();
        seqBusy = seqGoingIn = false;
        patternAsked = null;
        showSeqKey();
        showSeqPattern();
    }
}

/* Another document, or this one loaded again: what waits is not for it. */
function dropSeqWaiting ()
{
    switching = null;

    if (!seqGoingIn)
        seqWanted.clear();
}

function showSeqKey ()
{
    const scale = mode() === 'seq' ? gridScale() : undefined;

    $('seqkey').hidden = scale === undefined;

    if (scale === undefined || seqBusy)
        return;

    /* Read as a piece's `key' is, whatever this one is called. */
    const key = keyOf({ scales: [{ ...scale, name: 'key' }] }, new Set());

    $('seqroot').value = String(key.root);
    $('seqmood').value = key.mood;
    $('seqkey').title = key.written
        ? 'The key the tracks\' rows climb'
        : 'The key this piece sounds in; choosing one writes it';
}

/* The scale alone, so that a row stays the same step of it; near C3, so
   that no bass leaps up an octave. */
function chooseSeqKey ()
{
    const wanted = { root: Number($('seqroot').value),
                     mood: $('seqmood').value };

    seqDo('key', async () =>
    {
        const scale = gridScale();

        return scale !== undefined &&
               edit([['scale', scale.name, nearNotes(wanted)]]);
    });
}

/* ---- the sequence's patterns and length ---- */

const PATTERNS = 'ABCD';
const LENGTHS = [8, 16, 32, 64];

/* How far ahead of its bar line a switch is asked for, how far ahead of the
   line it is stamped so that the bar's first step is the new pattern's, how
   long after it has surely landed, and how close to it an edit waits. */
const SWITCH_LEAD_S = 0.2;
const SWITCH_EARLY_S = 0.005;
const SWITCH_LANDED_S = 0.1;
const SWITCH_CLEAR_S = 0.3;

let switching = null;       /* { n, at, stopped }: sent, not yet passed */
let patternAsked = null;           /* a pattern pressed and not yet sent */
let patternStep = null;     /* the text a switch's write belongs with */

const cellsName = (n) => n === 1 ? 'cells' : `cells${n}`;
const isWritten = (cells) => (cells ?? '""') !== '""';
/* The cells pattern `n' of a grid plays, which unwritten are the first's. */
const cellsOf = (g, n) => isWritten(g.params[cellsName(n)])
    ? g.params[cellsName(n)] : g.params.cells;
const patternIn = (value) => Math.max(1, Math.min(4, Math.trunc(value)));
/* The pattern a grid plays: the knob's, or a number of its own. */
const patternOf = (g) => g.params.pattern === '@pattern'
    ? patternShown() : patternIn(Number(g.params.pattern ?? 1));

const gridsOf = (chains) => (chains ?? []).flatMap((c) =>
    c.stages.map((s, at) => ({ chain: c.name, at, plugin: s.plugin,
        params: Object.fromEntries(s.params.map(
            (p) => [p.name, p.valueText.trim()])) }))
        .filter((s) => s.plugin === 'grid'));

/* The grids and the length they share, or undefined where their lengths or
   steps differ. */
function seqShape (chains)
{
    const grids = gridsOf(chains);
    const shared = (name, unwritten) =>
    {
        const all = new Set(grids.map((g) => g.params[name] ?? unwritten));

        return all.size === 1 ? [...all][0] : undefined;
    };
    const steps = Number(shared('steps', '16'));

    return Number.isInteger(steps) && steps >= 1 && steps <= 64 &&
           shared('period', '') !== undefined &&
           grids.every((g) => g.params.cells !== undefined &&
                              !Number.isNaN(patternOf(g)))
        ? { grids, steps } : undefined;
}

/* The rows of a `cells' as the grid reads them, each `steps' long. */
const rowsOf = (text, steps) => text.replace(/["| \t\r]/g, '').split('/')
    .map((row) => row.padEnd(steps, '.').slice(0, steps));

/* The pattern the piece says is playing: its knob's, or without one its
   first grid's. */
function patternShown ()
{
    const m = /^@pattern\s*=\s*(-?[\d.]+)\s*;/m.exec(loadedText);
    const grid = gridsOf(piece?.chains)[0];

    return patternIn(Number(m?.[1] ?? grid?.params.pattern ?? 1) || 1);
}

function showSeqPattern ()
{
    const shape = mode() === 'seq' && piece !== null
        ? seqShape(piece.chains) : undefined;

    for (const id of ['seqpattern', 'seqclear', 'seqlengthlabel'])
        $(id).hidden = shape === undefined;

    if (shape === undefined)
        return;

    const now = patternShown();
    const next = patternAsked ?? switching?.n ?? now;
    const waiting = lastTape?.running === true && next !== now ? next : null;

    [...$('seqpattern').querySelectorAll('button')].forEach((button, i) =>
    {
        button.setAttribute('aria-pressed', String(i + 1 === now));
        button.classList.toggle('waiting', i + 1 === waiting);
        button.ariaLabel = i + 1 === waiting
            ? `${PATTERNS[i]}, waiting for the next bar` : null;
    });

    if (seqBusy)
        return;

    const lengths = [...new Set([...LENGTHS, shape.steps])]
        .sort((a, b) => a - b);

    if ($('seqlength').options.length !== lengths.length ||
        lengths.some((n, i) => $('seqlength').options[i].value !== String(n)))
        $('seqlength').replaceChildren(...lengths.map((n) =>
            new Option(`${n} steps`, String(n))));

    $('seqlength').value = String(shape.steps);
}

/* An edit read from the text before a switch is written would put the old
   pattern back. */
async function switchClear ()
{
    while (switching !== null && lastTape?.running === true &&
           switching.at - lastTape.now < SWITCH_CLEAR_S)
        await new Promise((go) => setTimeout(go, 20));
}

/* What a press on A to D asks for: the piece taught patterns and the one
   pressed given its copy, where either is missing, and the knob turned at
   the next bar line. */
async function goToPattern (n)
{
    const { chains } = await synth.pieceChains();
    const shape = seqShape(chains);

    if (shape === undefined)
        return false;

    const ops = [];

    if (!/^@pattern\s*=/m.test(loadedText))
        ops.push(['knob', 'pattern', String(patternShown()), '1', '4',
                  'Pattern']);

    for (const g of shape.grids)
    {
        if (g.params.pattern !== '@pattern')
            ops.push(['param', g.chain, g.at, 'pattern', '@pattern']);

        if (n > 1 && !isWritten(g.params[cellsName(n)]))
            ops.push(['param', g.chain, g.at, cellsName(n),
                      cellsOf(g, patternOf(g))]);
    }

    if (ops.length > 0)
    {
        if (!await edit(ops))
            return false;

        patternStep = history().text;
    }

    const knob = piece.knobs.find((k) => k.name === 'pattern');
    const m = lastTape;
    const running = m?.running === true;

    if (!seqWanted.has('pattern'))
        patternAsked = null;

    /* Stopped, one whose line has passed has landed. */
    if (!running && switching !== null && switching.at <= m?.now)
        switching = null;

    if (knob === undefined || (switching === null && patternShown() === n))
        return knob !== undefined;

    const send = (at) =>
    {
        synth.knob('pattern', n, at);
        synth.knobWrite({ at, knob: knob.knob, value: n });
    };

    if (running)
    {
        let at = nextBar(m.now, m, SWITCH_LEAD_S);

        at = at < 0 ? at : at - SWITCH_EARLY_S;

        /* A later press for the same line is applied after the earlier. */
        if (switching !== null && at >= 0 && at - switching.at < 0.01 &&
            switching.at > m.now)
            at = switching.at;

        send(at);
        switching = at < 0 ? null : { n, at, stopped: false };
    }
    else
    {
        send(-1);

        /* One stamped before the stop is still to come. */
        if (switching !== null)
        {
            send(switching.at);
            switching = { ...switching, n, stopped: true };
        }
    }

    if (!running || switching === null)
    {
        sayPattern(n);

        /* An edit begun before the knob's write comes back is refused. */
        for (let i = 0; i < 100 && patternShown() !== n; i++)
            await new Promise((go) => setTimeout(go, 10));
    }

    return true;
}

function sayPattern (n, when = '')
{
    $('seqsaid').textContent = `Pattern ${PATTERNS[n - 1]}${when}`;
    setKnobShown(String(piece?.knobs?.find((k) => k.name === 'pattern')?.knob),
                 n);
}

function choosePattern (n)
{
    if (switching === null && patternAsked === null)
        patternStep = null;

    patternAsked = n;

    if (lastTape?.running === true && n !== patternShown())
        $('seqsaid').textContent =
            `Pattern ${PATTERNS[n - 1]} at the next bar`;

    seqDo('pattern', () => goToPattern(n));
    showSeqPattern();
}

/* A switch waiting when the transport stops goes in at once. */
function followSwitch (m)
{
    if (switching === null)
        return;

    if (!m.running && !switching.stopped)
    {
        switching.stopped = true;

        if (m.now < switching.at)
        {
            synth.knob('pattern', switching.n, -1);
            synth.knobWrite({ at: -1, value: switching.n,
                              knob: piece?.knobs?.find(
                                  (k) => k.name === 'pattern')?.knob ?? -1 });
            sayPattern(switching.n);
            showSeqPattern();
        }
    }
    else if (m.running && m.now >= switching.at + SWITCH_LANDED_S)
    {
        const { n } = switching;

        switching = null;
        sayPattern(n);
        showSeqPattern();
    }
}

/* The pattern showing, emptied on every track. */
function clearPattern ()
{
    seqDo('clear', async () =>
    {
        const { chains } = await synth.pieceChains();
        const shape = seqShape(chains);

        return shape !== undefined && edit(shape.grids.map((g) =>
            ['param', g.chain, g.at, cellsName(patternOf(g)), '"' +
             rowsOf(cellsOf(g, patternOf(g)), shape.steps)
                 .map((row) => '.'.repeat(row.length)).join('/') + '"']));
    });
}

/* Every pattern of every track `length' steps long: longer repeats what is
   there, a tie at the start of a repeat left out so that it holds nothing
   over the join; shorter cuts the end. */
function chooseLength ()
{
    const length = Number($('seqlength').value);

    seqDo('length', async () =>
    {
        const { chains } = await synth.pieceChains();
        const shape = seqShape(chains);

        if (shape === undefined)
            return false;

        const resized = (row) =>
        {
            const again = row.replace(/^[-_]+/,
                                      (ties) => '.'.repeat(ties.length));
            let out = row;

            while (out.length < length)
                out += again;

            return out.slice(0, length);
        };

        return edit(shape.grids.flatMap((g) => [
            ['param', g.chain, g.at, 'steps', String(length)],
            ...[1, 2, 3, 4].map(cellsName)
                .filter((name) => isWritten(g.params[name]))
                .map((name) => ['param', g.chain, g.at, name, '"' +
                    rowsOf(g.params[name], shape.steps).map(resized)
                        .join('/') + '"'])]));
    });
}

/* The band (bandview.js): each of its moves an edit by the door the
 * canvas uses for the same thing -- a param, a chain's seed, a freeze, a
 * mute -- on the terms those doors set about text that was never loaded.
 */
const band = createBand({
    piece: () => piece,
    params: (p, edits, passing = false) =>
    {
        for (const e of edits)
            synth?.param({ at: -1, chain: p.index, stage: e.stage,
                           row: e.row, text: e.text, chainName: p.name,
                           stageName: e.stageName, passing });
    },
    /* Resolves to whether the take went in. */
    vary: async (p, seed) =>
    {
        const was = $('gen').value;

        if (synth === null || was !== loadedText || loading > 0)
        {
            status('The piece\'s source has edits that are not loaded; ' +
                   'load them first.', true);
            return false;
        }

        const { text } = await synth.genSetChainSeed(was, p.name, seed);

        if (text === '' || $('gen').value !== was)
        {
            status(`Could not give ${p.name.replace(/_/g, ' ')} another ` +
                   'take.', true);
            return false;
        }

        return applyText(text);
    },
    keep: (p) => freezeChain(p.index, p.name),
    rest: (p, on) => composer?.setMix('mute', p.index, on, p.name),
    say: (text) => status(text, true),
    tell: (text) => status(text),

    /* Resolves to whether the stages went in. */
    touch: async (p, adds) =>
    {
        const was = $('gen').value;
        let text = was;

        if (synth === null || was !== loadedText || loading > 0)
        {
            status('The piece\'s source has edits that are not loaded; ' +
                   'load them first.', true);
            return false;
        }

        for (const a of adds)
        {
            ({ text } = await synth.genAddStage(text, p.name, a.name, 'xform',
                                                a.plugin, a.params));

            if (text === '')
            {
                status(`Could not change ${p.name.replace(/_/g, ' ')}.`,
                       true);
                return false;
            }
        }

        if ($('gen').value !== was)
        {
            status('The piece changed meanwhile; try again.', true);
            return false;
        }

        return applyText(text);
    },
    toMirror: (m) => synth?.toMirror(m),
    onGesture: (g) => synth?.input({ ...g, at: -1 }),

    edit,

    sounds: () => dspGroups,

    /* A scene: where it starts, and a chain's level in it -- the same
       command the composer view's lane sends, written into the piece. */
    seek: (at) => synth?.transport('seek', at),
    seekSection: (section) => synth?.transport('seekSection', section),
    cue: (section) => synth?.transport('cue', section),
    clock: () => ({ tempo: lastTape?.tempo ?? piece?.tempo ?? 120,
                    meter: lastTape?.meter ?? 4 }),
    level: (section, chain, level) =>
        synth?.section({ at: -1, section, chain, level }),

    /* A piece knob by name, as the knob strip moves one: live, and let
       go of, written into the piece. */
    knob: (name, value, commit) =>
    {
        const index = piece?.knobs?.find((k) => k.name === name)?.knob ?? -1;

        if (synth === null || index < 0)
            return;

        synth.knob(index, value);
        setKnobShown(String(index), value);

        if (commit)
            synth.knobWrite({ at: -1, knob: index, value });
    },
    knobValue: (name) =>
    {
        const m = new RegExp(`^@${name}\\s*=\\s*(-?[\\d.]+)\\s*;`, 'm')
            .exec(loadedText);

        return m === null ? null : Number(m[1]);
    },

    sound: async (p, dsp) =>
    {
        const was = $('gen').value;
        let why = 'the piece\'s source has edits that are not loaded';

        if (synth !== null && was === loadedText && loading === 0)
        {
            const r = await synth.genSetInstrument(was, p.instrument, dsp);

            why = r.why || 'the piece changed meanwhile';

            if (r.text !== '' && $('gen').value === was &&
                await applyText(r.text))
                return true;
        }

        status(`Could not change ${p.name.replace(/_/g, ' ')}'s sound: ` +
               `${why}.`, true);
        return false;
    },

    /* Start from a phrase: the piece that takes it, the keys put on
       its channel, and playing. Resolves to whether it is. */
    phrase: async () =>
    {
        if (synth === null || (history()?.canUndo &&
                               !confirm('Start from a phrase? The piece ' +
                                        'you have changed is put away.')))
            return false;

        await openText('A phrase', PHRASE.text);

        const listens = piece?.listens?.[0];

        if (listens === undefined)
            return false;

        pickChannel(listens, { chosen: true });
        setPlaying(true);
        return true;
    },
    keepPhrase: (p, bars) => freezeChain(p.index, p.name, bars),
    play: () =>
    {
        if (!isPlaying())
            setPlaying(true);
    },

    /* A beat, a bass and keys, as the gallery would add them. */
    newBand: async () =>
    {
        /* What New would put away is offered back only as the last
           session, so it is asked about when it has been changed. */
        if (synth === null || (history()?.canUndo &&
                               !confirm('Start a new band? The piece ' +
                                        'you have changed is put away.')))
            return;

        composer?.forgetMix();

        const taken = new Set();
        const ops = NEW_BAND.ideas.flatMap(([role, name]) =>
        {
            const idea = ideaNamed(role, name);
            const call = freeName(idea.call, taken);

            taken.add(call);
            return addOps(idea, call);
        });
        const { text } = await synth.genOps(NEW_BAND.text, ops);

        if (text === '')
            status('A new band could not be written.', true);
        else
            await openText('A new band', text);
    },
});

/* Evolve toward (evolveui.js). What it finds goes on the channel at the
   next window, by the same command a room sends. */
let triedCount = 0;

const evolve = createEvolve({
    synth: () => synth,
    piece: () => piece,
    loading: () => loading > 0,
    put: (instrument, graph, over, strict) =>
    {
        const tag = `solo:${triedCount++}`;
        const done = synth.tried(tag);

        synth.tryGraph({ instrument, graph, over, strict, tag });
        return done;
    },
    keep: (instrument, graph) => keepGraph(instrument, graph),
});

/* What growth has made of `instrument', kept: the worklet's grown graph,
 * the one that sounds, written into the box as the instrument's `dsp { }'
 * and the piece loaded again -- playing again if it was. On freezeChain's
 * terms about text that was never loaded. */
async function keepGrown (instrument)
{
    if (synth === null)
        return;

    const body = await synth.grownText(instrument);

    if (body === '')
    {
        status(`${instrument} has not grown.`, true);
        return;
    }

    await keepGraph(instrument, body);
}

/* `body' written into the box as `instrument''s `dsp { }', and the piece
   loaded again -- playing again if it was. False, said, if it could not be. */
async function keepGraph (instrument, body)
{
    if (synth === null)
        return false;

    const was = $('gen').value;

    if (was !== loadedText || loading > 0)
    {
        status('The text has changes that are not loaded; load them ' +
               'before keeping a grown graph.', true);
        return false;
    }

    const wasRunning = lastTape?.running === true;
    const { text, why } = await synth.genSetInline(was, instrument, body);

    if (text === '')
    {
        status(`Could not keep ${instrument}'s graph: ${why}.`, true);
        return false;
    }

    if ($('gen').value !== was || loadedText !== was || loading > 0)
    {
        status('The piece changed while the graph was being kept; try it ' +
               'again.', true);
        return false;
    }

    $('gen').value = text;
    await loadPiece();

    if (wasRunning && piece !== null)
        synth.transport('start');

    return true;
}

/* ---- the piece ---- */

/* The piece, and then the aiming.
 *
 * That order, and it is the whole of the fix: the piece declares what it
 * can, the page fills what the piece left to the reader, and what was on
 * a channel a moment ago decides nothing. Both inside one quietly(),
 * because the aiming builds graphs on the audio thread exactly as the
 * load does and the context is already down.
 */
async function loadPiece ()
{
    if (synth === null)
    {
        loadedText = $('gen').value;
        return;
    }

    let aiming = { placed: new Map(), failed: [] };

    /* What the box held when this load took it. A tempo change writes the
       statement back into the text, and it may only do that to a document
       nobody has since typed into -- see showTempo. */
    dropEdits();
    dropSeqWaiting();
    setLoaded($('gen').value);

    /* The mirror answers the load before the aiming is done, and the
       sequencer's height measurements arrive while `placed' still holds
       the last load's channels -- see fitTracks. */
    loading++;

    /* A chooser's answer is for the piece before this one: from here on
       it is stale, and while the load runs it is refused outright -- the
       engine has the new piece before `piece' does. */
    pickSerial++;

    let it;

    try
    {
        it = await quietly(async () =>
        {
            /* Held here: choosing another piece meanwhile drops it. */
            const link = linked;
            const text = $('gen').value;
            const theirs = text === link?.text;

            playedEdited.clear();
            markPlayed();

            const had = placedNames();
            const tuned = await voiceTunings();
            const loaded = await synth.loadPiece(
                text, theirs ? link.seed : undefined);

            /* MIDI in follows the piece the engine has now, not after the
               aiming: a key played while it is awaited goes to this
               piece's instruments. */
            midiRoutes.set('piece', loaded.errors.length === 0
                ? loaded.routes ?? [] : []);
            nodes?.rearm();

            if (aimHold !== null)
            {
                aimHold.waiting = true;
                await aimHold;
            }

            if (loaded.errors.length === 0)
            {
                ownVoices(loaded);
                await readAimed();
                aiming = await aimPiece(loaded, had);
                await retune(tuned, had, aiming.placed);

                if (theirs)
                    aiming.failed.push(...link.unknown.splice(0));
            }

            return loaded;
        });
    }
    finally
    {
        loading--;
    }

    piece = it.errors.length === 0 ? it : null;

    if (piece !== null)
        piece.text = loadedText;

    panes.refresh?.();
    pickSerial++;
    followRoutes();
    placed = aiming.placed;

    if (linkInAddress !== null)
        dropLink();

    if (linked?.mode === 'piece' && $('gen').value === linked.text)
        $('piece').selectedOptions[0].textContent =
            `${piece?.name || 'A piece'} (from a link)`;

    if (piece === null)
    {
        status('That .gen did not parse; see below.', true);
        it.errors.forEach(log);
        seeBelow();
    }
    else if (aiming.failed.length > 0)
    {
        status(`Loaded ${piece.name || $('piece').value}, but not ` +
               'everything it asked for; see below.', true);
        aiming.failed.forEach(log);
        seeBelow();
    }
    else
        status(`Loaded ${piece.name || $('piece').value}. Press Play.`);

    await followPiece();
}

/* Everything that shows what the piece is, after a load or an edit. */
async function followPiece ()
{
    showShare();

    if (mode() === 'band')
        band.follow($('piece').selectedOptions[0]?.textContent ?? '');

    showLiveIn();
    showPieceEffect();
    evolve.show();
    fitTracks();
    showSeqKey();
    showSeqPattern();

    $('about').textContent = piece === null ? '' : piece.description;
    $('about').title = $('about').textContent;
    showAbout();

    for (const id of ['play', 'rewind'])
        $(id).disabled = piece === null;

    showTempo();

    /* The redraw, as one thing a harness can wait for.
     *
     * Two of these now ask the worklet for a panel and wait for the answer,
     * and that round trip is not a load: quietly() does not know about it and
     * `quiet' is stable while it is still in flight. A harness that pressed
     * on before it landed found the knob row replaced under it between a
     * focus and a keypress -- which is the thing settled() exists to stop,
     * so settled() waits for this too. */
    drawn = (async () =>
    {
        await drawKnobs();
        await readLoaded();
        keysWhereTheySound();
        showChannels();
        showNodes();
        await showSession();
        await showParams();
    })();

    await drawn;
}

/* ---- the session grid ----
 *
 * The piece's sections as columns and its chains and knobs as rows
 * (sessionview.js), read by the worklet from the text loaded. An edit is
 * made to that text there and goes in as any other (applyText), so while
 * the piece plays it stays where it is.
 */
let sessionGrid = null;
let sessionDrawn = Promise.resolve();
let sessionEditing = Promise.resolve();

const session = createSessionView({
    root: $('sessiongrid'),
    said: $('sessionsaid'),
    form: $('sessionform'),

    /* Playing, for the end of the section playing or with Shift the next
       bar line; stopped, there. */
    onCue: (section, bar) =>
    {
        if (lastTape?.running === true)
        {
            synth?.transport(bar ? 'cueBar' : 'cueEnd', section);
            session.say(`${sessionGrid.columns[section].name} cued for ` +
                        (bar ? 'the next bar' : 'the end of this section'));
        }
        else
            synth?.transport('seekSection', section);
    },

    onEdit: (edit, then) => sessionWork(() => sessionEdit(edit, then)),

    onToggle: (section, chain) => sessionWork(async () =>
    {
        const was = loadedText;
        const { value } = await synth.sessionToggle(was, section, chain);

        if (was === loadedText && Number.isFinite(value))
            await sessionEdit({ kind: LEVEL, section, row: chain, value });
    }),

    onPick: (c, chain) =>
    {
        pickPart(chain);
        if (c >= 0)
            pickChannel(c, { chosen: true });
    },
});

/* ---- the part picked ----
 *
 * One chain of the piece, and one stage of it, whichever view it was picked
 * in: Rings, the canvas, Session, or its channel. Held by name, as an edit
 * moves the numbers. Picking a part picks its channel, and picking a channel
 * the part is not on picks the first part that is.
 */
let partName = null, partStage = null;
let parts = [];                 /* the mirror's chains and their stages */
let pieceLoads = 0;

const rings = createRingsView({
    toMirror: (m) => synth?.toMirror(m),
    onGesture: (g) => synth?.input({ ...g, at: -1 }),
    onPick: (r) =>
    {
        pickPart(r.chainName, r.stageName);
        pickChannelOf(r.chainName);
    },
    onRings: () => showPartChanges(),
});

const part = createPartView({
    toMirror: (m) => synth?.toMirror(m),
    onParam: (chain, stage, row, text, names, passing) =>
        synth?.param({ at: -1, chain, stage, row, text, ...names, passing }),
    onKnob: (name, value, commit) =>
    {
        const knob = piece?.knobs?.find((k) => k.name === name)?.knob;

        if (knob === undefined || value === null)
            return;

        synth?.knob(knob, value);
        setKnobShown(String(knob), value);

        if (commit)
            synth?.knobWrite({ at: -1, knob, value });
    },
    onKeep: (p, written) => synth?.keep({ ...p, written }),
    onStage: (chain, stage) => pickPart(chain, stage),
});

function pickChannelOf (chain)
{
    const c = parts.find((p) => p.name === chain)?.picks ?? -1;

    if (c >= 0)
        pickChannel(c, { chosen: true });
}

/* The part shown in every view. Of a chain with no stage named, the one
   already picked if it has it, then a ring, then its first. */
function pickPart (name, stage = null)
{
    const chain = parts.find((p) => p.name === name) ?? null;
    const has = (label) => chain?.stages.find((s) => s.label === label);
    const ring = rings.rings().find((r) => r.chainName === name);
    const at = chain === null ? undefined
        : has(stage) ?? (name === partName ? has(partStage) : undefined) ??
          has(ring?.stageName) ?? chain.stages[0];

    if (chain === null || at === undefined)
    {
        partName = partStage = null;
        part.show(null);
        session.pick(null);
        rings.pick(-1, -1);
        part.changed(null);
        return;
    }

    partName = chain.name;
    partStage = at.label;
    part.show(chain, at, pieceLoads);
    session.pick(partName);
    rings.pick(chain.chain, at.stage);
    synth?.toMirror({ type: 'select', chain: chain.chain, stage: at.stage });
    showPartChanges();
}

function showPartChanges ()
{
    part.changed(rings.rings().find((r) => r.chainName === partName &&
                                           r.stageName === partStage)
        ?.changes ?? null);
}

/* The part after a channel was picked, or, with `chains', the piece's chains
   changed: a part that plays on no channel then stays. */
function followPart (chains = false)
{
    const now = parts.find((p) => p.name === partName);
    const c = keyChannel();
    const here = now !== undefined && (now.plays.includes(c) || (chains && now.picks < 0))
        ? now : parts.find((p) => p.plays.includes(c)) ?? now ?? parts[0];

    pickPart(here?.name ?? null);
}

/* A click's edit, one after another and something settled() waits for. */
function sessionWork (fn)
{
    sessionEditing = sessionEditing.catch(() => {}).then(fn);
    return sessionEditing;
}

/* The grid of the piece loaded, drawn again. */
function showSession ()
{
    if (synth === null)
        return sessionDrawn;

    const text = loadedText;
    const playing = lastTape?.section ?? -1;
    const cued = lastTape?.sectionCued ?? -1;

    sessionDrawn = sessionDrawn.catch(() => {}).then(async () =>
    {
        const { grid } = await synth.session(text, playing, cued);

        if (text === loadedText)
        {
            sessionGrid = piece === null ? null : grid;
            session.draw(sessionGrid, keyChannel());
        }
    });

    return sessionDrawn;
}

/* On moveStage's terms about text that was never loaded; one that warns
   first goes in only if the person says so. Made, the grid's keyboard
   goes to section `then'. */
async function sessionEdit (edit, then)
{
    const was = $('gen').value;

    if (was !== loadedText || loading > 0)
    {
        status('The text has changes that are not loaded; load them ' +
               'before changing the session.', true);
        session.draw(sessionGrid, keyChannel());
        return;
    }

    let r = await synth.sessionEdit(was, edit);

    if (r.text === '' && r.warn !== '' && confirm(`${r.warn}. Go ahead?`))
        r = await synth.sessionEdit(was, edit, true);

    if (r.text === '' || $('gen').value !== was || loadedText !== was ||
        loading > 0)
    {
        if (r.text === '' && r.warn === '')
            session.say(r.why === '' ? 'That did not change the piece'
                                     : r.why);
        await showSession();
        return;
    }

    session.follow(then);
    await applyText(r.text);
}

/* ---- the sequence ----
 *
 * The mode this page opens on, and the one that asks least of anybody: a
 * row of tracks, a menu per track for what plays it, and cells to click.
 *
 * Its piece is written here rather than shipped in gen/, and that is the
 * point of it. A mode whose first step is "choose a piece" has already
 * asked somebody to know what a piece is and which of thirty-two of them
 * is the one to draw on; this one has four empty tracks in front of them
 * before they have chosen anything. What comes out is an ordinary .gen
 * all the same -- it is in the box under the .gen pane, it loads through
 * the same loader every shipped piece loads through, and it can be saved
 * and opened in the Composer like any other.
 *
 * Its `instrument' blocks are the person's here, though a channel any
 * other piece fills is the piece's and the page will not offer to replace
 * it. The menu on a track writes its instrument, so that Save, a reload
 * and Undo have it (ownVoices).
 */
const SEQ_STEPS = 16;
/* Six: five degrees and the octave above them, which is a range to
   write a line in and still leaves the tracks visible at once. */
const SEQ_ROWS = 6;

/* The tracks, in channel order, and what each opens playing: a kit on the
 * first three and two voices over it, the newer instruments rather than
 * the desktop's first-run four -- which are four tonal patches, six rows
 * each, and made the opening screen on a phone four tall grids of one
 * kind of sound.
 *
 * A drum that ignores the note gets a grid one row tall (see fitTracks),
 * so the kit costs a strip each. The beat is there so that Play makes
 * something straight away; the voices start empty, for somebody to draw
 * on. These are the page's defaults for its own sequence, handed to the
 * aiming ahead of the first-run ones, and a track's menu still replaces
 * any of them.
 */
const SEQ_VOICES = [
    { dsp: 'kit_kick.dsp',  cells: 'x...x...x...x...' },
    { dsp: 'kit_snare.dsp', cells: '....x.......x...' },
    { dsp: 'kit_hat.dsp',   cells: '..x...x...x...x.' },
    { dsp: 'ebass.dsp' },
    { dsp: 'rhodes.dsp' },
];

/* Where the keys go in the sequence: the last voice, the Rhodes, rather
   than channel 1 -- which is the kick. */
const SEQ_KEYS = SEQ_VOICES.length - 1;

/* The first line of what this writes, and what tells the box's contents
 * apart from any other piece.
 *
 * By a mark of its own rather than by what the text contains. "Does this
 * have a `gen::grid' in it" was the obvious question and the wrong one:
 * gen/scratch.gen has five, so going to look at it in piece mode and
 * coming back to the sequencer kept it -- playing a shipped piece as the
 * sequence, with none of the menus this mode is for. What the guard
 * means is "is this still the page's own sequence", and only the page
 * can answer that. */
const SEQ_MARK = '# A sequence, written by the page.';

function sequenceText ()
{
    /* A drum's pattern on its one row; a voice's on the bottom row of its
       ladder, the root, where a single line of cells reads as a line. */
    const cells = ({ dsp, cells = '' }) =>
    {
        const line = cells.padEnd(SEQ_STEPS, '.');

        if (!readsNote(dsp))
            return { rows: 1, cells: line };

        const empty = '.'.repeat(SEQ_STEPS);

        return { rows: SEQ_ROWS,
                 cells: [...Array(SEQ_ROWS - 1).fill(empty), line].join('/') };
    };

    const track = (voice, n) =>
    {
        const { rows, cells: grid } = cells(voice);

        return `instrument track${n} { dsp "${voice.dsp}"; };

chain track${n} {
    input midi;

    stage seq gen::grid {
        notes  = key;
        steps  = ${SEQ_STEPS};
        rows   = ${rows};
        cells  = "${grid}";
        period = 0.25 beats;
        hold   = 0.2 beats;
        vel    = 96;
        listen = 0;
    };
    sink { instrument = track${n}; };
};`;
    };

    return `${SEQ_MARK}
#
# A kit and two voices, one grid each on a channel of its own: rows are
# degrees of the ladder below, columns are steps, and a drum that plays
# the same sound at any pitch has one row. Fill in cells; the menu on
# each track says what plays it. Save this file and it opens in the
# Composer like any other.
#
# \`input midi' on each of them is what makes the keys play a track: a
# note aimed at a channel goes through that channel's chain and out its
# sink, so what you play is heard on the instrument the track is set to.
# \`listen = 0' is what keeps it from also drawing itself on the grid --
# turn that up and playing writes what it plays.

name "A sequence";
description "A beat, a bass and keys. Fill in cells; pick what plays them.";

tempo 112;

scale key "C3 D3 E3 G3 A3";

${SEQ_VOICES.map((v, i) => track(v, i + 1)).join('\n\n')}
`;
}

/* The sequence's own defaults, as channel -> the .dsp: what the aiming
   uses on a track nobody has chosen for, in a text whose tracks name
   channels. */
function sequenceVoices ()
{
    return new Map(SEQ_VOICES.map((v, i) => [i, v.dsp]));
}

/* A sequence's instruments made the person's to choose, in what a load or
   an edit of it answered: taken out of `instruments', which are the
   piece's, and their channels given to be aimed as ones a sink names. One
   that is not a shipped graph the page can place stays the piece's. */
function ownVoices (it)
{
    const mine = mode() !== 'seq' ? [] : it.instruments.filter(
        (i) => !i.midi && dspNames.includes(i.dsp));

    it.voices = mine;
    it.instruments = it.instruments.filter((i) => !mine.includes(i));
    it.sinks = [...new Set([...it.sinks, ...mine.map((i) => i.channel)])]
        .sort((a, b) => a - b);
}

/* What the text of `it' says of the instrument on `channel', to the next
   statement; undefined where the channel is not a track's instrument. */
function voiceBlock (it, channel)
{
    const name = it?.voices?.find((v) => v.channel === channel)?.name;

    return name && new RegExp(`^\\s*instrument\\s+${name}\\b[^]*?` +
                              '(?=^\\s*(?:instrument|chain)\\b|(?![^]))',
                              'm').exec(it.text ?? '')?.[0];
}

/* The patches a sequence's tracks were given, read if the rest have not
   been yet: aimedFor asks which graph each is over. */
async function readAimed ()
{
    const need = mode() !== 'seq' ? [] : [...new Set(aimed.values())].filter(
        (n) => n.endsWith('.patch') && !patchInfo.some((p) => p.name === n));

    if (need.length === 0)
        return;

    const read = new Promise((done) => patchReads.push(done));

    await readPatches(need);
    await read;
}

/* What goes on the channels of `it', as channel -> name. A sequence's
   tracks play what its text says, or a patch chosen for that graph. */
function aimedFor (it)
{
    if (mode() !== 'seq')
        return aimed;

    const all = new Map([...sequenceVoices(), ...aimed]);

    for (const { channel, dsp } of it.voices)
        if (graphOf(all.get(channel)) !== dsp)
            all.set(channel, dsp);

    return all;
}

/* The channels of `it' aimed (patch.js), but for the ones `stays' says are
   as they should be, and a sequence's tracks that play their instrument as
   the text has it, which the load has put there. */
async function aimPiece (it, had, stays = () => false)
{
    const chosen = aimedFor(it);
    const there = new Map([
        ...it.voices.filter((v) => chosen.get(v.channel) === v.dsp)
            .map((v) => [v.channel, patch.bare(v.dsp)]),
        ...[...placed].filter(([c]) => stays(c))]);

    /* A patch that was there is not what Save would write any more. */
    for (const c of there.keys())
        if (!stays(c))
            synth.patchForget(c);

    const aiming = await patch.aim(
        synth, it.sinks.filter((c) => !there.has(c)), chosen, had);

    return { ...aiming, placed: new Map([...there, ...aiming.placed]) };
}

/* The tunings the person has put on a sequence's tracks, which a load takes
   off with the instruments it replaces, and put back where a track plays
   what it did and what it plays names none of its own. */
async function voiceTunings ()
{
    const all = new Map();

    if (mode() === 'seq')
        for (const channel of placed.keys())
        {
            const { tuning } = await synth.tuningOf(channel);

            if (tuning.scale !== '')
                all.set(channel, tuning);
        }

    return all;
}

async function retune (tunings, had, now)
{
    for (const [channel, { name, scale, keymap }] of tunings)
    {
        const on = now.get(channel);

        if (on === undefined || had.get(channel) !== (on.patch || on.dsp) ||
            (await synth.tuningOf(channel)).tuning.scale !== '')
            continue;

        /* As the files they came from: a value a line, and a scale's
           description and count before them. */
        const lines = (values) => values.trim().split(/\s+/);
        const notes = lines(scale);

        await synth.tune(channel, on.dsp, 1,
                         ['', notes.length, ...notes, ''].join('\n'), name);

        if (keymap !== '')
            await synth.tune(channel, on.dsp, 2,
                             [...lines(keymap), ''].join('\n'));
    }
}

/* The graph a name from a menu plays: a .patch's, or itself. */
const graphOf = (name) =>
    patchInfo.find((p) => p.name === name)?.dsp ?? name;

/* A track's instrument written into the sequence, if `name' is not already
   on its graph. Resolves to whether it was; throws why it could not be. */
async function writeVoice (channel, name)
{
    const voice = piece?.voices?.find((v) => v.channel === channel);
    const dsp = graphOf(name);

    if (voice === undefined || voice.dsp === dsp)
        return false;

    const was = $('gen').value;

    if (loading > 0)
        throw new Error('the piece is still loading');

    if (was !== loadedText)
        throw new Error('the text has changes that are not loaded');

    const { text, why } = await synth.genSetInstrument(was, voice.name, dsp);

    if (text === '')
        throw new Error(why);

    if ($('gen').value !== was || loading > 0 ||
        !await applyText(text, true))
        throw new Error('the piece changed meanwhile');

    await following;
    return true;
}

/* Another sequence in the box, and the one before it an Undo away. */
async function putSequence (text)
{
    if (mode() !== 'seq')
    {
        $('mode').value = 'seq';
        await pickMode();
    }

    if ($('gen').value !== loadedText)
    {
        status('The text has changes that are not loaded; load them first.',
               true);
        return;
    }

    /* What was chosen for the tracks of the one before, some of which a
       load that failed has nothing placed for. */
    for (const channel of [...placed.keys(), ...sequenceVoices().keys()])
        aimed.delete(channel);

    placed = new Map();

    /* The visitor's own is kept in place of a link's from here on, and what
       that writes over is an Undo away as well. */
    if (borrowed)
    {
        writeSessions();

        const own = readSession('seq')?.text;

        if (own !== undefined)
            history().record(own);

        borrowed = false;
        borrowedAt = null;
    }

    opened.seq++;
    $('gen').value = text;
    await loadPiece();
    fromTheTop();
}

/* The mode, entered. The text is written once a session: coming back to
   it keeps whatever the box says, which is what somebody who went to look
   at a patch and came back expects to find. The first time, it is the last
   visit's sequence if there is one. */
async function loadSequence ()
{
    const other = holdText('seq');

    if (!$('gen').value.includes(SEQ_MARK))
        $('gen').value = readSession('seq')?.text ?? sequenceText();

    await loadPiece();

    if (other)
        fromTheTop();

    /* What the load had to say for itself stays up. */
    if (piece !== null && !$('status').hasAttribute('data-alert'))
        status(`${TAP} cells to draw a pattern. Press Play.`);
}

/* The .gen box is one box and two modes write in it: the sequence and the
 * piece. Each mode's text is kept here while the other has the box, so
 * entering a mode puts back what it held -- the piece the menu names, or
 * the pattern somebody drew -- rather than loading whatever the last mode
 * left there. Without it, the page opening on the sequencer and then going
 * to a piece loaded the sequence under a menu that said ebb.gen, and
 * choosing ebb.gen did nothing, since the menu already said so.
 *
 * `null' is a mode that has never had the box: the sequence writes its own
 * text the first time (loadSequence), and the piece is given the menu's
 * default at init. */
const modeText = { seq: null, piece: null };
const modeLoaded = { seq: null, piece: null }; /* loadedText, likewise */
let textMode = null;             /* whose text the box is holding now */

/* Whether the box changed hands: the sequence for the piece, or back. */
function holdText (which)
{
    if (textMode === which)
        return false;

    if (textMode !== null)
    {
        modeText[textMode] = $('gen').value;
        modeLoaded[textMode] = loadedText;
    }

    textMode = which;

    if (modeText[which] !== null)
    {
        $('gen').value = modeText[which];
        loadedText = modeLoaded[which];
    }

    if (linked !== null)
        linkVoices();

    showUndo();
    return true;
}

/* The piece mode, entered: its own text back in the box, then loaded. */
async function loadPieceMode ()
{
    const other = holdText('piece');

    await loadPiece();

    if (other)
        fromTheTop();
}

/* A choice from the menu, in flight. The fetch comes before the load and
   the load is what quietly() tracks, so without this a harness asking
   settled() between the two was told the page had settled on the piece
   before the one it chose. */
let picking = Promise.resolve();

/* The piece menu as a list to read: by category, each piece with its
   description, those that do not have `words' left out. Chosen, it is
   chosen in the menu. */
function listPieces (words)
{
    const find = words.trim().toLowerCase();
    const entry = (o, group) =>
    {
        if (!`${o.textContent} ${o.title} ${group}`.toLowerCase()
                .includes(find))
            return null;

        const b = document.createElement('button');

        b.className = 'pieceentry';
        b.dataset.file = o.value;
        b.append(Object.assign(document.createElement('b'),
                               { textContent: o.textContent }),
                 Object.assign(document.createElement('span'),
                               { textContent: o.title }));

        if (o.value === $('piece').value)
            b.setAttribute('aria-current', 'true');

        b.addEventListener('click', () =>
        {
            $('piecebrowser').close();

            if ($('piece').value !== o.value)
            {
                $('piece').value = o.value;
                $('piece').dispatchEvent(new Event('change'));
            }
        });
        return b;
    };

    $('piecelist').replaceChildren(...[...$('piece').children].flatMap((c) =>
    {
        if (c.tagName === 'OPTION')
            return [entry(c, '')].filter(Boolean);

        const entries = [...c.children].map((o) => entry(o, c.label))
            .filter(Boolean);

        return entries.length === 0 ? [] : [
            Object.assign(document.createElement('h3'),
                          { textContent: c.label }), ...entries];
    }));
}

async function pickPiece ()
{
    composer?.forgetMix();

    if ($('piece').value === '#saved')
    {
        $('piece').querySelector('option[value="#opened"]')?.remove();
        picking = openText(`Last session: ${lastSession.name || 'a piece'}`,
                           lastSession.text, '#saved').catch(() => {});
        await picking;
        return;
    }

    $('piece').querySelector('option[value="#opened"]')?.remove();
    leaveLink();
    band.forget();

    const run = (async () =>
    {
        $('gen').value =
            await (await fetch(`gen/${$('piece').value}`)).text();
        forgetHistory();

        await loadPiece();
        fromTheTop();
        showLiveIn();
    })();

    picking = run.catch(() => {});

    await run;
}

/* A load builds graphs on the audio thread, between two quanta, and a big
   one could run past the next quantum's deadline. Suspended around it, the
   gap is a clean one rather than a glitch.
 *
 * One at a time. A second load arriving while the first holds the context
 * suspended would find it already suspended, do nothing about it, and
 * have the first one's resume land in the middle of its own graph build
 * -- so each waits for the one before. */
let quiet = Promise.resolve();

/* The tail of a load: the panels it redraws, which are asked of the worklet
   and arrive after the load itself is done with. See loadPiece. */
let drawn = Promise.resolve();
let paramsDrawn = Promise.resolve();

/* The channel the last queued redraw of the panel is for. */
let paramsWanted = null;

function quietly (what)
{
    const run = quiet.then(async () =>
    {
        const wasRunning = ctx.state === 'running';

        if (wasRunning)
        {
            hushed = true;
            await ctx.suspend();
        }

        try
        {
            return await what();
        }
        finally
        {
            hushed = false;

            if (wasRunning)
                await ctx.resume();

            /* The mirror draws what the worklet's tape says it has done,
               and a worklet whose sound is held posts none unasked. */
            else
                await synth.flush();
        }
    });

    quiet = run.catch(() => {});

    return run;
}

/* One row per knob the piece declared, each bound straight to the command
 * that moves it. The command carries a frame like every other, so the page
 * is the nearest peer and not a privileged one (docs/JAM.md).
 *
 * The same renderer the channel's parameters use, over the same kind of
 * description (src/KnobPanel.cpp). A knob row's id is the number the
 * command names it by, which is why the edit is a Number() of it and
 * nothing here has to hold a second list.
 */
/* What showPanel handed back for the knob strip: how a move made
   somewhere else -- a knob dragged on the canvas -- is shown in it. */
let setKnobShown = () => {};

async function drawKnobs ()
{
    if (synth === null)
        return;

    const answer = piece === null
        ? { shape: 0 } : await synth.panel(1 /* thPanel::KNOB */, 0, 0);

    if (answer.shape === 0)
    {
        $('knobs').replaceChildren();
        return;
    }

    /* tw_knob takes a number and checks nothing: a knob is delivered by a
       stamped command rather than by tw_panel_edit, so KnobPanel::propose is
       on no path between this and the write. panel.js holds what it emits
       inside the row's travel; this is the last look before it becomes a
       command every peer applies. */
    setKnobShown = showPanel($('knobs'), JSON.parse(answer.json),
                             (row, text) =>
    {
        const value = numberIn(text);

        if (value !== null)
            synth.knob(Number(row), value);
    },
    /* The end of a drag or a typed value: into the piece. */
    (row, text) =>
    {
        const value = numberIn(text);

        if (value !== null)
            synth.knobWrite({ at: -1, knob: Number(row), value });
    }, `${textMode} ${opened[textMode]}`);
}

/* ---- the channels row ---- */

/* Every channel this piece touches, in the file's numbering.
 *
 * Which is the union of four things, and each is there for its own
 * reason: the channels its sinks name, because those are the ones it is
 * asking somebody to aim; the channels it takes `input midi' on, because
 * that is where playing goes; the channels its own instruments took,
 * because a person looking at the row wants to see the whole piece and
 * not the half of it that is theirs; and the key channel, because that is
 * where the keys go whether or not the piece has an opinion about it.
 */
function touched ()
{
    const all = new Set([keyChannel()]);

    for (const c of piece?.sinks ?? [])
        all.add(c);

    for (const c of piece?.listens ?? [])
        all.add(c);

    for (const inst of piece?.instruments ?? [])
        all.add(inst.channel);

    return [...all].sort((a, b) => a - b);
}

/* The piece's `midiin' lines are MIDI in's piece layer while it is the
   piece, from the moment it is; none, when there is none. */
function followRoutes ()
{
    midiRoutes.set('piece', piece?.routes ?? []);
}

/* Where the keys may go: MIDI's sixteen, and past them each channel the
   piece has something on. Counted the way the file counts them and the
   way the channels row does -- the engine's number is one lower and is
   what an option carries, since that is what a chain's `input midi' is
   matched against. So the file's channel 1 is where a piece's first
   instrument lands, and where hands.gen's arpeggiator listens. */
function showKeyChannels (keep = null)
{
    const sel = $('keychan');
    const was = keep ?? (sel.value === '' ? 0 : keyChannel());
    const want = [...new Set([...Array(16).keys(), was,
                              ...(piece === null ? [] : touched())])]
        .sort((a, b) => a - b);

    if (want.join() !== [...sel.options].map((o) => o.value).join())
        sel.replaceChildren(...want.map((c) => new Option(String(c + 1), c)));

    sel.value = String(was);
    colorBy(sel, was);
    colorBy($('keys'), controlChannel());
    seq?.setCurrent(was);
}

/* Whether the piece's text has the level of what is on `channel'. A patch
   over a sequence's instrument brings its own. */
const levelInPiece = (channel) => composing() &&
    (piecesChannel(channel) ||
     (piece?.voices ?? []).some((v) => v.channel === channel) &&
     !placed.get(channel)?.patch);

/* A level let go of: into the piece, where it has the instrument. */
function keepLevel (channel)
{
    if (!levelInPiece(channel) || loading > 0)
        showEdited();
    else if ($('gen').value !== loadedText)
        status('The text has changes that are not loaded, so the level is ' +
               'not in it.', true);
    else
        synth.levelWrite(channel);
}

const levels = createLevels({
    ask: (channels) => synth?.levels(channels),
    move: (channel, text) =>
        synth?.panelEdit(0 /* thPanel::CHANARG */, channel, 0, 'amp', text),
    commit: keepLevel,
});

/* The chains' mix as the mirror last said it, for the Channels rows. */
let mixNow = [];

const playingOn = (channel) =>
    mixNow.flatMap((c, chain) => c.channel === channel ? [{ ...c, chain }]
                                                       : []);

/* A row's pair, for every chain heard on its channel, kept across a new
   mix so that a press does not lose the focus. */
function showChannelMix (line)
{
    const channel = Number(line.dataset.channel);
    const on = playingOn(channel);

    if (on.length === 0)
    {
        line.mix?.el.remove();
        line.mix = undefined;
        return;
    }

    if (line.mix === undefined)
    {
        line.mix = mixButtons(`channel ${channel + 1}`, (type, set) =>
        {
            for (const c of playingOn(channel))
                composer?.setMix(type, c.chain, set, c.name);
        });
        line.querySelector('.chan').after(line.mix.el);
    }

    line.mix.show({ muted: on.every((c) => c.muted),
                    soloed: on.every((c) => c.soloed) });
}

/* What a channel somebody may aim has on its row: the menu, and what the
   patch it chose needs. */
function chosen (channel)
{
    /* And whether it has been edited since it was read.
     *
     * The desktop has said this for twenty years -- it is what its
     * Save button is lit by -- and the page could not, because the
     * page had no idea what was on a channel beyond the name it had
     * asked for. The slots are shared now (src/PatchSet.h), so the
     * module answers it, and a mark here is the whole of the record
     * that the file and the channel have parted company: nothing
     * writes a .patch by itself in either shell. */
    const mark = document.createElement('span');

    mark.className = 'edited';
    mark.dataset.channel = String(channel);
    mark.hidden = true;
    mark.textContent = 'edited';
    mark.title = 'This patch has been changed since it was loaded.';

    /* And a way to keep it. The desktop has had a Save button for
       twenty years and the page had nothing: a patch tweaked here
       was a patch that lasted until the tab closed. */
    const save = document.createElement('button');

    save.className = 'save';
    save.dataset.channel = String(channel);
    save.hidden = true;
    save.textContent = 'Save';
    save.title = 'Download this patch as a .patch file.';
    save.addEventListener('click', () => savePatch(channel));

    return [chooser(channel), mark, save];
}

/* One line per channel: its number, and what is on it. A channel the
   piece aimed itself has nothing to choose -- taking its instrument away
   would be the page overriding the piece, which is the wrong way round --
   so it says which instrument it is holding and stops there. */
function showChannels ({ tracks = true } = {})
{
    const box = $('channels');
    const rows = new Map([...box.children].map(
        (line) => [Number(line.dataset.channel), line]));

    showKeyChannels();

    const channels = piece === null ? [] : touched();

    for (const [channel, line] of rows)
        if (!channels.includes(channel))
            line.remove();

    if (piece === null)
        return;

    channels.forEach((channel, i) =>
    {
        /* A row there already is filled again around its level and its mix,
           which a hand may be on. */
        const line = rows.get(channel) ?? document.createElement('div');
        const num = document.createElement('span');
        const inst = piece.instruments.find((it) => it.channel === channel);
        const level = levels.strip(
            `channel ${channel}`, channel,
            inst === undefined ? '' : holding[channel] || inst.name,
            inst === undefined);

        for (const child of [...line.children])
            if (child !== level && child !== line.mix?.el)
                child.remove();

        line.className = 'row channel';
        line.dataset.channel = String(channel);
        colorBy(line, channel);

        if (level.parentElement !== line)
            line.append(level);

        num.className = 'chan';
        num.textContent = String(channel + 1);
        line.prepend(num);

        if (inst !== undefined)
        {
            if (inst.midi)
                line.append(...midiOutUI.picker(inst));
        }
        else
            level.before(...chosen(channel));

        if (box.children[i] !== line)
            box.insertBefore(line, box.children[i] ?? null);

        showChannelMix(line);
    });

    /* The marks, once the rows they hang off exist. Not awaited: a row that
       has just been drawn is correct until the module says otherwise, and
       the caller has nothing to do differently either way. */
    showEdited();

    /* The tracks name their channels' instruments, and this is every
       place that can change -- but not a pick, which changes no
       instrument and may come from a press on a track's own menu. */
    if (tracks)
        seq?.refresh();
}

/* One channel's patch, downloaded.
 *
 * The bytes are the module's (tw_patch_compose) and are the bytes the
 * application writes -- the slot's graph, effect, side and info, and the
 * values the channel holds now. So a patch saved here opens on the desktop,
 * and the desktop will not rewrite it on its first save.
 *
 * A download and not a write: a page has nowhere to write to. What it can do
 * is hand somebody a file, which is what the desktop's Save does too from
 * where they are standing.
 */
async function savePatch (channel)
{
    if (synth === null)
        return;

    /* Where ctime()'s line goes in the banner comment. A Date is the nearest
       thing a page has, and the line is a comment either way. */
    const { text } = await synth.patchCompose(channel, new Date().toString());

    if (text === '')
    {
        status(`Channel ${channel + 1}: nothing to save.`, true);
        return;
    }

    /* The name it came with, or the graph's with the extension changed --
       which is what the desktop's Save As offers for a patch that has never
       had a name. Without the drawer: a browser download names a file, not a
       place to put it. */
    const was = placed.get(channel);
    const name = (was?.patch ?? `${was?.dsp ?? 'patch'}`)
        .split('/').pop().replace(/\.(patch|dsp)$/, '') + '.patch';

    const url = URL.createObjectURL(
        new Blob([text], { type: 'text/plain' }));
    const link = document.createElement('a');

    link.href = url;
    link.download = name;

    /* In the document for the click, and the URL let go on the turn after
       it. A detached anchor is a link nothing has to follow, and a blob URL
       revoked in the same turn as the click is a download that races the
       browser fetching it -- Chromium takes both and not every browser
       does. */
    document.body.append(link);
    link.click();
    link.remove();

    setTimeout(() => URL.revokeObjectURL(url), 0);

    /* Saved, as far as anything here can tell -- which is exactly as far as
       the desktop can tell, since neither of them watches the file
       afterwards. The mark goes out. */
    synth.patchSaved(channel, name);
    await showEdited();

    status(`Channel ${channel + 1} saved as ${name}.`, true);
}

/* The `edited' marks, refreshed from the module.
 *
 * Asked rather than remembered: an edit can arrive from a piece's knob
 * wired to a chanarg as readily as from somebody typing, and what the row
 * must agree with is the slot the module keeps, not a guess the page made
 * when it last drew itself.
 *
 * Only the channels that have a mark, which is the channels the page aimed:
 * one the piece filled is the piece's and has no file behind it to have
 * parted company with. */
async function showEdited ()
{
    if (synth === null)
        return;

    for (const mark of $('channels').querySelectorAll('.edited'))
    {
        const channel = Number(mark.dataset.channel);
        const { json } = await synth.patchState(channel);
        const on = json !== '';

        mark.hidden = !on || !JSON.parse(json).dirty;

        /* Save is offered for anything that is actually on a channel, not
           only for something edited: somebody may want the file for a patch
           they chose and left alone. */
        const save = $('channels').querySelector(
            `.save[data-channel="${channel}"]`);

        if (save !== null)
            save.hidden = !on;
    }
}

/* The menu for one aimable channel: the graphs, under the drawers the
 * catalog files them in.
 *
 * Graphs and not patches, and that is the whole of the altitude question
 * this menu used to get wrong. It offered seventy-seven .patch files and
 * then sixty .dsp files in one list, which is two kinds of thing in a row
 * with nothing to say which is which: a person scrolling it met
 * `AcidBass', `FatRip' and `TranceSeq' and then, without warning,
 * `bass.dsp' -- one of which is what those three are made of.
 *
 * So the two questions are asked at the two altitudes they belong to.
 * What instrument is this? -- a graph, here. Which of the ones somebody
 * already made do you want? -- a patch, in the panel over that graph's
 * own knobs, where the values a patch *is* are what is in front of you.
 *
 * What it opens on is the graph that is on the channel now, whether it
 * got there from a patch, from a piece or from this menu; a channel with
 * nothing on it says so instead.
 */
function chooser (channel)
{
    const sel = document.createElement('select');
    const here = placed.get(channel);

    sel.setAttribute('aria-label', `Channel ${channel + 1}`);

    /* Not placed by this page: what the engine has there, which may be
       the last mode's, or nothing. */
    if (here === undefined)
        sel.add(new Option(loaded[channel] ? `${loaded[channel]}, as it was`
                                           : 'nothing', '', true, true));

    if (dspGroups.length > 0)
        patch.fillGraphs(sel, dspGroups, here?.dsp);
    else
    {
        const dsps = document.createElement('optgroup');

        dsps.label = 'dsp';

        for (const name of playableDsps())
            dsps.append(new Option(name, name, false, name === here?.dsp));

        sel.append(dsps);
    }

    if (here !== undefined)
        sel.value = here.dsp;

    sel.addEventListener('change', () => aimByHand(channel, sel.value));

    return sel;
}

/* The patches that are for the graph on this channel: a menu of presets
 * over what is already there, rather than a second way to choose an
 * instrument.
 *
 * Which is what a .patch has always been -- `dsp ts1.dsp' and a column of
 * values under it -- and what the page had no way to say. Empty, and not
 * offered at all, for a graph nobody has saved a patch for, which is most
 * of the corpus and every graph somebody writes themselves.
 */
function presets (channel)
{
    const here = placed.get(channel);

    if (here === undefined)
        return [];

    return patchInfo.filter((p) => p.dsp === here.dsp);
}

/* Somebody chose. It goes on the channel now, and, but for a graph on a
   sequence's track, which its text keeps, it stays theirs for the
   rest of the session: the next piece that names this channel gets this
   and not the default (patch.js, aim). */
let aimingByHand = Promise.resolve();

/* One at a time: a second pick is made of what the first one left. */
function aimByHand (channel, name)
{
    const asked = mode();

    return aimingByHand = aimingByHand.catch(() => {}).then(
        () => (mode() === asked ? aimNow(channel, name) : undefined));
}

async function aimNow (channel, name)
{
    if (name === '')
        return;

    try
    {
        const asked = mode();
        const wrote = await writeVoice(channel, name);

        if (mode() !== asked)
            return;

        const what = wrote && name.endsWith('.dsp')
            ? patch.bare(name)
            : await quietly(() => patch.place(synth, channel, name));

        /* Remembered once it is actually on the channel. A choice that
           did not load is not a choice to repeat at every load of every
           piece that names this channel for the rest of the session. A
           graph on a sequence's track is in its text instead. */
        if (name.endsWith('.dsp') &&
            piece?.voices?.some((v) => v.channel === channel))
            aimed.delete(channel);
        else
            aimed.set(channel, name);

        placed.set(channel, what);
        markPlayed();
        showShare();
        await readLoaded();
        status(`${what.title} on channel ${channel + 1}. Play.`);

        /* And every menu that says what is on a channel, since a choice
           made in one of them is a choice the others are showing too: the
           channels row and the track headings both draw from `placed',
           and the panel's presets are the ones for the graph that is
           there now. The row is then drawn from the slot rather than
           from any of this -- the mark belongs to the patch on the
           channel now, and Save is offered for anything that loaded. */
        showChannels();
        showPresets();
        await showEdited();
    }
    catch (e)
    {
        status(`Channel ${channel + 1}: ${e.message}; see below.`, true);
        log(`channel ${channel + 1}: ${e.message}`);
        seeBelow();

        /* The menu is showing something that is not there; the row is
           drawn from what is. */
        showChannels();
    }

    /* What is on the channel decides what the panel has rows for. */
    await showParams();
}

/* ---- the instrument's parameters ---- */

/* The panel that is up: which channel it is over, what the module said it
   was, and the function showPanel handed back for putting a value into one
   of its rows. */
let params = null;

/* The channel selector: the keys' channels and the keys' choice, since
   the two are one current channel (pickChannel); a patch's one channel
   when a patch is what plays. Numbered the way the rest of the page
   numbers channels: the file's, from 1, not the engine's, from 0. */
function fillParamChannels ()
{
    const all = playsPatch() ? [PATCH_CHANNEL]
              : [...$('keychan').options].map((o) => Number(o.value));

    $('paramchan').replaceChildren(
        ...all.map((c) => new Option(String(c + 1), String(c))));

    $('paramchan').value = String(controlChannel());

    for (const id of ['paramchan', 'params', 'keys'])
        colorBy($(id), controlChannel());

    showInstrumentName();
}

function paramChannel ()
{
    return Number($('paramchan').value);
}

/* The panel, from the module, drawn.
 *
 * Everything about what a row is comes over in the JSON; nothing here
 * decides any of it. An edit leaves as a command and is applied by every
 * instance including this page's, so the number in the box moves because
 * the module set the arg and not because the box was typed in -- which is
 * the same path a peer's edit takes, and the reason there is only one. */
/* The preset row: the patches for the graph on the panel's channel, with
 * the one that is on it selected if a patch is what put it there.
 *
 * Drawn from `placed', which is what the page actually put on the
 * channel, so it follows a piece's own instrument as readily as a choice
 * of somebody's -- and hidden outright where there is nothing to offer,
 * because a menu with one entry that says "as it is" is a control that
 * does nothing.
 */
function showPresets ()
{
    const row = $('presetrow');
    const sel = $('parampatch');
    const channel = paramChannel();
    const mine = presets(channel);

    sel.replaceChildren();
    row.hidden = mine.length === 0;

    if (row.hidden)
        return;

    const here = placed.get(channel);
    const bare = !here?.patch;

    /* The graph's own values, which is where a channel starts before any
       patch is over it and what there has to be a way back to. */
    sel.add(new Option('Default', '', bare, bare));

    for (const p of mine)
    {
        /* Called what the file is called, because two patches in this
           corpus give themselves the same title and a menu with two
           identical rows in it is a menu with a coin toss in it. The
           title is what the row says on hover, where a repeat costs
           nothing. */
        const option = new Option(
            p.name.split('/').pop().replace(/\.patch$/, ''),
            p.name, p.name === here?.patch, p.name === here?.patch);

        option.title = p.title ?? '';
        sel.add(option);
    }
}

/* One chosen. It goes on the channel through the same call every other
   choice takes, and it is remembered as this channel's for the session
   the same way -- a patch is a choice of instrument as much as a graph
   is, and a piece that reloads afterwards must not undo it. */
async function pickPreset ()
{
    const channel = paramChannel();
    const name = $('parampatch').value;

    /* The first entry is the graph with nothing over it, and choosing it
       is loading that graph again -- the way back from a patch, which a
       menu that only went forwards would not have. */
    await aimByHand(channel, name || placed.get(channel)?.dsp || '');
}

/* Whether the open piece put its instrument on `channel': its tuning is
   the piece's, as its instrument is. */
function piecesChannel (channel)
{
    return composing() &&
           (piece?.instruments ?? []).some((i) => i.channel === channel);
}

/* What a tuning chosen now is for: the channel, and what is on it. An
   answer from a file chooser that comes back after any of it changed is
   dropped. */
function tuningFor (channel)
{
    return JSON.stringify([channel, aimed.get(channel) ?? null,
                           placed.get(channel)?.patch ?? null,
                           loaded[channel] ?? null, pickSerial, mode()]);
}

let tuningAsked = null;

/* What the page last placed on each channel, by the name it was placed
   under: what a piece's re-aiming puts back keeping its tuning. */
function placedNames ()
{
    return new Map([...placed].map(([c, p]) => [c, p.patch || p.dsp]));
}

/* The Tuning row: what the channel is tuned to, and the four things to
   do about it, greyed where they mean nothing. */
async function showTuning (channel)
{
    const { tuning } = await synth.tuningOf(channel);
    const tuned = tuning.scale !== '';
    const theirs = piecesChannel(channel);

    $('tuningnow').textContent = theirs
        ? 'Tuning: set by the piece'
        : `Tuning: ${tuned ? (tuning.name || 'a scale') : '12-TET'}`;
    $('tuning12').disabled = theirs || !tuned;
    $('tuningscl').disabled = theirs;
    $('tuningkbm').disabled = theirs || !tuned;
    $('tuningnokbm').disabled = theirs || tuning.keymap === '';
    $('tuningrow').hidden = false;
}

/* One of the menu's four, on `channel', if it is still what it was. */
async function tune (channel, kind, text = '', fallback = '', asked = null)
{
    if ((asked !== null && asked !== tuningFor(channel)) ||
        piecesChannel(channel) || loading > 0)
        return;

    const dsp = placed.get(channel)?.dsp ?? aimed.get(channel) ??
                loaded[channel] ?? '';
    const { why } = await synth.tune(channel, dsp, kind, text, fallback);

    if (why !== '')
        status(`The tuning was not changed: ${why}`, true);

    showChannels();
    paramsDrawn = paramsDrawn.catch(() => {}).then(() => showParams());
}

/* The graph whose parameters the panel has, by file name. */
function paramGraph (channel)
{
    return playsPatch() ? $('patch').value
         : placed.get(channel)?.dsp ?? loaded[channel] ?? '';
}

/* The latest drawing asked for: one still waiting for its answers when
   another starts has the last instrument's, and is dropped. */
let paramsAsked = 0;

async function showParams ()
{
    if (synth === null)
        return;

    const asked = ++paramsAsked;

    fillParamChannels();

    const channel = paramChannel();
    const answer = await synth.panel(0 /* thPanel::CHANARG */, channel);

    if (asked !== paramsAsked)
        return;

    params = null;

    /* Another patch, or channel: a control learn had is not this one. */
    if (midiMap.learning())
        midiMap.learn(true);

    if (answer.shape === 0)
    {
        $('params').replaceChildren();
        $('paramwhat').textContent =
            'Nothing on this channel yet; load an instrument.';
        $('tuningrow').hidden = true;
        $('paramview-as').hidden = true;

        return;
    }

    await showTuning(channel);

    if (asked !== paramsAsked)
        return;

    const panel = JSON.parse(answer.json);

    $('paramwhat').textContent =
        `${panel.rows.length} parameters on channel ${channel + 1}`;

    const dsp = paramGraph(channel);
    const as = paramsAs.get(dsp) ?? (panel.named ? 'knobs' : 'list');

    $('paramview-as').hidden = false;

    for (const one of document.getElementsByName('paramsas'))
        one.checked = one.value === as;

    const setValue = showPanel(
        $('params'), panel,
        async (row, text) =>
        {
            await synth.panelEdit(0, channel, 0, row, text);

            /* Moving a control is editing the patch, and the row above says
               so. Here rather than in the poll because an edit is a thing
               that happened once and a poll is a thing that runs for ever. */
            await showEdited();
        },
        (row) =>
        {
            if (row === 'amp')
                keepLevel(channel);
        }, as === 'knobs' ? '' : null);

    params = { channel, panel, setValue };
    midiMap.draw();
    showPresets();
}

/* Until when the panel is polled every frame: a second past the last
 * value something wrote behind the page, so a sweep is drawn smoothly
 * and an idle panel costs four polls a second. A source that writes args
 * (a controller) calls pollSoon with each value it plays.
 */
let pollFastUntil = 0;

function pollSoon ()
{
    pollFastUntil = performance.now() + 1000;
}

/* The panel following the arg.
 *
 * A control moves behind the page all the time -- a piece's knob wired to
 * a chanarg, a peer's edit, this page's own edit coming back round -- and a
 * panel that did not follow would show what was true when it opened. The
 * poll is the values alone: rows are described once and their numbers are
 * read as often as it takes, which is what a panel's shape is for.
 *
 * A shape that has changed means the rows themselves did -- something was
 * loaded onto the channel -- and the answer to that is to ask for the
 * description again rather than to push values into widgets for a panel
 * that has gone.
 */
async function pollParams ()
{
    /* Only while the panel is in front of somebody: folded away, in a
       background tab, or in the mode that is not up, its rows are a
       message each way per quarter second for nobody. visible() answers
       all three the same way. */
    if (synth === null || params === null || !panes.visible('paramview'))
        return;

    /* Which panel this poll is about, held across the await.
     *
     * showParams() replaces `params' wholesale, and a channel switched while
     * a poll was in flight brings back the values of the channel that was
     * there before -- as many of them as that panel had rows. The shape is
     * not the check for that: two channels carrying the same patch have the
     * same shape, which is what a shape is for, so the answer would be
     * applied to the wrong channel's controls and a short one would blank the
     * rows past its end. The object's identity is the check. */
    const asked = params;

    const answer = await synth.panelValues(asked.panel.rows.length);

    if (params !== asked)
        return;

    if (answer.shape !== asked.panel.shape)
    {
        await showParams();
        return;
    }

    /* Values only. A row that holds words -- a note set, an output described
       rather than measured -- is told nothing by a number, and panel.js is
       where that is known; passing the description's own text back in every
       quarter second is how a readout came to be frozen at what it said when
       the panel opened. */
    asked.panel.rows.forEach((row, i) =>
        asked.setValue(row.id, answer.values[i]));
}

/* The notes out of a tape message, into tapeNotes above.
 *
 * An epoch that is not the one held empties it first: a rewind or a load
 * restarts the transport's seconds, and the worklet posts what it has
 * under the old epoch before anything from the new run joins it
 * (worklet.js), so a batch is all one run's. */
function takeTapeNotes (m)
{
    if (m.epoch !== tapeEpoch)
    {
        tapeEpoch = m.epoch;
        tapeNotes = [];
    }

    for (const e of m.events)
        if (e.kind === 'N')
            tapeNotes.push(e);

    /* Whatever ended before the window, wherever it sits: a long note at
       the front must not keep everything behind it alive. Rebuilt only
       when there is something to drop, so an idle piece is not copying
       its list every batch. */
    const first = m.now - TAPE_NOTE_SECONDS;

    if (tapeNotes.some((e) => e.at + e.duration < first))
        tapeNotes = tapeNotes.filter((e) => e.at + e.duration >= first);
}

/* ---- starting, and switching ---- */

async function start ()
{
    /* The page's own only once the instruments are in: until then a mode
       or a piece chosen is only chosen, and what it names is loaded below. */
    let made = null;

    $('retry').hidden = true;

    try
    {
        ctx = new AudioContext({ latencyHint: 'interactive' });
        ctx.addEventListener('statechange',
                             () => { soundFrom = performance.now(); });
        made = await createSynth(ctx, { onLog: log,
                                         onLibrary: library,
                                         onTape: (m) =>
                                         {
                                             micPeak = m.capture ?? 0;
                                             micDropped = m.captureDropped ?? 0;
                                             lastTape = m;
                                             takeTapeNotes(m);
                                             takes.tape(m);

                                             diff.take('worklet', m);
                                             showClock($('clock'), m);

                                             /* What a probe armed here
                                                is watching, as jam.js
                                                feeds it: without this
                                                the scope stays blank. */
                                             nodes?.feed(m.probes);
                                             session.at(m.section,
                                                        m.sectionCued,
                                                        m.running === true);
                                             band.at(m.section, m.running,
                                                     m.now, m.sectionStart,
                                                     m.sectionLength);
                                             band.heard(m.events, m.now);
                                             followSwitch(m);
                                             showTransport(m);

                                             if (m.running)
                                                 playing();
                                         },
                                         onParamEdits: paramsEdited,
                                         onEdited: (m) =>
                                         {
                                             following = edited(m);
                                         },
                                         onChannels: (m) =>
                                         {
                                             ({ names: loaded,
                                                holding } = m);
                                             showChannels();
                                             nodesFollow();
                                         },
                                         onRecorded: (m) =>
                                             takes.recorded(m),
                                         onMidi: (msgs) => midiOutUI.take(msgs),
                                         onMidiState: (list) =>
                                             midiOutUI.state(list),
                                         onMirror: fromMirror });
        made.node.connect(ctx.destination);

        /* Not waited for: a browser may hold the sound, and this with it,
           until somebody presses something (wake). */
        ctx.resume().catch(() => {});

        midiOutUI.start(made, ctx);
        video.attach(made, ctx);
    }
    catch (e)
    {
        /* A context that got this far holds the audio device and perhaps a
           worklet, and a browser allows only so many contexts; it goes
           before a retry makes another. */
        if (ctx !== null)
            ctx.close().catch(() => {});

        ctx = null;

        status(`Could not start: ${e.message}`, true);
        $('retry').hidden = false;
        return;
    }

    /* Here rather than at the end of start(), because these two are about the
       synth and everything below is about what to play on it. The microphone
       is a click away, and asking for one needs a gesture besides. */
    $('mic').disabled = !micAvailable();
    showLiveIn();

    if (!micAvailable())
        $('micstatus').textContent = 'needs https, or localhost';

    $('midi').disabled = $('midilearn').disabled = !midiAvailable();
    $('camera').disabled = !cameraAvailable();
    hidIn.start();
    phoneIn.start();

    if (!cameraAvailable())
        $('camerastatus').textContent = 'needs https, or localhost';

    if (!midiAvailable())
        $('midistatus').textContent = 'needs Chromium or Firefox, over https '
                                      + 'or on localhost';

    /* The instruments a piece may name, before any piece asks for one: a
       worklet has no file system of its own and cannot fetch. All at once,
       since nothing here waits on anything else.

       Through a helper that looks at the status, because fetch does not:
       a 404 is a response like any other and `text()' and `arrayBuffer()'
       both resolve on one. Taken at face value that hands the module the
       error page -- a graph that will not parse, or bytes that are not a
       RIFF -- and the failure surfaces as an instrument that makes no
       sound rather than as a file that is not on the server. A dist that
       shipped dsp/index.json without dsp/samples/ is what that looked
       like: the drums silently stopped and the synthesized voices played
       on. */
    /* Declared out here because dspTexts below is built from them. */
    const graphs = textDsps();
    let texts;

    try
    {
        texts = await Promise.all(
            graphs.map((name) => served(name).then((r) => r.text())));

        graphs.forEach((name, i) => made.instrument(name, texts[i]));

        /* And the kit, as bytes. osc::sample looks a file up on the same
           path a .dsp is looked up on, so a wav has to be in the worklet's
           MEMFS before the first note that plays one -- and a worklet can no
           more fetch a wav than it can fetch a graph. */
        const kit = sampleNames();
        const wavs = await Promise.all(
            kit.map((name) => served(name).then((r) => r.arrayBuffer())));

        kit.forEach((name, i) => made.sample(name, new Uint8Array(wavs[i])));

        /* And any sample pack somebody downloaded before, without holding
           the rest for it: osc::sample reads a file once it arrives, so an
           instrument plays its pack as soon as the pack is in. A pack that
           will not read is a missing instrument, not a page that will not
           start. */
        packs.loadInstalled(made).catch((e) => log(e.message));
    }
    catch (e)
    {
        /* The same teardown the start above does, and for the same reason:
           by here the context holds the audio device and a worklet, and a
           browser allows only so many. A file that 404s is exactly the
           failure somebody retries -- fix the server, press Try again --
           so this is the path that would leak one context per attempt. */
        if (ctx !== null)
            ctx.close().catch(() => {});

        video.attach(null, null);
        ctx = null;

        status(`Could not start: ${e.message}`, true);
        log(e.message);
        seeBelow();
        $('retry').hidden = false;
        return;
    }

    /* And kept, because they are also what a .patch's `dsp' line is
       resolved against: patch.js fetches the .patch and no more, since
       these are already here. */
    dspTexts = Object.fromEntries(graphs.map((name, i) => [name, texts[i]]));

    /* And what they say about themselves, now that the module has them: the
       module scans the same MEMFS copy it was just handed, with the same
       class the desktop's chooser uses. Until here the menu shows filenames,
       because reading a header takes the module;
       from here it shows what each graph is called.

       The choice is kept across the refill -- somebody who picked a patch
       before this picked it. */
    try
    {
        dspGroups = (await made.dsps()).catalog?.groups ?? [];
    }
    catch (e)
    {
        /* A menu that shows filenames is the menu that was there a moment
           ago, so this costs the titles and nothing else. */
        log(`dsp catalog: ${e.message}`);
    }

    if (dspGroups.length > 0)
    {
        const chosen = $('patch').value;

        $('patch').replaceChildren();
        patch.fillGraphs($('patch'), dspGroups, chosen);
    }

    /* And the pieces, the same way round: the module is handed each one's
       text and reads the header, because a second reading here in
       JavaScript is the thing the .patch format taught. Nothing plays from
       these -- a piece is played by handing loadPiece its text -- so a
       failure costs the sections and nothing else. */
    try
    {
        const texts = await Promise.all(
            genNames.map((name) => fetch(`gen/${name}`).then((r) =>
            {
                if (!r.ok)
                    throw new Error(`gen/${name}: ${r.status}`);

                return r.text();
            })));

        genNames.forEach((name, i) => made.piecefile(name, texts[i]));

        genGroups = (await made.gens()).catalog?.groups ?? [];
    }
    catch (e)
    {
        log(`piece catalog: ${e.message}`);
    }

    if (genGroups.length > 0)
    {
        const chosen = $('piece').value;
        const ours = [...$('piece').querySelectorAll('option[value^="#"]')];

        $('piece').replaceChildren();
        fillPieces($('piece'), chosen);
        $('piece').prepend(...ours);
        $('piece').value = chosen;
    }

    /* And the default patches, before anything needs one. The aiming runs
       inside quietly(), with the context suspended, and patchText fetches
       on first use -- so without this the first piece load holds the audio
       device down for a round trip per default. Failures are not reported
       here: a default that cannot be fetched is reported by the load that
       wanted it, which is where it means something. */
    await Promise.all(
        (await patch.defaultNames(made))
            .map((name) => patch.patchText(name).catch(() => {})));

    synth = made;
    synth.masterGain($('master').value / MASTER_UNITY);
    showLiveIn();
    delete document.body.dataset.unstarted;
    $('load').disabled = false;
    $('loadpiece').disabled = false;
    $('newsequence').disabled = false;
    $('openpiece').disabled = false;
    showUndo();
    $('exportmidi').disabled = false;
    grow.buttons();

    /* What the shipped patches are presets over, on its way. Not awaited:
       nothing on screen is waiting for it, and the panel that offers them
       draws itself again when it lands. */
    readPatches();

    /* The view before the load, not after. A load is answered by the
       mirror with a `piece' message, and fromMirror has nowhere to put
       one while composer is still null -- so made afterwards, the first
       load went by with the message dropped and the "Paint ..." buttons
       never appeared. Made here whether or not their panes are in front,
       for the same reason: a view made later, when its tab is raised,
       has missed the message and shows no tracks. */
    showComposer(panes.visible('composerview') && mode() === 'piece');
    showSeq(panes.visible('seqview') && composing());
    showRoll(panes.visible('roll') && composing());

    if (mode() === 'seq')
        await loadSequence();
    else if (playsPatch())
        await loadPatch();
    else
        await loadPieceMode();

    try
    {
        nodes = await createNodeView({
            files: nodeFiles,
            history: nodeHistory,
            onStatus: (text) => status(text, true),
            sampleRate: ctx.sampleRate,
            probe: (channel, node, arg) => synth.probe(channel, node, arg),
            unprobe: (slot) => synth.unprobe(slot),
        });

        showNodes();
        $('nodefile').addEventListener('change',
                                       () => nodes.onChannel(nodeChannel()));
    }
    catch (e)
    {
        log(`the instrument's graph did not start: ${e.message}`);
    }

    if (linkTrouble !== null)
        status(linkTrouble, true);

    linkTrouble = null;

    showLatency();
    setInterval(showLatency, 500);

    /* Faster than the rest of the chrome, because this one is being watched
       while somebody talks into it rather than read once. */
    setInterval(showMicLevel, 100);
}

/* ---- the composer view ---- */

/* Everything the mirror says. The view takes the frames it draws, the
   piece it loaded and the gestures its canvas wants sent; the tape is
   held against the worklet's here, and anything else is a line in the
   log. */
function fromMirror (m)
{
    if (m.type === 'mixed')
    {
        mixNow = m.chains;
        [...$('channels').children].forEach(showChannelMix);
        seq?.fromMirror(m);
        composer?.fromMirror(m);

        if (mode() === 'band')
            band.mix(m.chains);

        return;
    }

    if (rings.fromMirror(m) || part.fromMirror(m))
        return;

    /* Others read these too. */
    if (m.type === 'piece' || m.type === 'chains')
    {
        parts = m.chains;
        pieceLoads += m.type === 'piece';
        rings.ask();
        followPart(true);
    }

    if (band.fromMirror(m))
        return;

    if (seq !== null && seq.fromMirror(m))
        return;

    if (composer !== null && composer.fromMirror(m))
        return;

    if (roll !== null && roll.fromMirror(m))
        return;

    if (m.type === 'patchinfo')
    {
        patchInfo = [...patchInfo.filter(
            (p) => !m.items.some((i) => i.name === p.name)), ...m.items];
        patchReads.splice(0).forEach((done) => done());

        /* The panel was drawn before there was a list; the row that shows
           it is empty until this lands, so it is drawn again now. */
        showPresets();
        return;
    }

    if (m.type === 'exportedmidi')
    {
        exportWaiting.get(m.id)?.(m);
        exportWaiting.delete(m.id);
        return;
    }

    if (m.type === 'tape')
        diff.take('mirror', m);
    else if (m.type === 'log')
        log(m.text);
}

/* Export MIDI: the piece being played -- the text it was loaded from and
 * the seed it composes with -- composed offline by the mirror and handed
 * back as a download. */
const exportWaiting = new Map();
let exportId = 0;

async function exportMidi ()
{
    const say = (text) => { $('exportstatus').textContent = text; };

    if (synth === null || piece === null)
    {
        say('load a piece first');
        return;
    }

    /* Mid-load, the text has moved on and the seed and name have not. */
    if (loading > 0)
    {
        say('wait for the piece to load');
        return;
    }

    const id = ++exportId;
    const seconds = Math.max(1, Math.min(3600,
                                         Number($('exportlength').value) || 120));
    const done = new Promise((resolve) => exportWaiting.set(id, resolve));

    $('exportmidi').disabled = true;
    say('composing...');
    synth.toMirror({ type: 'exportmidi', id, text: loadedText, seconds,
                     seed: piece.seed ?? -1, name: piece.name ?? '' });

    const m = await done;

    $('exportmidi').disabled = false;

    if (!m.ok)
    {
        say(m.why);
        return;
    }

    const a = document.createElement('a');

    a.href = URL.createObjectURL(new Blob([m.bytes], { type: 'audio/midi' }));
    a.download = `${(piece.name || 'piece').replace(/[^\w.-]+/g, '_')}.mid`;
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 10000);
    say(`${Math.round(m.length)} s, ${m.bytes.length} bytes`);
}

/* ---- the instrument as a graph ----
 *
 * The room page's edits are splices into a shared document; this page has
 * no document, so the files are whatever it is playing. In patch mode
 * that is the .dsp in the text box, and an edit reloads it -- the canvas
 * and the box are two views of one text, which is what the desktop's
 * editor is too. In piece mode they are the piece's instruments, and an
 * edit is heard at the next Load, which is what the .gen box already
 * means here.
 *
 * And the telling is done here too. The room page has a document, and its
 * observer is what tells the node editor that a file it is showing has
 * moved -- including when the move was the editor's own, since an edit
 * there is a splice that comes back round. With no document there is no
 * observer, and without one a wire cut on the canvas rewrote the text and
 * the canvas went on drawing the graph from before the cut.
 */

/* Who wants to hear that a file changed, by name. */
const nodeWatchers = new Map();

function nodeFileChanged (name)
{
    for (const onChange of [...(nodeWatchers.get(name) ?? [])])
        onChange();
}

const nodeFiles = {
    names: () =>
    {
        if (playsPatch())
            return $('patch').value === '' ? [] : [$('patch').value];

        /* The .dsp each of the piece's instruments plays: what there is
           to edit while a piece is loaded. */
        return [...new Set((piece?.instruments ?? [])
            .map((i) => i.dsp)
            .filter((n) => n !== '' && dspTexts[n] !== undefined))];
    },

    read: (name) => (playsPatch() ? $('dsp').value
                                        : dspTexts[name] ?? ''),

    write: (name, next) =>
    {
        if (playsPatch())
        {
            /* Assigning to .value fires nothing, so the `input' listener
               below -- the only thing watching in patch mode -- never
               hears an edit the canvas made. Told directly instead. */
            $('dsp').value = next;
            loadPatch(true);
            nodeFileChanged(name);
            return;
        }

        /* The worklet resolves an instrument by name against what it was
           handed, so the new text goes over there before anything can
           play it -- and the piece picks it up at the next load. */
        if (!dspAsShipped.has(name))
            dspAsShipped.set(name, dspTexts[name]);

        dspTexts[name] = next;
        showShare();
        synth?.instrument(name, next);
        status(`${name} changed. Load the piece again to hear it.`, true);
        nodeFileChanged(name);
    },

    /* The text box is the other view of the same patch, so typing in it
       rebuilds the canvas -- and so does an edit made on the canvas,
       which arrives through nodeFileChanged rather than through an event
       the box never raises. Piece mode has only the second, which is why
       it is watched here too and not only in patch mode. */
    watch: (name, onChange) =>
    {
        let who = nodeWatchers.get(name);

        if (who === undefined)
            nodeWatchers.set(name, who = new Set());

        who.add(onChange);

        if (playsPatch())
            $('dsp').addEventListener('input', onChange);

        return () =>
        {
            who.delete(onChange);
            $('dsp').removeEventListener('input', onChange);
        };
    },
};

/* The graph's Undo: a history per file and per mode, since a patch and a
   piece's instrument can share a name. A step is what one gesture on the
   graph wrote, or a run of typing in the patch box. A change that came
   another way, a load, is a step of its own, taken up when the next one
   is. */
const nodeHistories = new Map();
const OTHER_CHANGE = 'change the text';

const nodeHistory = {
    of (name)
    {
        const key = `${playsPatch() ? 'patch' : 'piece'}:${name}`;
        let h = nodeHistories.get(key);

        if (h === undefined)
            nodeHistories.set(key, h = new TextHistory());

        return h;
    },

    /* Taking up a change the history has not seen. */
    caughtUp (name)
    {
        const h = nodeHistory.of(name);

        h.record(nodeFiles.read(name), OTHER_CHANGE);
        return h;
    },

    step (name, what, join, fn)
    {
        const h = nodeHistory.caughtUp(name);
        const done = fn();

        h.record(nodeFiles.read(name), what, join);
        return done;
    },

    /* What Undo and Redo would take, null for nothing; read without
       taking anything up, since a rebuild asks in the middle of a step --
       but a file seen for the first time starts there, or a change made
       before the first step would be where it starts. */
    names (name)
    {
        const h = nodeHistory.of(name);

        if (h.text === null)
            h.record(nodeFiles.read(name));

        if (h.text !== null && h.text !== nodeFiles.read(name))
            return { undo: OTHER_CHANGE, redo: null };

        return { undo: h.canUndo ? h.undoName : null,
                 redo: h.canRedo ? h.redoName : null };
    },

    /* A run of typing in the patch box is one step, from `before', the
       text the keystroke changed: anything else that changed it first
       is a step of its own. */
    typed (name, before)
    {
        const h = nodeHistory.of(name);

        if (before !== undefined)
            h.record(before, OTHER_CHANGE);

        h.record(nodeFiles.read(name), 'edit text', 'typing');
    },

    /* The name of the step taken, null with none to take. */
    go (name, back)
    {
        const h = nodeHistory.caughtUp(name);
        const s = back ? h.undo() : h.redo();

        if (s === null)
            return null;

        nodeFiles.write(name, s.text);
        return { what: s.what };
    },
};

/* The patch box and the graph are two views of one patch, with one
   Undo: typing is a step in the graph's history, and the box's Undo
   walks it. Heard from the first keystroke, synth or not, and before the
   graph's own listener on the box, so its Undo button names the typing. */
const patchName = () => (playsPatch() ? nodeFiles.names()[0] : undefined);

$('dsp').addEventListener('input', (e) =>
{
    if (patchName() !== undefined)
        nodeHistory.typed(patchName(), e.before);
});
$('dsp').undo = (back) =>
{
    if (patchName() === undefined)
        return false;

    const step = nodeHistory.go(patchName(), back);

    if (step !== null)
        status(`${back ? 'Undid' : 'Redid'} ${step.what}.`, true);

    return true;
};

/* Which channel what the canvas is showing is playing on, and so which
   one a probe is armed on: patch mode has one, and in piece mode the
   piece says -- the current channel, where its instrument plays the file. */
function nodeChannel ()
{
    if (playsPatch())
        return PATCH_CHANNEL;

    /* The .dsp a channel plays now: the instrument a swap put there, or
       the one declared on it. */
    const insts = piece?.instruments ?? [];
    const on = (c) => insts.find((i) => i.name === (holding[c] ||
        insts.find((d) => d.channel === c)?.name))?.dsp;
    const file = $('nodefile').value;

    if (on(keyChannel()) === file)
        return keyChannel();

    return [...insts.map((i) => i.channel), ...holding.keys()]
        .find((c) => on(c) === file) ?? -1;
}

/* The graph of the current channel's instrument -- the one it holds now,
   which a swap changes while the piece plays -- where the page has its
   file; the File list picks among the rest, and a file picked there stays
   until the channel or its instrument changes, or the channel is picked
   again (`again'). */
let nodesFollowed = '';

function nodesFollow (again = false)
{
    if (nodes === null)
        return;

    const declared = piece?.instruments?.find(
        (i) => i.channel === keyChannel());
    const inst = piece?.instruments?.find(
        (i) => i.name === holding[keyChannel()]) ?? declared;
    const dsp = playsPatch() ? undefined : inst?.dsp;
    const now = `${keyChannel()} ${inst?.name} ${dsp}`;
    const moved = again || now !== nodesFollowed;

    nodesFollowed = now;

    if (moved && dsp !== undefined && dsp !== $('nodefile').value &&
        nodeFiles.names().includes(dsp))
    {
        $('nodefile').value = dsp;
        nodes.showFile(dsp);
    }

    nodes.onChannel(nodeChannel());
}

function showNodes ()
{
    if (nodes === null)
        return;

    nodes.offer(nodeFiles.names());
    nodesFollow();
    nodes.show(panes.visible('nodeview'));
}

function showComposer (on)
{
    /* Made with the synth, visible or not, and never before it: there is no
       mirror to draw with until there is a synth. Hidden, it asks for no
       frames, but it still has to hear the `piece' message the load
       sends, which comes once. */
    if (composer === null && synth === null)
        return;

    /* On a solo page there are no peers and no lead to wait out, so a
       gesture is stamped for the next window, as this page's knobs are.
       It still goes the long way round -- out as a command, back in at
       its time -- because that is the one path a piece is composed
       from. */
    composer ??= createComposerView({
        pickSerial: () => pickSerial,
        onPick: (c, at) =>
        {
            if (at === pickSerial)
                pickChannel(c, { chosen: true, canvas: true });
        },
        onPickPart: (chain, stage, at) =>
        {
            const on = parts[chain];

            if (at === pickSerial && on !== undefined)
                pickPart(on.name,
                         on.stages.find((s) => s.stage === stage)?.label);
        },
        toMirror: (m) => synth?.toMirror(m),
        onGesture: (g) => synth?.input({ ...g, at: -1 }),

        /* A stage's param, set. Stamped for the next window, as this
           page's knobs and gestures are, and it still goes the long way
           round: out as a command, back in at its time, applied by every
           instance including this one. One path, whether or not there is
           anybody else in the room. */
        onParamEdit: (chain, stage, row, text, names) =>
            synth?.param({ at: -1, chain, stage, row, text, ...names }),

        /* A chain's M or S, for the next window like a knob -- and put
           back after a load of the same piece, as the desktop does. */
        onMix: (type, chain, on) => synth?.[type]({ at: -1, chain, on }),
        keepMix: true,

        /* A knob node dragged on the canvas: the knob strip's command, so
           the strip follows it as it follows any other move. Live only,
           as the strip is. */
        onKnob: (knob, value, commit) =>
        {
            synth?.knob(knob, value);
            setKnobShown(String(knob), value);

            /* Let go of: into the piece, as a desktop drag is. */
            if (commit)
                synth?.knobWrite({ at: -1, knob, value });
        },

        onMove: moveStage,

        /* A level in the lane: Session, at its cell. */
        onOpenCell: (section, chain) =>
        {
            panes.present('sessionview');
            session.open(section, chain);
        },

        onFreeze: freezeChain,
        onGrowBack: (channel, depth) => synth?.growBack({ channel, depth }),
        onKeep: keepGrown,

        /* A section's block: the transport there, in the next window. */
        onSeek: (at, section) => synth?.transport('seekSection', section),
    });

    composer.show(on);
}

/* What is on a channel, in the words a track's heading wants: the name
 * the piece gave its own instrument, or the file somebody aimed there by
 * hand, or nothing -- a channel with nothing on it says so by saying the
 * chain's name instead, which is at least what the track is called. */
function describeChannel (channel)
{
    if (channel < 0)
        return '';

    const inst = piece?.instruments?.find((i) => i.channel === channel);

    if (inst !== undefined)
        return inst.name;

    return aimed.get(channel) ?? '';
}

/* Whether a graph plays what it is sent at the pitch it is sent.
 *
 * The catalog's own reading of the file: something in the graph reads the
 * io node's `note' (src/DspCatalog.h). A graph nobody has a row for counts
 * as pitched, because a ladder that turns out to do nothing is a smaller
 * surprise than a pattern silently collapsed to one row. */
function readsNote (file)
{
    for (const group of dspGroups)
        for (const e of group.entries)
            if (e.file === file)
                return e.note;

    return true;
}

/* How tall each track's grid ought to be, given what is playing it.
 *
 * A kick, a hat, a clap ignores the note it is sent -- kick909.dsp says so
 * in its own header, "a kick is a kick" -- so a six-row ladder over one is
 * six rows that make one sound, and every cell in the column is the same
 * cell. One row is the whole of what that instrument has to say.
 *
 * The graph's answer and not its category, which is the distinction the
 * corpus insists on: `category "Drums"' holds Kick 909, which ignores the
 * note, and Tom 808, which does not. A tom keeps its ladder because a tom
 * is played at pitch.
 *
 * Sequence mode only. The piece there is the one the page wrote, and its
 * `rows' is the page's to set; a shipped piece's is its author's, and
 * aiming an instrument at one of its channels is not a licence to reshape
 * the pattern under it.
 *
 * Sent as a command rather than written into the box: the grid is playing,
 * the text is not what it is playing from, and a param that is heard lands
 * at a transport time on every peer the way a knob does.
 */
/* What each track was last asked for, and the height it was asked
   against. Kept between calls; see fitTracks. */
let asked = new Map();

/* How many loadPiece calls are between the load and the aiming. */
let loading = 0;

function fitTracks ()
{
    /* Not during a load: until the aiming lands, `placed' is empty or the
       last load's, and a drum on a channel with nothing placed yet reads as
       pitched -- so its grid was sent to six rows and, one measurement
       later, back to one. */
    if (mode() !== 'seq' || synth === null || seq === null || loading > 0)
        return;

    /* Rebuilt rather than edited, so a track the piece no longer has
       leaves with it. */
    const outstanding = new Map();

    for (const track of seq.tracks())
    {
        if (track.rowsParam < 0 || track.channel < 0)
            continue;

        const dsp = placed.get(track.channel)?.dsp;
        const want = dsp !== undefined && !readsNote(dsp) ? 1 : SEQ_ROWS;

        if (track.rows === want)
            continue;

        /* Asked once per height, not once per measurement. A measurement
           arrives per track and every one of them comes through here, so
           an unguarded ask goes out once per track before the first
           answer gets back -- four commands where one was wanted, on the
           queue a room relays. Both numbers are remembered, so a reload
           that puts the grid back to its file's height asks again, and so
           does a peer that moved it. A command that never takes is asked
           for once. */
        const last = asked.get(`${track.chain}:${track.stage}`);

        outstanding.set(`${track.chain}:${track.stage}`,
                        { want, rows: track.rows });

        if (last !== undefined && last.want === want &&
            last.rows === track.rows)
            continue;

        synth.stageParam({ chain: track.chain, stage: track.stage,
                           param: track.rowsParam, value: want });
    }

    asked = outstanding;
}

function showSeq (on)
{
    /* Made with the synth, visible or not, for the reason showComposer is. */
    if (seq === null && synth === null)
        return;

    seq ??= createSeqView({
        toMirror: (m) => synth?.toMirror(m),
        onGesture: (g) => synth?.input({ ...g, at: -1 }),
        onPick: (c) => pickChannel(c, { chosen: true }),
        onMix: (type, chain, on, name) =>
            composer?.setMix(type, chain, on, name),
        describeChannel,

        /* The same menu the channels list draws, on the track it is
           about -- and by the same rule: a channel the piece filled is
           the piece's and has nothing to choose. */
        chooserFor: (channel) =>
            (channel < 0 || !composing() ||
             piece?.instruments?.some((i) => i.channel === channel))
                ? null : chooser(channel),
        levelFor: (key, channel, name, named) =>
            channel < 0 ? null : levels.strip(key, channel, name, named),

        /* The pane has just been told how tall its grids say to be, which
           is the moment to say whether that is the height they want. The
           answer is the module's both ways round -- the page sends a
           param and hears what it became -- so a load, a menu and a peer
           all arrive here by the same door. */
        onMeasure: fitTracks,
    });

    seq.show(on);
}

/* The piano roll, on the same terms: made when it is first wanted, and
   drawing only while somebody is looking at it. Its drawing is the
   mirror's too -- that is where the scheduler is, and the scheduler is
   where the piece's future is. */
function showRoll (on)
{
    if (roll === null && (!on || synth === null))
        return;

    roll ??= createRollView({ toMirror: (m) => synth?.toMirror(m) });

    roll.show(on);
}

/* For pagetest: where a stage's params handle is, and what the popover
   ended up showing. The layout is the canvas's, so asking it is the only
   honest way to press one. */
window.solo = {
    /* The worklet's tape against the mirror's (tapediff.js): how many
       events both have delivered, and how many differ. */
    tapeDiff: () => ({ compared: diff.compared,
                       disagreements: diff.disagreements,
                       recent: [...diff.recent] }),
    handleOf: (chain, stage) => composer?.handleOf(chain, stage),
    rings: () => rings.rings(),
    ringStep: (chain, stage, step) => rings.stepAt(chain, stage, step),
    part: () => part.part(),
    chipOf: (chain, which) => composer?.chipOf(chain, which),
    mix: () => composer?.mix(),
    pieces: () => composer?.pieces() ?? 0,
    knobAt: (name) => composer?.knobAt(name),
    stageAt: (chain, stage) => composer?.stageAt(chain, stage),
    picksOf: (chain) => seq?.picksOf(chain) ?? -1,
    activity: () => composer?.activity(),
    canvasLayout: (arrow) => composer?.layout(arrow),
    lane: () => composer?.lane(),
    genText: () => $('gen').value,
    band: (name) => band.padOf(name),

    /* The piece's knobs as the worklet holds them: { id, value } by row. */
    knobValues: async () =>
    {
        const answer = await synth.panel(1 /* thPanel::KNOB */, 0, 0);

        return answer.shape === 0 ? []
            : JSON.parse(answer.json).rows.map((r) => ({ id: r.id,
                                                         value: r.value }));
    },
    params: () => composer?.params() ?? [],

    /* The graph growth has put on an instrument in the worklet. */
    grownText: (instrument) => synth.grownText(instrument),

    /* The tracks the sequencer pane ended up with: which stage each row
       is and how tall the grid behind it said to be. */
    tracks: () => seq?.tracks() ?? [],

    /* The piece's instruments and the channel each was given. */
    instruments: () => (piece?.instruments ?? []).map(
        ({ name, dsp, channel }) => ({ name, dsp, channel })),

    /* The notes the tape has carried, in transport seconds. What a
       harness about the tempo has to read: a control that moved a number
       in a box and nothing else would pass every check that asks the
       box. */
    notes: () => tapeNotes.map((e) => ({ at: e.at, note: e.note,
                                        channel: e.channel })),

    /* What is held down, and by how many hands and MIDI keys: the route
       and velocity each note went out with. */
    sounding: () => [...sounding].map(([note, held]) => ({ note, ...held })),

    /* MIDI in's routes (midi.js's MidiRoutes), and the notes they hold
       as `channel note'. */
    midiRoutes: (layer, routes) => midiRoutes.set(layer, routes),
    holdAim: () =>
    {
        let open;

        aimHold = new Promise((resolve) => { open = resolve; });
        aimHold.open = open;
    },
    aimHeld: () => aimHold?.waiting === true,
    releaseAim: () =>
    {
        aimHold?.open();
        aimHold = null;
    },
    routed: () => [...routed.keys()].sort(),

    /* What the page last read of the engine's channels (tw_loaded). */
    loaded: () => [...loaded],

    /* The four numbers the last tape message carried about the clock, and
       the rate to read them against.
     *
       Where transport zero is, how fast the clock is turned and where the
       output has got to are one line, and clock.js walks it from the
       other end to stamp a command (TransportClock). A harness that only
       watched the readout would not see the line come apart -- the
       readout is `now', which the module hands over ready-made. */
    transport: () => lastTape === null ? null
        : { now: lastTape.now, frame: lastTape.frame,
            origin: lastTape.origin, speed: lastTape.speed,
            section: lastTape.section, sectionCued: lastTape.sectionCued,
            rate: ctx?.sampleRate ?? 0 },

    /* Every load asked for so far, finished -- including the redraw each
       one ends with.
     *
       A harness about to press on a slider has to know that no load is
       still on its way to throwing that slider away: drawKnobs replaces
       every element in the row, and a load landing between a focus and a
       keypress leaves the key going to <body>. Counting the loads from
       outside is what pagetest used to do, and it got the count wrong --
       choosing a piece is one, the mode switch before it is another, and
       Load is a third. The page is what knows, so it is what is asked.

       The loop is for a load queued while an earlier one was being
       waited on: quiet is reassigned by every quietly(), so it is stable
       only once nothing has been added across an await and a frame. And
       `drawn' beside it, because the panels a load redraws are asked of the
       worklet and land after the load that quiet tracks is finished. */
    /* The page as it opened about the key channel: no mode chosen. */
    forgetKeyChoices: () => keysChosen.clear(),

    /* A channel's tuning as the module holds it, the .patch a download
       would write, and the channels the open piece filled. */
    tuningOf: async (c) => (await synth.tuningOf(c)).tuning,
    pitchOf: async (c, key) => (await synth.pitchOf(c, key)).pitch,
    patchText: async (c) => (await synth.patchCompose(c, '')).text,
    piecesChannels: () => (piece?.instruments ?? []).map((i) => i.channel),

    settled: async () =>
    {
        for (let was = null, drew = null, chose = null, ed = null, pd = null,
                 sd = null, se = null, sh = null, ah = null, sq = null;
             was !== quiet || drew !== drawn || chose !== picking ||
             ed !== editing || sq !== seqEditing || ah !== aimingByHand || pd !== paramsDrawn ||
             sd !== sessionDrawn ||
             se !== sessionEditing || sh !== sharing; )
        {
            se = sessionEditing;
            await sessionEditing.catch(() => {});
            was = quiet;
            drew = drawn;
            chose = picking;
            ed = editing;
            sq = seqEditing;
            ah = aimingByHand;
            pd = paramsDrawn;
            sd = sessionDrawn;
            sh = sharing;

            await sharing;
            await sessionDrawn.catch(() => {});
            await picking;
            await quiet;
            await editing;
            await seqEditing.catch(() => {});
            await following.catch(() => {});
            await aimingByHand.catch(() => {});
            await drawn.catch(() => {});
            await paramsDrawn.catch(() => {});
            await new Promise((go) => requestAnimationFrame(go));
        }

        return true;
    },

    /* The instrument's parameters: what the module said they are, so a
       harness can check a row against the description it was drawn from
       rather than against a number written twice. `params' above is the
       composer's popover, which is a different panel over a different
       thing. */
    chanParams: () => (params === null ? null : params.panel),

    /* And a poll on demand, since the timer's quarter second is a long
       time to wait on and longer still to guess at. */
    pollChanParams: () => pollParams(),
    pollParams: () => composer?.pollParams(),

    /* The panes this page has, so a harness reads the catalog rather
       than writing the list down a second time, and the layout they are
       in, which is what a drag has to be checked against. */
    panes: () => PANES,
    layout: () => panes.layout(),

    /* And the four verbs a pane has: raise one, put one away, rename
       one. What a top-level window would become if the desktop's shell
       were ever compiled for this page. */
    pane: (what, ...args) => panes[what](...args),

    /* The picture's state (videoview.js): running, how late each painted
       frame was, and what its line says. */
    video: () => video.stats(),

    /* What the worklet's process() calls have cost (host.js, quanta),
       and the audio clock to hold the wall clock against, for
       worklettime.mjs. */
    quanta: () => synth?.quanta() ?? null,
    audioTime: () => ctx?.currentTime ?? null,

    /* Which of the drawing panes is asking for frames. A pane in a
       background tab, folded away or in the mode that is not up costs
       nothing, and this is the only way to see from outside that it
       really costs nothing. */
    drawing: () => ({ composer: composer?.visible() ?? false,
                      roll: roll?.visible() ?? false,
                      nodes: nodes?.visible() ?? false,
                      seq: seq?.visible() ?? false }),

    /* Where the roll's now-line is and whether it is still live, so a
       harness that dragged on it can say that it scrubbed. */
    roll: () => roll?.where() ?? null,

    /* And the keys it is drawing as played. */
    rollPlayed: () => roll?.played() ?? null,

    /* The instrument's graph: where its boxes are, so a harness can press
       on one rather than at a guess, and what it has selected. */
    node: () => (nodes === null ? null : {
        boxes: nodes.boxes(),
        selected: nodes.selected(),
        probes: nodes.probes(),
        fed: nodes.fed(),
        zoom: nodes.zoom(),
        held: nodes.held(),
        hit: (x, y) => nodes.hit(x, y),
        box: (i) => nodes.boxAt(i),
        channel: nodes.channel(),
    }),
};

/* Where the keys go, kept for each mode that composes. The sequence's
   are on its Rhodes and a piece's on channel 1, where most pieces listen:
   one selector for both sent a piece's keys to the sequence's channel 5,
   which Ebb has nothing on. Whatever somebody picks in a mode is what
   that mode comes back to. */
const keyChans = { seq: SEQ_KEYS, piece: 0, band: 0 };
let keysMode = null;

function keysFor (which)
{
    pickSerial++;

    if (keysMode in keyChans)
        keyChans[keysMode] = keyChannel();

    if (which in keyChans)
        showKeyChannels(keyChans[which]);

    keysMode = which;
}

/* The panes a mode has. One it does not have is unavailable rather than
   hidden: it leaves the screen without what is kept of it being lost. */
function panesFor (which)
{
    const mine = new Set(modePanes[which] ?? []);

    /* In the frame Grow is one of a patch's views, to be chosen there. */
    if (which === 'patch' && panes.framed())
        mine.add('growview');

    for (const id of new Set(Object.values(modePanes).flat()))
        panes.available(id, mine.has(id));

    panes.mode(frameMode(which));
}

/* The frame's name for a mode: growing is patch mode there. */
function frameMode (which)
{
    return which === 'grow' ? 'patch' : which;
}

/* The mode's tab, with the frame's four where it is up. */
function showModeTab ()
{
    const framed = panes.framed();

    $('modefold').value = frameMode(mode());

    $('modes').classList.toggle('framed', framed);
    document.querySelector(
        `#modes [value="${framed ? frameMode(mode()) : mode()}"]`)
        .checked = true;
}

/* Grow chosen among a patch's views. The patch is already on its channel,
   so nothing is loaded: the mode's rules change and the list comes up. */
function enterGrow ()
{
    $('mode').value = 'grow';
    document.body.dataset.mode = 'grow';
    keysFor('grow');

    if (!grow.started())
        grow.reset(onChannel ?? $('dsp').value);

    panesFor('grow');
}

async function pickMode ()
{
    /* Patch, left on its Grow view, is gone back into growing. */
    if (mode() === 'patch' && panes.framed() &&
        panes.viewOf('patch') === 'growview')
        $('mode').value = 'grow';

    const which = mode();

    composer?.forgetMix();
    dropSeqWaiting();

    /* For style.css, which has rules for one mode on a phone. */
    document.body.dataset.mode = which;

    keysFor(which);

    /* The chrome each mode has: what to play, and the transport. What
       the piece section used to wrap are panes of their own now, and
       panesFor's. */
    $('patchmode').hidden = !playsPatch();
    $('piecemode').hidden = !playsPiece();
    $('transport').hidden = $('menutransport').hidden = playsPatch();
    $('redo').hidden = playsPatch();
    $('document').hidden = $('menufiles').hidden = playsPatch();
    $('newsequence').hidden = which !== 'seq';
    showAbout();

    panesFor(which);
    showModeTab();

    if (which === 'grow')
        panes.choose('growview');

    showLiveIn();

    /* The list outlives a visit to another mode, and its search does not:
       what a search finds goes onto the patch's channel. */
    if (which !== 'grow')
        grow.stop();
    else if (!grow.started())
        grow.reset($('dsp').value);

    if (synth === null)
    {
        /* A link's text and the piece's own are not to share the box. */
        if (linked !== null && !playsPatch())
            holdText(which === 'seq' ? 'seq' : 'piece');

        return;
    }

    showComposer(panes.visible('composerview') && which === 'piece');
    band.show(panes.visible('bandview') && which === 'band');
    showSeq(panes.visible('seqview') && composing());
    showRoll(panes.visible('roll') && composing());
    showNodes();

    /* Emptied rather than left showing the other mode's channel: what
       loadPatch and loadPiece do below is fill it again from what they
       put on the channels. */
    params = null;
    $('params').replaceChildren();

    releaseAll();

    /* Each mode loads what it plays as it is entered: the last one's is
       still on the channels until it does. */
    if (which === 'seq')
        await loadSequence();
    else if (playsPiece())
        await loadPieceMode();
    else
    {
        synth.transport('stop');
        piece = null;
        pickSerial++;
        followRoutes();
        placed = new Map();
        showChannels();
        showTempo();               /* nor a speed: see showSpeed */
        await loadPatch();
    }
}

/* The shipped .dsp files, as start() hands them to the worklet, and their
   texts once it has: a piece's instruments are looked up among these and
   so is the .dsp a .patch names. */
let dspNames = [];
let dspTexts = {};

/* What each one edited here said before. */
const dspAsShipped = new Map();

const dspEdited = (name) => dspAsShipped.has(name) &&
                            dspAsShipped.get(name) !== dspTexts[name];

/* The ones the piece may be playing as edited: an edit undone is heard
   until the next load. */
const playedEdited = new Set();

function markPlayed ()
{
    for (const name of dspAsShipped.keys())
        if (dspEdited(name))
            playedEdited.add(name);
}

/* The same graphs, as the module reads their headers: the groups a menu
   draws, each entry with the title and the description its author wrote
   (src/DspCatalog.h). Empty until the module is up and has been handed the
   texts, which is why the menus are filled twice -- filenames before that,
   titles after it. A second reading here in JavaScript is exactly what the
   .patch format's two parsers were, so there is not one. */
let dspGroups = [];

/* The shipped pieces, and the same for them: the sections gen/README.md
   groups the corpus into, which are in the files (a `category' statement) and
   are what the Composer's Open groups by too. */
let genNames = [];
let genGroups = [];

/* The ones among them that play a note.
 *
 * The index carries the effect graphs as well, as `fx/<name>', because the
 * worklet has to be handed every file a piece may name -- but an effect has
 * no envelope and nothing to trigger it, and putting one on a channel as an
 * instrument leaves an ungated graph running for as long as it is loaded.
 * Every menu that picks an instrument asks for this list rather than the
 * index. */
function playableDsps ()
{
    return dspNames.filter((n) => !n.startsWith('fx/') &&
                                  !n.startsWith('samples/') &&
                                  !n.startsWith('templates/'));
}

/* The index carries the kit too, as `samples/<name>' -- the wavs
   osc::sample plays. They are not text, are not graphs and are not
   playable, so everything above filters them out and start() below
   fetches them as bytes instead. */
function sampleNames ()
{
    return dspNames.filter((n) => n.startsWith('samples/'));
}

function textDsps ()
{
    return dspNames.filter((n) => !n.startsWith('samples/'));
}

/* One of the names above, off the server, with the status looked at.
   fetch rejects when the request could not be made and not when the
   answer was a 404 -- so without this a name the index carries and the
   site does not ship comes back as the error page's bytes, and what
   fails is the instrument rather than the fetch. */
async function served (name)
{
    const r = await fetch(`dsp/${name}`);

    if (!r.ok)
        throw new Error(`dsp/${name}: ${r.status} ${r.statusText}`);

    return r;
}

/* The shipped .patch files by relative name, `leads/SuperRes.patch' --
   the names the desktop's thinkrc uses. */
let patchNames = [];

/* And what each of them says it is: the graph it is a preset over, and
 * the title its author gave it.
 *
 * Read by the module, once, from the texts this fetches -- the format has
 * one reading and it is in C++ (src/PatchFile.h). Until the answer comes
 * back this is empty, and a panel drawn before then offers no presets,
 * which is right: it does not know of any yet. */
let patchInfo = [];
const patchReads = [];           /* what waits for the next answer */

/* Every shipped patch, fetched and read. Started after the synth and never
 * awaited by anything somebody is waiting on: the panel that wants it is
 * behind at least one click, and a menu that fills in a moment later is
 * better than a page that opens a moment later.
 */
async function readPatches (names = patchNames)
{
    const items = [];

    await Promise.all(names.map(async (name) =>
    {
        try
        {
            items.push({ name, text: await patch.patchText(name) });
        }
        catch
        {
            /* One that the server will not serve is one menu entry
               missing rather than a reason for the rest to be. */
        }
    }));

    synth?.toMirror({ type: 'patchinfo', items });
}

function fill (select, names, preferred)
{
    for (const name of names)
        select.add(new Option(name, name, name === preferred,
                              name === preferred));
}

/* A piece menu out of the catalog: an optgroup per section, the title each
 * piece declares, its description as the tooltip. The value stays the
 * filename, because that is what the page fetches and what index.json
 * lists. */
function fillPieces (select, preferred)
{
    for (const group of genGroups)
    {
        if (group.entries.length === 0)
            continue;

        const optgroup = document.createElement('optgroup');

        optgroup.label = group.name;

        for (const e of group.entries)
        {
            const option = new Option(e.name, e.file, e.file === preferred,
                                      e.file === preferred);

            option.title = e.desc;
            optgroup.append(option);
        }

        select.append(optgroup);
    }
}

let onPhone = false;            /* the phone's layout, decided at load */

async function init ()
{
    const [dsps, gens, patchList] = await Promise.all([
        ...['dsp', 'gen'].map((d) => fetch(`${d}/index.json`)
                                         .then((r) => r.json())),
        patch.index(),
    ]);

    dspNames = dsps;
    genNames = gens;
    patchNames = patchList;
    /* Patch mode opens on the ladder: one of the newer graphs, a sound
       that holds for as long as the key does, and cheap to start a note
       on. Not the grand, whose note-on costs about half a 128-frame
       quantum on a desktop, which is a whole one on a phone. */
    fill($('patch'), playableDsps(), 'ladder.dsp');
    fill($('piece'), gens, 'ebb.gen');
    offerLastSession();
    band.bar();
    grow.fill();

    [$('dsp').value, $('gen').value] = await Promise.all([
        fetch(`dsp/${$('patch').value}`).then((r) => r.text()),
        fetch(`gen/${$('piece').value}`).then((r) => r.text()),
    ]);

    /* The piece the menu names, which the box holds until a mode says
       otherwise -- see holdText. */
    textMode = 'piece';
    loadedText = $('gen').value;

    [packsOffered, packsHave] =
        await Promise.all([packs.available(), packs.installed()
                                                   .catch(() => new Map())]);

    /* Offline the site offers nothing, but what is kept is still listed,
       to be seen and removed. */
    if (packsOffered.length === 0)
        packsOffered = [...packsHave.values()];

    drawPacks();

    /* What is in play may have been chosen before the list came. */
    showPackNeed();
    $('packget').addEventListener('click', () =>
        getPacks($('packneed').dataset.packs.split(' ')));

    showKeyChannels();

    keyboard = new Keyboard($('keys'),
                            { onPress: press, onRelease: release });
    /* Who has the keyboard, and the one line on the page that says so.
       Escape hands it back, and lets go of anything it was holding on
       the way -- a note whose key-up is about to land somewhere else. */
    keyfocus = createKeyFocus({ editing: 'source-box',
                                indicator: $('keysstate'),
                                onRelease: releaseKeys });
    keys = new TypingKeys({ press, release, shifted, focus: keyfocus,
                            playable: () => synth !== null });
    keyboard.setLowest(keys.lowest);
    keyboard.fit();
    showRange($('range'), keyboard);

    $('retry').addEventListener('click', () =>
    {
        status('Loading...');
        starting = start();
    });
    $('mic').addEventListener('click', toggleMic);
    routesTable({ rows: $('midirouterows'), add: $('midirouteadd'),
                  onChange: (routes) => midiRoutes.set('machine', routes) });
    midiIn = midiToggle({
        button: $('midi'), status: $('midistatus'), routes: midiRoutes,
        onNoteOn: (note, velocity, targets) => targets === null
            ? press(note, velocity, 'midi')
            : routedPress(note, velocity, targets),
        onNoteOff: (note, targets) => targets === null
            ? release(note, 'midi') : routedRelease(note, targets),
        onPedal: (value, targets) => targets === null
            ? pedal(value) : routedPedalTo(value, targets),
        onControl: midiKnob,
        onPressure: (value, targets) => keyChanarg('Pressure', value, targets),
    });
    midiMap = midiMapView({
        button: $('midilearn'), status: $('midilearnstatus'),
        list: $('midimaps'),
        has: (arg) => params === null || params.channel !== controlChannel() ||
                      params.panel.rows.some((r) => r.id === arg),
    });

    for (const one of document.getElementsByName('paramsas'))
        one.addEventListener('change', () =>
        {
            saveParamsAs(paramGraph(paramChannel()), one.value);
            paramsDrawn = paramsDrawn.catch(() => {}).then(() => showParams());
        });

    /* Learn's control: a row moved that a knob can set. */
    $('params').addEventListener('input', (e) =>
    {
        const id = e.target.closest('.panelrow')?.dataset.row;
        const kind = params?.panel.rows.find((r) => r.id === id)?.kind;

        if (kind === SLIDER || kind === CHOICE)
            midiMap.moved(id);
    });
    cameraIn = cameraToggle({
        button: $('camera'), status: $('camerastatus'), zones: $('camerazones'),
        onNoteOn: (note, velocity) => press(note, velocity, 'camera'),
        onNoteOff: (note) => release(note, 'camera'),
        mode: $('cameramode'), snap: $('camerasnap'),
        /* As a theremin's: a bend and an aux on the note's own voice, which
           thhAction calls NOTE_BEND (3) and NOTE_AUX (4), as hid.js's are. */
        onBend: (note, semitones) =>
        {
            const channel = bendChannel(note);

            if (channel !== null)
                synth?.hid({ kind: 3, channel, note, t: semitones, frame: -1 });
        },
        onAux: (note, aux, value) =>
        {
            const channel = bendChannel(note);

            if (channel !== null)
                synth?.hid({ kind: 4, channel, note, aux, t: value, frame: -1 });
        },
        hint: () => playsPatch() ? ''
            : '; in a piece, notes the piece listens for go into it, where '
              + 'nothing bends them',
        pane: {
            root: $('camerapane'), rows: $('camerarows'), problem: $('cameraformproblem'),
            learn: $('cameralearn'), profile: $('cameraprofile'), apply: $('cameraapply'),
        },
        view: createCameraView({
            canvas: $('cameracanvas'),
            shown: () => panes.visible('cameraview'),
            onOpen: (on) =>
            {
                panes.available('cameraview', on);

                if (on)
                    panes.present('cameraview', { focus: false });
            },
        }),
    });
    /* A patch plays its keys on its own channel; a piece's are its, and
       go in as its input, where no voice of theirs can be bent. */
    hidIn = hidToggle({
        button: $('hid'), status: $('hidstatus'),
        onNoteOn: (note, velocity) => press(note, velocity, 'hid'),
        onNoteOff: (note) => release(note, 'hid'),
        play: (action) =>
        {
            pollSoon();
            synth?.hid(action);
        },
        channel: controlChannel,
        bendChannel,
        controller: (channel) => synth.controller(channel),
        pane: {
            root: $('hidpane'), line: $('hidpaneline'), rows: $('hidrows'),
            pair: $('hidpair'), swap: $('hidswap'), clear: $('hidclear'),
            profile: $('hidprofile'), reload: $('hidreload'),
            file: $('hidfile'), problem: $('hidproblem'),
            form: $('hidform'), formRows: $('hidformrows'),
            formProblem: $('hidformproblem'), learn: $('hidlearn'),
        },
    });
    /* A phone plays as the Index does: the same keys, the same channels. */
    phoneIn = phoneToggle({
        button: $('phone'), status: $('phonestatus'),
        onNoteOn: (note, velocity) => press(note, velocity, 'phone'),
        onNoteOff: (note) => release(note, 'phone'),
        play: (action) =>
        {
            pollSoon();
            synth?.hid(action);
        },
        channel: controlChannel,
        bendChannel,
        controller: (channel) => synth.controller(channel),
        pane: {
            root: $('phonepane'), qr: $('phoneqr'), link: $('phonelink'),
            end: $('phoneend'), again: $('phoneagain'),
            form: $('phoneform'), rows: $('phonerows'), problem: $('phoneformproblem'),
            learn: $('phonelearn'), profile: $('phoneprofile'), apply: $('phoneapply'),
        },
    });
    video = createVideoView({
        canvas: $('videocanvas'), frame: $('videoframe'), patch: $('videopatch'),
        fx: $('videofx'), knobs: $('videoknobs'), status: $('videostatus'),
        full: $('videofull'), delay: () => midiOutUI.delay,
    });
    midiOutUI = new MidiOutControls({
        button: $('midiout'), delay: $('midioutdelay'),
        status: $('midioutstatus'), clock: $('midiclock'),
        instruments: () => piece?.instruments ?? [],
        onChange: showChannels,
    });
    $('midioutdelay').addEventListener('change', () => video.delayed());
    $('showdevices').addEventListener('click', () =>
    {
        if (panes.dismiss?.('devices'))
            return;

        /* In the document both are in the page, and it may be a screen
           away. */
        panes.present('devices', { focus: false });
        $('devices').scrollIntoView({ block: 'nearest' });
    });
    $('mode').addEventListener('change', pickMode);
    $('modefold').addEventListener('change', (e) =>
    {
        $('mode').value = e.target.value;
        $('mode').dispatchEvent(new Event('change'));
    });
    $('modes').addEventListener('change', (e) =>
    {
        $('mode').value = e.target.value;
        $('mode').dispatchEvent(new Event('change'));
    });

    $('load').addEventListener('click', () => loadPatch(true));
    $('patch').addEventListener('change', pickPatch);

    $('loadpiece').addEventListener('click', loadPiece);
    $('newsequence').addEventListener('click', () =>
    {
        picking = putSequence(sequenceText()).catch(() => {});
    });
    $('undo').addEventListener('click', () => undo(true));
    keySelects($('seqroot'), $('seqmood'), chooseSeqKey);
    $('seqpattern').querySelectorAll('button').forEach((button, i) =>
        button.addEventListener('click', () => choosePattern(i + 1)));
    $('seqclear').addEventListener('click', clearPattern);
    $('seqlength').addEventListener('change', chooseLength);
    $('redo').addEventListener('click', () => undo(false));
    $('savepiece').addEventListener('click', savePiece);
    $('share').hidden = !share.canShare();
    $('share').addEventListener('click', shareIt);
    $('gen').addEventListener('input', showShare);
    $('openpiece').addEventListener('click', () => $('openfile').click());
    $('openfile').addEventListener('change', openPiece);
    $('exportmidi').addEventListener('click', exportMidi);
    $('pieceeffect').addEventListener('change', choosePieceEffect);
    $('piece').addEventListener('change', pickPiece);
    $('browsepieces').addEventListener('click', () =>
    {
        $('piecefilter').value = '';
        listPieces('');
        $('piecebrowser').showModal();
        $('piecelist').querySelector('[aria-current]')
            ?.scrollIntoView({ block: 'center' });
    });
    $('piecefilter').addEventListener('input',
                                      () => listPieces($('piecefilter').value));
    $('piecebrowserclose').addEventListener('click',
                                            () => $('piecebrowser').close());

    showLineNumbers(savedLineNumbers());
    followMaster();

    for (const box of document.querySelectorAll('.numbered input'))
        box.addEventListener('change', () =>
        {
            showLineNumbers(box.checked);
            saveLineNumbers(box.checked);
        });

    /* The key channel is one of the channels the row shows, so moving the
       keys moves which line is there. Nothing is loaded by it: where the
       keys go and what a channel sounds like are two questions. */
    $('keychan').addEventListener('change', () =>
        pickChannel(keyChannel(), { chosen: true }));
    $('paramchan').addEventListener('change', () =>
        pickChannel(paramChannel(), { chosen: true }));
    $('parampatch').addEventListener('change', pickPreset);

    for (const [id, kind] of [['tuning12', 0], ['tuningscl', 1],
                              ['tuningkbm', 2], ['tuningnokbm', 3]])
        $(id).addEventListener('click', () =>
        {
            const channel = paramChannel();

            if (kind === 1 || kind === 2)
            {
                tuningAsked = { channel, kind, at: tuningFor(channel) };
                $('tuningfile').accept = kind === 1 ? '.scl' : '.kbm';
                $('tuningfile').click();
                return;
            }

            tune(channel, kind);
        });

    $('tuningfile').addEventListener('change', async () =>
    {
        const file = $('tuningfile').files[0];
        const asked = tuningAsked;

        $('tuningfile').value = '';
        tuningAsked = null;

        if (file === undefined || asked === null)
            return;

        await tune(asked.channel, asked.kind, await file.text(),
                   file.name.replace(/\.[^.]*$/, ''), asked.at);
    });

    /* And the composer's popover, on the same beat. It is a different panel
       over a different thing -- a stage's line in the .gen rather than an
       arg on a channel -- so it polls the instance that holds the piece's
       picture rather than the one that sounds. */
    setInterval(() => composer?.pollParams(), 250);

    $('play').addEventListener('click', () => setPlaying(!isPlaying()));
    $('rewind').addEventListener('click', () => synth.transport('rewind'));

    /* `change' and not `input': a number box fires input on every
       keystroke, so typing 120 over 90 would send 1, then 12, then 120 --
       two tempo commands nobody asked for, the first of them below the
       range. */
    $('tempo').addEventListener('change', setTempo);
    $('speed').addEventListener('input', setSpeed);

    $('down').addEventListener('click', () => keys.shift(-1));
    $('up').addEventListener('click', () => keys.shift(1));

    window.addEventListener('keydown', (e) =>
    {
        /* Undo and redo of the piece, except where a box has its own. */
        if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'z' &&
            !e.target.closest?.('input:not([type="range"]), textarea, source-box, [contenteditable]'))
        {
            e.preventDefault();
            undo(!e.shiftKey);
            return;
        }

        keys.keyDown(e);
    });
    window.addEventListener('keyup', (e) => keys.keyUp(e));
    window.addEventListener('blur', releaseKeys);

    /* A screen with room for the source next to the keys opens it; one
       without keeps it folded, since on a phone it is most of the page.
       Asked once, at load: this is a starting point and not a rule, and
       the fold is the reader's from here on. */
    if (matchMedia('(min-width: 60em)').matches)
        $('patchsource').open = $('piecesource').open = true;

    /* And the parameters the other way round. On a phone they are a
       screen and more of sliders between the chrome and the keys, so the
       keys were a scroll away in every mode; folded, the summary says
       they are there. The piece's picture too, whose stages are too small
       to read at a phone's width. The same two shapes style.css calls
       small: narrow, and a phone held sideways. */
    if (matchMedia('(max-width: 40em), (max-height: 30em)').matches)
        $('paramview').open = $('composerview').open = false;

    /* The phone's fold over the tempo, speed and clock (style.css). */
    $('more').addEventListener('click', () =>
    {
        const open = $('transport').classList.toggle('more');

        $('more').setAttribute('aria-expanded', String(open));
    });

    dropTiledLayouts();

    /* A phone or not is decided at load, for what only a phone does. */
    const forced = new URLSearchParams(location.search).get('phone') === '1';

    onPhone = forced || matchMedia(PHONE).matches;
    showMenu();
    showPanesMenu();
    makeFrame(forced);

    /* And the mode the select is showing, applied to what has just been
       built. The markup cannot be the answer: it is one arrangement and
       there are four modes, and the page opens on whichever one the
       select says -- so the chrome and the panes are put right here,
       once, by the same function that puts them right on every change.
       With no synth yet it does nothing else. */
    await pickMode();

    /* Four times a second, or each frame as pollSoon asks, one at a time.
       Only while the panel is in front of somebody, which is what the
       layout above answers -- so it is started after there is one. */
    let polled = 0;
    const pollEachFrame = (t) =>
    {
        levels.tick(t);

        if (t < pollFastUntil || t - polled >= 250)
        {
            polled = t;
            pollParams().finally(() => requestAnimationFrame(pollEachFrame));
        }
        else
            requestAnimationFrame(pollEachFrame);
    };

    requestAnimationFrame(pollEachFrame);

    /* The two popovers, out of the areas and over them. Each is placed
       beside the box on a canvas that asked for it, in page coordinates,
       and an area is a box that scrolls -- so a popover left inside one
       would be clipped by it the moment it reached the edge. */
    panes.overlay().append($('composerparams'), $('nodemenu'));

    /* A piece from a link, last: it goes over what the page opened on, and
       is what the synth then loads. */
    addEventListener('hashchange', followLink);
    followLink();
    starting = picking.then(start);
}

offerInstall($('install'));

/* After init, whose fetches are done by then -- see offline.js. A new
   version takes over by itself until something has been pressed; after
   that it waits for the button. */
init().catch((e) =>
{
    status(`The page could not load: ${e.message}. Reload to try again.`,
           true);
    throw e;
}).finally(() =>
    keepOffline({
        idle: () => starting,
        busy: () => pressedOnce,
        offer: (go) =>
        {
            $('update').hidden = false;
            $('update').onclick = async () =>
            {
                $('update').disabled = true;

                if (!await go())
                {
                    status('Close thinksynth\'s other tabs and windows, ' +
                           'then Update.', true);
                    $('update').disabled = false;
                }
            };
        },
    }).catch((e) => console.warn('no offline copy:', e)));
