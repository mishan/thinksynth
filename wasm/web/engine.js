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
 * engine.js -- what a message means to an instance of the module.
 *
 * One switch: a `load', `instrument', `patch', `chanarg', `piece',
 * `transport', `begin', `batch', `edit', `noteat', `at', `knob', `paneledit',
 * `stageparam', `param', `mute', `solo', `section', `knobwrite',
 * `levelwrite', `mastergain', `input',
 * `midion', `midioff', `on', `off', `alloff', `hid' or `control' message,
 * turned into the tw_ call that applies it. It used to live in worklet.js,
 * and moved here when there were two instances to apply it to.
 *
 * The two are the worklet, which renders, and the mirror, which is the
 * same module in a worker with a synth that never renders -- fed the same
 * messages so that it composes the same piece, so that the composer view
 * has real composer instances to draw. That they are fed the same stream
 * is not a promise anybody keeps by hand: host.js posts each message to
 * both ports, and this is the one place that says what a message does.
 *
 * `host' is how the answers get back to whoever asked. Two messages have
 * one -- a load says whether it parsed, a piece says what it declared --
 * and anything this cannot make sense of is a line for the log. The
 * mirror passes a log and nothing else: the page's answers come from the
 * worklet, which is the instance whose answer is the one that sounds.
 */

/* thinkweb.cpp's TransportOp. */
export const TRANSPORT = { start: 0, stop: 1, rewind: 2, tempo: 3,
                           seek: 13, seekSection: 19, cue: 20,
                           cueEnd: 21, cueBar: 22 };

const NOWHERE = {
    loaded: () => {},
    patched: () => {},
    piece: () => {},
    log: () => {},
};

/* The requests a module's scheduler made and the libraries its applied
 * edits installed, as messages for the workers, in the order they
 * happened: a request after an edit is heard against its library, one
 * before against the old.
 */
export function asks (M)
{
    const out = [];

    for (const [type, next] of [['grow', M._tw_grow_next], ['hear', M._tw_ear_next],
                                ['graft', M._tw_graft_next],
                                ['library', M._tw_library_next]])
        for (let ask; (ask = M.UTF8ToString(next())); )
            out.push({ seq: M._tw_ask_seq(), type, ask });

    return out.sort((a, b) => a.seq - b.seq)
        .map(({ type, ask }) => type === 'library' ? { type, ...JSON.parse(ask) }
                                                   : { type, ask });
}

/* The growth steps asked of this instance that it can grow now, each with
 * its answer, in the order asked, against the libraries the asker had
 * (tw_libraries, tw_grow_at): none before this instance has installed as
 * many, or a step asked just after an edit would read its graph without
 * the templates the edit brought; a step from a worklet of another build,
 * which says no count, at once. `waiting' keeps the rest.
 */
export function growReady (M, waiting)
{
    const out = [];

    while (waiting.length > 0 &&
           (JSON.parse(waiting[0]).libraries ?? 0) <= M._tw_libraries())
    {
        const a = JSON.parse(waiting.shift());

        out.push({ ticket: a.ticket,
                   ...JSON.parse(M.ccall('tw_grow_at', 'string',
                       ['number', 'string', 'string', 'number', 'string', 'number'],
                       [a.libraries ?? M._tw_libraries(), a.text, a.base, a.choice,
                        a.kinds, a.want])) });
    }

    return out;
}

/* True if the message was one of these, false if it is somebody else's --
 * `start' and `ping' are the worklet's own, and the mirror has `align' and
 * `step'. A caller that gets false has a message this does not know about,
 * which is not by itself an error.
 */
export function apply (M, m, host = NOWHERE)
{
    const { loaded, patched, piece, log } = { ...NOWHERE, ...host };

    /* The edits the maker had seen, for a command that names something by
       index (thinkweb.cpp, Scheduled's `rev'). */
    if (typeof m.rev === 'number')
        M._tw_command_rev(m.rev);

    switch (m.type)
    {
        case 'load':
            loaded(m.id, M.ccall('tw_load', 'number',
                                 ['number', 'string', 'number'],
                                 [m.channel, m.text, m.keep ? 1 : 0]) !== 0);
            return true;

        case 'instrument':
            M.ccall('tw_instrument', 'number', ['string', 'string'],
                    [m.name, m.text]);
            return true;

        case 'sample':
            /* The one shipped file that is not text: a wav, for
               osc::sample. `array' rather than `string' because a wav
               has a NUL in its header before it has anything else, and
               a length beside it for the same reason. */
            {
                /* Through the heap, not ccall's `array', which copies onto
                   a one-megabyte stack: a recording can be longer. */
                const at = M._tw_alloc(m.bytes.length);

                M.HEAPU8.set(m.bytes, at);
                M.ccall('tw_sample', 'number', ['string', 'number', 'number'],
                        [m.name, at, m.bytes.length]);
                M._tw_free(at);
            }
            return true;

        /* A channel back to some edits on its declared graph, at a
           transport time: the composer view's choice of a grown stage's
           row, for every realm, which grow alike. */
        case 'growback':
            M._tw_grow_back(m.at ?? -1, m.channel, m.depth);
            return true;

        /* A search's graph on a channel, at a transport time, its outcome
           reported under `tag' (thinkweb.cpp, tw_try_graph). */
        case 'trygraph':
            M.ccall('tw_command_tag', null, ['string'], [m.tag ?? '']);
            M.ccall('tw_try_graph', null,
                    ['number', 'string', 'string', 'string', 'number'],
                    [m.at ?? -1, m.instrument, m.graph, m.over,
                     m.strict ? 1 : 0]);
            return true;

        case 'patch':
            /* A whole .patch, as text. The module reads it and puts it on
               the channel -- the graph it names, its side, its effect and
               its overrides, in the order the format requires
               (src/PatchApply.h). patch.js used to do the reading here in
               JavaScript and drove `load' and `chanarg' below by hand; what
               is left of it fetches.

               The document comes back so the page can say what it put on:
               what a .patch calls itself is an `info title' line, and only
               something that has read the file knows it. */
        {
            const ok = M.ccall('tw_patch_apply', 'number',
                               ['number', 'string', 'string', 'number'],
                               [m.channel, m.text, m.name ?? '',
                                m.keep ? 1 : 0]) !== 0;

            patched(m.id, ok,
                    M.ccall('tw_patch_why', 'string', [], []),
                    ok ? M.ccall('tw_patch_json', 'string', ['number'],
                                 [m.channel]) : '');
            return true;
        }

        case 'chanarg':
            /* The overrides half of a .patch (patch.js). `array' is the
               only pointer ccall takes, so the floats cross as the bytes
               of one -- it stack-allocates and copies, which is what a
               handful of numbers wants. */
            M.ccall('tw_chanarg', 'number',
                    ['number', 'string', 'array', 'number'],
                    [m.channel, m.name,
                     new Uint8Array(Float32Array.from(m.values).buffer),
                     m.values.length]);
            return true;

        case 'piece':
            piece(m.id, M.ccall('tw_piece_load', 'number',
                                ['string', 'number'],
                                [m.text, m.seed ?? -1]) !== 0);
            return true;

        case 'transport':
            /* Checked, because an op this does not know would reach the
               module as undefined, arrive as zero and start the transport
               -- a typo that plays the piece. */
            if (!Object.hasOwn(TRANSPORT, m.op))
            {
                log(`no transport op '${m.op}'`);
                return true;
            }

            M._tw_transport(m.frame, TRANSPORT[m.op], m.value ?? 0);
            return true;

        case 'begin':
            /* From the top, with transport zero at this frame exactly
               (thinkweb.cpp, tw_begin). `catchUp' is a late joiner's: a
               frame gone by stays where it is and the transport is
               stepped up to the output from there. */
            M._tw_begin(m.frame, m.from ?? 0, m.catchUp ? 1 : 0);
            return true;

        case 'batch':
            /* Several messages that must land together, between two
               renders: a late joiner's begin and the room's commands since
               the start, which the begin would drop if it came after them
               and the catching up would miss if they came a render late. */
            for (const each of m.messages)
                if (!apply(M, each, host))
                    log(`no message '${each.type}' in a batch`);

            return true;

        case 'at':
            /* A stop or a tempo at a transport time, inside the step. The
               other two ops are frame-stamped and go by 'transport'. */
            if (m.op !== 'stop' && m.op !== 'tempo')
            {
                log(`'${m.op}' cannot be stamped with a transport time`);
                return true;
            }

            M._tw_at(m.at, TRANSPORT[m.op], m.value ?? 0);
            return true;

        case 'hid':
            /* A Valve Index controller's value, bend or aux (hid.js), as
               the desktop plays it (thinkweb.cpp, tw_hid). */
            M.ccall('tw_hid', null,
                    ['number', 'number', 'number', 'number', 'number',
                     'number', 'string', 'number', 'number', 'number',
                     'number', 'number'],
                    [m.frame ?? -1, m.kind, m.channel, m.note ?? 0,
                     m.aux ?? 0, m.t, m.arg ?? '',
                     m.min !== undefined ? 1 : 0, m.min ?? 0,
                     m.max !== undefined ? 1 : 0, m.max ?? 0,
                     m.exp ? 1 : 0]);
            return true;

        case 'control':
            /* A MIDI knob's position along a chanarg (midimap.js). */
            M.ccall('tw_control', null, ['number', 'string', 'number'],
                    [m.channel, m.arg, m.t]);
            return true;

        case 'knob':
            /* A room's command names the knob; the solo page's numbers it.
               A name is looked up when the command applies, after any edit
               stamped before it (thinkweb.cpp, TW_KNOB). */
            if (typeof m.knob === 'string')
                M.ccall('tw_knob_named', null,
                        ['number', 'string', 'number'],
                        [m.at, m.knob, m.value]);
            else if (typeof m.knob === 'number')
                M._tw_knob(m.at, m.knob, m.value);

            return true;

        case 'edit':
            /* A new text for the piece at a transport time, and the other
               files the edit changed, which go in with it at its stamp and
               only if it loads (thinkweb.cpp, applyEdit). */
            for (const [name, text] of Object.entries(m.files ?? {}))
                M.ccall('tw_edit_file', null, ['string', 'string'],
                        [name, text]);

            M.ccall('tw_edit', null, ['number', 'string', 'number'],
                    [m.at, m.text, m.tie ?? 0]);
            return true;

        case 'speed':
            /* How fast the clock runs, as a multiple of real time. Not a
               tempo: it turns the transport itself, so a piece whose every
               duration is written in seconds moves with it. */
            M._tw_speed(m.at, m.value);
            return true;

        case 'paneledit':
            /* A parameter panel's row, set to what somebody typed or
             * dragged it to.
             *
             * Here with the rest of them because it is a command like the
             * rest: host.js posts it to every instance, and each applies
             * it for itself. The page that made it is the nearest peer and
             * not a privileged one, so its own panel moves because this
             * ran and not because a widget was dragged (docs/JAM.md).
             *
             * Stamped with nothing. A knob move is heard, so it lands at a
             * transport time and has to land at the same one everywhere; a
             * chanarg is what an instrument is, and setting it a window
             * early or late is the same instrument. `chanarg' above, which
             * is the other way into the same args, carries no stamp for
             * the same reason.
             *
             * The refusal is dropped here and read by whoever asked, if
             * anybody did: what the module says about a row it will not
             * set is for the page that typed it, and the other instances
             * have nobody to tell. */
            M.ccall('tw_panel_edit', 'number',
                    ['number', 'number', 'number', 'string', 'string'],
                    [m.kind, m.a, m.b, m.row, m.text]);
            return true;

        case 'stageparam':
            /* One numeric param of one composer stage, at a transport
               time: what a grid's `rows' is set to when the instrument
               under it turns out to ignore the note it is sent. Stamped
               like a knob, because a param is read at a tick. */
            M._tw_stage_param(m.at, m.chain, m.stage, m.param, m.value);
            return true;

        case 'param':
            /* A stage's parameter, at a transport time.
             *
             * Stamped, unlike `paneledit' above, and the difference is what
             * the two reach. A chanarg is what an instrument is, and setting
             * it a window early or late is the same instrument; a composer's
             * param is heard -- a `period' that changes a window earlier on
             * one peer moves that stage's next firing, and from there the
             * peers are composing different pieces.
             *
             * `row' is the param's name and `text' is the part of the line
             * the person touched. What it completes to is worked out on
             * arrival against the file this instance holds, by every
             * instance (src/StagePanel.h). */
            /* By name as well when the command carries names, which a room's
               does: an edit stamped before it may have moved the stage. */
            if (m.chainName && m.stageName)
                M.ccall('tw_param_named', null,
                        ['number', 'string', 'string', 'number', 'number',
                         'string', 'string', 'number'],
                        [m.at ?? -1, m.chainName, m.stageName, m.chain,
                         m.stage, m.row, m.text, m.passing ? 1 : 0]);
            else
                M.ccall('tw_param', null,
                        ['number', 'number', 'number', 'string', 'string',
                         'number'],
                        [m.at ?? -1, m.chain, m.stage, m.row, m.text,
                         m.passing ? 1 : 0]);

            return true;

        case 'mute':
            /* A chain's live mute or solo, at a transport time: stamped
               like a knob, because it decides which notes are heard. */
            M._tw_mute(m.at ?? -1, m.chain, m.on ? 1 : 0);
            return true;

        case 'solo':
            M._tw_solo(m.at ?? -1, m.chain, m.on ? 1 : 0);
            return true;

        case 'knobwrite':
            /* A knob's value written into the piece: the end of a drag
               whose middle was `knob' commands. Stamped the same, so the
               file changes where the sound did. */
            if (m.tag)
                M.ccall('tw_command_tag', null, ['string'], [m.tag]);

            M._tw_knob_write(m.at ?? -1, m.knob, m.value);
            return true;

        case 'levelwrite':
            M._tw_level_write(m.at ?? -1, m.channel);
            return true;

        /* A stage's drift, kept in the piece or put back as written. */
        case 'keep':
            M.ccall('tw_keep', null, ['number', 'string', 'string', 'number',
                                      'number', 'number'],
                    [m.at ?? -1, m.chainName, m.stageName, m.chain, m.stage,
                     m.written ? 1 : 0]);
            return true;

        case 'mastergain':
            M._tw_master_gain(m.value);
            return true;

        case 'section':
            /* A chain's level in one section of the arrangement, at a
               transport time: heard, so stamped, and written into the
               piece by every instance, as a param is. */
            M._tw_section_level(m.at ?? -1, m.section, m.chain, m.level);
            return true;

        case 'input':
            /* A gesture on a stage's picture, at a transport time.
               The coordinates are the ones the composer's own draw
               was handed, with the size it was drawn at, so every
               instance inverts the same arithmetic and reaches the
               same cell. */
            /* A room's command goes by its maker's name, so the edit its
               release writes comes back as that peer's (tw_command_tag). */
            if (m.tag)
                M.ccall('tw_command_tag', null, ['string'], [m.tag]);

            if (m.chainName && m.stageName)
                M.ccall('tw_input_named', null,
                        ['number', 'string', 'string', 'number', 'number',
                         'number', 'number', 'number', 'number', 'number',
                         'number'],
                        [m.at, m.chainName, m.stageName, m.chain, m.stage,
                         m.kind, m.x, m.y, m.w, m.h, m.button ?? 1]);
            else
                M._tw_input(m.at, m.chain, m.stage, m.kind, m.x, m.y, m.w,
                            m.h, m.button ?? 1);

            return true;

        case 'pick':
            /* An instrument onto another graph (thinkweb.cpp, TW_PICK). */
            M.ccall('tw_pick', null, ['number', 'string', 'string', 'number'],
                    [m.at, m.name, m.dsp, m.tie]);
            return true;

        case 'noteat':
            /* A key at a transport time (thinkweb.cpp, TW_NOTE). */
            M._tw_note_at(m.at, m.channel, m.note, m.velocity, m.on ? 1 : 0,
                          m.heard ? 1 : 0, m.tie);
            return true;

        case 'midion':
            M._tw_midi_on(m.frame, m.channel, m.note, m.velocity);
            return true;

        case 'midioff':
            M._tw_midi_off(m.frame, m.channel, m.note);
            return true;

        case 'on':
            M._tw_note_on(m.frame, m.channel, m.note, m.velocity);
            return true;

        case 'off':
            M._tw_note_off(m.frame, m.channel, m.note);
            return true;

        case 'alloff':
            M._tw_all_off();
            return true;
    }

    return false;
}
