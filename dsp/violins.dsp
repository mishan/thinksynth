# Violins -- four desks, each its own player.
#
# strings.dsp and section.dsp each make one voice sound like many with a
# chorus. This one is four: four sawtooth players on every note, each a
# few cents from the others by `Detune', each wandering by `Drift', each
# with a vibrato at its own rate that it leans into late, and each
# coming in up to `Stagger' after the key -- bows do not touch the
# string at once. A player's gate opens late and its whole note starts
# then; a note shorter than that leaves that player out. They sit across the stage by `Width', first desks
# left, seconds right.
#
# THE BODY IS SHARED. What makes a saw a violin is less the string than
# the box: a wooden resonance near 290 Hz and the bridge's hill around
# 2.8 kHz. Every instrument in a section has them, so they are applied
# once to each side of the summed section rather than per player, by
# `Body'. The tone filter before it tracks the note and opens with
# velocity, a harder bow being a brighter one.

name "Violins";
author "Misha Nasledov";
description "Four detuned, drifting players a note, each with its own vibrato and entry, seated across the stereo field through a violin body.";
category "Strings and pads";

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

    @vibrato = 14;
    @vibrato.widget = 1;
    @vibrato.min = 0;
    @vibrato.max = 50;
    @vibrato.label = "Vibrato (cents)";
    @vibrato.group = "Vibrato";

    @vibrate = 5.6;
    @vibrate.widget = 1;
    @vibrate.min = 3;
    @vibrate.max = 8;
    @vibrate.label = "Vibrato Rate (Hz)";
    @vibrate.group = "Vibrato";

    @vibdelay = 350 ms;
    @vibdelay.widget = 1;
    @vibdelay.min = 0 ms;
    @vibdelay.max = 2000 ms;
    @vibdelay.label = "Vibrato Delay";
    @vibdelay.group = "Vibrato";

    @bright = 6;
    @bright.widget = 1;
    @bright.min = 1;
    @bright.max = 16;
    @bright.label = "Brightness";
    @bright.group = "Tone";

    @body = 0.8;
    @body.widget = 1;
    @body.min = 0;
    @body.max = 2;
    @body.label = "Body";
    @body.group = "Tone";

    @a = 180 ms;
    @a.widget = 1;
    @a.min = 5 ms;
    @a.max = 3000 ms;
    @a.label = "Attack";
    @a.group = "Envelope";

    @d = 300 ms;
    @d.widget = 1;
    @d.min = 0 ms;
    @d.max = 3000 ms;
    @d.label = "Decay";
    @d.group = "Envelope";

    @s = 0.85;
    @s.widget = 1;
    @s.min = 0.01;
    @s.max = 1;
    @s.label = "Sustain";
    @s.group = "Envelope";

    @r = 450 ms;
    @r.widget = 1;
    @r.min = 70 ms;
    @r.max = 4000 ms;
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
    rate = 0.25;  depth = @drift;  seed = ionode->note + [1000, 2000, 3000, 4000];
};
node vib[4] misc::vibrato {
    in = freq->out * exp2((drift[]->out + @detune * [-1.0, -0.33, 0.33, 1.0]) / 1200);
    rate = @vibrate * [0.94, 1.03, 0.98, 1.07];
    depth = @vibrato;
    delay = @vibdelay + @stagger * [0.0, 0.6, 0.25, 0.9];
    rise = @vibdelay;
};
node osc[4] osc::blep { freq = vib[]->out; waveform = 0; phase = [0.0, 0.6, 0.25, 0.9]; };
node tone[4] filt::svf {
    in = osc[]->out;
    cutoff = min(freq->out * @bright * (0.6 + 0.4 * ionode->velocity), 16000);
    res = 0.1;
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

node bodyl1 filt::svf { in = suml->out; cutoff = 290; res = 0.6; };
node bodyl2 filt::svf { in = suml->out; cutoff = 2800; res = 0.4; };
node bodyr1 filt::svf { in = sumr->out; cutoff = 290; res = 0.6; };
node bodyr2 filt::svf { in = sumr->out; cutoff = 2800; res = 0.4; };

node outl math::mul {
    in0 = suml->out + (bodyl1->out_band + bodyl2->out_band * 0.8) * @body;
    in1 = 0.11;
};
node outr math::mul {
    in0 = sumr->out + (bodyr1->out_band + bodyr2->out_band * 0.8) * @body;
    in1 = 0.11;
};

io ionode;
