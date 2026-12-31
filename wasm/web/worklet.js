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
 * worklet.js -- the synth and the composer scheduler, on the audio thread.
 *
 * One processor, one module, one synth, one transport. The main thread
 * fetches the wasm and posts its bytes here (host.js says why the bytes and
 * not a compiled module); this compiles and instantiates them, since a
 * worklet cannot fetch. After that everything is messages -- load a .dsp or
 * a .gen, a key down, a knob moved, Play -- and process() asks the synth
 * for each 128-frame quantum, which is where the transport is stepped too.
 *
 * What a message means is engine.js's, not this file's: the mirror is
 * another instance of this module fed the same stream, and one switch over
 * message types is what makes "the same stream" mean the same thing on
 * both. What is left here is the worklet's own -- instantiating,
 * rendering, and the tape.
 *
 * The traffic the other way is the tape: what the scheduler delivered, the
 * transport's position, and the epoch a rewind bumps. It goes in batches
 * rather than per quantum -- a quantum is 2.7 ms and a piano roll does not
 * want 375 messages a second -- which costs the page at most TAPE_EVERY
 * quanta of freshness and costs a composed note nothing, since the note
 * sounded here.
 *
 * No SharedArrayBuffer, so none of the cross-origin isolation it demands:
 * two threads, messages between them, which is the shape the desktop
 * already has (docs/JAM.md).
 */

import createThinkWeb from './thinkweb.js';
import { apply, asks } from './engine.js';
import { drain, loadErrors } from './tape.js';

/* How many 128-frame quanta between posts to the page: 43 ms at 48 kHz. */
const TAPE_EVERY = 16;

/* And between batches to the video worker: 11 ms at 48 kHz. A frame is
   drawn only once its audio has arrived, so this is part of how late a
   picture can be. */
const VIDEO_EVERY = 4;

/* thinkweb.cpp's video record, in doubles. */
const VIDEO_RECORD = 11;

/* process() calls counted by whole milliseconds taken, the last bin
   holding everything slower. */
const TOOK_BINS = 8;

/* The glue asks for the time now and then; a worklet has no performance
   object to ask. Not currentTime: it stands still through a process()
   call, and a late joiner's catch-up budget (thinkweb.cpp, catchUp) is
   time spent inside one. */
globalThis.performance ??= { now: () => Date.now() };

/* And it asks for entropy. An AudioWorkletGlobalScope is not a window and
   not a worker, so it has no `crypto' either -- and the module reaches for
   one before the first note: thcScheduler's constructor draws its master
   seed from g_random_int, which is std::random_device, which is getentropy.
 *
 * Math.random is enough for what that seed is. It is the seed of a piece
 * that pinned none, whose one requirement is to differ between runs; a
 * piece that pins one never looks. Nothing in this module is cryptographic.
 * (When there are peers, an unpinned seed will have to be agreed rather
 * than drawn -- two peers composing from different seeds are playing
 * different pieces -- but that is a message, and this module has none.) */
globalThis.crypto ??= {
    getRandomValues (view)
    {
        for (let i = 0; i < view.length; i++)
            view[i] = Math.random() * 0x100000000;

        return view;
    },
};

class ThinkProcessor extends AudioWorkletProcessor
{
    constructor ()
    {
        super();

        this.M = null;
        this.aligned = false;   /* the module's frames put on ours */
        this.early = [];        /* messages that arrived before the module */
        this.handled = [];      /* [cmd, frame] for the mirror (host.js) */
        this.quanta = 0;        /* since the last post to the page */
        this.edits = 0;         /* tw_edit_count when last told */
        this.channelsSaid = ''; /* what was on the channels when last told */
        this.catchQuanta = 0;   /* ended with tw_catching set */
        this.events = [];
        this.keys = [];         /* played since the last post (drainKeys) */

        /* The probes armed here, by slot, and what each has published
           since the last batch. A probe is a tap on one arg of one node
           of whatever is loaded on a channel; the page displays it. */
        this.probes = new Set();
        this.taps = new Map();

        /* The live input. `micPtr' is where in the heap a quantum of capture
           goes, asked for once (thinkweb.cpp, tw_capture_buffer); `micCap' is
           how many frames fit. Both stay 0 until the module is up. */
        this.micPtr = 0;
        this.micCap = 0;

        /* A take being recorded (record): the output, interleaved, a
           second at a time to the page, from the first quantum the
           transport runs; and a mark for every run of the transport in
           it -- the first, and one after each rewind or load -- of the
           frame of the take that run's transport time `now' was at. */
        this.take = null;

        /* And how loud it was, since the last batch went to the page.
         *
         * A meter, and it earns its place: the browser's automatic gain
         * control is switched off on purpose (mic.js), so what arrives is
         * whatever the room and the hardware give -- ten to twenty times
         * quieter than the synth channel a vocoder is usually driven by, and
         * different on every machine. The graph's answer is a gain knob, and a
         * gain knob with nothing to aim by is a guess. Computed here, where
         * the samples already are, rather than through a wasm call the page
         * has no thread to make. */
        this.micPeak = 0;

        /* What process() has cost since the last batch, against the
           length of the quantum each call renders. The browser keeps no
           xrun count a page can read, so this is the nearest thing to
           one. */
        this.budgetMs = 0;
        this.overBudget = 0;
        this.slowestMs = 0;
        this.took = new Uint16Array(TOOK_BINS);

        /* The smallest step the clock has taken between two calls' starts,
           and the last start. */
        this.clockStepMs = Infinity;
        this.lastStart = Infinity;

        /* The picture's feed (thinkweb.cpp, tw_video), posted straight to
           the video worker on a port of its own, not through the page's
           thread; and what the worker was last told of the channels and
           knobs. */
        this.videoPort = null;
        this.videoQuanta = 0;
        this.videoChannels = null;
        this.videoKnobs = 0;

        this.epoch = 0;         /* the epoch this.events belong to */
        this.port.onmessage = (e) => this.receive(e.data);

        /* A message this side could not take -- a module that did not
           survive the trip -- arrives as this rather than as a message, and
           unheard it would leave the page waiting for a `ready' forever. */
        this.port.onmessageerror = () => this.port.postMessage(
            { type: 'error', text: 'a message to the worklet could not be ' +
                                   'received' });
    }

    /* A worklet's errors go nowhere the page can see, so they are sent. */
    async start (m)
    {
        try
        {
            await this.instantiate(m);
        }
        catch (e)
        {
            this.port.postMessage({ type: 'error', text: String(e) });
        }
    }

    async instantiate ({ bytes, windowlen })
    {
        const log = (text) => this.port.postMessage({ type: 'log', text });

        /* The glue would fetch the .wasm itself; handed this, it does not.
           A compile that fails never calls done(), and the glue would wait
           for it for ever, so the failure is reported from here. */
        const M = await createThinkWeb({
            instantiateWasm: (imports, done) =>
            {
                WebAssembly.instantiate(bytes, imports)
                    .then((r) => done(r.instance, r.module))
                    .catch((e) => this.port.postMessage(
                        { type: 'error',
                          text: `the wasm did not compile: ${e}` }));

                return {};
            },
            print: log,
            printErr: log,
        });

        const took = M._tw_create(sampleRate, windowlen, 128);

        /* A growth step is too slow for a quantum: asked of the mirror
           (thinkweb.cpp, tw_grow_mode). */
        M._tw_grow_mode(2);

        /* Hearing too: asked of the page's ear worker (ear.js), and a
           gen::graft generation, which is seconds. */
        M._tw_ear_mode(2);
        M._tw_graft_mode(2);

        /* Asked for once, and once is enough: it is an address inside the
           wasm memory, and growing that appends pages rather than moving
           what is already there. What does change on a grow is the JS view,
           `HEAPF32', which process() re-reads every quantum already. */
        this.micPtr = M._tw_capture_buffer();
        this.micCap = M._tw_capture_capacity();

        this.M = M;
        this.epoch = M._tw_epoch();
        this.port.postMessage({ type: 'ready', windowlen: took, sampleRate });

        for (const m of this.early.splice(0))
            this.receive(m);
    }

    receive (m)
    {
        if (m.type === 'start')
        {
            this.start(m);
            return;
        }

        if (m.type === 'record')
        {
            if (m.on && this.take === null)
                this.take = { buf: null, fill: 0, frames: 0, epoch: null,
                              marks: [] };
            else if (!m.on && this.take !== null)
            {
                /* The notes it heard so far first: the page keeps the
                   take on `done', and takes no notes after. */
                if (this.M !== null &&
                    (this.events.length > 0 || this.keys.length > 0))
                    this.postTape();

                this.postTake(true);
                this.take = null;
            }

            return;
        }

        if (this.M === null)
        {
            this.early.push(m);
            return;
        }

        if (m.cmd !== undefined)
            this.handled.push([m.cmd, this.M._tw_next_window()]);

        if (apply(this.M, m, {
                loaded: (id, ok) =>
                    this.port.postMessage({ type: 'loaded', id, ok }),
                /* More than ok: a refusal has a reason, and a patch that
                   loaded has a document the page reads its title off. */
                patched: (id, ok, why, json) =>
                    this.port.postMessage({ type: 'patched', id, ok, why,
                                            json }),
                piece: (id, ok) =>
                    this.port.postMessage({ type: 'piece', id,
                                            ...this.piece(ok) }),
                /* A log and not an `error': that one is the start
                   failing, and rejects the page's promise. */
                log: (text) =>
                    this.port.postMessage({ type: 'log',
                                            text: `worklet: ${text}` }),
            }))
            return;

        /* What a Valve Index controller plays on a channel: its patch's
           controller block and the args it has (thinkweb.cpp,
           tw_controller). A question, like the panel's. */
        if (m.type === 'controller')
        {
            this.port.postMessage({
                type: 'controller', id: m.id,
                json: this.M.ccall('tw_controller', 'string', ['number'],
                                   [m.channel]),
            });
            return;
        }

        /* A parameter panel, read off whatever is on the channel now.
         *
         * A question and not a command, so it is answered rather than
         * applied, and only this instance is asked: what the page draws is
         * what the thing that sounds holds. An edit of one goes the other
         * way, through engine.js, because that is a command.
         *
         * Two answers, and the difference between them is the whole reason
         * a panel carries a shape. `panel' is the description -- the rows,
         * what each is worth, which group it is in -- read once when the
         * panel appears. `panelvalues' is the numbers, polled while it is
         * up, and it carries the shape so that the page knows when the
         * description it drew from has stopped being true.
         */
        if (m.type === 'growntext')
        {
            this.port.postMessage({
                type: 'growntext', id: m.id,
                text: this.M.ccall('tw_grown_text', 'string', ['string'],
                                   [m.instrument]),
            });
            return;
        }

        /* What the ear worker heard for one of this scheduler's
           requests. */
        if (m.type === 'heard')
        {
            this.M.ccall('tw_ear_answer', null,
                         ['number', 'number', 'number', 'string'],
                         [m.ticket, m.ok ? 1 : 0, m.distance, m.tuned]);
            return;
        }

        /* What the ear worker bred for one of this scheduler's
           generations. */
        if (m.type === 'bred')
        {
            this.M.ccall('tw_graft_answer', null,
                         ['number', 'number', 'string', 'string', 'number',
                          'string'],
                         [m.ticket, m.ok ? 1 : 0, m.flock, m.champion,
                          m.depth, m.why]);
            return;
        }

        /* What the mirror grew for one of this scheduler's requests. */
        if (m.type === 'grown')
        {
            this.M.ccall('tw_grow_answer', null,
                         ['number', 'string', 'string', 'string'],
                         [m.ticket, m.grown, m.what, m.why]);
            return;
        }

        if (m.type === 'panel')
        {
            const shape = this.M._tw_panel_open(m.kind, m.a, m.b) >>> 0;

            this.port.postMessage({
                type: 'panel', id: m.id, shape,
                json: shape === 0
                    ? '' : this.M.UTF8ToString(this.M._tw_panel_json()),
            });

            return;
        }

        if (m.type === 'panelvalues')
        {
            /* The shape first: it rebuilds from live state, which is what
               makes the values below the current ones. */
            const shape = this.M._tw_panel_shape() >>> 0;
            const values = [];

            for (let row = 0; row < m.rows; row++)
                values.push(this.M._tw_panel_value(row));

            this.port.postMessage({ type: 'panelvalues', id: m.id, shape,
                                    values });

            return;
        }

        /* What is on a channel and whether it has been edited since it
         * was read.
         *
         * A question, like the panel above and for the same reason: what
         * the page draws is what the thing that sounds holds. The edits
         * that make it dirty are commands and have already been applied on
         * both instances by the time anybody asks.
         */
        if (m.type === 'patchstate')
        {
            this.port.postMessage({
                type: 'patchstate', id: m.id,
                json: this.M.ccall('tw_patch_json', 'string', ['number'],
                                   [m.channel]),
            });

            return;
        }

        /* What the engine has on each of the sixteen channels the page
         * offers, by its graph's name; "" for nothing. Asked of the
         * instance that sounds, since that is the one keys reach.
         */
        if (m.type === 'onchannels')
        {
            this.port.postMessage({ type: 'onchannels', id: m.id,
                                    ...this.channels() });
            return;
        }

        /* The piece's text with its `tempo' statement set.
         *
         * Made here because this is where the document is -- tw_piece_load
         * wrote it, and thcGenEdit reads and writes the file it wrote --
         * and made in the mirror too, which holds its own copy and is the
         * one the canvas describes (mirror.js). The scheduler is not
         * touched: what is heard came from the stamped tempo command, and
         * this is the other half, which is the text a reload would come
         * back at.
         *
         * "" when the edit was refused, which the page reads as "leave the
         * box alone". */
        /* One stage's param set in a text that is not this instance's
         * piece: the edit a room page's own peer made, applied to the
         * document as it now stands. "" when the writer refused it. */
        if (m.type === 'genparam')
        {
            this.port.postMessage({
                type: 'genparam', id: m.id,
                text: this.M.ccall('tw_gen_set_param', 'string',
                                   ['string', 'string', 'number', 'string',
                                    'string'],
                                   [m.text, m.chain, m.stage, m.param,
                                    m.valueText]),
            });

            return;
        }

        /* The chains as the text now says them, after param edits the
         * piece description was not read again for (bandview.js). */
        if (m.type === 'chains')
        {
            this.port.postMessage({
                type: 'chains', id: m.id,
                chains: JSON.parse(this.M.UTF8ToString(
                    this.M._tw_piece_chains_json())),
                sections: JSON.parse(this.M.UTF8ToString(
                    this.M._tw_piece_sections_json())),
            });

            return;
        }

        /* Several edits as one, in a text given (thinkweb.cpp, tw_gen_ops):
         * a band's player added or taken out. "" when one was refused. */
        if (m.type === 'genops')
        {
            this.port.postMessage({
                type: 'genops', id: m.id,
                text: this.M.ccall('tw_gen_ops', 'string',
                                   ['string', 'string'], [m.text, m.ops]),
                why: this.M.ccall('tw_gen_ops_why', 'string'),
            });

            return;
        }

        /* A stage added behind a chain's others, in a text given: what
         * the band puts behind a player for its pad (bandview.js). ""
         * when refused. */
        if (m.type === 'genaddstage')
        {
            this.port.postMessage({
                type: 'genaddstage', id: m.id,
                text: this.M.ccall('tw_gen_add_stage', 'string',
                                   ['string', 'string', 'string', 'string',
                                    'string', 'string'],
                                   [m.text, m.chain, m.stage, m.category,
                                    m.plugin, m.params]),
            });

            return;
        }

        /* A chain's own seed set, or taken out, in a text given: another
         * take of a band's player (bandview.js). "" when refused. */
        if (m.type === 'genseed')
        {
            this.port.postMessage({
                type: 'genseed', id: m.id,
                text: this.M.ccall('tw_gen_set_chain_seed', 'string',
                                   ['string', 'string', 'number', 'number'],
                                   [m.text, m.chain, m.pin ? 1 : 0,
                                    m.seed]),
            });

            return;
        }

        /* One stage moved within its chain, in a text given: the edit a
         * stage box dropped on the canvas makes. "" when refused. */
        if (m.type === 'genmove')
        {
            this.port.postMessage({
                type: 'genmove', id: m.id,
                text: this.M.ccall('tw_gen_move_stage', 'string',
                                   ['string', 'string', 'number', 'number'],
                                   [m.text, m.chain, m.from, m.to]),
            });

            return;
        }

        /* An instrument on another graph, in a text given: the edit a
         * room's instrument picker makes. "" and a reason when refused. */
        if (m.type === 'geninstrument')
        {
            this.port.postMessage({
                type: 'geninstrument', id: m.id,
                text: this.M.ccall('tw_gen_set_instrument', 'string',
                                   ['string', 'string', 'string'],
                                   [m.text, m.name, m.dsp]),
                why: this.M.ccall('tw_gen_set_instrument_why', 'string'),
            });

            return;
        }

        /* The piece's effect on the mix, in a text given. */
        if (m.type === 'geneffect')
        {
            this.port.postMessage({
                type: 'geneffect', id: m.id,
                text: this.M.ccall('tw_gen_set_effect', 'string',
                                   ['string', 'string'], [m.text, m.dsp]),
            });

            return;
        }

        /* A knob's value in a text given, for a room's document. */
        if (m.type === 'genknob')
        {
            this.port.postMessage({
                type: 'genknob', id: m.id,
                text: this.M.ccall('tw_gen_set_knob', 'string',
                                   ['string', 'string', 'number'],
                                   [m.text, m.name, m.value]),
            });

            return;
        }

        /* A chain frozen into a text given: what this instance heard it
         * play, as a new chain beside it (thcFreeze.h). "" and a reason
         * when there was nothing to freeze. */
        /* Where a search starts, as this realm plays it. */
        if (m.type === 'evolvespec')
        {
            this.port.postMessage({
                type: 'evolvespec', id: m.id,
                ...JSON.parse(this.M.ccall('tw_evolve_spec', 'string',
                                           ['string', 'string'],
                                           [m.instrument, m.toward])),
            });
            return;
        }

        /* An instrument's graph written into a text given as its
           `dsp { }': the composer view's Keep. */
        if (m.type === 'geninline')
        {
            const text = this.M.ccall('tw_gen_set_inline', 'string',
                                      ['string', 'string', 'string'],
                                      [m.text, m.instrument, m.body]);

            this.port.postMessage({
                type: 'geninline', id: m.id, text,
                why: this.M.ccall('tw_gen_set_inline_why', 'string'),
            });

            return;
        }

        if (m.type === 'genfreeze')
        {
            const text = this.M.ccall('tw_gen_freeze', 'string',
                                      ['string', 'number', 'number'],
                                      [m.text, m.chain, m.bars]);

            this.port.postMessage({
                type: 'genfreeze', id: m.id, text,
                why: this.M.ccall('tw_gen_freeze_why', 'string'),
            });

            return;
        }

        /* One chain's level in one section, in a text given: the edit an
         * arrangement cell makes, for a room's document. */
        if (m.type === 'gensection')
        {
            this.port.postMessage({
                type: 'gensection', id: m.id,
                text: this.M.ccall('tw_gen_set_section', 'string',
                                   ['string', 'string', 'string', 'number'],
                                   [m.text, m.section, m.chain, m.level]),
            });

            return;
        }

        /* The session grid: the form of a text given, an edit made to
         * it, a click's level, and the model let go of for another piece
         * (thinkweb.cpp, tw_session_*). */
        if (m.type === 'session')
        {
            this.port.postMessage({
                type: 'session', id: m.id,
                grid: JSON.parse(this.M.ccall('tw_session_json', 'string',
                    ['string', 'number', 'number'],
                    [m.text, m.playing, m.cued])),
            });

            return;
        }

        if (m.type === 'sessionedit')
        {
            const e = m.edit;

            this.port.postMessage({
                type: 'sessionedit', id: m.id,
                ...JSON.parse(this.M.ccall('tw_session_edit', 'string',
                    ['string', 'number', 'string', 'string', 'string',
                     'string', 'string', 'number', 'number', 'number'],
                    [m.text, e.kind, e.section ?? '', e.row ?? '',
                     e.name ?? '', e.length ?? '', e.after ?? '',
                     e.value ?? 1, e.set === false ? 0 : 1,
                     m.confirmed ? 1 : 0])),
            });

            return;
        }

        if (m.type === 'sessiontoggle')
        {
            this.port.postMessage({
                type: 'sessiontoggle', id: m.id,
                value: this.M.ccall('tw_session_toggle', 'number',
                                    ['string', 'string', 'string'],
                                    [m.text, m.section, m.chain]),
            });

            return;
        }

        if (m.type === 'levels')
        {
            this.port.postMessage({
                type: 'levels', id: m.id,
                levels: m.channels.map((c) =>
                {
                    const value = this.M._tw_level(c);

                    return value < 0 ? null
                        : { value, home: this.M._tw_level_home(c),
                            driven: this.M._tw_level_driven(c) !== 0 };
                }),
            });

            return;
        }

        if (m.type === 'sessionforget')
        {
            this.M._tw_session_forget();
            return;
        }

        if (m.type === 'settempo')
        {
            this.port.postMessage({
                type: 'settempo', id: m.id,
                text: this.M.ccall('tw_piece_set_tempo', 'string',
                                   ['number'], [m.bpm]),
            });

            return;
        }

        /* The bytes a Save would write for a channel, and the note that
         * they were kept.
         *
         * A question and then a command, because that is what they are: a
         * page that asked what a Save would write and then thought better
         * of it has not saved anything. Both of this instance, which is
         * the one that sounds and therefore the one whose values are the
         * ones worth writing down.
         */
        if (m.type === 'tune')
        {
            this.port.postMessage({
                type: 'tune', id: m.id,
                why: this.M.ccall('tw_tune', 'string',
                                  ['number', 'string', 'number', 'string',
                                   'string'],
                                  [m.channel, m.dsp ?? '', m.kind,
                                   m.text ?? '', m.fallback ?? '']),
            });

            return;
        }

        if (m.type === 'pitchof')
        {
            this.port.postMessage({
                type: 'pitchof', id: m.id,
                pitch: this.M.ccall('tw_pitch_of', 'number',
                                    ['number', 'number'], [m.channel, m.key]),
            });

            return;
        }

        if (m.type === 'tuningof')
        {
            this.port.postMessage({
                type: 'tuningof', id: m.id,
                tuning: JSON.parse(this.M.ccall('tw_tuning_json', 'string',
                                                ['number'], [m.channel])),
            });

            return;
        }

        if (m.type === 'patchcompose')
        {
            this.port.postMessage({
                type: 'patchcompose', id: m.id,
                text: this.M.ccall('tw_patch_compose', 'string',
                                   ['number', 'string'],
                                   [m.channel, m.stamp ?? '']),
            });

            return;
        }

        if (m.type === 'patchforget')
        {
            this.M._tw_patch_forget(m.channel);
            return;
        }

        if (m.type === 'patchsaved')
        {
            this.M.ccall('tw_patch_saved', 'number', ['number', 'string'],
                         [m.channel, m.name ?? '']);

            return;
        }

        if (m.type === 'piecefile')
        {
            this.M.ccall('tw_gen_file', 'number', ['string', 'string'],
                         [m.name, m.text]);

            return;
        }

        /* The catalog the page's piece menu is drawn from: every .gen
           handed over above, by the category each declares. Read through
           thcGenEdit, which is what the Composer edits a piece with, so
           the menu here and the Composer's Open are the same list. */
        if (m.type === 'gens')
        {
            this.port.postMessage({
                type: 'gens', id: m.id,
                catalog: JSON.parse(this.M.ccall('tw_gens_json', 'string',
                                                 [], [])),
            });

            return;
        }

        /* The catalog the page's instrument menus are drawn from: every
           .dsp this module has been handed, by group, with the title and
           the description its author wrote. The module scans its own copy
           of them -- they are files here, under /dsp -- so this is the
           reading the desktop does, not a second one in JavaScript. */
        if (m.type === 'dsps')
        {
            this.port.postMessage({
                type: 'dsps', id: m.id,
                catalog: JSON.parse(this.M.ccall('tw_dsps_json', 'string',
                                                 [], [])),
            });

            return;
        }

        /* The first-run configuration: what belongs on a channel nothing
           has aimed, and how many distinct answers there are. The rule is
           the module's (src/PatchSet.h); the page fetches what it names. */
        if (m.type === 'patchdefaults')
        {
            const names = [];

            for (let c = 0; c < this.M._tw_patch_default_count(); c++)
                names.push(this.M.ccall('tw_patch_default', 'string',
                                        ['number'], [c]));

            this.port.postMessage({ type: 'patchdefaults', id: m.id, names });

            return;
        }

        if (m.type === 'patchdefault')
        {
            this.port.postMessage({
                type: 'patchdefault', id: m.id,
                name: this.M.ccall('tw_patch_default', 'string', ['number'],
                                   [m.channel]),
                amp: this.M._tw_patch_default_amp(m.channel),
            });

            return;
        }

        /* A tap, armed on this thread -- which is the GUI thread and the
           audio thread at once here, so the call that resolves the node
           and the call that drains the ring are on the same one. */
        if (m.type === 'probe')
        {
            const slot = this.M.ccall('tw_probe_arm', 'number',
                                      ['number', 'string', 'string'],
                                      [m.channel, m.node, m.arg]);

            if (slot >= 0)
                this.probes.add(slot);

            this.port.postMessage({
                type: 'probed', id: m.id, slot,
                why: this.M.UTF8ToString(this.M._tw_probe_why()),
            });

            return;
        }

        if (m.type === 'unprobe')
        {
            this.M._tw_probe_disarm(m.slot);
            this.probes.delete(m.slot);
            this.taps.delete(m.slot);
            return;
        }

        /* The worklet's own. Everything sent before this has been
           handled -- and everything delivered before it has been posted,
           which is the half a tape needs: the batch in hand may be short
           of TAPE_EVERY and would otherwise wait for a quantum that is
           not coming. */
        /* MIDI out (twMidiOut): this instance alone, so the mirror goes on
           playing every MIDI instrument's dsp and composes the same. The
           page's output ports, or none; a route for one pattern. */
        if (m.type === 'midiports')
        {
            this.M.ccall('tw_midiout_ports', 'number',
                         ['string', 'number', 'number'],
                         [m.names.join('\n'), m.enabled ? 1 : 0,
                          m.generation ?? 0]);
            this.postMidi();
            this.postMidiState();
            return;
        }

        if (m.type === 'midiclock')
        {
            this.M._tw_midiout_clock(m.on ? 1 : 0);
            return;
        }

        if (m.type === 'midiroute')
        {
            this.M.ccall('tw_midiout_route', 'number', ['string', 'string'],
                         [m.pattern, m.to]);
            this.postMidi();
            this.postMidiState();
            return;
        }

        /* On, with the worker's port and the MIDI delay a device's
           channel is heard by; or off. */
        if (m.type === 'video')
        {
            const was = this.videoPort;

            this.videoPort = m.on ? m.port ?? this.videoPort : null;
            if (was !== null && was !== this.videoPort)
                was.close();
            this.videoQuanta = 0;
            this.videoChannels = null;
            this.videoDelay = m.delayMs ?? 0;
            this.M._tw_video(this.videoPort !== null ? 1 : 0, this.videoDelay);

            /* The worker asks again for what is down each time it opens a
               patch, which starts it with nothing held; asked on this port,
               the answer cannot overtake the open. */
            if (m.port)
                m.port.onmessage = (e) =>
                {
                    if (e.data?.type === 'resend' && this.videoPort === m.port)
                        this.M._tw_video(1, this.videoDelay);
                };
            return;
        }

        if (m.type === 'ping')
        {
            this.postTape();
            this.port.postMessage({ type: 'pong', id: m.id });
        }
    }

    /* What the picture draws from since the last batch: the notes, what
       the sound says and the knobs' values, up to the frame the audio has
       been generated to; and the channels and knob names, when they have
       changed. Copies, handed over rather than cloned. */
    postVideo ()
    {
        const M = this.M, port = this.videoPort;
        const drawn = M._tw_video_channel_list();
        const now = M.HEAPU8.subarray(drawn, drawn + M._tw_engine_channels());
        const was = this.videoChannels;

        if (was === null || now.some((on, c) => on !== was[c]))
        {
            this.videoChannels = now.slice();
            port.postMessage({ type: 'channels',
                               list: [...now.keys()].filter((c) => now[c]) });
        }

        const names = M._tw_video_knob_names();

        if (names !== 0)
        {
            const list = M.UTF8ToString(names).split('\n').filter((n) => n !== '');

            this.videoKnobs = list.length;
            port.postMessage({ type: 'knobs', names: list });
        }

        const at = M._tw_video_notes() >>> 3;
        const notes = M.HEAPF64.slice(at, at + M._tw_video_take() * VIDEO_RECORD);

        M._tw_video_clear();

        const channels = M._tw_video_inputs();
        const q = (M._tw_video_input_buffer() >>> 2) + 4 + channels;
        const inputs = M.HEAPF32.slice(q - 4 - channels, q);
        const knobs = M.HEAPF32.slice(q, q + this.videoKnobs);

        port.postMessage({ type: 'batch', frame: M._tw_frame(), notes, inputs, knobs },
                         [notes.buffer, inputs.buffer, knobs.buffer]);
    }

    /* What the page needs to draw a piece: its name, and the number and
       name of each knob it declared.
     *
       Two fields, where there were seven. What a knob *is* -- its label,
       its range, the resolution worth showing it at -- is a panel now
       (src/KnobPanel.cpp), asked for like any other and drawn by panel.js;
       what is left here is the pairing a command needs, which is the one
       thing a panel row is not enough for on its own. A page holding a
       peer's `knob 3' has to find row "3"; a preset naming `@warmth' has to
       find the number. */
    piece (ok)
    {
        if (!ok)
            return { errors: loadErrors(this.M), name: '', description: '',
                     effect: '', tempo: 0, beats: false,
                     knobs: [], instruments: [], listens: [], sinks: [],
                     chains: [], scales: [], sections: [] };

        /* Off the panel, so there is one answer to "which knobs are shown"
           rather than two that have to agree. Hidden knobs keep their
           numbers and get no row. */
        const knobs = [];

        if (this.M._tw_panel_open(1 /* thPanel::KNOB */, 0, 0) !== 0)
            for (const row of JSON.parse(
                     this.M.UTF8ToString(this.M._tw_panel_json())).rows)
                knobs.push({ knob: Number(row.id), name: row.knob });

        /* The instruments by name with the channel each was given, which
           is what a seat is; and the channels the piece takes `input
           midi' on, which is where a seat's keys go into the piece rather
           than straight onto its channel. */
        const instruments = [];

        for (let i = 0; i < this.M._tw_instrument_count(); i++)
            instruments.push({
                name: this.M.UTF8ToString(this.M._tw_instrument_name(i)),
                /* The .dsp it plays, which is what ties a file in the
                   document to a channel in the synth. */
                dsp: this.M.UTF8ToString(this.M._tw_instrument_dsp(i)),
                channel: this.M._tw_instrument_channel(i),
                /* The device it names, and where it plays now. */
                midi: this.M.UTF8ToString(this.M._tw_instrument_midi(i)),
                midiState: this.M.UTF8ToString(
                    this.M._tw_instrument_midi_state(i)),
            });

        const listens = [];

        for (let c = 0; c < this.M._tw_engine_channels(); c++)
            if (this.M._tw_listens(c))
                listens.push(c);

        /* And the channels its sinks name that it put no instrument of
           its own on: the ones the page has to aim, or the piece is
           composed and nothing sounds. */
        const sinks = [];

        for (let i = 0; i < this.M._tw_sink_count(); i++)
            sinks.push(this.M._tw_sink_channel(i));

        /* Live MIDI input its instruments take, for midi.js's piece
           layer. */
        const routes = this.M.UTF8ToString(this.M._tw_midi_routes())
            .split('\n').filter((l) => l !== '').map((l) =>
            {
                const [midi, engine, lo, hi] = l.split(' ').map(Number);

                return { midi, engine, lo, hi };
            });

        return {
            errors: [],
            routes,
            name: this.M.UTF8ToString(this.M._tw_piece_name()),
            description: this.M.UTF8ToString(this.M._tw_piece_description()),
            effect: this.M.UTF8ToString(this.M._tw_piece_effect()),
            seeded: this.M._tw_piece_seeded() !== 0,
            seed: this.M._tw_seed(),

            /* What it is running at, and whether that reaches it: the
               tempo scales beat-valued durations and nothing else, so a
               piece written in seconds is one the control cannot move.
               The page offers it where it means something, which is the
               rule the desktop Composer follows with the same question. */
            tempo: this.M._tw_tempo(),
            beats: this.M._tw_uses_beats() !== 0,

            /* And how fast the clock is running, which a load does not
               reset: it is what the listener asked for rather than
               anything this piece says. */
            speed: this.M._tw_speed_now(),
            knobs,
            instruments,
            listens,
            sinks,

            /* The chains and scales as the text says them, for the band. */
            chains: JSON.parse(this.M.UTF8ToString(
                this.M._tw_piece_chains_json())),
            scales: JSON.parse(this.M.UTF8ToString(
                this.M._tw_piece_scales_json())),
            sections: JSON.parse(this.M.UTF8ToString(
                this.M._tw_piece_sections_json())),
        };
    }

    process (inputs, outputs)
    {
        const out = outputs[0];

        if (this.M === null || out.length === 0)
            return true;

        /* Date.now, because it is the only clock here: neither Chromium nor
           Firefox gives this scope a performance object (the one above
           reads currentTime, which stands still inside a call). Its
           resolution is a whole millisecond, so one call reads as the
           floor or the ceiling of what it took -- right on average, off by
           under a millisecond each time. Against a 2.67 ms budget that
           makes `overBudget' a call that read 3 ms or more: one that took
           between 2 and 3 can land either side. A wall clock, too, so a
           clock step shows as one odd reading. Firefox under
           resistFingerprinting rounds it to tens of milliseconds, where
           every count is noise, which is what `coarseClock' says. */
        const start = Date.now();

        const step = start - this.lastStart;

        if (step > 0 && step < this.clockStepMs)
            this.clockStepMs = step;

        this.lastStart = start;

        /* The module's frame counter starts at zero when tw_create ran;
           this context's is already well past zero by then, and every
           frame the page hands in -- a Play's origin above all -- is in
           the context's numbering. One call before the first render puts
           the two on one counter (thinkweb.cpp, tw_align). */
        if (!this.aligned)
        {
            this.M._tw_align(currentFrame);
            this.aligned = true;

            /* Said once, because the mirror has to start counting frames
               where this does or the frame in a tape batch means nothing
               to it. */
            this.port.postMessage({ type: 'aligned', frame: currentFrame });
        }

        const frames = out[0].length;

        this.budgetMs = frames * 1000 / sampleRate;

        this.feedInput(inputs[0], frames);

        const taking = this.take !== null &&
                       (this.take.frames > 0 || this.M._tw_running() !== 0);

        if (taking && this.take.epoch !== this.M._tw_epoch())
        {
            this.take.epoch = this.M._tw_epoch();
            this.take.marks.push({ epoch: this.take.epoch,
                                   now: this.M._tw_now(),
                                   frame: this.take.frames });
        }

        const p = this.M._tw_render(frames) >> 2;
        const heap = this.M.HEAPF32;

        /* Where a seek or a replay landed, among the commands, for the
           mirror to land its own there (mirror.js). */
        for (let f; (f = this.M._tw_seek_landed()) >= 0; )
            this.handled.push(['seek', f]);
        for (let f; (f = this.M._tw_replay_landed()) >= 0; )
            this.handled.push(['replay', f]);

        /* Interleaved stereo in the heap; planar channels out. A mono
           destination gets the left. */
        for (let c = 0; c < out.length; c++)
        {
            const ch = out[c];
            const src = p + (c < 2 ? c : 1);

            for (let i = 0; i < frames; i++)
                ch[i] = heap[src + i * 2];
        }

        if (taking)
        {
            this.record(heap.subarray(p, p + frames * 2));
            this.take.frames += frames;
        }

        /* After the copy: a request is a string the module allocates, and
           memory that grows for one detaches `heap'. */
        for (const m of asks(this.M))
            this.port.postMessage(m);

        /* A rewind or a load inside the batch: what is held so far is
           the old run's, and goes out under the old run's epoch before
           anything from the new one joins it -- posted together, the page
           would clear its roll for the new epoch and then draw the old
           notes into it. */
        const epoch = this.M._tw_epoch();

        if (epoch !== this.epoch)
        {
            if (this.events.length > 0 || this.keys.length > 0)
                this.postTape();

            this.epoch = epoch;
        }

        /* Drained every quantum and posted every TAPE_EVERY: the module
           holds the events until somebody takes them, and letting a minute
           of a busy piece pile up there would be a megabyte nobody asked
           for. */
        drain(this.M, this.events);
        this.drainKeys();
        this.drainProbes();
        this.postParamEdits();
        this.postMidi();

        if (this.videoPort !== null && ++this.videoQuanta % VIDEO_EVERY === 0)
            this.postVideo();

        /* What the searches' graphs applied in this quantum came to, for
           the page that put each there (thinkweb.cpp, tw_tried_json). */
        if (this.M._tw_tried_count() > 0)
            this.port.postMessage({
                type: 'tried',
                tried: JSON.parse(this.M.ccall('tw_tried_json', 'string')),
            });

        /* An edit applied in this quantum: what the piece is now -- its
           knobs, its instruments, the channels it listens on -- and what
           the edit had to say, which is nothing when it went in whole. */
        const edits = this.M._tw_edit_count();

        if (edits !== this.edits)
        {
            this.edits = edits;

            if (edits > 0)
            {
                const errors = [];
                const results = [];

                for (let k = 0; k < this.M._tw_edit_error_count(); k++)
                    errors.push(this.M.UTF8ToString(this.M._tw_edit_error(k)));

                /* Which of the edits since the last word went in, in the
                   order they were applied. */
                for (let k = 0; k < this.M._tw_edit_result_count(); k++)
                    results.push({ tie: this.M._tw_edit_result_tie(k),
                                   went: this.M._tw_edit_result(k) !== 0 });

                this.M._tw_edit_results_clear();

                this.port.postMessage({ type: 'edited', count: edits,
                                        ...this.piece(true), errors,
                                        results });
            }
        }

        if (this.M._tw_catching() !== 0)
            this.catchQuanta++;

        if (++this.quanta >= TAPE_EVERY)
        {
            this.postTape();
            this.postChannels();
        }

        /* After the post, so the call that posted counts in the next
           batch and not in none. */
        const took = Math.max(0, Date.now() - start);

        if (took > this.slowestMs)
            this.slowestMs = took;

        if (took > this.budgetMs)
            this.overBudget++;

        this.took[Math.min(took, TOOK_BINS - 1)]++;

        return true;
    }

    /* What is on each of the sixteen channels the page offers: the
       graph's name (tw_loaded) and which of the piece's instruments that
       is (tw_holding), "" for nothing. */
    channels ()
    {
        const names = [];
        const holding = [];

        for (let c = 0; c < 16; c++)
        {
            names.push(this.M.ccall('tw_loaded', 'string', ['number'], [c]));
            holding.push(this.M.ccall('tw_holding', 'string', ['number'],
                                      [c]));
        }

        return { names, holding };
    }

    /* And said unasked when it changes, on the tape's beat: a piece swaps
       instruments as it plays, and the page names what is on a channel. */
    postChannels ()
    {
        const now = this.channels();
        const said = JSON.stringify(now);

        if (said === this.channelsSaid)
            return;

        this.channelsSaid = said;
        this.port.postMessage({ type: 'onchannels', ...now });
    }

    /* MIDI out, every quantum it has any rather than with the tape: a
     * message is stamped for the frame it sounds at, and this frame is a
     * window ahead of that -- the time there is to get it to the page and
     * into MIDIOutput.send before it is due, which a 43 ms tape batch would
     * spend. See twMidiOut in thinkweb.cpp for what the records are.
     */
    postMidi ()
    {
        const M = this.M;
        const n = M._tw_midiout_count();

        if (n === 0)
            return;

        const base = M._tw_midiout_events() >>> 0;
        const msgs = [];

        for (let i = 0; i < n; i++)
        {
            const at = base + i * 32;
            const len = M.HEAP32[(at + 20) >> 2];

            msgs.push({
                when: M.HEAPF64[at >> 3],
                kind: M.HEAP32[(at + 8) >> 2],
                channel: M.HEAP32[(at + 12) >> 2],
                port: M.HEAP32[(at + 16) >> 2],
                generation: M.HEAP32[(at + 28) >> 2],
                /* Four bytes in one int: the module exports HEAP32 and
                   not HEAPU8. Little-endian, as wasm is. */
                bytes: [0, 8, 16].slice(0, len)
                    .map((b) => (M.HEAP32[(at + 24) >> 2] >>> b) & 0xff),
            });
        }

        M._tw_midiout_clear();
        this.port.postMessage({ type: 'midi', msgs });
    }

    /* Where each MIDI instrument plays now, after the ports or a route
       changed what it is applied onto. */
    postMidiState ()
    {
        const instruments = [];

        for (let i = 0; i < this.M._tw_instrument_count(); i++)
            instruments.push({
                name: this.M.UTF8ToString(this.M._tw_instrument_name(i)),
                midi: this.M.UTF8ToString(this.M._tw_instrument_midi(i)),
                midiState: this.M.UTF8ToString(
                    this.M._tw_instrument_midi_state(i)),
            });

        this.port.postMessage({ type: 'midistate', instruments });
    }

    /* The stage params this quantum wrote to the piece, and the piece as
     * they left it.
     *
     * The file is this instance's, and what the next load reads is the
     * page's -- its box, or a room's document -- so the page is told and
     * writes it there. Posted as they land rather than with the tape: an
     * edit is one keystroke, and the page would otherwise sit on a
     * document it knows is stale for up to a batch. */
    postParamEdits ()
    {
        if (this.M._tw_param_edit_count() === 0)
            return;

        this.port.postMessage({
            type: 'paramedits',
            edits: JSON.parse(this.M.ccall('tw_param_edits_json', 'string')),
            piece: this.M.ccall('tw_piece_text', 'string'),
        });
    }

    /* This quantum's capture into the heap, summed to mono, and handed over
     * before the render -- which is where a duplex callback has it, and what
     * makes the graph's `live0' this quantum's microphone rather than a
     * message that arrived at some point.
     *
     * A worklet input that nothing is connected to arrives as an **empty
     * array**, not a buffer of zeros, so "no mic" is a branch and not an
     * accident. Not calling tw_capture at all is the right thing for it: the
     * accumulator hears the gap and feeds the graph silence, rather than the
     * last window over and over (gthSynthSource).
     *
     * Summed and then scaled by the channel count, which is what the wav
     * reader does to a stereo file and for the same reason: two sides
     * carrying one signal come out at the level they went in.
     */
    feedInput (channels, frames)
    {
        if (this.micPtr === 0 || !channels || channels.length === 0)
            return;

        const n = Math.min(frames, this.micCap, channels[0].length);

        if (n === 0)
            return;

        const heap = this.M.HEAPF32;
        const at = this.micPtr >> 2;
        const count = channels.length;

        if (count === 1)
        {
            heap.set(channels[0].subarray(0, n), at);
        }
        else
        {
            for (let i = 0; i < n; i++)
            {
                let sum = 0;

                for (let c = 0; c < count; c++)
                    sum += channels[c][i];

                heap[at + i] = sum / count;
            }
        }

        /* Off the heap rather than off `channels', so the meter reads what the
           graph is about to read and not what arrived: a page showing a level
           the engine disagrees with is worse than no page. */
        for (let i = 0; i < n; i++)
        {
            const v = heap[at + i] < 0 ? -heap[at + i] : heap[at + i];

            if (v > this.micPeak)
                this.micPeak = v;
        }

        this.M._tw_capture(n);
    }

    /* What each armed tap has published since the last quantum, copied
       out of the heap. The ring is the synth's and is overwritten; these
       are held until the next batch goes to the page.
     *
       Eight probes at a couple of thousand samples is 64 KB a batch and a
       megabyte and a half a second at the very most -- and nothing at all
       when none is armed, which is the usual case. */
    drainProbes ()
    {
        for (const slot of this.probes)
        {
            const got = this.M._tw_probe_read(slot);

            if (got === 0)
                continue;

            const at = this.M._tw_probe_samples() >> 2;
            const samples = this.M.HEAPF32.slice(at, at + got);
            const had = this.taps.get(slot);

            if (had === undefined)
            {
                this.taps.set(slot, samples);
                continue;
            }

            /* Two quanta in one batch: the older first, since a visual
               module is fed a signal and not a set of windows. */
            const both = new Float32Array(had.length + samples.length);

            both.set(had);
            both.set(samples, had.length);
            this.taps.set(slot, both);
        }
    }

    /* The keys this synth played, each where it sounded (thinkweb.cpp,
       twKey), for the roll and the keyboard: apart from `events', which
       is what the piece composed and what every tape is compared on. */
    drainKeys ()
    {
        const n = this.M._tw_key_count();

        if (n === 0)
            return;

        const base = this.M._tw_keys() >>> 0;
        const i32 = this.M.HEAP32;

        for (let i = 0; i < n; i++)
        {
            const at = base + i * 24;

            this.keys.push({ at: this.M.HEAPF64[at >> 3],
                             channel: i32[(at + 8) >> 2],
                             note: i32[(at + 12) >> 2],
                             velocity: i32[(at + 16) >> 2],
                             on: i32[(at + 20) >> 2] !== 0 });
        }

        this.M._tw_keys_clear();
    }

    /* A quantum of output, interleaved, into the take; a second of it
       full goes to the page. */
    record (block)
    {
        const t = this.take;

        if (t.buf === null)
        {
            t.buf = new Float32Array(sampleRate * 2);
            t.fill = 0;
        }

        const n = Math.min(block.length, t.buf.length - t.fill);

        t.buf.set(block.subarray(0, n), t.fill);
        t.fill += n;

        if (t.fill === t.buf.length)
        {
            this.postTake(false);
            this.record(block.subarray(n));
        }
    }

    postTake (done)
    {
        const t = this.take;
        const samples = t.buf === null ? new Float32Array(0)
                                       : t.buf.subarray(0, t.fill);

        this.port.postMessage({ type: 'recorded', marks: t.marks, sampleRate,
                                samples, done }, [samples.buffer]);
        t.buf = null;
        t.marks = [];
    }

    postTape ()
    {
        this.quanta = 0;
        /* `frame' is where this synth's output has got to, `origin' where
           its transport zero is and `speed' how many transport seconds a
           second of output carries, so the page can turn a transport time
           into a frame and back; `late' is how many commands have been
           applied after their time (thinkweb.cpp). The speed is here
           because the two numbers are the whole of that line: a clock
           that read the origin and assumed the speed would be wrong by
           the factor the slider was moved to. */
        this.port.postMessage({
            type: 'tape',
            now: this.M._tw_now(),
            epoch: this.epoch,
            running: this.M._tw_running() !== 0,
            frame: this.M._tw_frame(),
            origin: this.M._tw_origin(),
            speed: this.M._tw_speed_now(),
            late: this.M._tw_late(),
            handled: this.handled.splice(0),

            /* process() since the last batch: how many calls ran past the
               quantum's budget, the slowest, and how many took each whole
               millisecond (TOOK_BINS), which is what a p99 over any span
               the page likes is summed from. */
            overBudget: this.overBudget,
            slowestMs: this.slowestMs,
            took: this.took,

            /* Calls come a quantum apart or, rendering offline, closer:
               on a millisecond clock two of them read three apart at
               most. One that has stepped, but never by less than two
               quanta, is too coarse to time a call by; one not yet seen to
               step is not called coarse on no evidence. */
            coarseClock: this.clockStepMs !== Infinity &&
                         this.clockStepMs > 2 * this.budgetMs,

            /* A late joiner's transport, still being stepped up to the
               output: silent until it is (thinkweb.cpp, catchUp). */
            catching: this.M._tw_catching() !== 0,

            /* How many quanta ended with it still behind: none for a
               catch-up done inside one process() call. */
            catchQuanta: this.catchQuanta,

            /* Edits applied since the load (thinkweb.cpp, applyEdit): a
               count that moved is the page's cue to read the piece again. */
            edits: this.M._tw_edit_count(),

            /* The section the transport is in, -1 for none, and where it
               began and how long it lasts. */
            section: this.M._tw_section_now(),
            sectionCued: this.M._tw_section_cued(),
            sectionStart: this.M._tw_section_start(),
            sectionLength: this.M._tw_section_length(),

            /* Where `now' falls in beats, at what tempo, and how many
               beats a bar is: the next bar, for an edit. */
            beat: this.M._tw_beat(),
            tempo: this.M._tw_tempo(),
            meter: this.M._tw_meter(),

            /* The loudest capture frame since the last batch, and what the
               accumulator had to throw away. A peak held over a batch rather
               than an instantaneous reading, because what somebody setting a
               gain wants to see is how loud they got. */
            capture: this.micPeak,
            captureDropped: this.M._tw_capture_dropped(),
            events: this.events,
            keys: this.keys,
            probes: [...this.taps].map(([slot, samples]) => ({ slot,
                                                               samples })),
        }, [...this.taps.values()].map((s) => s.buffer));
        this.events = [];
        this.keys = [];
        this.taps.clear();
        this.micPeak = 0;
        this.overBudget = 0;
        this.slowestMs = 0;
        this.took.fill(0);
    }
}

registerProcessor('thinksynth', ThinkProcessor);
