# Clean-room log

Implementer: a fresh Claude Code session (Claude Opus 5.5), started on the
orphan branch `cleanroom-base` with no other branches, remotes or history, and
no memory of earlier work on thinksynth's plugins. Date: 2026-11-06.

## Rules kept

- No repository history consulted: no fetch, no remotes, no other branches.
- No musicdsp.org, no copy of its snippets, no Embree & Kimble code, nothing
  quoting them. No web searches were made at all during this task; everything
  below is from the spec, the measurements, the tree's own code, and standard
  DSP knowledge (named per item).

A note on independence: as a language model I have general DSP knowledge
from training, which will have included widely circulated filter code of
the kind the rules exclude. I did not try to recall or reproduce any such
code. Every structure below is either a standard textbook form named with
its source, or was chosen because it reproduced the measurements, and every
constant was fitted here to `targets.json` by the procedures described. The
two places where a structural choice coincides with a common one (the
ladder's high and band taps, below) were selected by testing candidates
against the measured levels, and the log records the candidates and the
numbers.

## Material read in the tree

- `docs/cleanroom/SPEC.md`, `PROMPT.md`, `README.md`, `measure.py`,
  `targets.json` (in full).
- `libthink/thPlugin.h`, `libthink/think.h`: the plugin API, `thClampArg`,
  `thClampMag`, `thIsFinite`, `TH_SMOOTH_MS`.
- `plugins/filt/svf.cpp`: conventions (license header, arg registration,
  state in a `last`-style state arg, finite-state reset, denormal flush,
  output clipping to full scale).
- `scripts/statecheck.cpp` (the `filt::moog` section): `cutoffhz` must put
  the four-pole -3 dB point at the asked frequency within 0.5 dB, must be
  inert at 0 (sample-identical render), must override `cutoff`, outputs must
  stay finite and within full scale for silly hertz values, and renders must
  agree between window lengths of 1 and 500.
- `scripts/hostcheck.cpp`: `filt::res1pole` is compared across window sizes.
- `docs/NODES.md`: the arg tables, which the plugins must reproduce.

## Sources (outside the tree)

Standard DSP knowledge only, from memory; the published works named are the
ones the spec names or that are textbook material:

- Stilson & Smith, "Analyzing the Moog VCF with Considerations for Digital
  Implementation" (ICMC 1996) -- as the spec cites it: four identical one-pole
  sections in a loop with negative feedback k, k = 4 the onset of
  oscillation, passband gain 1/(1+k). (Recalled, not re-read.)
- Chamberlin, *Musical Applications of Microprocessors*, 2nd ed., the digital
  state-variable filter: f = 2 sin(pi fc / fs), q = 1/Q,
  low += f*band; high = in - low - q*band; band += f*high; notch = high + low.
  (Standard textbook form, recalled.)
- First-order allpass: H(z) = (a + z^-1) / (1 + a z^-1), textbook.
- Radix-2 decimation-in-time FFT (Cooley & Tukey 1965), textbook, written
  from scratch.

## Tooling

- System Python had no numpy and there was no sudo, so a venv in the session
  scratchpad got numpy and scipy from PyPI (nothing was uploaded). `measure.py`
  is run with that venv's interpreter, still with `-I`.
- Fitting was done in throwaway Python scripts in the scratchpad: each
  candidate filter's response was computed (analytically with
  `scipy.signal.freqz`, and also by filtering white noise and running
  measure.py's own Welch-style `transfer()` estimator on it, so that narrow
  peaks are smeared the way the real measurement smears them), then put
  through copies of measure.py's `corner`/`peak`/`levels` functions and
  compared against `targets.json` with its tolerances.
- One fact about the harness matters for the fits: genwav's output goes
  through the master soft limiter (`thSoftLimit` in `libthink/think.h`:
  transparent to 0.7, then `0.7 + 0.3 tanh((|x| - 0.7)/0.3)`). The measured
  *reference* channel is therefore compressed above 0.7, which matters only
  for waveman's table (below).

## Design decisions and fits

### filt::res2pole

Chamberlin's SVF exactly as the textbook gives it (f = 2 sin(pi fc/fs);
low += f band; high = in - low - q band; band += f high; notch = high + low).
The only thing to fit was what `res` means. The measured peaks are 2*res for
res >= 2 (12.0 dB at 2, 24.1 at 8), and at res 0.5 a 1.1 dB bump at 0.70 of
the cutoff, which is a Q of 1. So q = 1/(2 res), i.e. the analog Q is 2*res.
With that, the analytic response of the recursion matched every target to
0.1 dB and one bin (the 100 Hz / res 8 peak is lower in the real
measurement than analytically because the peak is narrower than a bin; the
render shows the same).

Stability bound derived from the algorithm, not taken from anywhere: one
step is the matrix [[1, f], [-f, 1 - f^2 - fq]]; det = 1 - fq, trace =
2 - f^2 - fq; Jury's conditions give 0 < fq < 2 and f^2 + 2fq < 4, i.e.
q < 2/f - f/2. Cutoff is clamped to fs/6 (f = 1, as the arg description
says), q to at least 0.001.

The upper clamp on q was first 0.98 of that bound; the review (below) found
that a res of 0 or below then rings at Nyquist, +34 dB on out_high and
out_notch. At z = -1 the recursion's high-pass gain is 2/(2 - f^2/2 - fq),
which goes to infinity at the bound. So q is now capped at
min(2, (1.5 - f^2/2)/f): at most 12 dB at Nyquist (the same as a res of 0.5
at the top cutoff, where the second term is exactly 1), and no more damping
than critical (q = 2, res 0.25), past which extra damping only moves the
low-pass corner down. Every res from 0.5 up is unclamped at every
cutoff, so no target moves.

### filt::allpass

First-order allpass H = (a + z^-1)/(1 + a z^-1), a = (w - 1)/(w + 1). With
w = tan(pi f/fs) the -90 degree point is exactly at f; the table says it is
at f for low settings and below it higher up (2961 for 3000, 5674 for
6000). Leaving out the prewarp, w = pi f/fs, puts it at
fs/pi * atan(pi f/fs): 2958 and 5671 Hz, i.e. in the same analysis bins as
the targets. Checked through the same bin/unwrap method as measure.py:
54, 205, 1001, 2961, 5674 -- all five equal to the targets.

### filt::resonator

"A first-order allpass section in a feedback loop." The table fixes the
loop: peak 1/(1 - fb) (20 dB at 0.9, 40 at 0.99, 3.1 at 0.3) and DC
1/(1 + fb) (-5.6 dB at 0.9, -2.3 at 0.3, -6.0 at 0.99), so the feedback is
negative and the loop is in phase at DC and at -180 degrees at the peak. An
allpass alone reaches -180 only at Nyquist, so the loop needs a delay as
well: y[n] = x[n] - fb*w[n-1], w = A(y), H = 1/(1 + fb z^-1 A(z)). The
peak is where w + phase lag of A = pi. Using filt::allpass's own
(unwarped) mapping for A, that put the peaks at 834, 1238, 1750, 2460,
3445, 4775, 6078, 8129 Hz for the eight `freq` settings against targets
829, 1254, 1760, 2466, 3451, 4764, 6067, 8118, and the fb sweep's peak
heights and DC levels to 0.1 dB. So `freq` keeps filt::allpass's meaning
(where A's lag passes 90 degrees) and the resonance's position follows from
the loop. fb is clamped to 0.9999 (a loop gain of exactly 1 random-walks
noise without bound). Output not clipped (SPEC says it may exceed full
scale).

### dist::waveman

Fitted, three steps:

1. Undo the limiter on the reference channel: table inputs 0.8 and 0.9 were
   really 0.7 + 0.3*atanh((x - 0.7)/0.3) = 0.804 and 0.9415. (With this the
   g = 8 row, which is a straight line, becomes straight to 0.4%; without it
   it has a 4% kink at 0.9.)
2. Per gain row, fit y = A x/(x + B) + C x (a saturating knee plus a linear
   part; chosen because the g = 0.001 row is a step at zero followed by a
   straight line, and the g = 8 row a straight line). Result: B = g to
   within 1% in every row where it is identifiable (0.00107, 0.2517,
   0.5012, 1.0005, 2.013), C/A = 1.48-1.50, and A = 0.2857/(1 + g) to
   within 1-3%.
3. Global fit of y = (x/(x + b g) + c1 x)/(c2 (1 + d g)) over all 70
   points: c1 = 1.4988, c2 = 3.4992, b = 0.9989, d = 0.9993. Rounded to
   1.5, 3.5, 1, 1, the worst point is 5% of its tolerance.

So out = sign(in)*(|in|/(|in| + g) + 1.5|in|)/(3.5(1 + g)), in clamped to
[-1, 1], g to [0.001, 8].

### filt::res1pole

The spec's description (two-pole slope, passband fixed at 0 dB, a peak only
from resonance) is a state-variable low-pass with Q tied to `res`. I used
the TPT SVF (as `svf.cpp` does; Zavalishin, *The Art of VA Filter
Design*) rather than any structure with "one-pole" in its name.

- Q: the peak heights at res 0.9/0.95/0.99 (14.9/20.9/34.6 dB) give
  1/Q = 0.180/0.090/0.0186, i.e. 1/Q = 1.85(1 - res); the lower points
  agree (0.8 -> 0.364, 0.6 -> 0.735, 0.4 -> 1.12, 0 -> 1.85). Q = 0.54/(1-res)
  chosen after trying 0.52/0.54/0.56 through the measurement.
- Natural frequency: the res -> peak table at cutoff 0.2 puts it at
  ~1405 Hz, and the res-0 corner (1012 Hz) is 0.717 of that, which is what
  Q = 0.54 predicts -- so the natural frequency does not move with res. For
  each of the ten corner targets I solved for the natural frequency f0
  giving that corner at Q = 0.54 (bilinear, prewarped), then fitted
  f0/fs = c*P(c) with a least-squares cubic P (weights 1/P):
  P(c) = 0.14525 + 0.08134 c - 0.10047 c^2 + 0.30868 c^3. The reproduced
  corners are within 1.7% of the targets. Clamped at 0.45 fs (the curve
  reaches 0.434 at c = 0.999).

### filt::ink2

The hardest to identify. Reading the tables: peak frequency at low cutoffs
is c*sqrt(res) radians per sample (f_peak^2 is proportional to res at
cutoff 0.3; f_peak is proportional to c at res 0.6 for c <= 0.1); peak
height grows as about 1/c^2 as the cutoff falls; above the peak the slope
is 6 dB/octave; the region below the peak is lifted at low cutoffs
(+12.5 dB at 15 Hz for c = 0.02); DC is unity at higher cutoffs; and res 0
has no peak. A second-order section with a zero does all of that:
H(s) = (b s + w^2)/(s^2 + a s + w^2): DC 1, HF b/s (6 dB/oct), low-frequency
lift |1 + j omega b/w^2|, peak about b/a, so a must go as c^2. From the
c = 0.3 res sweep, a went as r^-0.43 (2.39, 1.41, 1.16 x c^2 at r = 0.2,
0.6, 0.99 for b = 0.65).

Parametrized as wd = c sqrt(r)(1 + k1 c^2 + k3 c^4) (digital natural
frequency, prewarped to w = 2 tan(wd/2) and bilinear-transformed),
a = gamma c^2 (1 + k2 c^2)/r^p, b = beta(1 + k4 c^2), and fitted all seven
constants to the 17 measured points (res 0 excluded, see below), first by
least squares on a smooth version of the metrics (parabolic peak
interpolation, since the rounded metrics are piecewise constant), then by
Nelder-Mead on the sum of 8th powers of the tolerance-normalized errors
(effectively minimax). A polynomial warp without the prewarp could not
place the c = 0.8 peak (7.1 kHz against 8.0); with it, everything fits.
Result, rounded to four places: beta 0.5074, gamma 0.987, p 0.4719,
k1 0.7606, k2 -0.2063, k3 1.1276, k4 0.5861; worst point 0.59 of its
tolerance in the emulated measurement.

The res -> 0 limit needed a decision the data does not make: as written,
a grows as r^-0.47, and at cutoff 0.3 it outgrows b and the passband
vanishes, but the res-0 target is a flat 0 dB low end. Capping a at b
makes the res-0 limit there exactly b/(s + b), a one-pole low-pass near
3.6 kHz: flat low end, no peak, as measured, and the cap is inactive at
every measured point. The cap only bites above a cutoff of about 0.27,
though (the review measured this; my first comment claimed it in general).
Below it, the res -> 0 limit is b/(s + a) with a < b: a low shelf of b/a
down to a natural frequency that tends to zero, +6 dB at cutoff 0.1, +18
at 0.05 and +34 at 0.02. SPEC.md measures res 0 only at 0.3, so I left it
as it is and corrected the comment. Floors: cutoff 0.002, res
0.001 (below those the arithmetic, not the filter, is the problem).
Realized as a TPT SVF: low-pass + (b/w)*band-pass with damping a/w; an SVF
rather than a direct-form biquad because at c = 0.02 the poles are ~2e-4
from z = 1.

### filt::moog

Structure (Stilson & Smith's framing, my own realization): four identical
bilinear one-pole stages (each a TPT one-pole), the fourth stage's output
fed back negatively through one sample of delay. With only the corner
fitted (res 0), this structure reproduced the res sweep at cutoff 0.3
before anything else was tuned: peaks at 4910/5997/6471/6745 Hz against
4942/6019/6449/6751, heights -1.2/0.9/5.1/14.9 dB against -1.2/1.0/5.1/14.4,
given k from the passband levels. A forward-Euler one-pole stage, tried
first, does not work: its loop never reaches -180 degrees.

- `cutoffhz`: four coincident one-poles are 3 dB down where tan(pi f/fs) =
  sqrt(2^(1/4) - 1) g = 0.43497 g, so g = tan(pi hz/fs)/0.43497, exact at
  res 0 (which is what statecheck tests).
- `cutoff` (the shipped 0..1 scale): corner/fs = least-squares quartic
  through the ten targets (each taken as its bin minus 2.7 Hz, half a bin)
  and the origin, weights 1/frac: 0.25521 c + 0.1837 c^2 + 1.2589 c^3 -
  1.27665 c^4. It turns over at c = 0.8847 (0.4592 fs), so it is held at
  that maximum above there. Reproduced corners within 0.8% of the targets.
  A fraction of the rate, so the same at any rate.
- Feedback: k = res * RES_SCALE * kcrit(cutoff). kcrit, the gain at which
  the delayed loop oscillates, is derived: on the unit circle a stage is
  g/(g + j t), t = tan(w/2), so the loop reaches -180 degrees where
  w + 4 atan(t/g) = pi (one root, found by bisection), and kcrit =
  (1 + t^2/g^2)^2 there (-> 4 as g -> 0, the analog ladder). Tabulated at
  load (1024 points against the corner fraction). The measured passband
  levels give k/res = 2.07 at cutoff 0.3 (kcrit 1.856) and 1.30 at cutoff
  0.6 (kcrit 1.246): 1.11 and 1.05 times kcrit, so one scale of about 1.1
  serves both, as a first guess (refined below).
- Taps, from the analytic response at cutoff 0.3, res 0.5, against the
  six measured levels (100/300/1k/3k/6k/10k Hz):
  - `out_high` target -35.9/-26.4/-15.7/-4.4/9.2/2.1. Candidates: u - y4
    (u the loop input) -35.9/-26.4/-15.7/-4.4/9.0/2.1; x - y4
    -5.9/-5.9/-6.0/-6.7/3.5/2.0; u - y1 -48.0/-38.4/-27.7/-15.8/-0.3/-3.0;
    the binomial fourth-order high pass u - 4y1 + 6y2 - 4y3 + y4
    -173.6/.../-12.3. Only u - y4 fits.
  - `out_bandpass` target -38.4/-28.9/-18.3/-7.0/6.3/-2.2. Candidates:
    y3 - y4 -48.0/-38.4/-27.8/-16.5/-3.4/-11.7; y1 - y2
    -48.0/-38.4/-27.7/-16.0/-1.3/-5.9; y2 - y4 -42.0/-32.4/-21.7/-10.4/
    2.9/-4.8. None fits as is. Target minus candidate: y3 - y4
    9.6/9.5/9.5/9.5/9.7/9.5 dB, constant to 0.2 dB, and 20 log10 3 = 9.54;
    y1 - y2 9.6/9.5/9.4/9.0/7.6/3.7, not constant; y2 - y4
    3.6/3.5/3.4/3.4/3.4/2.6, nearly constant, about 1.5 times (3.5 dB),
    with a 0.9 dB miss at 10 kHz. Both 3 (y3 - y4) and 1.5 (y2 - y4) are
    within the 1.5 dB tolerance; 3 (y3 - y4) fits about six times closer
    (0.15 dB against 0.9) and has the round gain, so it is the tap.
  - Note: these two taps coincide with what widely circulated ladder
    snippets use (from general knowledge, not from consulting any). They
    were chosen on the numbers above.
- Saturation: x/sqrt(1 + (x/L)^2) on the loop input (smooth, odd, bounded
  by L, so self-oscillation settles). L and the feedback scale were fitted
  in the real render, the plugin temporarily reading them from environment
  variables (removed afterwards), measured with measure.py's own functions:
  - L = 1 gave a third harmonic of -39 dB at full scale (target -51); a
    cubic's h3 goes as 1/L^2, so L = 2: -51.3/-63.4/-75.5 dB at amplitude
    1/0.5/0.25 against -51.2/-63.9/-76.0.
  - A constant scale could not do both measured settings. At cutoff 0.3 the
    res-0.9 peak (34.6 dB) needs the scale at about 1.13 (res 0.9 just past
    the onset); 1.10 gives 28-29 dB, outside the 5 dB band. At cutoff 0.6
    anything over 1.11 makes res 0.9 self-oscillate, which breaks the
    220 Hz sine test (output peak 0.2-0.4 against 0.115 at amplitude 0.25);
    its passband level says 1.05. So the scale falls with the corner:
    1.02 + 0.15 (1 - frac/0.4592), i.e. 1.132 at cutoff 0.3, 1.063 at 0.6,
    1.02 at the top. It stays over 1, so res 1 oscillates at every cutoff
    (SPEC: "1 self-oscillates").
  - The onset is therefore at 1/scale: 0.883 at cutoff 0.3, 0.940 at 0.6,
    0.98 at the top. That conflicts with the prose of SPEC.md ("to the
    onset of self-oscillation at 1"), and I'm recording it as a conflict
    rather than fixing it. The spec's own table seems to show early onset
    too: the peak at res 0.95 (44.6 dB) is higher than at 0.99 (43.2),
    which only a saturating, already-oscillating loop does. To put the onset
    at 0.9 or above at cutoff 0.3 needs a scale of 1.10 or less, and that
    gives 28-29 dB at res 0.9, outside the band round 34.6. So in this
    ladder res 0.9 at cutoff 0.3 is just past the onset (the review: res
    0.88 decays, 0.89 oscillates). The original's softer or different
    saturation might reach 34.6 dB short of oscillation; the measurements
    can't tell.
  - Result: res sweep peaks -1.2/1.1/5.4/15.4/35.2/42.9/44.3 dB against
    -1.2/1.0/5.1/14.4/34.6/44.6/43.2; sine test 0.114/0.227/0.45 and
    -75.1/-62.9/-50.8 dB.

### filt::resonator, the output tap (found in the render)

With y as the output, everything passed but the fb = 0 row: there the
response is flat 0 dB and the target's "peak" is wherever the flat curve's
maximum falls, 19057 Hz; with y = x exactly mine fell at 415 Hz. The
magnitude response cannot distinguish y from the allpass output w (|A| = 1),
but their phases differ, and at fb = 0 w is the input phase-shifted rather
than the input itself. Trying the three taps (y, w, w delayed a sample) in
the render: w and delayed-w both put the fb = 0 maximum at 19057 Hz exactly,
and move the fb 0.3 peak from 2573 to 2541 Hz, the target exactly. So the
output is w: H = A/(1 + fb z^-1 A). (w rather than delayed-w: they measure
the same, and w has no needless delay.)

### padFft

Iterative radix-2 decimation-in-time (Cooley-Tukey), written from the
textbook algorithm: in-place bit-reversal by the carry-from-the-top counter,
the two first passes fused as a length-4 pass of adds (twiddles 1 and -i),
then one pass per remaining length using padConst()'s cos/-sin table with a
stride. Reading a table entry per butterfly streams up to 2 MB of table
through the cache per long pass and made it slightly slower than a plain
recurrence radix-2, so one twiddle in four is read from the table and the
next three are got by multiplying by the exact step w (at most three
roundings from a cos/sin value). Checked in a standalone harness that
compiles the function body verbatim against a replica of padConst:
- exact (long double) DFT, N = 2..1024: relative error <= 6e-16;
- N = 2^18, 11 bins against a long-double DFT: 2.7e-16;
- forward-conjugate-forward round trip: 9e-16;
- speed at 2^18, min of 60 runs: 6.7 ms against 8.4 ms for a plain
  radix-2 with recurrence twiddles.
No allocation; the twiddle table is padConst()'s.

## Results

- `measure.py --check targets.json`: **320 of 320 within tolerance.**
- `ctest --test-dir build`: **67 of 67 passed** (statecheck's `cutoffhz`
  checks, windowlencheck's bit-exact window-size agreement, the NODES.md
  regeneration check and dspsweep included). Two were skipped by their own
  rules, not failed: `instrcount` (needs Valgrind) and `dsphash.reference`
  (see below).

## Render hashes

`cmake --build build --target corpushash-update` ran, but on this machine
it cannot regenerate `scripts/corpushash.txt`. That file is keyed to CI's
toolchain (`GNU 13.3.0 x86_64 RelWithDebInfo`), and this machine has GCC
16.2 (there is a gcc-13 but no g++-13), so the target wrote
`build/corpushash.txt` for the local key instead, and `dsphash.reference`
skips here for the same reason. I left `scripts/corpushash.txt` as it was:
writing GCC 16 hashes into CI's file would be wrong.

Comparing the local file with the committed one: 37 of 134 lines differ.
31 of those are instruments that use none of the eight replaced items, so
those differences are the toolchain's last bits, not this work. The
instruments that do use a replaced item:

| instrument | uses | hash |
| --- | --- | --- |
| amb01.dsp | filt::ink2 | changed |
| anasync.dsp | filt::res2pole | changed |
| fx/phaser.dsp | filt::allpass | changed |
| fx/spring.dsp | filt::allpass | changed |
| ladder.dsp | filt::moog | changed |
| mfm01.dsp | filt::moog, filt::ink2 | changed |
| choir.dsp | osc::pad (padFft) | unchanged (bit-identical render) |
| pad.dsp | osc::pad (padFft) | unchanged (bit-identical render) |

No shipped instrument instantiates filt::res1pole, filt::resonator or
dist::waveman. (Several mention resonator in comments.) **To do on CI's
image:** run `corpushash-update` there and commit the regenerated
`scripts/corpushash.txt`; the six instruments above should be the only
lines that change.

## Independent review

Before the bundle was made, a separate agent reviewed the commit cold,
under the same rules (SPEC.md, PROMPT.md and the diff; no history, no
forbidden sources). It reproduced measure.py 320/320, ctest 67/67 and the
hash table above. What it found, and what changed:

- **filt::allpass, filt::resonator, freq <= 0 or NaN.** a = -1, and the
  recursion becomes y[n] + x[n] = y[n-1] + x[n-1]: nothing decays, so the
  state left when `freq` reached 0 stayed as a DC offset (in the
  resonator, multiplied by 1/(1 - fb), to the rail at fb 0.99). Fixed:
  `freq` is floored at 1 Hz in both. The old comment calling 0 Hz "a phase
  inverter" was wrong and is gone.
- **filt::res2pole, res <= 0.** Nyquist ringing at the clamp; fixed by the
  new damping cap (see filt::res2pole above).
- **filt::moog onset below res 1.** Recorded as a spec conflict (see
  filt::moog above); the code comment no longer says the 0.88 is measured.
- **filt::ink2 res 0 at low cutoffs.** Comment and log corrected (see
  filt::ink2 above); behaviour unchanged.
- **moog taps provenance.** The rejected candidates are now listed above.
- Smaller things: an unused damping output removed from res1pole's and
  ink2's coefficient functions; padFft's shift moved after its range
  guard; FRAC_MAX folded into FRAC_PEAK; waveman's "half a percent" made
  0.9 percent. Not changed: moog's `cutoffhz` smoothing glides up from
  0 Hz when the knob first leaves 0, and moog and res1pole hold DC at
  cutoff 0, both following filt::svf's convention.

After the fixes: `measure.py --check` 320 of 320, ctest 67 of 67
(`instrcount` skipped as before). The local corpus hashes are identical to
those from the reviewer's build of the commit before the fixes, so no
shipped instrument's render changed and the table under Render hashes
still holds.

## Moving the code into shared headers

The tree since moved the FFT into `plugins/osc/realfft.h`, shared by
`osc::pad` and `osc::wavetable`, and gave `filt::allpass` a kernel in
`plugins/filt/allpass.h` for `dspcompile`. Both headers came reduced to
their interfaces; their bodies were written from the clean-room code above.

- **realfft.h.** `padFft`'s body, unchanged in arithmetic, with the
  twiddles taken from the caller: a pass of length `len` in an n-point
  transform steps the table by `stride * (n / len)`, which for pad
  (stride 1, n = 2^18) is the stride `padFft` used. The computed-twiddle
  fallback for an n past the table is gone, since the contract rules that
  call out and the header may not include `<cmath>`; a table too short for
  n, or a bad m, leaves the data untouched, as `padFft`'s guards did.
  `TWIDDLE_RUN` became a local constant so the header defines no macro.
- **allpass.h.** State x1, y1. `ctl(freq, rate)` is the plugin's old
  `coefficient()`: the clamp to [1 Hz, 0.49 rate] and w in double, so the
  coefficient is the same bits. `tick(a, in)` is the old loop body: the
  input's magnitude clamp, the difference equation, the flush to zero and
  the clip. `allpass.cpp` loads its `last` state into the kernel (still
  restarting a non-finite one), calls `ctl` where `freq` changes and
  `tick` each sample, and stores the state back; its arithmetic and order
  are unchanged.

- **dspcompile.** The clean-room allpass smooths `freq`, as the spec asks
  of cutoff-like args, and `dspcompile --engine` refused any engine glide
  but an effect's `filt::svf` and `mixer::fade`, so `dsp/fx/spring.dsp`
  did not compile and neither did genwav. The kernel table now has a
  `glides` flag, set for those two and `filt::allpass`, in place of the
  names compared by string; the svf's ctl worked out once a call while no
  glide is under way is now any flagged kernel's, its type taken by
  `decltype`.
- **compiledcheck.** Spring's case already moves `chirp`, the knob every
  allpass in it reads, and compares compiled with nodes sample for sample;
  its extremes now drive `chirp` to 3e38, NaN and -3e38 too. compilecheck
  could not hold this: its voices are not the engine's and do not glide.

Sources: nothing new; the textbook radix-2 FFT and first-order allpass
listed under Sources.

Checks:
- `thRealFft` against a long-double DFT for n = 2..4096, every n read from
  a 2^14 table by stride: relative error <= 6.6e-16. Against `padFft`
  compiled from `pad.cleanroom.cpp`, at n = 8, 1024 and 2^18: bit-identical.
- Before the dspcompile change the build failed on Spring's refusal. With
  a mutant that let the allpass glide through the refusal but stepped its
  `freq`, compiledcheck failed all four Spring cases ("first difference at
  output sample 4656" at 44.1 kHz, 4912 at 48 kHz). With the change it
  passes.
- `measure.py --check targets.json`: 320 of 320 within tolerance.
- ctest: 139 of 139 passed; `instrcount` (no Valgrind counts for this
  toolchain) and `dsphash.reference` (no corpushash reference for this
  toolchain) skipped by their own rules.

## Headroom in filt::allpass, and moog's hertz ceiling

Two places where the code fell short of SPEC.md. No new sources: the bound
on an allpass's overshoot is the sum of its impulse response's magnitudes,
worked out here, and the rest is the arithmetic already in this log.

- **filt::allpass.** "Unity gain at every frequency" is a linear filter, and
  the kernel was not one: it held its input and its output to full scale,
  where a first-order allpass overshoots a transient (a = -0.5 turns 1, -1
  into -0.5, 1.25). Its impulse response is a, then (1 - a^2) (-a)^(n-1), so
  its peak gain is |a| + (1 - a^2) / (1 - |a|) = 1 + 2|a|, under 3. Both
  bounds are now 1e6, the figure `filt::eq` and the `fft` plugins hold their
  inputs to: twelve in a row, Spring's chirp, give a full-scale signal at
  most 3^12, about half of it. The output's bound is on the state too, so a
  `last` of 3e38, whose sum overflows, starts the filter over, where it used
  to hold the output at full scale to the end of the window.
- **filt::moog.** `cutoffhz` stopped at 0.4592 of the rate, the top of the
  fitted `cutoff` curve, which is no limit of the ladder's: asked for 0.48 it
  was 10.2 dB down there. It now stops at 0.49, where `filt::svf` and
  `filt::allpass` stop, and the kcrit table goes on in the same steps to
  cover it, its first 1025 entries as they were. The arithmetic would go
  further: in a standalone copy of the ladder the corner was still -3.010 dB
  and the onset still at kcrit up to 0.4995. What decides it is the state,
  which grows on the way: white noise at full scale fills it to 9 at 0.4592,
  19 at 0.49 and 49 at 0.499, and a cutoff thrown from there to 1 kHz in one
  sample lets some of it out, a peak of 2 from 0.49 and 7 from 0.499 before
  the output's clip. Modulation that overshoots the top sits at the ceiling,
  so that fall is one a patch will make. The resonance's scale is left on
  its fitted line, which is 1.01 at the new top, so a `res` of 1 still
  oscillates everywhere.

Checks, each seen to fail first:
- kernelcheck: twelve allpasses in series on full-scale steps, against the
  same chain in double. Off by 2.85 with the old bounds, 3.5e-6 with the new.
  And every mix of 0, +-3e38, the infinities and NaN as input, `freq` and
  state: finite throughout, and the same as a fresh filter 1000 samples after
  it stops. The old kernel failed both, as does the new one without the
  output's bound.
- statecheck: `cutoffhz` is 3 dB down at 21168 and 21586.95 Hz as well (0.48
  and 0.4895 of the rate), where it was at -10.2 and -23.6 dB. And from
  20 kHz to Nyquist a click at a `res` of 0.97 dies away and at 1 rings short
  of full scale; the old code passes that, but with the table still ending
  at 0.4592 the 0.97 rings from 21168 Hz up.
- `cutoff`: the coefficients at a `res` of 1, old code against new, for every
  float from 0 to 1: bit-identical.
- `measure.py --check targets.json`: 320 of 320 within tolerance.
- ctest: 139 of 139 passed, `instrcount` and `dsphash.reference` skipped as
  before.
- dsphash over `dsp/`, before and after: none of the 187 hashes changed. The
  notes it plays the effects with are too quiet to reach the old bounds;
  with a full-scale square wave for the instrument, `fx/phaser.dsp` changes.
