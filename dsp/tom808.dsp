# Tom 808 -- a sine that falls, tuned by the note number.
#
# Three toms on the front panel of an 808, and one circuit behind them:
# a network rung by the trigger, with a resistor picked by which button
# was pressed. Here the note number is the resistor. Play E2, A2 and E3
# on one channel and that is the low, mid and high tom of the original;
# play anything else and it is the tom the original did not have.
#
# THAT IS THE WHOLE REASON THIS TAKES A NOTE and `kick808' does not. A
# kick is one sound and wants the note number free; a tom fill is three
# sounds that differ only in pitch, and a channel per tom is three
# copies of a graph where one will do. `xform::ratchet' and a scale of
# three notes is a fill.
#
# The pitch drop is bigger than the kick's and much shorter. A drum head
# struck hard goes sharp for a moment as the skin tightens, and that
# moment is the difference between a tom and a sine with an envelope on
# it. Past about a whole tone of drop it stops being a tom and becomes
# the sound a synthesizer makes when it is pretending, which is also
# worth having -- see `syndrum.dsp', which is that on purpose.
#
# The click is the beater. Noise, two milliseconds, high-passed so it
# lands on the attack rather than thickening the body.
#
# The drum is the drum808 library's tunedDrum (dsp/templates/drum808.dspt).

name "Tom 808";
author "Misha Nasledov";
description "A falling sine with a beater click, tuned by the note: the 808 toms.";
category "Drums";

use "drum808";

    # A ratio on top of the note, so the drop is the same interval
    # wherever the tom is tuned. 0.25 is about a major third.
    @drop = 0.25;
    @sweep = 28 ms;
    @decay = 420 ms;
    @click = 0.35;
    @drive = 1.2;

node ionode {
    channels = 2;
    out0 = drum->out;
    out1 = drum->out;
    play = drum->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node drum tunedDrum {
    pitch = freq->out;
    velocity = ionode->velocity;
    attack = 0.3 ms;
    length = 2 ms;
    corner = 1800;
};

io ionode;
