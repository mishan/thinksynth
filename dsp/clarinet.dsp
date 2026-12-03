# Clarinet -- osc::reed at the middle of its bore.
#
# Nothing here draws a wave: the tone is what a waveguide bore and a reed
# make of the breath, so this graph only blows. The reed sits halfway
# down the bore, a cylinder's place, and the odd harmonics come of that.
#
# THE BREATH is the breath library's (dsp/templates/breath.dspt): an
# envelope that is the player's air, holding at `Breath', softer for a
# softer note. The reed does not speak until the breath passes about
# half, so the attack is the bore catching, and a release is the tone
# choking off as the air falls under it rather than a fade. `Noise' is
# the hiss in the air.
#
# THE REED. `Stiffness' is a harder reed: brighter, and it needs more air
# to speak.
#
# NO VIBRATO by default, as a clarinetist plays; `Vibrato' bends the
# pitch and the breath together if it is wanted.

name "Clarinet";
author "Misha Nasledov";
description "A blown clarinet: a waveguide reed and bore, played by its breath.";
category "Leads and stabs";

use "breath";

    @breath = 0.75;
    @breath.min = 0.5;

    @stiffness = 0.5;
    @stiffness.widget = 1;
    @stiffness.min = 0.4;
    @stiffness.max = 1;
    @stiffness.label = "Stiffness";

    @noise = 0.06;
    @noise.widget = 1;
    @noise.min = 0;
    @noise.max = 0.5;
    @noise.label = "Noise";

    @vibrato = 0;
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
    delay = 300 ms;
    rise = 300 ms;
    floor = 0.8;
    swell = 0.2;
};

node reed osc::reed {
    freq = wind->freq;
    pressure = wind->pressure;
    stiffness = @stiffness;
    noise = @noise;
    position = 0.5;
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
