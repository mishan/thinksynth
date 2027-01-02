# thinksynth MCP server

Tools for a model that writes music it cannot hear: what the tree offers,
whether a piece or an instrument loads, what it played, how it measures, and
what it costs to render. Every answer comes from the tree's own harnesses
(`genwav`, `gencheck`, `dspcheck`, `dsplevel`, `dspsweep`, `dspmatch`,
`dspcatalog`, `dspnodes`, `panelcheck`), so the server, the command line and
the program agree about what a piece means.

## Running it

Build the tree, then install the server's two dependencies:

```sh
cmake -S . -B build && cmake --build build
cd mcp && npm ci
```

Add it to Claude Code:

```sh
claude mcp add thinksynth -- node /path/to/thinksynth/mcp/server.mjs
```

Or to any MCP client, as a stdio server running `node mcp/server.mjs`.

| Variable | Default | What it is |
| --- | --- | --- |
| `THINK_BUILD` | `build/` beside `mcp/` | the build directory whose `scripts/` and `plugins/` are used |
| `THINK_MCP_OUT` | `$TMPDIR/thinksynth-mcp` | where renders, stems and tapes are written |
| `THINK_MCP_KEEP` | 32 | how many renders, auditions and matches are kept; older ones are deleted once no call is using them, and their render ids forgotten. Other calls' files go when the call ends |

## Tools

Pieces and instruments go in as text, or as a path relative to the tree; a path outside the tree and `THINK_MCP_OUT` is refused.

## Another worktree

Every tool takes `tree`, a worktree of this repo by its directory's name
(`winds` for `.claude/worktrees/winds`), and plays it on its own build: its
`dsp/`, its `gen/`, its plugins, its harnesses. Only the worktrees `git
worktree list` names are trees. Its build is `THINK_BUILD` when that is
inside it, else `build` if that holds `scripts/genwav`, else the one
`build-*` directory that does; name one with `build` when there are
several. Without `tree`, a call plays the server's own checkout on
`THINK_BUILD`.

A named tree's harnesses run with `THINK_PLUGIN_PATH` set to its plugins
and without `THINK_DSP_PATH`: they read both before their own plugins and
`dsp/`.
The tools are this server's and the harnesses the tree's: a tree from
before a harness existed says so, and the tree's own `mcp/` is not used.

Any call, with a tree or without, asks `ninja -n` first. When the build
has steps left the answer comes with a second text item, `warning: stale
build: ...`, naming the first of them (and a failed call's message ends
with it). No ninja on the PATH, or a build that is not ninja's, is not
asked.

| Tool | What it answers |
| --- | --- |
| `catalog_instruments` | the shipped `.dsp` instruments; with `controls`, each one's chanargs |
| `catalog_stages` | every `gen::` and `xform::` plugin and its params |
| `catalog_nodes` | every DSP node and its args, for writing a graph |
| `catalog_pieces` | the shipped pieces, as worked examples |
| `piece_check` | load errors by line, and the knobs, chains, instruments and sections declared |
| `piece_render` | a WAV and a stem per instrument; loudness per instrument and section; the sections as they played; knobs moved on a timeline, as a game moves them |
| `piece_tape` | every note by name, bar and beat, per instrument |
| `piece_compare` | how much each instrument changes when one knob moves |
| `audio_analyze` | per section, bar or span: loudness, brightness, low/mid/high balance, left against right, busyness, per instrument from the stems, and findings such as "strings is 21 LU under toms", "crash is nearly all highs, around 9 kHz, and only 11 LU under the whole mix: may be harsh", "pad drops 12 LU under the windows either side" or "bass's left is 20 dB under its right" |
| `piece_profile` | render cost against real time, worst window, and each instrument's share |
| `dsp_check` | whether a graph loads, renders finite audio, and stays safe across every control's range |
| `dsp_levels` | peak against voice count |
| `dsp_audition` | notes at velocities, each measured as struck -- peak, brightness at the front and after, time to fall 40 dB -- and as held: its pitch in Hz and in cents against the note (cents null where its clarity, 0..1, is under 0.5), ms to speak (`stillRising` when it was still swelling at note-off), harmonics 2..8 in dB against the fundamental (null with no fundamental to measure them against); what is not the note -- its level (`aperiodicDb`), its share under 1 kHz, 1-3, 3-8 and over 8 (`aperiodicBands`), and how strongly it beats at the pitch (`noisePulseDb`, a rasp) -- and how far the level swings (`rippleDb`, a warble); `silent` or `short` where there is nothing to measure, `overlapped` where the note before still sounded |
| `dsp_sweep` | one control across its range, measured the same way |
| `node_probe` | one DSP node alone, each input held, ramped or stepped (exactly, through a wired math::add), at any rate and window length: per output finite, peak, RMS, DC; with `note`, pitch, speaking time, harmonics and frames of RMS and pitch through the render; the WAV is 32-bit float, so a NaN comes through |
| `dsp_match` | distance from a target recording, or the chanargs fitted to it |
| `breed_report` | a flock bred from an instrument as `gen::graft` breeds it, for a few seeds: each generation's champion, its edits, distance from a target, move from the last, level, brightness and balance, findings, and a WAV of the champions in turn |

The held-note measures read one note at a time, and say what they cannot
see only in part:

- an interval or a chord reads as some one pitch, confidently;
- an inharmonic sound -- a bell, a bar -- reads its strongest periodicity,
  often a hum an octave down, and clarity does not flag it;
- a glide or a bend reads its middle, with nothing to say it moved;
- two channels detuned apart read the clearer one;
- notes over about C9 and partials stretched past a quarter of the
  fundamental either side are not read reliably;
- `silent` is under -60 dBFS RMS, and `speaksMs` is at least 10, half its
  20 ms window.

There is no tool for a running instance of the program yet: the desktop
application has no control channel to reach.

## Tests

`npm test` here, or `ctest -R mcp` from the build, which sets `THINK_BUILD`.
`test/analyze.test.mjs` holds the held-note measures to signals built with
known answers. The others start the server over stdio and check each
tool's claim against the fixture in `test/` and the shipped `kit_tom.dsp`
and `bambooflute.dsp`; `test/tree.test.mjs` adds a detached worktree for
the length of the run and removes it after.
