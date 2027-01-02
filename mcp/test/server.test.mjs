// The server as a client sees it: started over stdio, each tool called
// with the fixture or a shipped instrument, and each answer checked for
// what it claims -- not for its exact numbers, which belong to the engine.

import assert from 'node:assert/strict';
import { existsSync, readFileSync } from 'node:fs';
import { after, before, test } from 'node:test';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { StdioClientTransport } from '@modelcontextprotocol/sdk/client/stdio.js';

const here = path.dirname(fileURLToPath(import.meta.url));
const fixture = { path: 'mcp/test/fixture.gen' };
let client;

before(async () =>
{
    client = new Client({ name: 'test', version: '0' });
    await client.connect(new StdioClientTransport({
        command: process.execPath, args: [path.join(here, '..', 'server.mjs')] }));
});

after(() => client.close());

async function call (name, args = {})
{
    const r = await client.callTool({ name, arguments: args });

    assert.ok(!r.isError, `${name}: ${r.content[0].text}`);

    return JSON.parse(r.content[0].text);
}

test('catalogs list what the tree ships', async () =>
{
    const stages = await call('catalog_stages', { name: 'euclid' });

    assert.equal(stages[0].kind, 'gen');
    assert.ok(stages[0].params.some(p => p.name === 'period' && p.units === 's'));

    const nodes = await call('catalog_nodes', { query: 'osc::simple' });

    assert.equal(nodes[0].values ?? nodes[0].args.find(a => a.name === 'waveform').values['1'],
                 'Sawtooth');

    const toms = await call('catalog_instruments', { query: 'kit tom', controls: true });

    assert.ok(toms[0].controls.some(c => c.name === 'decay' && c.max > c.min));
    assert.ok((await call('catalog_pieces')).groups.length > 0);
});

test('a broken piece says where', async () =>
{
    const r = await call('piece_check', { text: 'chain c { stage s gen::nope { }; sink { channel = 1; }; };' });

    assert.equal(r.ok, false);
    assert.match(r.errors.join('\n'), /:1:/);

    const ok = await call('piece_check', fixture);

    assert.deepEqual(ok.chains, ['kick', 'pad']);
    assert.deepEqual(ok.sections.map(s => s.name), ['a', 'b']);
});

test('the tape reads in note names, bars and beats', async () =>
{
    const r = await call('piece_tape', { ...fixture, seconds: 4, instruments: ['kick'] });
    const first = r.events[0];

    assert.equal(first.note, 'C2');
    assert.deepEqual([first.bar, first.beat], [1, 1]);
    assert.ok(r.events.some(e => e.bar === 2 && e.beat === 4));
});

test('a render, and an analysis that finds the buried pad', async () =>
{
    const r = await call('piece_render', { ...fixture, seconds: 4 });

    assert.deepEqual(r.timeline.map(t => t.section), ['a', 'b']);

    const a = await call('audio_analyze', { render: r.render, window: 'section' });

    // The same loudness genwav measured, from the same samples.
    assert.ok(Math.abs(a.lufs - r.mix.lufs) < 0.5, `${a.lufs} against ${r.mix.lufs}`);
    assert.ok(a.findings.some(f => /^pad is \d+ LU under kick \(a, bar 1\)$/.test(f)),
              a.findings.join('; '));
    // Muted in b, the pad's release still rings into it, quieter.
    const pad = (w) => a.windows[w].instruments.find(i => i.instrument === 'pad')?.lufs ?? -Infinity;

    assert.ok(pad(1) < pad(0), `${pad(1)} < ${pad(0)}`);
});

test('a part that drops out for a window, or goes quiet on one side, is found', async () =>
{
    // A tone struck every beat, its right channel a twentieth of its left,
    // and a knob taking it down 30 dB over the second of three windows.
    const text = `tempo 120; seed 1; @lvl = 1;
instrument tone {
    dsp {
        @gain = 1;
        node ionode { channels = 2; out0 = g->out; out1 = side->out; play = env->play; };
        io ionode;
        node o osc::simple { freq = ionode->note; waveform = 0; amp = env->out; };
        node g math::mul { in0 = o->out; in1 = @gain; };
        node side math::mul { in0 = g->out; in1 = 0.05; };
        node env env::ad { a = 1 ms; d = 400 ms; trigger = ionode->trigger; };
    };
    amp = 30; gain = @lvl;
};
chain c {
    stage s gen::euclid { steps = 1; fills = 1; notes = "A3"; period = 1 beats;
        hold = 0.2 beats; vel = 100; };
    sink { instrument = tone; };
};`;
    const r = await call('piece_render', { text, seconds: 6, timeline: [
        { at: 1.5, knob: 'lvl', value: 0.03 }, { at: 4, knob: 'lvl', value: 1 }] });
    const a = await call('audio_analyze', { render: r.render, window: 2 });

    assert.ok(a.findings.some(f => /^tone drops [23]\d LU under the windows either side \(2\.0 s\)$/.test(f)),
              a.findings.join('; '));
    assert.ok(a.findings.some(f => /^tone's right is 2\d dB under its left \(0\.0 s to 6\.0 s\)$/.test(f)),
              a.findings.join('; '));
});

test('a cymbal loud enough to be harsh is found, and a quiet one is not', async () =>
{
    for (const [amp, harsh] of [[40, true], [4, false]])
    {
        const r = await call('piece_render', { seconds: 8, text: `
            name "t"; author "t"; category "Pieces"; tempo 120;
            instrument kick { dsp "kick909.dsp"; amp = 30; };
            instrument crash { dsp "crash909.dsp"; amp = ${amp}; };
            chain k { stage s gen::euclid { steps = 1; fills = 1; notes = "C2";
                      period = 1 beats; hold = 0.3 beats; }; sink { instrument = kick; }; };
            chain c { stage s gen::euclid { steps = 1; fills = 1; notes = "C4";
                      period = 4 beats; hold = 1 beats; }; sink { instrument = crash; }; };` });
        const a = await call('audio_analyze', { render: r.render, window: 8 });
        const crash = a.windows[0].instruments.find(i => i.instrument === 'crash');

        assert.ok(crash.lufs > -60, 'the crash sounds');
        assert.equal(a.findings.some(f => /^crash is nearly all highs/.test(f)), harsh,
                     `amp ${amp}: ${a.findings.join('; ')}`);
    }
});

test('a trimmed render is analyzed where its audio is', async () =>
{
    // Section b alone, against the same two seconds of the whole render:
    // the pad's tail measures the same in both.
    const pad = (w) => w.instruments.find(i => i.instrument === 'pad')?.lufs;
    const whole = await call('piece_render', { ...fixture, seconds: 4 });
    const cut = await call('piece_render', { ...fixture, seconds: 4, from: 2, length: 2 });
    const a = await call('audio_analyze', { render: whole.render, window: 2 });
    const b = await call('audio_analyze', { render: cut.render });

    // Numbered as the piece numbers its bars, not from the cut.
    assert.deepEqual(b.windows.map(w => w.label), ['b, bar 2']);

    const bars = await call('audio_analyze', { render: cut.render, window: 'bar' });

    assert.deepEqual(bars.windows.map(w => w.label), ['bar 2']);

    // Cut before b begins, the analysis does not report it.
    const early = await call('piece_render', { ...fixture, seconds: 4, length: 2 });

    assert.deepEqual((await call('audio_analyze', { render: early.render })).windows
                         .map(w => w.label), ['a, bar 1']);
    assert.ok(Math.abs(pad(a.windows[1]) - pad(b.windows[0])) < 1,
              `${pad(b.windows[0])} against ${pad(a.windows[1])}`);

    // genwav's own levels are of the audio it wrote, not of all it rendered.
    const meter = cut.channels.find(c => c.instrument === 'pad').lufs;

    assert.ok(Math.abs(meter - pad(b.windows[0])) < 1, `${meter} against ${pad(b.windows[0])}`);
});

test('a knob moved mid-piece changes what plays from then on', async () =>
{
    const quiet = await call('piece_render', { ...fixture, seconds: 4,
                                               timeline: [{ at: 0, knob: 'pad', value: 0 }] });
    const pad = (r) => r.channels.find(c => c.instrument === 'pad')?.lufs ?? null;

    assert.equal(pad(quiet), null);

    const cmp = await call('piece_compare', { ...fixture, knob: 'pad', a: 0, b: 3, seconds: 4 });

    assert.ok(cmp.channels.find(c => c.instrument === 'pad').diffRms > 0);
    assert.equal(cmp.channels.find(c => c.instrument === 'kick').diffRms, 0);
});

test('an instrument heard: harder is louder, longer decay rings longer', async () =>
{
    const tom = { path: 'dsp/kit_tom.dsp' };
    const checked = await call('dsp_check', tom);

    assert.ok(checked.ok, checked.load);

    const a = await call('dsp_audition', { ...tom, notes: ['C2'], velocities: [127, 30] });

    assert.ok(a.strikes[0].peakDb > a.strikes[1].peakDb + 6);

    const sweep = await call('dsp_sweep', { ...tom, control: 'decay', note: 'C2', points: 3 });
    const rings = sweep.points.map(p => p.minus40DbAfter ?? p.ringsPast * 10);

    assert.ok(rings[0] < rings[2], rings.join(' < '));

    const levels = await call('dsp_levels', { ...tom, voices: 2 });

    assert.deepEqual(levels.map(l => l.voices), [1, 2]);
});

// A 60 ms swell, struck where genwav's windows fall differently each time:
// each strike speaks at the swell's middle only if each is measured from
// where genwav played it.
test('a held note is in tune and speaks where it swells, at every strike', async () =>
{
    const swell = 'name "Swell";\n' +
        'node ionode { channels = 1; out0 = out->out; play = env->play; };\n' +
        'node env env::adsr { a = 60 ms; d = 1 ms; s = 1; r = 20 ms; p = 1; trigger = ionode->trigger; };\n' +
        'node tone osc::simple { freq = ionode->note * 0 + 440; waveform = 0; };\n' +
        'node out math::mul { in0 = tone->out; in1 = env->out * 0.5; };\nio ionode;\n';
    const a = await call('dsp_audition', { text: swell, notes: ['A4', 'A4', 'A4'], velocities: [100],
                                           length: 1, gap: 1.3 });

    for (const s of a.strikes)
    {
        assert.ok(Math.abs(s.speaksMs - 30) <= 4, `at ${s.at} s: speaks at ${s.speaksMs} ms`);
        assert.ok(typeof s.pitch.cents === 'number' && Math.abs(s.pitch.cents) < 1,
                  `at ${s.at} s: ${s.pitch.cents} cents`);
        assert.ok(s.harmonics[0] < -40, `a sine's 2nd: ${s.harmonics[0]} dB`);
    }

    const flute = await call('dsp_audition', { path: 'dsp/bambooflute.dsp', notes: ['C4', 'G5'],
                                               velocities: [100], controls: { scoop: 0 },
                                               length: 1.2, gap: 1.6 });

    for (const s of flute.strikes)
        assert.ok(typeof s.pitch.cents === 'number' && Math.abs(s.pitch.cents) < 10,
                  `${s.note}: ${s.pitch.cents} cents`);

    const sweep = await call('dsp_sweep', { path: 'dsp/bambooflute.dsp', control: 'meri', note: 'C4',
                                            points: 2, length: 1.2, gap: 1.6 });
    const [straight, bent] = sweep.points.map(p => p.pitch.hz);

    // Meri's three semitones down, not an octave read wrong.
    assert.ok(bent / straight > 0.8 && bent / straight < 0.9, `meri 0 at ${straight} Hz, full at ${bent} Hz`);
});

test('a last window that goes quiet is a lapse only where the edges count', async () =>
{
    const { lapses } = await import('../lib/analyze.mjs');
    const parts = [{ lufs: -14 }, { lufs: -14 }, { lufs: -30 }];

    assert.deepEqual(lapses('x', parts).flat(), []);
    assert.deepEqual(lapses('x', parts, { edges: true }).flat(),
                     ['x drops 16 LU under the window beside it']);
});

test('a breeding report hears every champion after the declared graph', async () =>
{
    // Bred toward itself, the declared graph is where the target is.
    const r = await call('breed_report', { path: 'mcp/test/gain.dsp', targetPath: 'mcp/test/gain.dsp',
                                           seeds: [1], generations: 2, population: 3 });
    const run = r.runs[0];

    assert.ok(r.declared.distance < 0.5, `${r.declared.distance}`);
    assert.equal(run.generations.length, 2);

    for (const g of run.generations)
    {
        assert.ok(g.distance >= 0 && g.sound.lufs < 0 && Array.isArray(g.findings),
                  JSON.stringify(g));
        assert.ok(Math.abs(g.end - g.start - r.phraseSeconds) < 0.002);
    }

    const { readWav } = await import('../lib/wav.mjs');
    const wav = await readWav(run.wav);

    assert.ok(Math.abs(wav.channels[0].length / wav.rate - 3 * r.phraseSeconds) < 0.01);
    assert.deepEqual(r.summary.map(g => g.generation), [1, 2]);
});

test('a control in dB is set in dB', async () =>
{
    const a = await call('dsp_audition', { path: 'mcp/test/gain.dsp', notes: ['A3'],
                                           velocities: [100], controls: { gain: -20 } });
    const b = await call('dsp_audition', { path: 'mcp/test/gain.dsp', notes: ['A3'],
                                           velocities: [100], controls: { gain: 0 } });
    const drop = b.strikes[0].peakDb - a.strikes[0].peakDb;

    assert.ok(Math.abs(drop - 20) < 1, `${drop} dB apart`);
});

test('only the newest work is kept', async () =>
{
    const small = new Client({ name: 'keep', version: '0' });

    await small.connect(new StdioClientTransport({
        command: process.execPath, args: [path.join(here, '..', 'server.mjs')],
        env: { ...process.env, THINK_MCP_KEEP: '1' } }));

    const first = JSON.parse((await small.callTool({ name: 'piece_render',
        arguments: { ...fixture, seconds: 1 } })).content[0].text);

    // A call that keeps nothing takes nothing's place.
    await small.callTool({ name: 'piece_check', arguments: fixture });
    assert.ok(!(await small.callTool({ name: 'audio_analyze',
                                       arguments: { render: first.render } })).isError);

    await small.callTool({ name: 'piece_render', arguments: { ...fixture, seconds: 1 } });

    const r = await small.callTool({ name: 'audio_analyze', arguments: { render: first.render } });

    // A call's work is not taken away while it runs, though a call that
    // started after it and finished first is past what is kept.
    const [long, short] = await Promise.all([
        small.callTool({ name: 'dsp_audition', arguments: {
            text: readFileSync(path.join(here, 'gain.dsp'), 'utf8'), notes: ['A3', 'C4', 'E4'],
            velocities: [100, 60] } }),
        small.callTool({ name: 'piece_check', arguments: fixture }) ]);

    await small.close();

    assert.ok(!long.isError, long.content[0].text);
    assert.ok(!short.isError, short.content[0].text);

    assert.ok(r.isError && /no longer kept/.test(r.content[0].text));
    assert.equal(existsSync(path.dirname(first.wav)), false);
});

test('what cannot be asked is refused before any work', async () =>
{
    const gain = { path: 'mcp/test/gain.dsp' };

    for (const [name, args, why] of [
        ['dsp_audition', { ...gain, notes: Array(100).fill('C3'), velocities: [100], gap: 20 },
         /longer than 1200 s/],
        ['dsp_audition', { ...gain, notes: ['C3"; amp = 1'] }, /not a note name/],
        ['dsp_audition', { ...gain, controls: { 'gain = 1; x': 0 } }, /no control/],
        ['piece_check', { path: '../outside.gen' }, /outside the tree/],
        ['audio_analyze', { wav: '/etc/hostname' }, /outside the tree/],
    ])
    {
        const r = await client.callTool({ name, arguments: args });

        assert.ok(r.isError && why.test(r.content[0].text), `${name}: ${r.content[0].text}`);
    }
});

test('the profile says what each instrument costs', async () =>
{
    const p = await call('piece_profile', { ...fixture, seconds: 4 });
    assert.ok(p.meanMs > 0 && p.windowMs > 20);
    assert.deepEqual(p.channels.slice(0, 2).map(c => c.name).sort(), ['kick', 'pad']);
    assert.ok(p.overheadShare >= 0 && p.overheadShare < 1);
});

// ---- node_probe -------------------------------------------------------------

test('node_probe drives inputs exactly: a ramp, a step, a NaN', async () =>
{
    const { readWav } = await import('../lib/wav.mjs');
    const ramp = await call('node_probe', { node: 'math::add', inputs: { in0: { from: 0, to: 1, seconds: 1 }, in1: 0 },
                                            seconds: 2 });
    const r = (await readWav(ramp.wav)).channels[0];

    assert.equal(r[0], 0);
    assert.equal(r[22050], 0.5);
    assert.equal(r[44100], 1);
    assert.equal(r[88199], 1);

    const step = await call('node_probe', { node: 'math::add', inputs: { in0: { from: 2, to: 3, at: 0.5 }, in1: 0 },
                                            seconds: 1, window: 100 });
    const s = (await readWav(step.wav)).channels[0];

    assert.deepEqual([s[22049], s[22050]], [2, 3]);

    // Ends near float's range, whose difference would overflow.
    const wide = await call('node_probe', { node: 'math::add', inputs: { in0: { from: -3e38, to: 3e38, seconds: 1 } },
                                            seconds: 1 });

    assert.equal(wide.outputs[0].finite, true);

    const nan = await call('node_probe', { node: 'math::add', inputs: { in0: 'nan' }, seconds: 0.1 });

    assert.equal(nan.outputs[0].finite, false);
    assert.equal(nan.outputs[0].nonFinite, nan.samples);
    assert.equal(nan.outputs[0].firstNonFinite, 0);
});

test('node_probe hears a pitch held and a pitch swept', async () =>
{
    const held = await call('node_probe', { node: 'osc::simple', inputs: { freq: 440 }, note: 'A4', rate: 48000 });

    assert.ok(Number.isFinite(held.outputs[0].pitch.cents) && Math.abs(held.outputs[0].pitch.cents) < 0.1,
              JSON.stringify(held.outputs[0].pitch));
    assert.equal(held.rate, 48000);

    const swept = await call('node_probe', { node: 'osc::simple', inputs: { freq: { from: 220, to: 440, seconds: 2 } },
                                             note: 'A3', seconds: 2 });
    const hz = swept.outputs[0].frames.map(f => f.hz).filter(Boolean);

    assert.ok(hz.length > 10 && hz.every((f, i) => i === 0 || f > hz[i - 1]), hz.join(' '));
    assert.ok(hz[0] < 240 && hz[hz.length - 1] > 400, `${hz[0]} to ${hz[hz.length - 1]}`);

    const env = await call('node_probe', { node: 'env::ad', seconds: 0.01 });

    assert.equal(env.units.a, 'samples');
});

test('node_probe refuses what it cannot play', async () =>
{
    for (const [args, why] of [
        [{ node: 'osc::nosuch' }, /not in the plugin path/],
        [{ node: 'osc::simple', inputs: { frq: 440 } }, /has no input frq/],
        [{ node: 'osc::simple', watch: ['freq'] }, /has no output freq/],
        [{ node: 'osc::simple', rate: 384000, seconds: 60 }, /longer than/],
        [{ node: '../../x::y' }, /node/],
        [{ node: 'osc::simple', note: 'A1024' }, /no pitch to look for/],
    ])
    {
        const r = await client.callTool({ name: 'node_probe', arguments: args });

        assert.ok(r.isError && why.test(r.content[0].text), `${JSON.stringify(args)}: ${r.content[0].text}`);
    }
});

test('an audition of a note too high to read a pitch from still measures its strike', async () =>
{
    const a = await call('dsp_audition', { path: 'mcp/test/gain.dsp', notes: ['G9'], velocities: [100] });

    assert.equal(a.strikes[0].pitch, null);
    assert.ok(Number.isFinite(a.strikes[0].peakDb));
});
