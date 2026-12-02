# TS-2
# Leif Ames <ink@bespin.org>
# 5-11-2003
#
# The voice after the two oscillators is the tsvoice library's sweptPair
# (dsp/templates/tsvoice.dspt).

name "TS-2";
author "Leif Ames";
description "A soft square frequency-modulating a second oscillator of any waveform, into a swept resonant lowpass.";
category "Synths";

use "tsvoice";

    @blim = 0.5;
    @blim.widget = 1;
    @blim.min = 0;
    @blim.max = 2;
    @blim.label = "OSC1 Band Limit";

    @pw1 = 0.3;
    @pw1.widget = 1;
    @pw1.min = 0;
    @pw1.max = 1;
    @pw1.label = "OSC1 Pulse Width";
    @pw2 = 0.5;
    @pw2.widget = 1;
    @pw2.min = 0;
    @pw2.max = 1;
    @pw2.label = "OSC2 Pulse Width";

    @fmamt = 1;
    @fmamt.widget = 1;
    @fmamt.min = 0;
    @fmamt.max = 20;
    @fmamt.label = "OSC2 FM Amount";

    @waveform = 2;
    @waveform.widget = 1;
    @waveform.min = 0;
    @waveform.max = 5;
    @waveform.label = "OSC2 Waveform";

    @res = 1.5;
    @cutoff = 4;
    @cutoff.widget = 1;
    @cutoff.min = 0;
    @cutoff.max = 16;
    @cutoff.label = "Cutoff";
    @famt = 3;
    @oscmul = 0.5;
    @oscmul.label = "OSC2 Multiplier";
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

node osc2 osc::simple {
    freq = voice->pitch2;
    fm = osc->out;
    fmamt = @fmamt;
    waveform = @waveform;
    pw = @pw2;
};

io ionode;
