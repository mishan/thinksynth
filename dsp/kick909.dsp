# Kick 909 -- a sine that falls, a click that does not, and a clip.
#
# The drum machine kick that every dance record since has been built on:
# a sine wave whose pitch drops from `Pitch' to `Floor' over `Sweep',
# with a burst of noise on the very front for the beater, and enough
# saturation after the sum that the body flattens into a thump rather
# than a boom. The note number is ignored -- a kick is a kick -- which is
# what `Floor' in hertz rather than a tuning is for.
#
# Both envelopes are env::ad: a drum has nothing to sustain. The note
# ends when the longer one ends, which is the amp's.
#
# The click and the amp are the percussion library's
# (dsp/templates/perc.dspt): noiseBurst and driveAmp.

name "Kick 909";
author "Misha Nasledov";
description "A falling sine with a noise click and saturation: the dance-floor kick.";
category "Drums";

use "perc";

    @pitch = 190;
    @pitch.widget = 1;
    @pitch.min = 40;
    @pitch.max = 800;
    @pitch.label = "Pitch (Hz)";

    @floor = 46;
    @floor.widget = 1;
    @floor.min = 20;
    @floor.max = 200;
    @floor.label = "Floor (Hz)";

    @sweep = 70 ms;
    @sweep.widget = 1;
    @sweep.min = 1ms;
    @sweep.max = 800ms;
    @sweep.label = "Sweep";

    @decay = 380 ms;
    @decay.min = 20ms;

    @click = 0.5;
    @click.widget = 1;
    @click.min = 0;
    @click.max = 1;
    @click.label = "Click";

    @drive = 2.4;
    @drive.max = 8;

node ionode {
    channels = 2;
    out0 = amp->out;
    out1 = amp->out;
    play = amp->play;
};

# The pitch envelope, 1 at the hit and 0 after `Sweep'.
node penv env::ad {
    a = 0;
    d = @sweep;
};

node body osc::simple {
    freq = @floor + (@pitch - @floor) * penv->out;
    waveform = 0;
};

# The beater: two milliseconds of white noise.
node click noiseBurst { length = 2 ms; };

node amp driveAmp {
    input = body->out + click->out * @click;
    velocity = ionode->velocity;
    attack = 0.5 ms;
};

io ionode;
