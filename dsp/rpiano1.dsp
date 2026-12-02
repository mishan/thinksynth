# Piano-like synth
# Leif Ames <ink@bespin.org>
# 5-11-2003
#
# The crossfade and amplifier are the synth library's oscFade and
# adsfrVca (dsp/templates/synth.dspt).

name "Resonant Piano 1";
author "Leif Ames";
description "Two soft squares whose band opens with the envelope, into a filter with a drive on its feedback.";
category "Keys";

use "synth";

    @sfreqlo = 1600;
    @sfreqlo.widget = 1;
    @sfreqlo.min = 100;
    @sfreqlo.max = 10000;
    @sfreqlo.label = "Band Low";
    @sfreqhi = 5500;
    @sfreqhi.widget = 1;
    @sfreqhi.min = 100;
    @sfreqhi.max = 10000;
    @sfreqhi.label = "Band High";

    @pw1 = 0.38;
    @pw1.widget = 1;
    @pw1.min = 0;
    @pw1.max = 1;
    @pw1.label = "Pulse Width 1";
    @pw2 = 0.75;
    @pw2.widget = 1;
    @pw2.min = 0;
    @pw2.max = 1;
    @pw2.label = "Pulse Width 2";

    @res = 0.4;
    @res.widget = 1;
    @res.min = 0;
    @res.max = 1;
    @res.label = "Resonance";
    @fmin = 0;
    @fmin.widget = 1;
    @fmin.min = 0;
    @fmin.max = 1;
    @fmin.label = "Cutoff Low";
    @fmax = 0.9;
    @fmax.widget = 1;
    @fmax.min = 0;
    @fmax.max = 1;
    @fmax.label = "Cutoff High";
    @shape = 0.5;
    @shape.widget = 1;
    @shape.min = 0;
    @shape.max = 5;
    @shape.label = "Shape";

    @oscmul = 1.0001;
    @oscfade = 0.25;
    @a = 0.7 ms;
    @d = 50 ms;
    @s = 0.420;
    @f = 7000 ms;
    @r = 400 ms;
    @r.max = 5000ms;


node ionode {
    out0 = amp->out;
    out1 = amp->out;
    channels = 2;
    play = amp->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node pair oscFade {
    pitch = freq->out;
    first = osc->out;
    second = osc2->out;
};

node map1 env::map {
    in = amp->env;
    inmin = 0;
    inmax = th_max;
    outmin = @fmin;
    outmax = @fmax;
};

node filt filt::ink3 {
    in = pair->out;
    cutoff = map1->out;
    res = @res;
    shape = @shape;
};

node amp adsfrVca {
    input = filt->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
};

node map2 env::map {
    in = amp->env;
    inmin = th_min;
    inmax = th_max;
    outmin = @sfreqlo;
    outmax = @sfreqhi;
};

node osc osc::softsqr {
    freq = freq->out;
    sfreq = map2->out;
    pw = @pw1;
};

node osc2 osc::softsqr {
    freq = pair->pitch2;
    sfreq = map2->out;
    pw = @pw2;
};

io ionode;
