# DX 16 -- five operators into one carrier, the DX7's algorithm 16.
#
# 2 straight into 1, 4 through 3, and 6 -- feeding back -- through 5, so
# one sine is pushed three ways at once. A single carrier is a single
# pitch with everything spent on timbre, which is a bass. As shipped, op 2
# is the pluck, the 3/4 branch the growl, and 5/6 the buzz under it.
#
# THE KNOBS ARE THE DX7'S, op by op: a frequency ratio, a detune in
# cents, an output level and a velocity sensitivity, and an env::dx with
# four rates and four levels, all 0 to 99. Output level is in the
# envelope's own decibels -- 0.75 dB a step -- so on a modulator it is
# the brightness and on a carrier the volume, as on the hardware.
# Velocity sensitivity, 0 to 7, takes up to 25 dB off an op played
# softly; on a modulator that is a duller note rather than a quieter one.
#
# THE WIRING IS THE ALGORITHM. Each op is the fm library's fmoperator
# (dsp/templates/fm.dspt), an osc::fmop, and a modulator's
# output, through its envelope and level, is summed onto the `mod' of the
# op it feeds; the sum is scaled so a modulator at 99 swings the phase by
# 8 radians. Another algorithm is another file, not a knob -- see
# osc::fmop's head for why. `Feedback', 0 to 7 as on the panel, is op 6
# on itself.

name "DX 16: One Carrier";
author "Misha Nasledov";
description "Six FM operators into one carrier, the DX7's algorithm 16, set up as a bass.";
category "Keys";

use "fm";

    @o1ratio = 0.5;
    @o1det = 0;
    @o1level = 99;
    @o1vel = 1;
    @o1r1 = 99;
    @o1r2 = 30;
    @o1r3 = 30;
    @o1r4 = 70;
    @o1l1 = 99;
    @o1l2 = 88;
    @o1l3 = 80;
    @o1l4 = 0;

    @o2ratio = 0.5;
    @o2det = 0;
    @o2level = 82;
    @o2vel = 5;
    @o2r1 = 99;
    @o2r2 = 55;
    @o2r3 = 40;
    @o2r4 = 70;
    @o2l1 = 99;
    @o2l2 = 60;
    @o2l3 = 0;
    @o2l4 = 0;

    @o3ratio = 1;
    @o3det = 2;
    @o3level = 72;
    @o3vel = 3;
    @o3r1 = 99;
    @o3r2 = 45;
    @o3r3 = 30;
    @o3r4 = 70;
    @o3l1 = 99;
    @o3l2 = 70;
    @o3l3 = 50;
    @o3l4 = 0;

    @o4ratio = 3;
    @o4det = 0;
    @o4level = 60;
    @o4vel = 3;
    @o4r1 = 99;
    @o4r2 = 50;
    @o4r3 = 40;
    @o4r4 = 70;
    @o4l1 = 99;
    @o4l2 = 60;
    @o4l3 = 0;
    @o4l4 = 0;

    @o5ratio = 1;
    @o5det = -2;
    @o5level = 68;
    @o5vel = 2;
    @o5r1 = 99;
    @o5r2 = 40;
    @o5r3 = 30;
    @o5r4 = 70;
    @o5l1 = 99;
    @o5l2 = 70;
    @o5l3 = 60;
    @o5l4 = 0;

    @o6ratio = 1;
    @o6det = 0;
    @o6level = 72;
    @o6vel = 0;
    @o6r1 = 99;
    @o6r2 = 40;
    @o6r3 = 30;
    @o6r4 = 70;
    @o6l1 = 99;
    @o6l2 = 80;
    @o6l3 = 70;
    @o6l4 = 0;

    @feedback = 7;
    @feedback.widget = 1;
    @feedback.min = 0;
    @feedback.max = 7;
    @feedback.step = 1;
    @feedback.label = "Feedback";

    @ratescale = 2;
    @ratescale.widget = 1;
    @ratescale.min = 0;
    @ratescale.max = 7;
    @ratescale.step = 1;
    @ratescale.label = "Rate Scaling";

    @mix = 0.3;
    @mix.widget = 1;
    @mix.min = 0;
    @mix.max = 1;
    @mix.label = "Output";

node ionode {
    channels = 2;
    out0 = mix->out;
    out1 = mix->out;
    play = op1->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node op6 fmoperator knobs "o6" {
    note = ionode->note;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    freq = freq->out;
    ratescale = @ratescale;
    op = "Op 6";
    mod = 0;
    index = 0;
    feedback = @feedback / 7;
};

node op5 fmoperator knobs "o5" {
    note = ionode->note;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    freq = freq->out;
    ratescale = @ratescale;
    op = "Op 5";
    mod = op6->out;
    index = 8;
    feedback = 0;
};

node op4 fmoperator knobs "o4" {
    note = ionode->note;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    freq = freq->out;
    ratescale = @ratescale;
    op = "Op 4";
    mod = 0;
    index = 0;
    feedback = 0;
};

node op3 fmoperator knobs "o3" {
    note = ionode->note;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    freq = freq->out;
    ratescale = @ratescale;
    op = "Op 3";
    mod = op4->out;
    index = 8;
    feedback = 0;
};

node op2 fmoperator knobs "o2" {
    note = ionode->note;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    freq = freq->out;
    ratescale = @ratescale;
    op = "Op 2";
    mod = 0;
    index = 0;
    feedback = 0;
};

node op1 fmoperator knobs "o1" {
    note = ionode->note;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    freq = freq->out;
    ratescale = @ratescale;
    op = "Op 1";
    mod = op2->out + op3->out + op5->out;
    index = 8;
    feedback = 0;
};

node mix math::mul {
    in0 = op1->out;
    in1 = @mix / 1;
};

io ionode;
