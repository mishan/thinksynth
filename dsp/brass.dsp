# TS-1
# Leif Ames <ink@bespin.org>
# 5-11-2003
#
# The crossfade and the amplifier are the synth library's oscFade and vca
# (dsp/templates/synth.dspt), the filter the tsvoice library's trackLow.

name "Brass Box";
author "Leif Ames";
description "Made for brass";
category "Leads and stabs";

use "synth";
use "tsvoice";

    @buzz = 80ms;
    @buzz.min = 0;
    @buzz.max = 2000ms;
    @buzz.widget = 1;
    @buzz.label = "Buzz Length";
    @buzzf = 28;
    @buzzf.min = 0;
    @buzzf.max = 50;
    @buzzf.widget = 1;
    @buzzf.label = "Buzz Frequency";    

    @fall = 0;
    @fall.min = 0;
    @fall.max = 1200;
    @fall.widget = 1;
    @fall.label = "Fall (cents)";

    @bend = -1;
    @bend.min = -24;
    @bend.max = 24;
    @bend.widget = 1;
    @bend.label = "Bend Amount";    
    @bendl = 18ms;
    @bendl.min = 0;
    @bendl.max = 2000ms;
    @bendl.widget = 1;
    @bendl.label = "Bend Length";

    @pw1 = 0.2;
    @pw1.widget = 1;
    @pw1.min = 0;
    @pw1.max = 1;
    @pw1.label = "Pulse Width 1";
    @pw2 = 0.1;
    @pw2.widget = 1;
    @pw2.min = 0;
    @pw2.max = 1;
    @pw2.label = "Pulse Width 2";

    @res = 2;
    @cutoff = 4;
    @cutoff.widget = 1;
    @cutoff.min = 0;
    @cutoff.max = 16;
    @cutoff.label = "Cutoff";
    @famt = 2;
    @famt.max = 16;
    @oscmul = 2;
    @oscfade = 0.25;

    # The player's other hand. A brass note is placed, held, and only
    # then leaned on, so nothing bends for `Vibrato Delay' -- which is
    # longer than most of the notes this graph is asked for, and that is
    # the point: the short ones are as straight as they ever were.
    @vibrato = 20;
    @vibrato.min = 0;
    @vibrato.max = 100;
    @vibrato.widget = 1;
    @vibrato.label = "Vibrato (cents)";
    @vibrate = 5;
    @vibrate.min = 0.5;
    @vibrate.max = 12;
    @vibrate.widget = 1;
    @vibrate.label = "Vibrato Rate (Hz)";
    @vibdelay = 350 ms;
    @vibdelay.min = 0;
    @vibdelay.max = 2000ms;
    @vibdelay.widget = 1;
    @vibdelay.label = "Vibrato Delay";

    @a = 8 ms;
    @a.max = 2000ms;
    @d = 60 ms;
    @d.min = 0;
    @d.max = 2000ms;
    @s = 0.6;
    @r = 10 ms;


node ionode {
    out0 = amp->out;
    out1 = amp->out;
    channels = 2;
    play = amp->play;
};

# pitch = ionode->note + (@bend * bend envelope)

node bendenv env::adsr {
    a = 1;
    d = @bendl;
    s = 0;
    r = 1;
    trigger = 0;
};

node bendcalc1 math::mul {
    in0 = @bend;
    in1 = bendenv->out;
};

node bendcalc2 math::add {
    in0 = bendcalc1->out;
    in1 = ionode->note;
};

node freq misc::midi2freq {
    note = bendcalc2->out;
};

# The bend goes to the oscillators and not to the filter: a cutoff that
# followed the vibrato would take the whole timbre round with it, which
# is a siren rather than a player.
node vib misc::vibrato {
    in = freq->out;
    rate = @vibrate;
    depth = @vibrato;
    delay = @vibdelay;
    rise = @vibdelay * 0.5;
};

# The fall at the end of a stab: the player's lip letting go, so the
# pitch slides down as the note fades. `Fall' is in cents over the whole
# release, and its gate is a separate envelope rather than the amp's --
# the amp's peak and sustain are scaled by velocity, so a note held at
# half an envelope would sit half a fall flat for as long as it lasted.
# This one is 1 while the key is down and 0 when the release is over, so
# the note is in tune while it is played and falls only as it goes.
#
# At `Fall' of 0 the multiplier is exp2(0), which is 1 to the bit, and
# this file is what it was.
node fallgate env::adsr {
    a = 0;
    d = 0;
    s = th_max;
    r = @r;
    trigger = ionode->trigger;
};

node fall math::mul {
    in0 = vib->out;
    in1 = exp2(0 - @fall * (1 - fallgate->out) / 1200);
};

node buzzenv env::adsr {
    a = 1;
    d = @buzz;
    s = 0;
    r = 1;
    p = 1;
    trigger = 0;
};

node buzzlfo osc::simple {
    freq = @buzzf;
    waveform = 3;
};

node buzzmap env::map {
    in = buzzlfo->out;
    inmin = th_min;
    inmax = th_max;
    outmin = 0;
    outmax = 1;
};

node buzzfade mixer::fade {
    in0 = 1;
    in1 = buzzmap->out;
    fade = buzzenv->out;
};

node amp vca {
    input = buzzmix->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
};

node buzzmix math::mul {
    in0 = tone->out;
    in1 = buzzfade->out;
};

node pair oscFade {
    pitch = fall->out;
    first = osc->out;
    second = osc2->out;
};

node tone trackLow {
    input = pair->out;
    pitch = freq->out;
    env = amp->env;
    cutoffRatio = @cutoff;
};

node osc osc::simple {
    freq = fall->out;
    waveform = 1;
    pw = @pw1;
};

node osc2 osc::simple {
    freq = pair->pitch2;
    waveform = 1;
    pw = @pw2;
};

io ionode;
