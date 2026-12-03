# Contrabass Pizzicato -- contrabass.dsp's string, plucked.
#
# The same waveguide string and body as contrabass.dsp, with the bow off the
# string: the finger pulls the string aside at `Pluck Position' and lets
# go, and the corner it leaves runs round the string, the body's modes
# ringing with it (osc::bow, dsp/templates/bowed.dspt). Toward the
# bridge it is thinner and brighter, over the fingerboard rounder. The
# key's velocity is how hard it is plucked.
#
# A plucked string rings on after the finger leaves it: `Decay' is how
# long the double bass's middle note takes to fall 60 dB, a higher note less
# and a lower one more. Letting the key go fades it over three times
# `Release'. Every note is its own voice, so a chord rings, as across
# strings it does. Pan is the note's aux0.

name "Contrabass Pizzicato";
author "Misha Nasledov";
description "A double bass plucked pizzicato: a waveguide string and body, the key's velocity how hard, ringing on after the finger leaves it.";
category "Strings and pads";

use "bowed";

    @decay = 1900 ms;

node ionode {
    channels = 2;
    out0 = pan->out0;
    out1 = pan->out1;
    play = player->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node player plucked {
    pitch = freq->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    member = 3;
    gain = 6;
    middle = 73.42;
};

node pan mixer::pan {
    in = player->out;
    pan = ionode->aux0;
};

io ionode;
