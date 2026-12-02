# Stab -- three saws and a fifth, hit and let go.
#
# The rave stab: a chord's worth of brightness for a quarter of a
# second. Three saws detuned in cents, a fourth an octave and a fifth
# up on the `Fifth' mix so one note already sounds like a chord, a
# filter with a little resonance that opens with the hit, and a decay
# with nothing after it. The composer plays it in chords through
# xform::harmonize; this is one voice of one.

name "Stab";
author "Misha Nasledov";
description "Three detuned saws and a fifth through a snapping filter: the rave stab.";
category "Leads and stabs";

use "subtractive";

    @detune = 9;
    @detune.widget = 1;
    @detune.min = 0;
    @detune.max = 40;
    @detune.label = "Detune (cents)";

    @fifth = 0.35;
    @fifth.widget = 1;
    @fifth.min = 0;
    @fifth.max = 1;
    @fifth.label = "Fifth";

    @cutoff = 500;
    @cutoff.widget = 1;
    @cutoff.min = 60;
    @cutoff.max = 8000;
    @cutoff.label = "Cutoff (Hz)";
    @depth = 3500;
    @depth.max = 12000;
    @res = 0.45;
    @fd = 160 ms;
    @d = 240 ms;
    @r = 90 ms;

node ionode {
    channels = 2;
    out0 = amp->out;
    out1 = amp->out;
    play = amp->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node s0 osc::simple { freq = freq->out;                              waveform = 1; };
node s1 osc::simple { freq = freq->out * exp2(@detune / 1200);       waveform = 1; };
node s2 osc::simple { freq = freq->out / exp2(@detune / 1200);       waveform = 1; };
node s3 osc::simple { freq = freq->out * 3;                          waveform = 1; };

# The envelope's reach is scaled by velocity: a stab played softly is a
# darker stab, not just a smaller one.
node tone snapLow {
    input = (s0->out + s1->out + s2->out) * 0.3 + s3->out * 0.3 * @fifth;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    cutoffHz = @cutoff;
};

node amp keyAmp {
    input = tone->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    s = 0;
};

io ionode;
