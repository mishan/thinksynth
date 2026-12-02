# TS-1
# Leif Ames <ink@bespin.org>
# 5-11-2003
#
# The voice after the two oscillators is the tsvoice library's sweptPair
# (dsp/templates/tsvoice.dspt).

name "Shapeo";
author "Leif Ames";
description "Uses the shapeo osc";
category "Synths";

use "tsvoice";

    @shape1 = 0.3;
    @shape1.widget = 1;
    @shape1.min = 0;
    @shape1.max = 12;
    @shape1.label = "Shape 1";
    @shape2 = 3.0;
    @shape2.widget = 1;
    @shape2.min = 0;
    @shape2.max = 12;
    @shape2.label = "Shape 2";

    @res = 1.5;
    @cutoff = 4;
    @cutoff.widget = 1;
    @cutoff.min = 0;
    @cutoff.max = 16;
    @cutoff.label = "Cutoff";
    @famt = 3;
    @oscmul = 2;
    @oscfade = 0.25;
    @a = 5 ms;
    @d = 30 ms;
    @s = 0.75;
    @f = 7000 ms;
    @r = 300 ms;


node ionode {
    out0 = voice->out;
    out1 = voice->out;
    channels = 2;
    play = voice->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node voice sweptPair {
    pitch = freq->out;
    first = osc->out;
    second = osc2->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    cutoffRatio = @cutoff;
};

node osc osc::shapeo {
    freq = freq->out;
    shape = @shape1;
};

node osc2 osc::shapeo {
    freq = voice->pitch2;
    shape = @shape2;
};

io ionode;
