# DX 22 -- four carriers, one of them alone, the DX7's algorithm 22.
#
# 2 into 1, and 6 -- feeding back -- into 3, 4 and 5 at once, so three
# carriers share one modulator and move as a section. As shipped, they
# are tuned a few cents apart and swell in together with the modulator's
# index opening a moment behind them: the brass.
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

name "DX 22: Four Carriers";
author "Misha Nasledov";
description "Six FM operators, one modulator over three carriers, the DX7's algorithm 22, set up as brass.";
category "Keys";

use "fm";

    @o1ratio = 1;
    @o1det = 0;
    @o1level = 90;
    @o1vel = 2;
    @o1r1 = 72;
    @o1r2 = 40;
    @o1r3 = 35;
    @o1r4 = 70;
    @o1l1 = 99;
    @o1l2 = 92;
    @o1l3 = 90;
    @o1l4 = 0;

    @o2ratio = 1;
    @o2det = 0;
    @o2level = 74;
    @o2vel = 4;
    @o2r1 = 60;
    @o2r2 = 30;
    @o2r3 = 35;
    @o2r4 = 70;
    @o2l1 = 99;
    @o2l2 = 90;
    @o2l3 = 82;
    @o2l4 = 0;

    @o3ratio = 1;
    @o3det = 5;
    @o3level = 94;
    @o3vel = 2;
    @o3r1 = 68;
    @o3r2 = 40;
    @o3r3 = 35;
    @o3r4 = 70;
    @o3l1 = 99;
    @o3l2 = 95;
    @o3l3 = 92;
    @o3l4 = 0;

    @o4ratio = 1;
    @o4det = -5;
    @o4level = 94;
    @o4vel = 2;
    @o4r1 = 68;
    @o4r2 = 40;
    @o4r3 = 35;
    @o4r4 = 70;
    @o4l1 = 99;
    @o4l2 = 95;
    @o4l3 = 92;
    @o4l4 = 0;

    @o5ratio = 2;
    @o5det = 0;
    @o5level = 82;
    @o5vel = 2;
    @o5r1 = 66;
    @o5r2 = 40;
    @o5r3 = 35;
    @o5r4 = 70;
    @o5l1 = 99;
    @o5l2 = 92;
    @o5l3 = 88;
    @o5l4 = 0;

    @o6ratio = 1;
    @o6det = 0;
    @o6level = 80;
    @o6vel = 4;
    @o6r1 = 55;
    @o6r2 = 35;
    @o6r3 = 35;
    @o6r4 = 70;
    @o6l1 = 99;
    @o6l2 = 88;
    @o6l3 = 80;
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

    @mix = 0.5;
    @mix.widget = 1;
    @mix.min = 0;
    @mix.max = 1;
    @mix.label = "Output";

node ionode {
    channels = 2;
    out0 = mix->out;
    out1 = mix->out;
    play = max(op5->play, max(op4->play, max(op3->play, op1->play)));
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
    mod = op6->out;
    index = 8;
    feedback = 0;
};

node op3 fmoperator knobs "o3" {
    note = ionode->note;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    freq = freq->out;
    ratescale = @ratescale;
    op = "Op 3";
    mod = op6->out;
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
    in0 = op1->out + op3->out + op4->out + op5->out;
    in1 = @mix / 4;
};

io ionode;
