# Video

thinksynth draws moving pictures the way it makes sound. A video synth is
an ordinary synth whose sample clock is the pixel clock: each sample is one
pixel of a raster, row by row, left to right, so the nodes that make sound
make pictures. An oscillator at the note's pitch draws horizontal bars; a
sine of the distance from a point draws rings; anything finer than the
pixels draws moire. It plays a piece's notes and hears its music, and a
render is the same bytes every time.

`genwav` renders a piece's audio and its video side by side, and the page
draws the video live (see "On the page").

## Rendering

From the source tree, with the build in `build/`:

```
build/scripts/genwav -p build/plugins/ -s 60 -o ebb.wav \
    --video video/moire.dsp --video-out ebb.y4m gen/ebb.gen
```

| option | |
|---|---|
| `--video DSP` | the video synth's graph |
| `--video-out FILE` | where its frames go, as a `.y4m` |
| `--raster WxH@FPS` | the picture: 160x120@60 unless given |
| `--video-follow A,B` | the instruments whose notes it plays; every one unless given |
| `--video-fx DSP` | an effect on the whole picture |
| `--interpret` | every graph on its nodes, not compiled (docs/KERNELS.md) |

mpv plays the `.y4m` as it is. To put the sound with it:

```
ffmpeg -i ebb.y4m -i ebb.wav -vf scale=640:480:flags=neighbor \
       -c:v libx264 -pix_fmt yuv420p -colorspace bt470bg \
       -color_primaries bt470bg -color_trc gamma28 -c:a aac -shortest ebb.mp4
```

The frames are BT.601. A `.y4m` cannot say so, and on a picture 1280 or
more wide or over 576 tall mpv guesses BT.709 and shows the colors shifted; the `-colorspace` flags above
keep an encode right at any size.

With `--video`, `--from` and `--length` are rounded to whole frames, so
the two files start and end together, to the sample where the frame rate
divides 44100 (25, 30, 50 and 60 do; 24 does not, and 29.97 is not a frame
rate here).

## Writing a video patch

A video patch is a `.dsp` like any other. What is different:

- **`channels = 3`**: `out0`, `out1` and `out2` are red, green and blue,
  0 black to 1 full. Past 1 is white and under 0 is black, so the
  negative half of an oscillator is black. A patch with fewer outputs
  draws in red only, and genwav says so.
- **`play`** must be wired, to an envelope's: a voice with none draws
  nothing.
- **Voices add like light.** Each note is a voice, every voice draws onto
  the same raster, and a chord is its notes' pictures summed. There is no
  limiter: what adds past white clips there.
- **Two voices a channel**, unless the patch's io says `poly`: every
  voice draws every pixel, and a dense piece's long releases would stack
  up past what a browser draws at 60 fps. A third note fades the oldest.
- **Where a sample lands** comes from `misc::scan`:

| output | |
|---|---|
| `x`, `y` | 0 to 1, across from the left and down from the top |
| `hsync`, `vsync` | 1 on a line's and a frame's first pixel |
| `frame` | which frame, from 0 |
| `t` | seconds since the start, at the frame's first pixel: one moment a frame |
| `width`, `size` | a line's pixels and a frame's: what a delay a frame long is set by |

Two dimensions are an expression away: a ring is a `math::sin` of
`(x - 0.5)^2 + (y - 0.5)^2`, a diagonal a sine of `x + y`. On a 4:3
picture multiply the x term by 1.78 for round rings.

Pitch maps straight to the picture. At 60 frames a second a note at f Hz
draws f / 60 bars down the screen, moving by what is left over each frame:
C4 is 4.36 bars, jumping a third of a bar a frame, which strobes. A pitch
near a multiple of 60 Hz holds still or crawls. At a frequency near a
multiple of the line rate (60 x 120 lines, 7200 Hz) the bars stand up and
lean into diagonals.
Fast full-screen stripes are hard to watch; rings and moire are kinder.

**Audio patches do not port.** At a pixel clock of a megahertz or more:

- a time given as samples (`env::adsr`'s units) runs as many times
  faster as the pixel clock is than 44.1 kHz: 26 at 160x120@60, 104 at
  320x240@60; give times in
  `ms` or `s`, which are converted at the synth's own rate;
- the slowest frequency a node can hold is the rate / 2^24, 0.07 Hz at
  160x120@60 and 0.27 Hz at 320x240@60;
- `misc::scan`'s `t` moves a frame at a time, and as a float it rounds
  no coarser than a 60th of a second until about 36 hours in.

## What the music says

After each audio window the video synth's channels get these chanargs,
where its `.dsp` uses them. Declare one (`@in_level = 0;`) and read it like
any other:

| chanarg | |
|---|---|
| `@in_level` | the mix's loudness, RMS |
| `@in_level0` ... | each audio channel's own, before the master |
| `@in_bass`, `@in_mid`, `@in_high` | the mix's amplitude under 250 Hz, to 2 kHz, and above, DC taken out: a full-scale sine reads 1 |
| `@in_level_slow`, `@in_bass_slow`, `@in_mid_slow`, `@in_high_slow` | the same, smoothed: a step swells over about a tenth of a second, critically damped |
| `@knob_NAME` | each of the piece's knobs |

A step in the plain ones lands partway down a frame and can cut the
picture across; the slow ones swell instead. They are smoothed once a
window, not once a pixel, so they cost a patch nothing, where a filter
in the patch runs on every pixel. A skip ahead, and a synth's first
window, take them straight to the sound. A patch that wants the sound louder
multiplies it: a typical mix's `@in_level` is around 0.1 to 0.2.

## Feedback

A delay inside a voice ends with the note. An effect on the picture sees
the whole picture and outlives every note, and a delay one frame long is
the oldest video synth trick there is: the picture fed back into itself.
`video/fx/feedback.dsp` does it with `delay::echo` set by `misc::scan`'s
`size`, a line and a pixel more than a frame, so the trail drifts down and
right as it fades, wrapping at the edges:

```
scripts/genwav ... --video video/rings.dsp --video-fx video/fx/feedback.dsp ...
```

An effect hears the raw signal: what clamps to black on screen is still
negative in there. Fed back, a patch's negative half is a dark trail that
eats whatever it drifts into, so `feedback.dsp` holds what comes in at 0
and up first. An effect of your own wants the same.

## The patches

| | |
|---|---|
| `video/aurora.dsp` | a rippling curtain of light per note, pink at its edge, green, then red and violet above; hanging lower the lower the note, taller with the bass |
| `video/constellation.dsp` | a star per note, placed by its pitch and lingering, so a tune leaves its shape |
| `video/moire.dsp` | fine rings per note, wandering slowly, interfering into moire; brighter as the music is louder |
| `video/pond.dsp` | a ripple per note, dropped where its pitch chooses, spreading slowly; crossing ripples reinforce and cancel |
| `video/rings.dsp` | rings from the middle, as many as the note is high, as bright as it is loud |
| `video/wells.dsp` | two points per note circling the middle, with bands along lines of equal total pull, moire near each point |
| `video/fx/feedback.dsp` | the picture a frame late, drifting and fading |
| `video/fx/palette.dsp` | the picture recolored by brightness into one of four palettes: Ember, Ice, Verdigris, Violet |
| `video/fx/soften.dsp` | the picture blurred and mixed back in, softening hard edges |

They live in `video/` and not `dsp/`: they are not instruments, and the
page's menus, the corpus sweeps and the sound hashes are all of `dsp/`.

## How it keeps time

After each audio window, the video synth renders every window of its own
that ends at or before the audio's time, counted in whole samples on both
clocks, so the two never drift. A video window is whole lines and no
longer than an audio window, so the picture trails the sound by less than
one, about 23 ms, and a note reaches it within two. (On a picture so short
that one line outlasts an audio window, a window is that line.) It gets the piece's
seed and tempo as the audio synth does. After the music's tail it renders
on to the end of the frame that holds the last of the audio.

## On the page

The page draws the same patches live, beside the sound, in **Video**: a view
of Piece mode, and in the other modes something to open from the View menu (the
☰ menu on a phone). Choose a patch and an effect. The patch's own knobs and
the effect's appear under the picture.
**Fullscreen** puts the picture alone on the whole screen.

- Every note heard draws, whether it comes from the piece, the keys, MIDI
  or the camera.
- An instrument played on a MIDI device draws at the moment the device
  hears it, after the page's MIDI delay.
- The picture is 160x120 at 60 frames a second, scaled up with square
  pixels.

The synth runs in its own worker, and the audio thread tells it what was
played and what the sound says every four quanta, about 11 ms. Each
finished frame is painted when the audio clock says its sound is being
heard. A machine that cannot draw that fast skips ahead to the frame that
is due rather than falling behind, and the pane says that it is dropping
frames. Behind in two seconds running with a worker busy all the while,
it draws at 80x60 instead, a quarter of the pixels, and says so; another
patch or effect, or the pane shown again, starts at 160x120 again. So
does the same patch once drawing it small has dropped no frame and taken
under an eighth of the worker's time for 4 s running, which means that
at full size it would take under half, or else once it has drawn small
for four times as long without dropping a frame: the small picture costs
more than a quarter of the full one's time, so a picture made small by
a passing load might never pass the first test. Each time 160x120 falls behind again, the
waits before the next try double, up to 30 s and 2 minutes.

The worker draws with as few workers as keep up. It starts alone; two
seconds behind, it adds a helper, and another each time it still is, up
to one a core past the page's and the audio's and no more than the
channels the picture follows; ten seconds with room to spare, it lets one
go, waiting twice as long after one it let go had to come back. Only with
as many as it may have does falling behind shrink the picture to 80x60.
Each worker draws some of the channels; the worker sums their frames,
paints the sum, and decides every skip for all of them, so a frame is
never drawn from two moments. A channel moves between workers at a
moment: the notes struck before stay with the one it leaves, release and
all, and the one it goes to takes those struck after, so nothing is cut.
The one it leaves strikes the other's notes too, silently, so a channel's
voices are cut past its limit as on one worker. A helper that
stops handing frames back is given up on, and the picture goes on with
the others. The pane says how many workers draw it. An effect runs once,
on the summed frame, in the worker; on the page a window divides the
frame (6 lines at 80x60, not 8), so a frame goes through it whole. A
helper's sends don't reach it, and no shipped patch or effect sends.
`?helpers=N` on the page's address keeps it to N helpers, 0 for none. Summed across workers, a frame can
differ from genwav's by a rounding step in a pixel; drawn by one worker it
matches.

The video runs only while it is on screen and the tab is shown. When it
comes back, the video starts again from the present, with any
notes already held.
