Playing thinksynth
=================

Audio and MIDI
--------------

Audio goes through RtAudio and MIDI through RtMidi, so the same build talks to
ALSA, JACK, CoreAudio, WASAPI, CoreMIDI and WinMM without a per-backend code
path.

```sh
thinksynth -d rtaudio          # the default
thinksynth -d jack             # JACK directly
thinksynth -d none             # no audio device; useful headless
```

If you want JACK on Linux, start `jackd` before thinksynth -- RtAudio will use
the running server.

The audio API and device are remembered in `thinkrc`, and the preferences
dialog lists what the machine actually has -- RtAudio enumerates devices, so
there is nothing to type.

`thinkrc` lives under the platform's config directory --
`~/.config/thinksynth/thinkrc` on Linux, `~/Library/Application
Support/thinksynth/thinkrc` on macOS, `%LOCALAPPDATA%\thinksynth\thinkrc` on
Windows. A `~/.thinkrc` from an older version is still read if no current one
exists, but is never written back to.

On Windows, launching thinksynth does not open a terminal alongside it -- it is
a GUI-subsystem program. Run it *from* a terminal and it prints there anyway,
so `-h`, `-G` and every diagnostic still work when you want them; redirection
(`thinksynth.exe -h > log.txt`) works whether or not a terminal is involved.

The first run
-------------

With no configuration file anywhere, thinksynth writes one and starts with
four channels already loaded:

```
channel 0,keys/Rhodes.patch,30
channel 1,pads/Juno.patch,30
channel 2,bass/ElectricBass.patch,60
channel 3,leads/Pluck.patch,28
```

So the on-screen keyboard makes a sound immediately, and the channel spinner
moves between four different ones: an electric piano, a pad, a fingered bass
and a pluck, each at a level measured against the others. Edit or delete lines
to change that; delete the whole file to get the defaults back.

The patches are named relatively and looked up the same way DSPs are, which is
what lets the file survive the install moving -- a `.app`, a Windows zip and a
Flatpak all live somewhere the build never knew about. `THINK_PATCH_PATH`
overrides where they are searched for.

The main window has three modes, switched by the **Patch**, **Piece** and
**Sequence** buttons at the left of its title bar (Ctrl+1, Ctrl+2 and
Ctrl+3): patch mode is a channel's graph, its parameters and the keys, piece
mode is the composer's canvas, the sequencer, the piece's settings and the
piano roll, and sequence mode is grid tracks to click patterns into, with
what plays each one. Each keeps its own layout.

Keyboards and controllers
-------------------------

For MIDI, connect an external sequencer or keyboard to thinksynth's input port
using whatever your platform uses for that (`aconnect` or a patchbay on Linux,
Audio MIDI Setup on macOS). Assign a DSP to each channel the MIDI uses and turn
up the amplitudes. The on-screen keyboard works without any of this.

A channel's pitch bend bends the notes it is holding, two semitones either
way. An MPE controller (a Seaboard, a LinnStrument, an Osmose) plays one
patch with each note's own bend, pressure and timbre: add `mpe 1` to
`thinkrc`, with the channel its notes should play on in place of 1. Its lower
zone is folded onto that channel, each note's bend is 48 semitones either way
unless the controller sets its own range, channel 1's bend bends every note,
and pressure and CC 74 reach a patch as each note's `aux0` and `aux1`
(`ionode->aux0`). Two fingers on one pitch are one voice, the later finger's,
and a note let go of is bent no further.

A controller's knobs and sliders can move a patch's controls. On the desktop
the MIDI routing pane maps one by hand. In the browser, press **Devices** over
the keys, **MIDI in**, then **Learn knob**, and move a control on the patch panel and turn a knob,
in either order. The knob then moves the control of that name on whatever
patch the keys play, over that control's own range, so a menu steps through
its entries. The browser keeps the mappings; **Remove** takes one away. The
sustain pedal stays the pedal, and in a jam room knobs aren't mapped yet.

MIDI out
--------

A piece can be taken into a DAW as a MIDI file: **Export MIDI** in the
Composer's menu or under the page's piece source, or `genwav --midi`. Each
chain is a track, sections are markers, and chanargs are labeled
controllers.

The composer can also play external instruments. An instrument in a piece that
says `midi "Surge XT"; midichannel = 3;` is played on the MIDI output port
whose name matches, and falls back to its `dsp` where none does
([GEN_FORMAT.md](GEN_FORMAT.md) §4b). `thinksynth -L` lists the output ports;
the Composer's MIDI out section picks a different one on this machine and sets
the delay that lines the device up with the synth. In the browser, the page's
MIDI out button does the same through Web MIDI (Chromium and Firefox). Either
can also send MIDI clock, so a drum machine or a DAW follows the piece's tempo
and transport.

Sampled instruments
-------------------

The sampled instruments (`sampled_*.dsp`: strings, harp, horn, trumpet,
trombone, tuba, flute, oboe, clarinet, bassoon, upright piano, a drum kit,
timpani and orchestral percussion) play public-domain recordings that are not
in this repository: they are published as a release of their own, built by
the `sample packs` workflow. `scripts/packs.py install` (it needs ffmpeg)
downloads it into this user's data directory, where thinksynth looks --
`~/.local/share/thinksynth` on Linux, `~/Library/Application Support/thinksynth`
on macOS, `%LOCALAPPDATA%\thinksynth` on Windows, and the first of those for
the Flatpak too. A running thinksynth finds a newly installed pack the next
time it loads an instrument; the page offers each pack for download when
something in play needs it.

Composing
---------

A `.gen` file describes a piece the way a `.dsp` describes a sound: as a small
graph, in the same language, with the same scanner. Composer plugins -- tape
loops, Euclidean rhythms, L-systems, Markov chains, cellular automata, genetic
algorithms -- run in chains, each stage hearing only the one before it, and a
sink at the end says where the notes go.

```
instrument pad {
    dsp  "amb01.dsp";
    a    = 900 ms;
};

chain loop_ab3 {
    stage src gen::eno_line {
        notes = "Ab3"; period = 19.4 s; jitter = 1.5 s;
        prob = @density; hold = 6 s;
    };
    sink { instrument = pad; };
};
```

A piece carries its own instruments, so one file is the whole thing: open
`gen/airports.gen` from the main window's menu (**☰ → Open Piece...**), press
**Play**, and seven loops whose periods share no factor start and never
repeat. A `@knob` declared in the piece is a live slider, and one slider can
drive a stage's density and the instrument's own filter at once.

The line between composing and synthesis runs both ways. A DSP node can be a
stage -- `breath.gen` puts an `osc::simple` and an `env::adsr` in a chain,
running at the composer's rate, shaping a line's density over twenty seconds
with the same plugins a patch is built from. And a composer can reach back
into the instrument: `reshape.gen` rebuilds a channel around a different
`.dsp` every forty seconds and moves constants the patch never declared,
while the notes stay exactly the same.

Time carries its unit. `period = 19.4 s` is a free-running loop;
`period = 4 beats` is clocked and moves with the tempo. A piece with a
`seed` replays identically, and the build proves it: `scripts/gencheck`
loads every shipped piece, renders it twice through a virtual clock, and
diffs the two note streams byte for byte.

[gen/README.md](../gen/README.md) is the index of the shipped pieces,
[GEN_FORMAT.md](GEN_FORMAT.md) is the language, and
[UNIFICATION.md](UNIFICATION.md) is where the two languages are going, and why
they keep their `node` and `stage` keywords apart on purpose.

In a browser
------------

Two things to play: a patch -- one `.dsp` -- and a piece, a `.gen` composed as
it plays, with the knobs it declares and a piano roll of what it
delivered. Either is played from the keys on screen or from the computer
keyboard, and the page works on a phone: the keys take as many octaves as the
screen has room for, several fingers at once, and a phone opens them from the
**Keys** button at the bottom.

The solo page installs as an app (the browser's Install item, or Add to Home
Screen) and keeps itself for offline use: once loaded over https it plays with
no network, every shipped patch and piece included. A new build takes over on
the first load after it has downloaded, when no other window of the site is
open. The room page loads from the same copy, so its code always matches the
synth's.

Play -- touch or click the keys, or use the computer
keyboard: `Z` to `/` is an octave and a bit from C, `Q` to `P` the octave
above, and `-` and `=` move both, as do the arrows beside the keys. The page is
silent until the first press, which turns the sound on wherever it lands. In
*Patch*, choose **Text** to edit the `.dsp`, and **Load edits** to hear the change.

An instrument's parameters open as knobs if it names groups for them, and as a
list of sliders if not. **Knobs** and **List** show them the other way, which
the browser remembers for that instrument; the desktop's Patch params does the
same. On a phone or in a narrow window
*Patch* opens on them, as **Controls**, beside **Graph**, **Text** and **Grow**.

*Patch*'s **Grow** view changes a patch for you. **Grow** makes one random edit
to its graph -- a node spliced into a wire, an LFO on a constant, a second
voice -- and **Evolve** searches for the graph nearest another patch's sound or
a recording's. Each graph lands in a list, and the keys play whichever row
you pick, so any two can be compared by ear; **Hear target** plays what it
is evolving toward. **Keep** downloads the chosen graph as a `.dsp`.

Switch to *Piece* for the other half: pick one of the shipped `.gen` files
and press **Play**. The knobs are whatever the piece declared
and move it as it runs; a double click puts one back where the piece had it; the **Piano roll** strip is what the scheduler has
delivered, a color per channel. The keyboard still plays, into whatever
chains the piece routed `input midi` to.

*A band* plays the same piece as its players -- a card for each chain that
plays notes, named for its role. Drag a player's pad across from calm to busy
and up from steady to wandering -- on a drawn pattern, the pad drops notes
toward calm, rolls them toward busy and loosens the line upward, leaving the
drawing as it is; ▲ and ▼ move it an octave. A card shows the player's own
picture: a grid to click notes into, a Life board to paint on. **Vary** is
another take of what it plays, from where the piece is, and the numbered
takes go back to one; **Keep** turns the take into notes, and **Rest** leaves
it out while it plays. **Key** is a root and a mood every player but the
drums moves to. A piece's sections are its **scenes**: one chosen is played
from, a Rest is written into the scene playing, and **+ Scene** copies a scene
to change. All of it but a Rest in a piece with no scenes is written into the
`.gen`, which **Undo**, **Save** and **Open** treat as a document.

![The web page's band, playing village.gen](screenshots/web-band.png)

**Channels** has a line for each channel the piece touches. A piece that
carries its own instruments has aimed them itself and says so. One whose
sinks just name channels -- `fern.gen` asks for something plucked and a soft
pad -- is asking the reader to aim them, and the page fills each from the
same patch the desktop's first run puts there, so the piece sounds without
being set up; the menu on its line is every shipped `.patch` and `.dsp` if
you want something else.

**Share**, beside Save, copies a link that opens the page with the piece as
loaded (on a phone it opens the share sheet). The piece is in the link, after
the `#`, which no server is sent: a shipped piece by its name and the lines
you changed, which keeps the link short, and any other piece whole. So are the
instruments you chose for its channels and the seed of a piece that pins none,
so it plays the same notes. A link made from a shipped piece that a later
version of the site changes says so, and does not open. Controls in Patch params, tunings, speed, Master, mute
and solo, MIDI maps, layouts and your own samples stay behind; a channel's
level comes along where its instrument is the piece's own. A piece too
long for a link needs **Save**. Whoever opens one presses Play to hear it,
and their last session is kept until they change the piece. An edited
instrument graph that the piece plays turns **Share** off.

Playing together
----------------

`jam.html` is the same synth with a room around it: several people, one
piece, each browser rendering the whole of it. The piece's text is shared
and edited together, with everyone's cursors; Play starts every peer's
transport at one agreed moment; a knob moved anywhere moves everywhere at
the same point in the piece; keys play into the seat you took. What
crosses the network is the score, never the audio.
[JAM.md](JAM.md) is the design.

It needs a relay: one small server that holds the document, answers the
clock, and introduces the peers to each other. Run it beside the site
(building the site is in [BUILDING.md](BUILDING.md)):

```sh
node relay/relay.mjs                                   # ws://0.0.0.0:8787
node wasm/web/serve.mjs --relay ws://localhost:8787    # http://localhost:8080/
```

and open `http://localhost:8080/jam.html`, pick a room and a name, Join,
Start, take a seat, Play. A second tab in the same room is a second peer.
For a second machine on the LAN, forward the site's port and open it as
`localhost`; the relay needs no secure context, so give it the first
machine's address: `?relay=ws://ADDRESS:8787` on the URL, or `--relay` to
that machine's `serve.mjs`. A new room is seeded with `gen/airports.gen`;
`?piece=ebb.gen` seeds it with another.

The numbers panel shows what the clocks think -- the relay's round trip
and the spread of the offset, the audio clock's residual -- and how many
commands arrived after their time. **Download the tape** on two peers
after a play, and diff them: they should be the same file.
