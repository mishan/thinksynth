# TS-1
# Leif Ames <ink@bespin.org>
# 5-11-2003
#
# The voice after the two oscillators is the tsvoice library's sweptPair
# (dsp/templates/tsvoice.dspt).

name "TS-1";
author "Leif Ames";
description "Two soft squares band-limited by the envelope, crossfaded into a resonant lowpass it also sweeps.";
category "Synths";

use "tsvoice";

    @blim = 0.5;
    @blim.widget = 1;
    @blim.min = 0;
    @blim.max = 2;
    @blim.label = "Band Limit";

    @pw1 = 0.3;
    @pw1.widget = 1;
    @pw1.min = 0;
    @pw1.max = 1;
    @pw1.label = "Pulse Width 1";
    @pw2 = 0.5;
    @pw2.widget = 1;
    @pw2.min = 0;
    @pw2.max = 1;
    @pw2.label = "Pulse Width 2";

    @res = 1.5;
    @cutoff = 4;
    @cutoff.widget = 1;
    @cutoff.min = 0;
    @cutoff.max = 16;
    @cutoff.label = "Cutoff";
    @famt = 3;
    @oscmul = 0.5;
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

node map2 math::mul {
    in0 = voice->cutoff;
    in1 = @blim;
};

node osc osc::softsqr {
    freq = freq->out;
    sfreq = map2->out;
    pw = @pw1;
};

node osc2 osc::softsqr {
    freq = voice->pitch2;
    sfreq = map2->out;
    pw = @pw2;
};

io ionode;
