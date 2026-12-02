# Pluck -- a saw and a square through a filter that snaps shut.
#
# The trance pluck: bright for a few tens of milliseconds and then
# gone. The whole sound is the filter envelope -- fast attack, a short
# decay to almost nothing -- over a saw and a square mixed by `Mix', and
# an amp envelope with almost no sustain under it, so a held note and a
# short one sound the same and the sequencer is what gives it length.
#
# The three are the subtractive library's (dsp/templates/subtractive.dspt):
# sawSquare, snapLow and keyAmp.

name "Pluck";
author "Misha Nasledov";
description "A saw and a square through a fast filter envelope: the trance pluck.";
category "Leads and stabs";

use "subtractive";

    @mix = 0.4;
    @cutoff = 300;
    @cutoff.widget = 1;
    @cutoff.min = 60;
    @cutoff.max = 8000;
    @cutoff.label = "Cutoff (Hz)";
    @depth = 5000;
    @res = 0.35;
    @fd = 110 ms;
    @d = 260 ms;
    @s = 0.12;
    @r = 80 ms;

# On an ESP32-S3-BOX (esp32/box), over its strip of keys: roll and its filter opens or closes.
controller box {
    roll = "cutoff" { smooth = 0.05; };
};

node ionode {
    channels = 2;
    out0 = amp->out;
    out1 = amp->out;
    play = amp->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node source sawSquare { pitch = freq->out; };

node tone snapLow {
    input = source->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    cutoffHz = @cutoff;
};

node amp keyAmp {
    input = tone->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
};

io ionode;
