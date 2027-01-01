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
 * partview.js -- the part picked, whichever view it was picked in.
 *
 * A part is a chain, and one stage of it is shown: the one pressed, or the
 * one that makes its notes. The few of the stage's parameters a hand goes to
 * first are knobs, and all of them are under them, as the canvas's popover
 * lists them. Under a stage that changes by itself are Keep, which writes
 * down what it is playing now, and As written, which puts it back.
 *
 * The rows are the mirror's account of the stage, as the popover's are, and
 * an edit goes out as the same command.
 */

import { NUMBER, SLIDER, numberIn, showPanel } from './panel.js';

/* By plugin, the parameters that are knobs and what each is called. A stage
   not named here has the first few a knob can turn. */
const FIRST = {
    euclid: { fills: 'Hits', rotate: 'Turn', drift: 'Drift',
              most: 'Changes at once' },
};
const SEVERAL = 4;

export function createPartView ({ root = document, toMirror, onParam, onKnob,
                                  onKeep, onStage })
{
    const $ = (id) => root.getElementById(id);
    let part = null;            /* { chain, stage, chainName, stageName,
                                     plugin } */
    let load = 0;               /* which load of a piece it is of */
    let shape = '';             /* the rows drawn, but for their values */
    let put = [];
    let changes = '', kept = '';

    const named = ({ chainName, stageName }) => ({ chainName, stageName });

    function edit (row, text, passing)
    {
        if (part !== null)
            onParam(part.chain, part.stage, row, text, named(part), passing);
    }

    /* The rows that are knobs, held to what this stage can use: a ring has
       no more hits than steps. One the piece has put on a knob of its own
       is that knob, here too. */
    function knobRows (panel)
    {
        const wanted = FIRST[part.plugin];
        const turns = (r) => (r.kind === SLIDER || r.kind === NUMBER) &&
                             (r.editable || r.knob) &&
                             Number.isFinite(r.value);
        const rows = wanted === undefined
            ? panel.rows.filter(turns).slice(0, SEVERAL)
            : Object.keys(wanted)
                .map((id) => panel.rows.find((r) => r.id === id))
                .filter((r) => r !== undefined && turns(r));
        const steps = panel.rows.find((r) => r.id === 'steps')?.value;

        return rows.map((r) => ({
            ...r, kind: SLIDER, group: '', editable: true, bindable: false,
            label: (wanted?.[r.id] ?? r.label) +
                   (r.knob ? ` (@${r.knob})` : ''),
            knob: r.id, drives: r.knob,
            unitChoices: [],
            hi: ['fills', 'rotate'].includes(r.id) && steps > 0
                ? Math.min(r.hi, r.id === 'fills' ? steps : steps - 1) : r.hi,
        }));
    }

    function showChanges ()
    {
        const n = changes === '' ? 0 : changes.split(' ').length;
        const same = changes === kept;

        $('partkeep').disabled = same;
        $('partback').disabled = n === 0 && same;
        $('partsaid').textContent = n === 0 ? 'As written'
            : (n === 1 ? '1 hit changed' : `${n} hits changed`) +
              (same ? ', and kept' : '');
        $('partsaid').title = changes;
    }

    function draw (m)
    {
        const panel = m.panel === null ? null : JSON.parse(m.panel);
        const values = ({ value, text, ...row }) => row;
        const row = (id) => panel?.rows.find((r) => r.id === id);
        /* And the steps, which say how far two of the knobs go. */
        const now = JSON.stringify([m.chainName, m.stageName,
                                    row('steps')?.value,
                                    panel?.rows.map(values)]);

        kept = row('changes')?.text ?? '';
        showChanges();

        if (now === shape && panel !== null)
        {
            for (const row of panel.rows)
                for (const set of put)
                    set(row.id, row.value, row.text);

            return;
        }

        shape = now;
        put = [];
        $('partrows').replaceChildren();
        $('partquick').replaceChildren();

        if (panel === null)
            return;

        const key = `${load}/${m.chainName}/${m.stageName}`;
        const knobs = knobRows(panel);
        const turn = (row, text, passing) =>
        {
            const knob = knobs.find((k) => k.id === row)?.drives;

            if (knob)
                onKnob(knob, numberIn(text), !passing);
            else
                edit(row, text, passing);
        };

        if (knobs.length > 0)
            put.push(showPanel($('partquick'),
                               { ...panel, rows: knobs, groups: [], knobs: [] },
                               (row, text) => turn(row, text, true),
                               (row, text) => turn(row, text, false), key));

        put.push(showPanel($('partrows'), panel,
                           (row, text) => edit(row, text, false)));
    }

    $('partkeep').addEventListener('click',
        () => part !== null && onKeep(part, false));
    $('partback').addEventListener('click',
        () => part !== null && onKeep(part, true));
    $('partstage').addEventListener('change',
        (e) => part !== null && onStage(part.chainName, e.target.value));

    return {
        /* `chain' as the mirror lists them, and the stage of it to show; or
           null, for a piece with nothing in it. */
        show: (chain, stage, of = load) =>
        {
            const was = `${load}/${part?.chainName}/${part?.stageName}`;

            load = of;
            part = chain === null ? null
                : { chain: chain.chain, chainName: chain.name,
                    stage: stage.stage, stageName: stage.label,
                    plugin: stage.name };

            /* Another stage's controls would write into this one. */
            if (part === null ||
                was !== `${load}/${part.chainName}/${part.stageName}`)
            {
                shape = kept = '';
                put = [];
                $('partquick').replaceChildren();
                $('partrows').replaceChildren();
            }

            $('partname').textContent = chain?.name ?? 'No part';
            $('partstage').hidden = (chain?.stages.length ?? 0) < 2;
            $('partstage').replaceChildren(...(chain?.stages ?? []).map(
                (s) => new Option(s.name, s.label)));
            $('partstage').value = stage?.label ?? '';
            toMirror({ type: 'partpanel', chain: part?.chain ?? -1,
                       stage: part?.stage ?? -1 });
        },
        part: () => part,

        /* What the stage shown has drifted to, or null for one that does
           not change by itself. */
        changed: (text) =>
        {
            $('partdrift').hidden = text === null;
            changes = text ?? '';
            showChanges();
        },

        fromMirror: (m) =>
        {
            if (m.type !== 'partpanel')
                return false;

            if (part !== null && m.chainName === part.chainName &&
                m.stageName === part.stageName)
                draw(m);

            return true;
        },
    };
}
