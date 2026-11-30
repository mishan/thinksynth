# DX 32 -- six carriers and no modulators, the DX7's algorithm 32.
#
# Additive synthesis: six sines summed, op 6's feedback the only FM left,
# which turns one of them toward a sawtooth. Set up as an organ -- the
# ratios are drawbar footages, 16' to 2' -- because six sines at
# harmonic ratios with square envelopes is exactly what a drawbar organ
# is.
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

name "DX 32: Six Carriers";
author "Misha Nasledov";
description "Six FM operators all heard, the DX7's algorithm 32, set up as an organ.";
category "Keys";

use "fm";

    @o1ratio = 0.5;
    @o1det = 0;
    @o1level = 92;
    @o1vel = 0;
    @o1r1 = 99;
    @o1r2 = 99;
    @o1r3 = 99;
    @o1r4 = 70;
    @o1l1 = 99;
    @o1l2 = 99;
    @o1l3 = 99;
    @o1l4 = 0;

    @o2ratio = 1;
    @o2det = 0;
    @o2level = 99;
    @o2vel = 0;
    @o2r1 = 99;
    @o2r2 = 99;
    @o2r3 = 99;
    @o2r4 = 70;
    @o2l1 = 99;
    @o2l2 = 99;
    @o2l3 = 99;
    @o2l4 = 0;

    @o3ratio = 1.5;
    @o3det = 0;
    @o3level = 88;
    @o3vel = 0;
    @o3r1 = 99;
    @o3r2 = 99;
    @o3r3 = 99;
    @o3r4 = 70;
    @o3l1 = 99;
    @o3l2 = 99;
    @o3l3 = 99;
    @o3l4 = 0;

    @o4ratio = 2;
    @o4det = 0;
    @o4level = 92;
    @o4vel = 0;
    @o4r1 = 99;
    @o4r2 = 99;
    @o4r3 = 99;
    @o4r4 = 70;
    @o4l1 = 99;
    @o4l2 = 99;
    @o4l3 = 99;
    @o4l4 = 0;

    @o5ratio = 3;
    @o5det = 0;
    @o5level = 82;
    @o5vel = 0;
    @o5r1 = 99;
    @o5r2 = 99;
    @o5r3 = 99;
    @o5r4 = 70;
    @o5l1 = 99;
    @o5l2 = 99;
    @o5l3 = 99;
    @o5l4 = 0;

    @o6ratio = 4;
    @o6det = 0;
    @o6level = 80;
    @o6vel = 0;
    @o6r1 = 99;
    @o6r2 = 99;
    @o6r3 = 99;
    @o6r4 = 70;
    @o6l1 = 99;
    @o6l2 = 99;
    @o6l3 = 99;
    @o6l4 = 0;

    @feedback = 0;
    @feedback.widget = 1;
    @feedback.min = 0;
    @feedback.max = 7;
    @feedback.step = 1;
    @feedback.label = "Feedback";

    @ratescale = 0;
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
    play = max(op6->play, max(op5->play, max(op4->play, max(op3->play, max(op2->play, op1->play)))));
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
    mod = 0;
    index = 0;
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
    mod = 0;
    index = 0;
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
    mod = 0;
    index = 0;
    feedback = 0;
};

node mix math::mul {
    in0 = op1->out + op2->out + op3->out + op4->out + op5->out + op6->out;
    in1 = @mix / 6;
};

io ionode;
