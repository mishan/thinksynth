# Conga 808 -- the tom circuit, higher and much shorter.
#
# On a real 808 the three congas and the three toms are the same six
# buttons' worth of circuit with different capacitors: the conga is
# tuned up around 165, 250 and 370 Hz, its decay is a fraction of the
# tom's, and it is struck with a hand rather than a beater so there is
# far less click on the front. Everything else is identical, which is
# why this file is `tom808.dsp' with four defaults moved and is not
# pretending otherwise.
#
# THE SHORT DECAY IS THE POINT. A conga pattern is fast -- offbeats,
# doubles, a roll into the bar -- and a drum that rings for four hundred
# milliseconds turns that into mud. At ninety it is a pattern you can
# hear the shape of, and the difference between this and the tom is
# almost entirely that number.
#
# THE PITCH DROP IS SMALL for the same reason a hand is not a stick: a
# slap tightens the head much less than a beater does, and a conga that
# swoops is a tom. Turned up it becomes one, which is a fair thing to
# want at two in the morning.
#
# Note number for the tuning, same as the tom: play D3, B3 and F#4 on
# one channel for the three the original had.
#
# The drum is the drum808 library's tunedDrum (dsp/templates/drum808.dspt).

name "Conga 808";
author "Misha Nasledov";
description "The 808 tom circuit tuned up and cut short: the congas.";
category "Drums";

use "drum808";

    @drop = 0.08;
    @sweep = 14 ms;
    @decay = 95 ms;
    @decay.min = 20ms;
    @decay.max = 1500ms;
    @click = 0.15;
    @click.label = "Slap";
    @drive = 1.4;

node ionode {
    channels = 2;
    out0 = drum->out;
    out1 = drum->out;
    play = drum->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

# The click higher than the tom's beater: a hand on a skin is a slap and
# not a knock, and what is left of it above three kilohertz is all of it.
node drum tunedDrum {
    pitch = freq->out;
    velocity = ionode->velocity;
    attack = 0.3 ms;
    length = 1.5 ms;
    corner = 3000;
};

io ionode;
