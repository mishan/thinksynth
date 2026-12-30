# Ladder -- two saws and a sub through a ladder filter with an envelope
# of its own.
#
# The shape of a monophonic lead from the early seventies: a pair of
# sawtooth oscillators a few hertz apart so they beat against each
# other, a square an octave down under them, a four-pole ladder lowpass
# whose cutoff is not the note's but the envelope's -- it opens on every
# attack and settles to where `cutoff' says -- and a little saturation
# after the filter, because the filter that clips a little is the sound.
#
# The filter's cutoff is in hertz: `cutoff' is where it rests, `fmax' is
# where the filter envelope throws it on each note, and the four `f'
# times are that envelope. The amp envelope is the usual one, with
# sustain scaled by velocity.
#
# It used to be filt::moog's own 0 to 1, because that was the only thing
# the node took. `cutoffhz' is the same cutoff in the units every other
# filter here uses, and the numbers below are what the fractions this
# shipped with measure as: 0.18 is 2564 Hz and 0.6 is 14415. What it
# buys is `Key Follow', which needs a cutoff in the units a pitch is in.
#
# `Vibrato' is a misc::vibrato between the note and the oscillators, and
# the two knobs beside it are the whole of what makes a wobble sound like
# a hand rather than an LFO: it waits `Vibrato Delay' after the note
# starts and then grows in. A note shorter than that delay comes out
# exactly as it did before there was a vibrato here at all.
#
# `Cutoff Glide' is a misc::slew on the resting cutoff, and it is there
# for what a composer does to that knob rather than for what a player
# does: a gen::walk writing a new cutoff once a period is a staircase,
# and this is the lag that turns it into a line. A knob nothing moves is
# a knob nothing lags, so at a fixed cutoff the glide is inaudible by
# construction -- see the head of plugins/misc/slew.cpp for why a lag
# starts where its input is.

name "Ladder";
author "Misha Nasledov";
description "Two detuned saws and a sub octave through a ladder filter with its own envelope.";
category "Leads and stabs";

    @detune = 1.3;
    @detune.widget = 1;
    @detune.min = 0;
    @detune.max = 12;
    @detune.label = "Detune (Hz)";
    @detune.group = "Oscillators";

    @sub = 0.3;
    @sub.widget = 1;
    @sub.min = 0;
    @sub.max = 1;
    @sub.label = "Sub Octave";
    @sub.group = "Oscillators";

    @cutoff = 2564;
    @cutoff.widget = 1;
    @cutoff.min = 30;
    @cutoff.max = 12000;
    @cutoff.label = "Cutoff (Hz)";
    @cutoff.group = "Filter";

    @glide = 40 ms;
    @glide.widget = 1;
    @glide.min = 0;
    @glide.max = 2000ms;
    @glide.label = "Cutoff Glide";
    @glide.group = "Filter";

    @fmax = 14415;
    @fmax.widget = 1;
    @fmax.min = 30;
    @fmax.max = 20000;
    @fmax.label = "Envelope Peak (Hz)";
    @fmax.group = "Filter";

    @track = 0;
    @track.widget = 1;
    @track.min = 0;
    @track.max = 2;
    @track.label = "Key Follow";
    @track.group = "Filter";

    @res = 0.45;
    @res.widget = 1;
    @res.min = 0;
    @res.max = 0.95;
    @res.label = "Resonance";
    @res.group = "Filter";

    @drive = 1.6;
    @drive.widget = 1;
    @drive.min = 1;
    @drive.max = 6;
    @drive.label = "Drive";
    @drive.group = "Filter";

    @vibrato = 15;
    @vibrato.widget = 1;
    @vibrato.min = 0;
    @vibrato.max = 100;
    @vibrato.label = "Vibrato (cents)";
    @vibrato.group = "Vibrato";
    @vibrate = 5.5;
    @vibrate.widget = 1;
    @vibrate.min = 0.5;
    @vibrate.max = 12;
    @vibrate.label = "Vibrato Rate (Hz)";
    @vibrate.group = "Vibrato";
    @vibdelay = 300 ms;
    @vibdelay.widget = 1;
    @vibdelay.min = 0;
    @vibdelay.max = 2000ms;
    @vibdelay.label = "Vibrato Delay";
    @vibdelay.group = "Vibrato";

    @fa = 4 ms;
    @fa.widget = 1;
    @fa.min = 0;
    @fa.max = 2000ms;
    @fa.label = "Filter Attack";
    @fa.group = "Filter Envelope";
    @fd = 260 ms;
    @fd.widget = 1;
    @fd.min = 0;
    @fd.max = 5000ms;
    @fd.label = "Filter Decay";
    @fd.group = "Filter Envelope";
    @fs = 0.25;
    @fs.widget = 1;
    @fs.min = 0;
    @fs.max = 1;
    @fs.label = "Filter Sustain";
    @fs.group = "Filter Envelope";
    @fr = 200 ms;
    @fr.widget = 1;
    @fr.min = 0;
    @fr.max = 5000ms;
    @fr.label = "Filter Release";
    @fr.group = "Filter Envelope";

    @a = 6 ms;
    @a.widget = 1;
    @a.min = 0;
    @a.max = 2000ms;
    @a.label = "Attack";
    @a.group = "Envelope";
    @d = 120 ms;
    @d.widget = 1;
    @d.min = 0;
    @d.max = 2000ms;
    @d.label = "Decay";
    @d.group = "Envelope";
    @s = 0.7;    # 1 = full, 0 = off
    @s.widget = 1;
    @s.min = 0;
    @s.max = 1;
    @s.label = "Sustain";
    @s.group = "Envelope";
    @r = 120 ms;
    @r.widget = 1;
    @r.min = 0;
    @r.max = 5000ms;
    @r.label = "Release";
    @r.group = "Envelope";

node ionode {
    channels = 2;
    out0 = vca->out;
    out1 = vca->out;
    play = env->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

# The hand, after the note is placed. Nothing for `Vibrato Delay', then
# a bend of `Vibrato' cents either way growing in over half that delay
# again -- so a note shorter than the delay is a note with no vibrato on
# it, which is what makes this a player's vibrato and not an LFO.
node vib misc::vibrato {
    in = freq->out;
    rate = @vibrate;
    depth = @vibrato;
    delay = @vibdelay;
    rise = @vibdelay * 0.5;
};

node osc1 osc::simple {
    freq = vib->out;
    waveform = 1;
};

# The second saw a few hertz off the first, so the beat is the same at
# every pitch; the sub an octave down. Both were a math:: node apiece and
# are arithmetic on the arg instead -- the same two nodes, built at load,
# named after the args they feed.
node osc2 osc::simple {
    freq = vib->out + @detune;
    waveform = 1;
};

node osc3 osc::simple {
    freq = vib->out * 0.5;
    waveform = 2;
};

# The filter's own envelope, from the floor to the peak and back.
node fenv env::adsr {
    a = @fa;
    d = @fd;
    s = @fs;
    r = @fr;
    trigger = ionode->trigger;
};

# The resting cutoff, lagged, so a knob that is stepped arrives as a ramp.
node cutglide misc::slew {
    in = @cutoff;
    time = @glide;
};

# How far up the envelope throws the cutoff is scaled by velocity: the
# peak is the whole distance from the resting cutoff only on a note
# played hard, so a soft note opens less far as well as sounding
# quieter.
node fmap env::map {
    in = fenv->out;
    inmin = 0;
    inmax = th_max;
    outmin = cutglide->out;
    outmax = cutglide->out + (@fmax - cutglide->out) * ionode->velocity;
};

# Where the sub gives up. The same clamp dsp/bass.dsp carries, for the
# same reason: `osc3' plays an octave below the note, so at MIDI 24 it
# plays at 16 Hz, which is not a pitch but sixteen pulses a second. It
# fades out below 120 Hz and is gone by 55 Hz; above 120 Hz -- which is
# most of what a lead plays -- nothing here changes. The detune is not
# part of this and was measured not to be: with `Detune' at zero the
# flutter is still there.
#
# The same clamp scales what is taken off the two saws, so the fade does
# not also make the low notes quieter.
node subamt math::clamp {
    in = (vib->out - 55) / 65;
    lo = 0;
    hi = 1;
};

# The two saws averaged, then faded against the sub. This was a pair of
# mixer::fade nodes -- `(a + b) * 0.5' and `mix*(1 - sub) + sub*osc3' are
# what each of them computed -- and is the same two multiplies and two
# adds either way, built at load and named after the arg they feed.
#
# `Key Follow', and it is zero, so this is the filter it was. A seventies
# lead does not track the keyboard and neither did this; what the control
# is for is a composed line that wants one timbre across two octaves,
# which a gen:: stage asks for constantly and a player at a keyboard
# never does.
#
# Octaves of cutoff per octave of pitch, the same shape dsp/bass.dsp
# uses and for the same reason -- adding hertz to hertz barely moves a
# cutoff that already sits in the kilohertz. The pitch it is a ratio
# against is C4, the middle of what a lead plays: there the cutoff is
# exactly what the envelope asks for whatever this is set to. At 1 the
# spectral centroid holds between 2.3 and 2.5 times the note from MIDI
# 48 to 84, against 2.78 falling to 1.75 with this at zero.
#
# `vib->out' rather than the bare note, so a tracked cutoff wobbles with
# the vibrato instead of sitting still underneath it -- and `fmap->out'
# is inside the multiply, so the envelope sweeps from and to the pitch
# it is tracking.
node filt filt::moog {
    in = (osc1->out + osc2->out) * 0.5 * (1 - @sub * subamt->out) +
         osc3->out * @sub * subamt->out;
    cutoffhz = fmap->out * pow(vib->out / 261.626, @track);
    res = @res;
};

node drive dist::saturate {
    in = filt->out_low;
    factor = @drive;
};

node env env::adsr {
    a = @a;
    d = @d;
    s = ionode->velocity * @s;
    r = @r;
    p = ionode->velocity;
    trigger = ionode->trigger;
};

node vca mixer::mul {
    in0 = drive->out;
    in1 = env->out;
};

io ionode;
