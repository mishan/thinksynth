# Flute -- osc::jet, an air jet across a waveguide bore.
#
# THE BREATH is the breath library's (dsp/templates/breath.dspt): an
# envelope over `Breath', pushed past it at the start so the jet locks to
# the bore at once, and a late vibrato that is the breath's as much as
# the pitch's. More breath is brighter, as on a real flute; under about
# 0.55 of it the jet does not speak.
#
# THE JET. `Jet' is its length against the bore's: it moves the tone a
# little, rounder in the middle of its range.
#
# THE AIR. `Noise' is breath in the jet, which a flute has more of than a
# reed; the bore colors it, so it rings at the note.

name "Flute";
author "Misha Nasledov";
description "A blown flute: a waveguide jet and bore, breathy, with late vibrato.";
category "Leads and stabs";

use "breath";

    @breath = 0.8;
    @breath.min = 0.55;

    @jet = 0.32;
    @jet.widget = 1;
    @jet.min = 0.28;
    @jet.max = 0.42;
    @jet.label = "Jet";

    @noise = 0.12;
    @noise.widget = 1;
    @noise.min = 0;
    @noise.max = 0.5;
    @noise.label = "Noise";

    @vibrato = 15;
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
    peak = 1.25;
    floor = 0.8;
    swell = 0.2;
};

node jet osc::jet {
    freq = wind->freq;
    pressure = wind->pressure;
    jet = @jet;
    noise = @noise;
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
    in0 = jet->out;
    in1 = gain->out;
};

io ionode;
