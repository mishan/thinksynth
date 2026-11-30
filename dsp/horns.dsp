# Horns -- a four-piece horn section, as on a funk or disco record.
#
# brass.dsp is one synth brass voice. This is four players on the note,
# and each does what a horn player does and a synth does not: comes in
# from under the pitch -- `Scoop' cents flat, rising over `Scoop Time'
# -- and gets brighter the harder it blows, its filter opening with its
# own envelope by `Bite' times the velocity. The brightness is a
# multiple of the note, so the timbre is the same up the range.
#
# THE SECTION IS LOOSE ON PURPOSE. Each player is `Detune' cents from
# the others and drifting, they come in up to `Stagger' after the key,
# each scooping from its own entry, their vibratos run at different
# rates, and they stand across the stereo field by `Width'. A section
# that hit together to the sample would be one horn played loud.

name "Horns";
author "Misha Nasledov";
description "Four brass players a note, each scooping up into it, brightening with velocity, entering a little apart and seated across the stereo field.";
category "Leads and stabs";

    @detune = 6;
    @detune.widget = 1;
    @detune.min = 0;
    @detune.max = 30;
    @detune.label = "Detune (cents)";
    @detune.group = "Players";

    @drift = 3;
    @drift.widget = 1;
    @drift.min = 0;
    @drift.max = 20;
    @drift.label = "Drift (cents)";
    @drift.group = "Players";

    @stagger = 40 ms;
    @stagger.widget = 1;
    @stagger.min = 0 ms;
    @stagger.max = 200 ms;
    @stagger.label = "Stagger";
    @stagger.group = "Players";

    @width = 0.8;
    @width.widget = 1;
    @width.min = 0;
    @width.max = 1;
    @width.label = "Width";
    @width.group = "Players";

    @scoop = 40;
    @scoop.widget = 1;
    @scoop.min = 0;
    @scoop.max = 200;
    @scoop.label = "Scoop (cents)";
    @scoop.group = "Players";

    @scooptime = 60 ms;
    @scooptime.widget = 1;
    @scooptime.min = 5 ms;
    @scooptime.max = 400 ms;
    @scooptime.label = "Scoop Time";
    @scooptime.group = "Players";

    @bite = 8;
    @bite.widget = 1;
    @bite.min = 0;
    @bite.max = 20;
    @bite.label = "Bite";
    @bite.group = "Tone";

    @vibrato = 8;
    @vibrato.widget = 1;
    @vibrato.min = 0;
    @vibrato.max = 50;
    @vibrato.label = "Vibrato (cents)";
    @vibrato.group = "Vibrato";

    @vibrate = 5.2;
    @vibrate.widget = 1;
    @vibrate.min = 3;
    @vibrate.max = 8;
    @vibrate.label = "Vibrato Rate (Hz)";
    @vibrate.group = "Vibrato";

    @vibdelay = 450 ms;
    @vibdelay.widget = 1;
    @vibdelay.min = 0 ms;
    @vibdelay.max = 2000 ms;
    @vibdelay.label = "Vibrato Delay";
    @vibdelay.group = "Vibrato";

    @a = 25 ms;
    @a.widget = 1;
    @a.min = 1 ms;
    @a.max = 1000 ms;
    @a.label = "Attack";
    @a.group = "Envelope";

    @d = 250 ms;
    @d.widget = 1;
    @d.min = 0 ms;
    @d.max = 3000 ms;
    @d.label = "Decay";
    @d.group = "Envelope";

    @s = 0.75;
    @s.widget = 1;
    @s.min = 0.01;
    @s.max = 1;
    @s.label = "Sustain";
    @s.group = "Envelope";

    @r = 160 ms;
    @r.widget = 1;
    @r.min = 70 ms;
    @r.max = 3000 ms;
    @r.label = "Release";
    @r.group = "Envelope";

node ionode {
    channels = 2;
    out0 = outl->out;
    out1 = outr->out;
    play = max(max(env[0]->play, env[1]->play), max(env[2]->play, env[3]->play));
};

node freq misc::midi2freq {
    note = ionode->note;
};

# Four players, an array each of them reads by its element: they come in
# `Stagger' times 0.0, 0.6, 0.25 and 0.9 after the key, a timer that opens
# its gate then and shuts it with the key, and sit across the field.
node wait[4] env::adsr {
    a = @stagger * [0.0, 0.6, 0.25, 0.9];  d = 0;  s = 1;  r = 0;
    trigger = ionode->trigger;
};
node gate[4] math::clamp { in = (wait[]->out - 0.999) * 1000; lo = 0; hi = 1; };
node drift[4] misc::drift {
    rate = 0.3;  depth = @drift;  seed = ionode->note + [1000, 2000, 3000, 4000];
};
# From `Scoop' cents flat to the note over `Scoop Time', from the entry.
# A sustain just over 0, since an env::adsr that decays to 0 restarts.
node scoop[4] env::adsr {
    a = 0;  d = @scooptime;  s = 0.001;  r = 0;
    trigger = gate[]->out;
};
node vib[4] misc::vibrato {
    in = freq->out * exp2((drift[]->out + @detune * [-1.0, -0.33, 0.33, 1.0] -
                           @scoop * scoop[]->out) / 1200);
    rate = @vibrate * [0.94, 1.03, 0.98, 1.07];
    depth = @vibrato;
    delay = @vibdelay + @stagger * [0.0, 0.6, 0.25, 0.9];
    rise = @vibdelay;
};
node osc[4] osc::blep { freq = vib[]->out; waveform = 0; phase = [0.0, 0.6, 0.25, 0.9]; };
node fenv[4] env::adsr {
    a = @a;
    d = @d;
    s = 0.6;
    r = @r;
    trigger = gate[]->out;
};
node tone[4] filt::svf {
    in = osc[]->out;
    cutoff = min(freq->out * (1 + fenv[]->out * @bite * ionode->velocity), 16000);
    res = 0.2;
};
node env[4] env::adsr {
    a = @a;
    d = @d;
    s = @s * ionode->velocity;
    r = @r;
    p = ionode->velocity;
    trigger = gate[]->out;
};
node seat[4] mixer::pan {
    in = tone[]->out_low * env[]->out;
    pan = [-0.8, -0.3, 0.3, 0.8] * @width;
};

node suml math::add {
    in0 = seat[0]->out0 + seat[1]->out0;
    in1 = seat[2]->out0 + seat[3]->out0;
};
node sumr math::add {
    in0 = seat[0]->out1 + seat[1]->out1;
    in1 = seat[2]->out1 + seat[3]->out1;
};

node outl math::mul { in0 = suml->out; in1 = 0.18; };
node outr math::mul { in0 = sumr->out; in1 = 0.18; };

io ionode;
