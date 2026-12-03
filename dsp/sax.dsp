# Saxophone -- osc::reed nearer its mouthpiece, with a growl.
#
# The same reed and bore as clarinet.dsp, the reed moved to 0.4 of the
# way along: every harmonic comes in, the second within a few dB of the
# first, toward a cone's sound. Nearer still, where osc::reed's own
# saxophone sits, the loop jumps between a note and its octave as the
# breath moves, so a played patch stays at 0.4.
#
# THE BREATH is the breath library's (dsp/templates/breath.dspt): an
# envelope over `Breath', pushed past it at the start, the tongue letting
# the air go, so a low note speaks at once, and a late vibrato that moves
# the breath with the pitch.
#
# THE GROWL. A player hums into the horn as they blow: here a
# 30 Hz flutter in the breath and more noise, `Growl' deep.

name "Saxophone";
author "Misha Nasledov";
description "A blown saxophone: a waveguide reed and bore, with late vibrato and a growl.";
category "Leads and stabs";

use "breath";

    @breath = 0.75;
    @breath.min = 0.5;

    @stiffness = 0.6;
    @stiffness.widget = 1;
    @stiffness.min = 0.4;
    @stiffness.max = 1;
    @stiffness.label = "Stiffness";

    @noise = 0.06;
    @noise.widget = 1;
    @noise.min = 0;
    @noise.max = 0.5;
    @noise.label = "Noise";

    @growl = 0;
    @growl.widget = 1;
    @growl.min = 0;
    @growl.max = 1;
    @growl.label = "Growl";

    @vibrato = 18;
    @vibrate = 5;
    @attack = 15 ms;
    @release = 60 ms;

    @level = 1;
    @level.widget = 1;
    @level.min = 0;
    @level.max = 2;
    @level.label = "Level";

node ionode {
    channels = 2;
    out0 = mix->out;
    out1 = mix->out;
    play = tail->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node wind breath {
    pitch = freq->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    delay = 350 ms;
    floor = 0.8;
    swell = 0.2;
};

node flutter osc::simple {
    freq = 30;
    waveform = 3;
};

# Growl, as a gain on the flutter, where mixer::mul glides a turn.
node growled mixer::mul {
    in0 = flutter->out;
    in1 = 0.25 * @growl;
};

node reed osc::reed {
    freq = wind->freq;
    pressure = wind->pressure * (1 + growled->out);
    stiffness = @stiffness;
    noise = @noise + 0.3 * @growl;
    position = 0.4;
};

node tail tail {
    trigger = ionode->trigger;
};

# The level, as a gain on the tail, where mixer::mul glides a turn
# under a held note.
node gain mixer::mul {
    in0 = tail->out;
    in1 = @level * 0.6 * (0.4 + 0.6 * ionode->velocity);
};

node mix math::mul {
    in0 = reed->out;
    in1 = gain->out;
};

io ionode;
