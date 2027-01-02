# The shipped pieces

Each `.gen` file here is meant to be read as well as heard. Some of them
exercise every composer plugin in the tree and every ability the `.gen`
language has, each built around a single idea rather than around being
impressive; the rest are pieces first and lessons second. The comment at
the top of each file is the lesson; this is the index.

Open one from the main window's menu (**☰ → Open Piece...**) and press **Play**.

Writing one: [`../docs/GEN_FORMAT.md`](../docs/GEN_FORMAT.md) is the language, and
its "Rendering and measuring" is how to check a mix, each instrument alone
included.

**The sections below are in the files.** Each piece declares
`category "Game music";` beside its `name`, and that is what the Composer's
Open and the page's piece menu group by -- so this index and the menus say the
same thing because they are the same fact, rather than because somebody kept
them in step. They were not in step: three pieces had drifted out of every
section here before the field existed. `scripts/gencheck` now fails a shipped
piece that is filed under none of the eight or under something else; a piece of
your own may say whatever it likes, and one that says nothing lands under
Uncategorized. See [`../docs/GEN_FORMAT.md`](../docs/GEN_FORMAT.md) § 7a.

`airports.gen`, `weather.gen`, `breath.gen`, `reshape.gen`, `colony.gen`,
`ebb.gen`, `eddy.gen`, `round.gen`, `orrery.gen`, `overworld.gen`, `cavern.gen`, `boss.gen`,
`attract.gen`, `village.gen`, `invention.gen`, `belfry.gen`, `warehouse.gen`,
`anthem.gen`, `acetate.gen`, `boombox.gen`, `outrun.gen`, `nightdrive.gen`, `transmission.gen`, `pearl.gen`,
`riviera.gen`, `cumulus.gen`, `kodachrome.gen`, `lighthouse.gen`, `lantern.gen`, `midnight.gen`, `tide.gen`, `scratch.gen`, `seq.gen`, `cloud.gen`, `thaw.gen`, `winds.gen` and `free.gen` need nothing
else: they carry their own instruments. An `instrument` block names a `.dsp` and the chanarg values that
make it *this* instrument, a sink binds to the name, and the loader puts it on
a channel and loads it for you — one file you can send somebody. A piece knob
can reach in there too, so one slider drives a composer and an instrument at
once. See [`../docs/GEN_FORMAT.md`](../docs/GEN_FORMAT.md), and `../docs/UNIFICATION.md`
for where this is going.

The rest still name channels, so aim the ones each header lists at patches you
like before pressing Play. The remaining timbre piece, `bloom.gen`, moves
`amp`, the one chanarg every channel has, so it does something audible
whatever is loaded; its filter components need `amb01.dsp`. Channels are 1–16 here, the same
numbers the main window's patch tabs show.

## The window

The canvas is the piece. Chains read left to right, one row each; the knobs a
piece declares sit in a lane across the top with a wire down to every param
they drive. Everything is reachable from there:

- **Drag a knob node's track** to move it while the piece plays. The file
  remembers where you let go.
- **Drag from a knob's port** — the dot on its bottom edge — onto a stage box
  to bind it. The drop asks which param, because a stage with six numbers is
  six honest answers. Unbinding is in the Selection tab, next to the param it
  releases.
- **Press the handle** in a stage box's title bar (the three little sliders)
  for that stage's parameters, with units and knob bindings.
- **Double-click a stage** that draws something to fill the canvas with it, and
  again — or Escape — to put it back. `glider.gen` is the piece to try this on.
- **Drag a stage box** sideways to reorder its chain.
- **M and S** at the foot of a chain's name mute it, or solo it so only the
  soloed chains are heard. Both are live and not saved; the chain keeps
  running underneath, so it comes back mid-phrase.
- **The lights**: while the piece plays, each arrow lights as an event goes
  along it and each stage's dot as it emits; the arrows into the sinks turn red
  when the mute, a solo or the arrangement drops what reached them. *Color
  Notes by Chain* colors the piano roll by the chain that made each note, and
  stripes each chain's name to match.
- **The triangle** on a chain's name collapses it to one short line, its
  stages and sinks shrunk to pills; *Collapse Chains* and *Expand Chains* do
  every chain. When the view is wide enough the chains are laid out in
  columns, in file order down each one.
- **The arrangement**: a piece with sections gets a lane above the chains, a
  block per section as wide as it is long, the one playing lit and a line
  where the transport is, and a row per chain with its level in each section.
  Click a cell to step that chain's level there -- as written, silent, half --
  which is heard at once and written into the piece. Click a section's block
  to jump there: the piece is played up to it silently, so every generator is
  where it would have been, and goes on from there.
- **F** on a chain freezes it: what it played in the last two bars becomes a
  new chain, `<name>_frozen`, with a `gen::grid` holding the phrase, and the
  original is muted (on the room page it is left playing). The frozen chain
  keeps the original's `start` and its level in every section. Edit the
  grid, or unmute the original and keep both.
- **Drawn controls**: besides grid, life, ca and evolve, the euclid ring is a
  control -- a click in its middle adds a hit (the other button takes one
  away) and dragging round the ring turns the pattern -- and accent's steps
  are drawn and clicked to mark the ones to lean on. What a grid, the ring or
  accent's steps are set to is written into the piece at the end of each
  gesture, in the window and on the page, and so is a knob when it is let go
  of.
- **Click an arrow** to probe it: a small roll under it shows the last three
  seconds of what the stage before it let out, and, for a transformer, what
  went into it as outlines -- so a swing or a humanize is a bar beside its
  outline, a chance's drop an outline with no bar, a transposition a bar above
  it. Click again, or Escape, to put it away.
- **Ctrl+wheel** zooms.

Beside the canvas, in piece mode, are two tabs: *Piece settings* for the
things the whole file declares — name, seed, tempo, knobs, scales, presets —
and *Selection* for whatever is selected on the canvas, which clicking raises
for you. New, Open, Save and Revert are in the menu; **☰ → Piano Roll** puts
the roll away when the canvas wants the whole window.

Behind the canvas is the *Sequencer* tab: every `gen::grid` in the piece as a
track, one row per degree of its ladder, with the channel and what plays it
at the left. Click a cell for a note, again for an accent, again to clear it;
drag a note to the right to tie it, and use the right button to erase. What
you draw goes into the piece, so Save keeps it. `scratch.gen` is five tracks
to start from.

**Sequence** mode (Ctrl+3) is that pane on its own, over a sequence of its
own: a copy of `scratch.gen`, kept apart from the piece open in piece mode.
There each track's heading is a button naming the graph that plays it; pick
another and the track follows — a graph that ignores the note, like a kick,
gets a grid one row tall, and one played at pitch gets a ladder back. Save
asks where, so the shipped scratch pad stays as it is.

Every piece is gated: `scripts/gencheck` loads all of them on every build, and
requires each one with a generator in it to deliver something inside a minute
of virtual time — a piece that loads and then says nothing is a piece with a
typo in it.

## Start here

| piece | the idea |
| --- | --- |
| [`airports.gen`](airports.gen) | **Free-running time**, and **a piece that carries its instrument.** Seven tape loops whose periods share no factor, so the piece never repeats. The original: `gen::eno_line`, a live `@density` knob, and a slow filter sweep the v1 format had no way to say — and now an `instrument` block, so it is the one piece here that needs no setting up at all. |
| [`pulse.gen`](pulse.gen) | **Clocked time.** The same machinery with every duration written in `beats`: change the tempo and four Euclidean patterns move together and stay locked. The other half of airports' argument — the clock lives in the value, not in the plugin. |
| [`loosen.gen`](loosen.gen) | **What a transformer does.** One Euclidean phrase, played straight, humanized, and then quantized, on three channels at once. Mute two and listen to each alone. |

## Playing it yourself

| piece | the idea |
| --- | --- |
| [`free.gen`](free.gen) | **Nothing composed.** Eight `input midi` chains, each straight into an instrument of its own: the piece for a room that wants only seats. In a room, the picker beside your seat puts it on another graph at the next bar, for everyone. |
| [`hands.gen`](hands.gen) | **Live MIDI in.** Nothing generates anything: every chain is fed by `input midi`, so hardware MIDI and the on-screen keys on a chain's channel drive an arpeggiator, a corrector, and a slow shadow. The piece that shows why `THC_EV_NOTEOFF` exists. |
| [`voice.gen`](voice.gen) | **Live audio in.** A string machine holding a chord, and a vocoder whose modulator is the microphone rather than another channel: talk and the chord says what you say. The one piece whose input is a sound rather than a note — title bar → **Live in**, then turn `Mic gain` up until the bands open, and `Chord` down to 0 once they have. Headphones: a microphone and speakers in one room is an oscillator. |
| [`scratch.gen`](scratch.gen) | **The pattern you click.** Five `gen::grid` tracks and nothing else — rows are degrees of a ladder, columns are steps, and what plays is what is drawn. Press Play, enlarge a grid and click cells while it runs; a cell lands on the next step. The keys track also declares `input midi`, so a phrase you play draws itself on the grid and loops. The place to start if you want to hear your own pattern rather than read somebody's piece. |
| [`seq.gen`](seq.gen) | **A sequencer for a room.** Six `gen::grid` tracks — four synthesized drums, a bass and a pad — and nothing else. Open it in a room and everybody there clicks the same pattern from the Sequencer pane: a click is a stamped command, so it lands on the same step on every peer, and the one who made it writes it into the shared document for whoever joins next. |
| [`glider.gen`](glider.gen) | **A picture that is a control.** Conway's Game of Life, played. Double-click a stage on the canvas to fill the window with its board, then click cells while it runs — the next generation takes whatever you leave. **Capture to file** writes the board you made back into the piece. |

## Algorithms

| piece | the idea |
| --- | --- |
| [`fern.gen`](fern.gen) | **L-systems.** One grammar at three depths, three tempos and three octaves. Brackets push and pop time as well as degree, so a branch runs alongside what follows it and polyphony falls out of the grammar. |
| [`loom.gen`](loom.gen) | **Markov chains, and cellular automata.** A markov stage listens to an L-system in the same chain and paraphrases it with the teacher struck silent; underneath, rule 110 walks a sixteen-cell ring with the rule on a slider. |
| [`growth.gen`](growth.gen) | **Genetic algorithms over phrases.** `gen::evolve` plays its current champion each cycle and runs a generation while it sounds, so the piece *is* the search. |
| [`reshape.gen`](reshape.gen) | **The composer changes the instrument.** Two chains emit no pitches: one rebuilds the channel around a different instrument every forty seconds, the other reaches inside whatever is there and moves a constant the patch never declared. The notes never change — everything you hear moving is the instrument underneath them. |
| [`colony.gen`](colony.gen) | **A chain is a pipeline.** Four stages, each hearing only the one before it: a Euclidean rhythm draws itself onto Conway's board, a markov learns the colony that grows and paraphrases it, and a harmonizer answers every note with a chord counted in scale degrees. The rhythm is never heard — its notes become *cells*, so everything you do hear is a consequence. Silence the line and the board plays three pitches forever. Underneath, `gen::swap` and `gen::reshape` rebuild the instrument while none of that changes. |
| [`eddy.gen`](eddy.gen) | **Rings that drift.** Five `gen::euclid` rings round four chords, each with `drift`: now and then a hit moves a step or plays a neighboring note, and the oldest change goes back to make room, so the groove wanders and stays itself. The keys' ring is twelve steps against sixteen. The Drift knob at 0 plays it as written. Seeded. |
| [`breath.gen`](breath.gen) | **DSP modules composing.** An `osc::simple` and an `env::adsr` in the chains, running fifty times a second on the composer's side — the same plugins a patch is built from, wired with the same `->`, modulating the music instead of the audio. One breathes a line's density over twenty seconds; the other shapes another over ten minutes. |

## Timbre as material

| piece | the idea |
| --- | --- |
| [`weather.gen`](weather.gen) | **Generative timbre, plainly** — and **one knob, both worlds.** Four random walks pointed at knobs, over a pad of three lines: the walk emits a number and does not know where it lands, and the sink names the target. It carries that pad now, so `Breadth` drives a stage's density and two of the instrument's own chanargs from one slider, and `Tail` sets the pad's release in milliseconds. Read its header before pointing a walk at something new — a chanarg's range belongs to the patch, and `amp` runs 0–127. |
| [`tide.gen`](tide.gen) | **Presets, and the line between two.** `gen::morph` travels between two named chanarg vectors — as a generator on its own clock, and as a transformer where each note schedules its own sweep. |
| [`bloom.gen`](bloom.gen) | **Genetic algorithms over timbre.** `gen::breed` searches the corridor the piece's own presets declare. A component neither preset names cannot be invented, which is the reach limit stated as arithmetic. |
| [`cloud.gen`](cloud.gen) | **A recording as a texture.** `cloud.dsp` holds the tree's own orchestra hit and ride cymbal as grain clouds (`osc::grain`) sustained for as long as a note is down, three `eno_line` loops of long notes hold chords of them, and two `gen::walk`s move where in the recordings the grains come from and lean the cloud from the hit to the ride. Under it `bed.dsp`, three colors of noise through wandering bands; once a minute, when `xform::chance` allows, a singing bowl. Every channel is in one `fx/space.dsp` on the mix by its `send`. Ten minutes, arranged in seconds. |
| [`thaw.gen`](thaw.gen) | **The spectral nodes, one part each.** Chords of `frost.dsp`, a bell whose strike `fft::freeze` catches sixty milliseconds in and holds as a pad, go through `fx/sieve.dsp`: open at first, then thinned until only their strongest partials whistle (Sieve), then inverted so the notes are taken out and the shimmer between them is left (Hollow). A tune on `rhodes.dsp` through `fx/freeze.dsp`, which a `gen::steps` row on `fx.freeze` turns on for the last bar of every four, stops on an instant and hangs there. Plucks through `fx/blur.dsp` swell and linger into a wash in Smear. A second rhodes plays the tune through `fx/shift.dsp` a fifth up with its formants kept (Fifth), then with every partial moved 97 Hz more, so its harmonics are no longer harmonic (Ring). Six knobs, Shimmer, Smear, Thin, Hollow, Shadow and Ring, are set by each section. |
| [`winds.gen`](winds.gen) | **Instruments that are blown.** `flute.dsp` is `osc::jet`, an air jet across a waveguide bore; `clarinet.dsp` and `sax.dsp` are `osc::reed`, a reed into a bore. Each patch only breathes, so a note speaks when the air passes the threshold and chokes off under it. The flute's tune in a five-in-eight rhythm, a clarinet part `xform::counterpoint` puts under it every other time round, a growling saxophone bass. Seeded. |
| [`westcoast.gen`](westcoast.gen) | **West Coast synthesis.** Nothing filtered down from bright: `bongo.dsp`, an FM pair folded by `dist::fold` and struck through `filt::lpg`, the vactrol gate that closes the filter and the gain together so a note darkens as it fades, in two Euclidean lines, five against seven, the second thinned by `xform::chance`; under them `wcdrone.dsp`, a fifth whose fold drifts and whose gate a looping `env::ad` breathes. Seeded. |
| [`tables.gen`](tables.gen) | **Wavetables, each moved by something else.** Three `osc::wavetable` voices, the colour of each the table it reads: `wtvowels.dsp` through five vowels, its `vowel` chanarg walked by `gen::walk` so the chords change what they say; `wtsweep.dsp`, a saw's partials added one by one under an envelope, as a pluck on a Euclidean line; and `wtpwm.dsp`, a band-limited pulse whose width breathes under its own LFO. Seeded, so the browser renders it against the desktop. |

## Pieces

Ten files where the idea is the music and the mechanism is in service of
it. Each carries its own instruments; each header says how it is put
together, in the same detail as the others.

| piece | the idea |
| --- | --- |
| [`ebb.gen`](ebb.gen) | **Two keys and the tide between them.** A C pentatonic cloud that never changes, over a ground that does: two bass chains, one on A and one on F, each with its own control-rate sine, wired so one is empty where the other is full. The piece turns from A minor to F lydian and back on a cycle the `Tide` knob sets, with nothing transposed — only the root moves. One upper voice takes a side and plays the lydian fourth on the F side alone. |
| [`round.gen`](round.gen) | **A canon on one grammar.** One L-system subject, three entries: straight, six steps later a fifth up, and at half speed an octave and a half down. The lag is written as rests in the axiom, the augmentation as `math::mul` on the `Pace` knob, and the ladders are pentatonic so every lag is consonant. Take the trailing rests off the lead and it becomes a phase piece. |
| [`orrery.gen`](orrery.gen) | **Gears on one clock, and a bass that reads the chords.** Four Euclidean rings of different sizes in `beats`, a harmonizer spelling the chords by degree and voicing each against the one before it, a genetic lead on the `Lift` knob, and two voices swapped under it every thirty-two bars. The bass follows the progression without a message passing between chains: its pool is one four-bar phrase long, five notes under each chord, and the ring is the index. |
| [`invention.gen`](invention.gen) | **Two voices on a Moog, a chorus on the way out, and the ornaments are rules.** In the spirit of Wendy Carlos: a two-part invention in D minor, a saw lead and a square bass each on their own patch, a harpsichord of broken chords from a pool, and for once an L-system's rules are not empty -- `M`, `T` and `N` in the axiom are rewritten into a mordent, a trill and a turn on whatever note the turtle is standing on. The alto reads the same axiom with the ornaments spelled plain, through `xform::counterpoint`, every other time round, on a `Third` fader. |
| [`discreet.gen`](discreet.gen) | **Two phrases and a tape loop, for twenty minutes.** Discreet Music's arrangement: two `gen::lsystem` phrases of different lengths, 13 and 18.6 seconds, on one electric piano, into `fx/tapeloop.dsp`, a 14-second loop that keeps 88% of each lap, so everything played comes back layered under what is played next and the two phrases drift against each other and the tape. `xform::cloud` thickens the second phrase for five minutes. The room is a send: `fx/space.dsp` on the mix at `mix = 0`, the piano's `send` into it, and a walk riding `fx.send`. |
| [`cumulus.gen`](cumulus.gen) | **Ambient house, and a mixing desk played as an instrument.** A beatless dawn -- a shortwave radio between stations, a pad, a ride cymbal played down into a slow swell (the piece choosing its sampler's file with `smp.file`), and a voice reading a line -- with a groove let in under it. The break is `osc::stretch` keeping its pitch at the piece's tempo, its filter ridden open by `gen::steps` and wound to a halt by `fx/tapestop.dsp` before the drop. The snare is dry but for one hit in four bars, and the last word of each line, thrown into `fx/dub.dsp` by `xform::throw`. Sub, acid, a dub siren. |
| [`shimmer.gen`](shimmer.gen) | **Five long notes into a reverb that climbs.** `glass.dsp` and `pad.dsp` on five `gen::eno_line` loops of their own lengths, into `fx/shimmer.dsp` on the mix -- `delay::fdn` with a pitch shifter in its feedback, so everything comes back an octave up, and again. A `misc::drift` at control rate, read by a `gen::walk`, writes the `Interval` knob, taking the climb between a fifth and an octave. Sections in minutes. |
| [`kodachrome.gen`](kodachrome.gen) | **A summer remembered off a worn tape.** In the way of Boards of Canada: `fx/cassette.dsp` is the master effect, so one motor's wow bends everything and its hiss and dropouts are the room. Drifting `analog.dsp` chords from `xform::harmonize`, a thin lead through a dotted-eighth echo, the kit swung behind the beat and crushed to 12 bits by `fx/crush.dsp`, and a child's voice from `speak.dsp` arriving through `fx/reverse.dsp`, each word swelling in backwards. |
| [`lighthouse.gen`](lighthouse.gen) | **Arpeggios turning against each other, and builds that drop.** In the way of Orbital: three `gen::euclid` arpeggios in cycles of three, five and seven sixteenths, an acid line under `fx/sweep.dsp` ridden a bar at a time by a `gen::steps` row, and the break cut into sixteenths by `slicer.dsp`, played in a new order and caught by `fx/stutter.dsp` on the last two beats of every four bars. Each build is `riser.dsp` climbing, and `revcymbal.dsp` lands on the drop; both repeat every eight bars and are muted everywhere else, which is what keeps them in place. |
| [`lantern.gen`](lantern.gen) | **One knob, and the arrangement is where it is set.** Every part listens to `@energy`: `xform::chance` thins the arpeggio and the hats, a glass line and a clap come in only above a threshold written as arithmetic on the param, and `xform::level` lifts the pad. Each section sets `@energy` as it begins, so the form is a list of numbers; after the first pass it goes round from `kindle` with `section loop`. Move the knob by hand and it holds until the next section sets it. |
| [`midnight.gen`](midnight.gen) | **A countdown that lands on time.** Press Play at 11:57:00 and it reaches midnight at midnight: at a hundred and twenty a second is two beats, so the clock that opens it is a real one. Every tune is written once in scale degrees and phrased twice, in D minor for the old year and D major for the new. A voice from `speak.dsp` counts down the scale through `xform::say`, and sings the theme's first five notes as "happy new year" once it is. The countdown and the fills are `gen::phrase` with `once = 1`. The fireworks are instruments written in the file, on the `Fireworks` knob. |

## Game music

Six pieces in the idioms of the consoles and cabinets, which were generative
music before the word: a few voices, a loop, and a chip's tricks for making
them sound like more. Each is written, where it is written, as a depth-0
L-system -- an axiom that nothing rewrites is a phrase said one step at a
time, with rests, and with `_` tying a note across the steps after it. Each
carries its own instruments.

| piece | the idea |
| --- | --- |
| [`overworld.gen`](overworld.gen) | **A console's voices, and the echo.** Two pulses, an arpeggio pulse, a triangle and noise, at a hundred and fifty. The tune is one grammar in sixteenths with ties; the second pulse plays only its echo, a dotted eighth behind, through `xform::echo` on the `Echo` knob. The arpeggio is a sixteen-step ring over a hundred-and-twenty-eight-note pool, and the `Duty` knob is the lead's pulse width, reaching into the instrument. |
| [`cavern.gen`](cavern.gen) | **Seven to the bar, and water that keeps no time.** An ostinato and a heartbeat on a seven-step ring, a tune in seven-eight on the phrygian ladder, and a markov that hears the tune with the teacher silenced and dreams it on a bell. Over all of it, `gen::ca` running rule 30 in *seconds*, on the `Drip` knob: the machine keeps seven, the cave keeps none. |
| [`boss.gen`](boss.gen) | **A riff that never moves.** Two bars of sixteenths on E, a tresillo of stabs spelled by `xform::harmonize` from E phrygian, a solo bred by `gen::evolve` on the `Fury` knob, gated by `xform::form` to three phrases in four and rebuilt around the other of two voices every sixteen bars, and a gear of seven sixteenths turning against the four. The hats go through `xform::chance` and `xform::ratchet`. |
| [`attract.gen`](attract.gen) | **One voice pretending to be a chord.** The arpeggio-chord trick: a sixty-four-step ring of thirty-second notes over a hundred-and-twenty-eight-note pool, one voice sounding a chord a bar. `gen::morph` sweeps the chip's filter between two presets and back through a `*` sink, a walk moves its pulse width, and the tune slides into every note on the `Glide` knob. |
| [`belfry.gen`](belfry.gen) | **A castle at night.** Harmonic minor with its leading tone, sixteenth arpeggios from a pool, an organ whose triads are three rings in lockstep because a G and a G sharp cannot both be spelled from one scale, a lead with a mordent and a cadence trill written as rules, and a galloping kick. The second pulse is the lead's echo for four bars and the lead in thirds for four, two chains on one instrument through `xform::form`. |
| [`village.gen`](village.gen) | **Chords that behave, and a second voice that argues.** A town theme with a shuffle. `gen::progression` walks the chords of G major with a cadence every four, spelled by `harmonize` on one chain -- voice-led, so the comping hand stays where it is -- and played by `xform::bassline` on another that shares its `seed`, so the two agree without a message. A pentatonic tune, and `xform::counterpoint` hearing the same grammar and putting a first-species voice under it. `xform::swing` on the `Shuffle` knob, `xform::form` for the intro and for the bars the flute sits out, `chance`, `ratchet` and `level` on the brushes. |

## The floor

Two pieces for a room with a kick in it, and the plugins and graphs the room
turned out to need: a monophonic bass that slides (`mono = 1` on the io node
and a slew on the frequency), effect graphs on a channel's sum for the delay
throw and the reverb tail, and three composers -- `gen::steps` for a row of
values to a knob, `gen::pump` for the sidechain a channel cannot hear, and
`xform::transpose` for the octave down. They are also the first two pieces
with an arrangement rather than a texture: a list of `section` statements at
the top saying, in order, how long each stretch of the piece is and which
chains it mutes or leans on, and `section end` so the piece stops.

And the two that stop a written line repeating itself exactly: `xform::vary`,
which does one of six things to each note -- leaves it out, takes it an octave
away, pushes it off the grid, says it twice, leans into it from the scale, or
flicks a mordent on it -- and `xform::accent`, which weights a note by where it
falls, over a pattern and across a bar. `gen::euclid` answers three bars with a
fourth from its `fill` pool. The filter envelopes in `supersaw`, `stab`, `bass`
and `ladder` are scaled by velocity, so all of that is heard as tone and not
only as level; `pluck` already was. `vary` also dresses every note, beside
that one thing: `pan`, `tone` and `attack` move the note's `aux0`, `aux1` and
`aux2` by up to that much either way, which a graph reads per voice (see
`docs/DSP_FORMAT.md` on the io node). `supersaw` reads `aux1` as an octave of
cutoff either way, so `tone = 0.5` on a line through it is a line whose notes
are each a little brighter or darker than the last.

`xform::cloud` goes the other way: one note becomes `count` copies spread over
`time`, each a pitch from `scale` within `pitch` semitones, each quieter than
the last by its `level`, each placed somewhere else in `aux0` -- a held chord
arriving in pieces, the note-level counterpart of `osc::grain`.

| piece | the idea |
| --- | --- |
| [`warehouse.gen`](warehouse.gen) | **Techno.** A bass line in sixteenths whose `hold` is longer than its `step`, so adjacent notes slide on a one-voice instrument and a rest is a fresh attack; `gen::steps` walking the bass filter's cutoff through eight values, and a row of accents on the hat's `amp`; stabs from a ring with rests in its pool into `fx/echo.dsp` on their channel, answered every fourth bar by the ring's `fill` pool; `xform::accent` weighting the bass, which its filter hears as brightness; a supersaw pad in `fx/hall.dsp` with `gen::pump` ducking it under every kick on the `Pump` knob; and sixty-four bars of `section` at the top saying where the piece goes, over `fx/limiter.dsp` on the mix -- a top-level `effect` statement, which is the one place a limiter can be. |
| [`anthem.gen`](anthem.gen) | **Trance.** A chord a bar on a supersaw pad, voice-led so Am F C G moves rather than climbs, chopped by a sixteenth-note gate from `gen::steps`; plucks arpeggiating the chord tones into a delay, pumped by `gen::pump`, with every eighth bar coming from the ring's `fill` pool; a rolling offbeat bass and a second copy an octave down through `xform::transpose` that the arrangement swaps in for the breakdown; a lead whose filter climbs over eight bars and drops, by `gen::morph` looping between two presets, and which `xform::vary` leans into, ornaments and pushes off the grid; `xform::accent` on the hats; the `Width` knob reaching into two supersaws at once. |

## The eighties

Seven pieces on the instruments the decade is made of, which the tree did not
have until recently: a phase-modulation operator (`osc::fmop`) and the DX
graphs on it, a sampler (`osc::sample`) and a kit of this repository's own
drums rendered to wavs, a string machine, a Juno pad, a clav, a vocoder, a
flanger and a gated reverb. Each carries its own instruments and its own
arrangement.

| piece | the idea |
| --- | --- |
| [`pearl.gen`](pearl.gen) | **Synthpop.** One chord walk heard three times at once: three chains run `gen::progression` with the same `seed`, and a DX electric piano voice-leads it, a Juno pad spells it wider, and `xform::bassline` puts a two-operator bass under it. The piano's velocity goes to its modulator's index rather than its output, so `harmonize`'s taper makes the inner voices duller and not just quieter. The kit is `osc::sample` on one channel with the note number picking the drum, and the snare is a *second* channel of the same kit, because `fx/gate.dsp` has to be on the snare alone and a channel has one effect. `xform::swing` a quarter of the way to a triplet, on the hats and the bass. |
| [`acetate.gen`](acetate.gen) | **A kit that is recordings, and an orchestra that is one note.** Nothing in it is synthesized at the moment you hear it: every drum is a recording of one of this tree's own drum graphs played back by `osc::sample` -- a machine playing short recordings, which is a LinnDrum -- and the chord answering the turnaround is one recording of `stab` and `brass` at C4, transposed by key, which is a Fairlight. The hit gets shorter as it climbs, because a sample read at `freq / root` frames is, and every record that used the sound has that property. The bass is the one voice that is *not* sampled, for the reason it was not then. |
| [`boombox.gen`](boombox.gen) | **Electro, and a vocoder that needs two channels.** A string machine holds the chord and is the carrier; a ts1 line in sixteenths is the modulator and is never heard at all -- `fx/vocoder.dsp` sits on its channel and replaces everything it plays with sixteen bands of the carrier. `side = pads` is what makes that possible and is why the piece is here: an effect used to hear its own channel's sum and nothing else, so a vocoder could not be written. The modulator's `amp` is a drive rather than a volume, and both factors are amplitudes, so the staging is quadratic. |
| [`outrun.gen`](outrun.gen) | **Synthwave, and why an arpeggiator is a `gen::` stage.** An `xform::` stage runs when an event passes through it and a `gen::` stage is woken by the transport, and an arpeggiator needs both -- it hears a chord once a bar and then has to put sixteen steps between that event and the next -- so `xform::arp` holds a chord it is never asked about and the channel is silent. The flanger is on the channel and not in the voice, through zero, so the sweep is on the figure rather than restarted by every note in it; the `Jet` knob is signed feedback, and the two signs are two different records. |
| [`nightdrive.gen`](nightdrive.gen) | **Synthwave on one graph.** Bass, strings, brass and lead are all `analog.dsp`, set four ways, so what makes each part what it is reads as a list of chanargs. The lead is hard-synced -- its second oscillator restarts on every cycle of the first and the filter envelope sweeps it down -- and `osc::blep` corrects the restart as it does a wrap, so the sweep does not alias. Its echo is timed in beats through `misc::tempo`, so the dotted eighth survives the tempo control; the strings run through `fx/ensemble.dsp`, and the octave bass ducks under the kick through `fx/comp.dsp`'s `side`. |
| [`transmission.gen`](transmission.gen) | **A machine that sings.** The voice is `osc::speak`, a formant synthesizer with its source turned toward a sawtooth, and its words come from `xform::say`, which puts the next syllable of the lyric on each note of an ordinary depth-0 `lsystem` melody -- eighteen notes, eighteen syllables, so they go round together, and a section that mutes the voice keeps them in step. Each vowel is held for its note and the consonants after it are said as the note ends. An octave bass, a string machine, the same chords arpeggiated as blips, and an 808 kit. |
| [`riviera.gen`](riviera.gen) | **Italo disco.** Root and octave in eighths with `xform::accent` marking one step a beat, and `bass.dsp` turning a velocity over its threshold into filter envelope and resonance rather than level -- the 303's accent circuit, which is what makes the part sound played. The same walk on three chains again: a Solina whose ensemble chorus lives *inside* the voice because that is what the instrument is, and a clav on `.r.f.r.t`, eighths with the downbeats left out. The orchestra hit is a recording of this tree's own `stab` and `brass` at unison, one per eight bars from `euclid`'s `fill` pool -- which moves only on the cycles that fire, where a pool consumed every bar would land on the same pitch every time. |

## Disco

Three pieces on the instruments the seventies were played on, which the tree
grew for it: a kit that sounds struck (`kit_kick`, `kit_snare`, a `kit_hat`
with `choke = 1` so the closed hat ends the open one), a string section
beside the string machine, a filter and a tape echo as channel effects, and
`xform::run` for the pickup into a chord. Each carries its own instruments
and its own arrangement.

| piece | the idea |
| --- | --- |
| [`sunrise.gen`](sunrise.gen) | **Moroder.** An octave sequence in sixteenths that runs for seventy-two bars, and a filter on its *channel* rather than in its instrument: `fx/filter.dsp` swept by a `gen::steps` row of seventy-two values, one a bar, drawn in the shape of the arrangement -- shut through the intro, open across the rise, shut and reopening through the break, closing over the outro. The hat is two chains on one channel, closed on the beats and open on the `and`s, each open hat choked by the closed one after it; a shaker carries the sixteenths instead. Four chains carry one sixteen-bar axiom of chord roots -- the Solina spells triads, the section spells them with a scale run into half of them, the pulse arpeggiates them into a delay, and the bass turns each into two bars of root and octave -- and because the whole phrase is emitted at once, `xform::run` can place a pickup *before* the chord it leads to. The section's octave slide enters three beats before the main and drop, from a chain that starts at beat 93 and repeats every 96 beats. |
| [`mirrorball.gen`](mirrorball.gen) | **Chic.** Two chords for sixty-four bars, and the guitar is the mute: `guitar.dsp` is a string in the Karplus-Strong sense, and its palm is the `Palm Mute` knob. The part is written in two stages, `xform::bassline` turning each root into the sixteenth-note rhythm and `xform::harmonize` spelling a triad on every hit with a few milliseconds of `spread`, which is a strum. The bass is a string too and slides where its notes touch. The chords come from a `gen::euclid` with `ahead = 1`, emitted a cycle early so `xform::run` can put a pickup before a chord; the section's octave slide has a chain `start` three beats before every eighth bar. The claps arrive only in the breakdown, where everything else leaves. |
| [`philly.gen`](philly.gen) | **The Philadelphia sound.** Four chords under a kit with brushes, congas, a tambourine, a fingered bass, a Rhodes, a Hammond and a string section that runs into its chords: `xform::run` seven degrees over a beat, into one chord in four in the verses and every one in the chorus, as two chains on one instrument that the arrangement plays one at a time. The horns fall off their stabs, `brass.dsp`'s `fall` gated by the release so the note is in tune until it lets go. The Hammond is on `fx/rotary.dsp`, and the rotor's `speed` is a `gen::steps` row a bar long per value across the whole arrangement: slow for the verses, spun up for each chorus. |

## Tunings

Pieces whose keys are not twelve to the octave. Each declares a `tuning`
and gives its stages a `mode`, a scale picked out of the tuning's degrees,
so a step, a third and an octave are counted in that tuning's keys
(docs/GEN_FORMAT.md, 4c).

| piece | the idea |
| --- | --- |
| [`nineteen-steps.gen`](nineteen-steps.gen) | **Phrases in a mode.** Nineteen equal steps to the octave and a mode of seven of them: `xform::follow` moves a figure through a progression counted in mode steps, `xform::run` leads into its notes, and after sixteen beats `xform::bassline` answers a period down. |
| [`nineteen-cloud.gen`](nineteen-cloud.gen) | **Variation in a mode.** One phrase four ways, a section each: dry, with `xform::vary`'s ornaments and leaps, with `xform::cloud`'s copies, and with both; every added note is one of the mode's. |
| [`nineteen-counterpoint.gen`](nineteen-counterpoint.gen) | **Counterpoint in a mode.** One phrase alone, then with `xform::harmonize` a fifth above it, then with `xform::counterpoint` choosing a voice from intervals counted in 19-EDO keys, moving against the line where the first moved with it. |
| [`nineteen-ladders.gen`](nineteen-ladders.gen) | **Ladders in a mode.** A `gen::lsystem` turtle climbs the mode's members, a `gen::ca` lays rule 90 across them, and then both play: each generator's ladder starts at its first note and steps a member at a time. |
| [`nineteen-boards.gen`](nineteen-boards.gen) | **Boards in a mode.** A `gen::grid` bass figure, then a `gen::life` glider, then both: each board's rows are the mode's members from its first note up, so the glider steps down the 19-EDO degrees and wraps to the top. |
| [`over-the-period.gen`](over-the-period.gen) | **A motif in two tunings.** One `motif`, eight steps counted in mode members from C4, played in 19-EDO and then in a just tritave: the same numbers cross an octave in one and a 3/1 in the other. |
| [`call-and-return.gen`](call-and-return.gen) | **Terms joined with `then`.** One motif, then the same motif backward: a sixteen-step phrase on an eight-step ring, from C4 and then from G5 with the reply inverted too. |
| [`rising-reply.gen`](rising-reply.gen) | **One term shifted.** The call and its backward reply from C4, then the same call with `shift 2` on the reply alone, so the reply sounds two mode members higher. |
| [`knock-and-ring.gen`](knock-and-ring.gen) | **Ties, played.** One `gen::phrase` on an electric piano: each degree struck twice, then the same two slots as one held note, then both again two mode members higher. |
| [`one-motif-two-rhythms.gen`](one-motif-two-rhythms.gen) | **A motif fitted to two rhythms.** Four degrees from C4 to a named `rhythm`, then the same four to another that enters a slot late and holds its last note. |
| [`call-twice.gen`](call-twice.gen) | **A group repeated.** A call and its answer two mode members up, in parentheses with `repeat 2`, then the call backward; the first attack of each term is accented. |

## Voicing

A chord is which notes are in it; a voicing is which octave each of them is
sung in. Until now the second answered to the first: `xform::harmonize`
stacked the degrees on the root, wherever the root happened to be, so a
progression moved in parallel blocks and the ear heard a row of chords rather
than a few voices going somewhere. `lead = 1` keeps the notes and chooses the
octaves -- each voice to the register nearest the voice it replaces in the
chord before, inside `span` semitones of the root -- which is how a root
that leaps a fifth can leave two of its three voices standing still.

`village.gen`, `orrery.gen` and `anthem.gen` ask for it. The pieces that
harmonize a melody rather than a progression -- `colony.gen`, `belfry.gen` --
do not, because there the chord is meant to follow the line.

## A note that moves

Three nodes for the things a held note does that an envelope cannot.
`misc::vibrato` bends a frequency by a number of *cents*, so the bend is the
same interval at every pitch, and waits out a `delay` before it starts --
which is what makes it a player's vibrato rather than an LFO, since a note
shorter than the delay comes out exactly as it did before. `delay::allpass` is
Schroeder's: a delay line fed back and fed forward at once, flat at every
frequency, which is what `fx/hall.dsp` needed to stop being a bank of combs
with countable echoes. `delay::chorus` reads a short line at two or three
places an LFO keeps moving, so the copies drift in and out of tune with the
original -- a section rather than a player.

An `effect` statement at the top of a piece puts a graph on the **mix**: after
every channel has been summed, before the master gain and the output limiter.
It is the same clause an instrument carries and the same object the engine
runs, in the one place a reverb belongs and the only place a limiter can be --
what a limiter limits is the sum, and no channel can see it. `fx/limiter.dsp`
is a peak follower into a gain, and `warehouse.gen` plays through one. An
instrument's `send = 0.3;` puts that much of its channel onto a send bus the
master effect hears beside the mix, and `fx/space.dsp` there at `mix = 0` is
one room every channel is in by its own amount; `discreet.gen` is built that
way.

`ladder.dsp` and `brass.dsp` carry a vibrato by default and `supersaw.dsp`
carries the control at zero; `anthem.gen`'s lead turns it up, and
`invention.gen`'s Moog plays through `fx/chorus.dsp` on its channel, which is
the box that turned one synthesizer into a section on the record it is in the
spirit of.

## What each piece covers

Plugins: `eno_line` (airports, weather), `euclid` (pulse, loosen, tide),
`quantize` (airports, hands, loosen), `humanize` (loosen, fern), `walk`
(airports, weather), `arp` (hands), `lsystem` (fern, growth, loom), `markov`
(loom), `ca` (loom), `life` (glider), `evolve` (growth), `morph` (tide),
`breed` (bloom), `swap` and `reshape` (reshape), `harmonize` (colony).
invention uses `lsystem` rules as ornaments and `counterpoint`, `level`
and `form` on its third voice. The game pieces use `lsystem` at depth 0 as
a sequencer, with ties (all six), `euclid` as one with its pool as the
progression (all six), `ca` and `markov` in seconds against a clocked bar
(cavern), `evolve` and `swap` (boss), `morph` through a `*` sink
(attract), `echo` (overworld), `form` (boss, village), `chance` and
`ratchet` (boss, village), `swing`, `level`, `progression`, `bassline`
and `counterpoint` (village), `steps` and `pump`
(warehouse, anthem), `transpose` (anthem), `accent` (warehouse, anthem),
`vary` (warehouse, anthem), and `euclid`'s `fill` pool (warehouse,
anthem, riviera). pearl and riviera add `progression` walked by three
chains on one seed (both), `bassline` as an octave figure and as an
offbeat comp (riviera), `accent` into an instrument's accent circuit
(riviera) and `swing` on a sixteenth grid (pearl).
eddy adds `euclid`'s `drift`, with `follow` carrying the drifted bass to
each chord.
sunrise adds `run` as a pickup into a chord, `steps` as a sweep row the
length of the arrangement, and `arp` fed by a harmonizer. mirrorball and philly
add `euclid` emitted `ahead`, a chain `start`, and `bassline` as a guitar's
rhythm with a harmonizer strumming behind it.
discreet adds `cloud`, an instrument's `send` into a master reverb, and a
chain riding `fx.send`.
`life` appears twice and differently: `glider.gen` plays it, `colony.gen`
feeds it. scratch is `grid` five times over and nothing else: a drum track
is one row tall, the bass is ties, the hat is accents, and the keys chain
puts `input midi` in front of one so what is played is what is drawn.
cumulus adds `throw`, on a snare and on the last word of a line, and
`steps` riding an effect's switch.
transmission adds `say`, words on a melody's notes.
midnight adds `phrase` with `once`, for what happens one time.
shimmer adds a chain writing a piece knob, `sink { knob = @interval; }`,
and a knob bound into the master effect.
nineteen-steps adds a `tuning` by `edo`, a degree scale, and `mode` on
`follow`, `run` and `bassline`; nineteen-cloud `mode` on `vary` and
`cloud`; nineteen-counterpoint on `harmonize` and `counterpoint` with its
`intervals`; nineteen-ladders on `lsystem` and `ca`; nineteen-boards on
`grid` and `life`; over-the-period adds a `phrase` and a `motif`;
call-and-return joins terms with `then`; rising-reply adds `shift`;
knock-and-ring ties in a phrase, played by `gen::phrase`;
one-motif-two-rhythms fits a motif to a named `rhythm`;
call-twice repeats a group of terms and accents an attack with `X`.

Language: `tempo` and `beats` (pulse), free-running seconds (airports,
weather), `scale` (airports, hands, loosen, weather), `preset` (tide, bloom),
`instrument` blocks and sinks bound by name (airports, weather), knobs bound
into an instrument (weather), dsp nodes as chain stages and `->` bindings
(breath), structure edits -- swaps and node constants (reshape, colony),
a generator's output drawn onto another stage's state (colony),
`@knob` bindings on floats (airports, weather) and on whole numbers (pulse,
hands), `input midi` (hands), clicks on a
plugin's draw (glider), note sinks, named chanarg sinks (airports,
weather), the `chanarg = "*"` wildcard (tide, bloom), fan-out to several sinks
(weather, tide), `meter` and `section` -- the arrangement, with `section end`
closing it (warehouse, anthem, pearl, riviera), a section setting a knob
and `section loop` (lantern), two channels of one graph so
that each can carry its own effect (pearl), pinned and unpinned seeds (all of
them, both ways).

See [`../docs/GEN_FORMAT.md`](../docs/GEN_FORMAT.md) for the language and
[`../docs/UNIFICATION.md`](../docs/UNIFICATION.md) for where it is going.
