thinksynth
==========

thinksynth is a modular synthesizer and a composer. Sounds are graphs of
DSP nodes -- oscillators, filters, envelopes, delays and arithmetic --
written in a small language and rendered in real time. Pieces are graphs
too: chains of composer stages that write the notes as they play. The
same engine runs on the desktop (Linux, macOS, Windows) and in a browser.

[Try it in your browser](https://thinksynth.org/) -- it works
on a phone, and installs as an app that plays offline.

Features
--------

- **Modular synthesis.** Every node is a plugin: subtractive and FM
  synthesis, physical models, resonators, waveshaping, samplers and a range
  of filters. New nodes are ordinary shared libraries.
- **Patches you can read.** A `.dsp` is a short text file; templates and
  libraries give common blocks names (a filter, a breath, a drum).
  Patches put graphs on MIDI channels, so one instrument can layer voices.
- **A live node editor.** Edit a patch's graph while it plays, on the
  desktop or in the browser, and look inside the templates it uses.
- **Composing.** A `.gen` piece chains composer plugins -- tape loops,
  Euclidean rhythms, L-systems, Markov chains, cellular automata, genetic
  algorithms -- and carries its own instruments. Knobs it declares are live
  sliders, and a piece with a seed replays identically.
- **Three ways to play.** Patch mode (a channel's graph and the keys),
  piece mode (the composer's canvas and a piano roll), and sequence mode
  (grid tracks to click patterns into).
- **MIDI in and out.** Keyboards and MPE controllers, knobs mapped to
  controls, external instruments and MIDI clock, and pieces exported as MIDI
  files.
- **In the browser.** The whole engine as WebAssembly in an AudioWorklet:
  patches, pieces, a band view, and a search that evolves a patch toward a
  sound.
- **Playing together.** Jam rooms where several people play one piece,
  each browser rendering it locally; only the score crosses the network.
- **Sampled instruments** from public-domain recordings, installed as packs.

Screenshots
-----------

A piece playing on the desktop: `gen/mirrorball.gen`'s chains on the
canvas, its knobs and scale beside them, and the roll underneath.

![The desktop in piece mode, playing mirrorball.gen](docs/screenshots/desktop-piece.png)

A patch: the Rhodes's graph, which can be edited live, and its parameters.

![The desktop in patch mode, with the Rhodes's graph](docs/screenshots/desktop-patch.png)

The same engine in a browser, playing the same piece, and on a phone.

<p>
<img src="docs/screenshots/web-piece.png" alt="The web page playing mirrorball.gen" width="74%">
<img src="docs/screenshots/web-phone.png" alt="The web page on a phone, the roll in front" width="24%">
</p>

More pictures, of sequence mode and the band, are in
[docs/screenshots](docs/screenshots).

Getting started
---------------

**In a browser:** open <https://thinksynth.org/>, press
**Start**, and play the keys on screen or the computer keyboard (`Z` to `/`
and `Q` to `P`). Switch **Play** to *a piece*, pick one, **Load** and
**Play**.

**On the desktop**, build it. On Debian or Ubuntu:

```sh
sudo apt install build-essential cmake ninja-build flex pkg-config \
    libgtkmm-4.0-dev libsigc++-3.0-dev libasound2-dev
cmake -S . -B build
cmake --build build
./build/src/thinksynth
```

There is nothing to set up: the first run loads four channels (an electric
piano, a pad, a bass and a pluck), so the on-screen keyboard plays at once.
Connect a MIDI keyboard to thinksynth's input port to play from it. To hear
a piece, open `gen/airports.gen` from the menu (**☰ → Open Piece...**) and
press **Play**.

Pre-release builds for Linux, macOS and Windows are on the
[releases page](https://github.com/mishan/thinksynth/releases).

Next:

- [docs/BUILDING.md](docs/BUILDING.md): dependencies, build options, the
  tests, and building and hosting the web page.
- [docs/PLAYING.md](docs/PLAYING.md): audio and MIDI setup, controllers,
  MIDI out, the sampled instruments, composing, and jam rooms.
- [gen/README.md](gen/README.md): the shipped pieces, each built around one
  idea and meant to be read as well as heard.

Documentation
-------------

| | |
|---|---|
| [docs/BUILDING.md](docs/BUILDING.md) | building the desktop program and the web page, options, tests, hosting |
| [docs/PLAYING.md](docs/PLAYING.md) | audio, MIDI, controllers, sample packs, composing, jam rooms |
| [docs/DSP_FORMAT.md](docs/DSP_FORMAT.md) | the `.dsp` and `.patch` formats, templates, and the rules for writing them |
| [docs/GEN_FORMAT.md](docs/GEN_FORMAT.md) | the `.gen` format: chains, sinks, instruments, knobs, the arrangement |
| [docs/NODES.md](docs/NODES.md) | every node's args: direction, default, range, units. Generated from the plugins |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | the layers, key classes, threading model, audio and MIDI paths |
| [docs/AUDIO.md](docs/AUDIO.md) | the output stage: clamping, gain staging, arg initialization, the harnesses |
| [docs/NODE_EDITOR.md](docs/NODE_EDITOR.md) | the visual editor's model, behavior and layout |
| [docs/GUI.md](docs/GUI.md) | the two front ends: modes, panes, the current channel, the keys, tuning |
| [docs/VISUALIZERS.md](docs/VISUALIZERS.md) | writing a visual module, and how probes work |
| [docs/PORTING.md](docs/PORTING.md) | macOS and Windows: decisions, build system, CI, traps |
| [docs/PACKAGING.md](docs/PACKAGING.md) | the three install layouts, dependency closure, GTK bundling, Flatpak |
| [docs/JAM.md](docs/JAM.md) | playing together in a browser: the plan, milestones and risks |
| [docs/JAM_BACKLOG.md](docs/JAM_BACKLOG.md) | what comes after those milestones, and the decisions to make early |
| [docs/UNIFICATION.md](docs/UNIFICATION.md) | uniting the two languages: what has landed and what is left |
| [TODO](TODO) | what is left |
