# Bowed String -- osc::bow alone, with no body.
#
# A string and a bow and nothing else: what a violin sounds like with
# the violin taken away, thin and buzzy, which is what a bowed string is
# before a body colors it. The tone is the string's own Helmholtz motion,
# sticking to the bow and slipping once a period.
#
# THE STROKE. The bow is on the string before it moves: the force is
# there from the start and the bow's speed rises over `Attack', faster
# for a harder note. A bow that started at full speed would skate and
# take a few periods to catch. On release it stops on the string, which
# damps it.
#
# `Force' is the bow's weight against what its position allows: past 1
# it crunches, under about 0.15 it slips more than once a period and
# goes glassy. `Position' is how far the bow is from the bridge: near it
# brighter and harder to hold, further away rounder.

name "Bowed String";
author "Misha Nasledov";
description "osc::bow with no body: a bowed string's own sound.";
category "Strings and pads";

    @force = 0.6;
    @force.widget = 1;
    @force.min = 0;
    @force.max = 1.5;
    @force.label = "Force";

    @position = 0.12;
    @position.widget = 1;
    @position.min = 0.03;
    @position.max = 0.3;
    @position.label = "Position";

    @noise = 0.1;
    @noise.widget = 1;
    @noise.min = 0;
    @noise.max = 1;
    @noise.label = "Rosin";

    @attack = 150 ms;
    @attack.widget = 1;
    @attack.min = 10 ms;
    @attack.max = 1000 ms;
    @attack.label = "Attack";

    @release = 60 ms;
    @release.widget = 1;
    @release.min = 5 ms;
    @release.max = 1000 ms;
    @release.label = "Release";

    @level = 1;
    @level.widget = 1;
    @level.min = 0;
    @level.max = 2;
    @level.label = "Level";

node ionode {
    channels = 2;
    out0 = mix->out;
    out1 = mix->out;
    play = stroke->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node stroke env::adsr {
    a = @attack * (1.5 - ionode->velocity);
    d = 1 ms;
    s = 100%;
    r = @release;
    trigger = ionode->trigger;
};

node string osc::bow {
    freq = freq->out;
    force = @force;
    speed = stroke->out * (0.2 + 0.5 * ionode->velocity);
    position = @position;
    noise = @noise;
};

node mix math::mul {
    in0 = string->out;
    in1 = @level;
};

io ionode;
