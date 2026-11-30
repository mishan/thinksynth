# DX 5 -- three two-operator stacks, the DX7's algorithm 5.
#
# 2 into 1, 4 into 3, 6 into 5, and op 6 feeding back on itself: three
# voices in one, which is why this algorithm carries the electric piano.
# As shipped, the 1/2 pair is the body, 3/4 at fourteen times the pitch
# is the tine that barks when hit hard, and 5/6 is the low thump.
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

name "DX 5: Three Stacks";
author "Misha Nasledov";
description "Six FM operators as three pairs, the DX7's algorithm 5, set up as the electric piano.";
category "Keys";

use "fm";

    @o1ratio = 1;
    @o1det = 3;
    @o1level = 99;
    @o1vel = 2;
    @o1r1 = 96;
    @o1r2 = 25;
    @o1r3 = 25;
    @o1r4 = 67;
    @o1l1 = 99;
    @o1l2 = 75;
    @o1l3 = 0;
    @o1l4 = 0;

    @o2ratio = 1;
    @o2det = -3;
    @o2level = 76;
    @o2vel = 4;
    @o2r1 = 95;
    @o2r2 = 50;
    @o2r3 = 35;
    @o2r4 = 78;
    @o2l1 = 99;
    @o2l2 = 75;
    @o2l3 = 0;
    @o2l4 = 0;

    @o3ratio = 1;
    @o3det = 0;
    @o3level = 92;
    @o3vel = 2;
    @o3r1 = 95;
    @o3r2 = 20;
    @o3r3 = 20;
    @o3r4 = 50;
    @o3l1 = 99;
    @o3l2 = 95;
    @o3l3 = 0;
    @o3l4 = 0;

    @o4ratio = 14;
    @o4det = 0;
    @o4level = 66;
    @o4vel = 6;
    @o4r1 = 95;
    @o4r2 = 29;
    @o4r3 = 20;
    @o4r4 = 50;
    @o4l1 = 99;
    @o4l2 = 95;
    @o4l3 = 0;
    @o4l4 = 0;

    @o5ratio = 1;
    @o5det = -7;
    @o5level = 80;
    @o5vel = 0;
    @o5r1 = 95;
    @o5r2 = 20;
    @o5r3 = 20;
    @o5r4 = 50;
    @o5l1 = 99;
    @o5l2 = 95;
    @o5l3 = 0;
    @o5l4 = 0;

    @o6ratio = 1;
    @o6det = 7;
    @o6level = 60;
    @o6vel = 2;
    @o6r1 = 95;
    @o6r2 = 29;
    @o6r3 = 20;
    @o6r4 = 50;
    @o6l1 = 99;
    @o6l2 = 95;
    @o6l3 = 0;
    @o6l4 = 0;

    @feedback = 6;
    @feedback.widget = 1;
    @feedback.min = 0;
    @feedback.max = 7;
    @feedback.step = 1;
    @feedback.label = "Feedback";

    @ratescale = 3;
    @ratescale.widget = 1;
    @ratescale.min = 0;
    @ratescale.max = 7;
    @ratescale.step = 1;
    @ratescale.label = "Rate Scaling";

    @mix = 0.45;
    @mix.widget = 1;
    @mix.min = 0;
    @mix.max = 1;
    @mix.label = "Output";

node ionode {
    channels = 2;
    out0 = mix->out;
    out1 = mix->out;
    play = max(op5->play, max(op3->play, op1->play));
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
    mod = op2->out;
    index = 8;
    feedback = 0;
};

node mix math::mul {
    in0 = op1->out + op3->out + op5->out;
    in1 = @mix / 3;
};

io ionode;
