# Viola section (sampled) -- recorded, from the `violas' sample pack.
#
# VSCO 2 Community Edition, Versilian Studios / Sam Gossner; CC0. The
# recordings are not in this repository: scripts/packs.py builds them
# from their source into a release of their own, and the page offers the
# pack for download when something in play needs it. Without it, this
# plays silence.
#
# The graph is the sampler library's (dsp/templates/sampler.dspt):
# one osc::sample, its `file' a set of zones -- each recording with the
# note it was made at -- so every note is played from the nearest
# recording. 2 velocity layers, chosen by how hard the note is played.
#
# The recordings are trimmed to a few seconds, and the last second
# loops with a 300 ms crossfade, so a held note holds.

name "Viola section (sampled)";
author "Misha Nasledov";
description "Viola section, recorded (VSCO 2 Community Edition, Versilian Studios / Sam Gossner).";
category "Strings and pads";

use "sampler";

    @a = 120 ms;
    @r = 450 ms;

node ionode {
    channels = 2;
    out0 = voice->out;
    out1 = voice->out;
    play = voice->play;
};

node voice sampler {
    note = ionode->note;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    file = "violas/violas_48_1.wav@48 violas/violas_50_1.wav@50 violas/violas_52_1.wav@52 violas/violas_55_1.wav@55 violas/violas_59_1.wav@59 violas/violas_62_1.wav@62 violas/violas_65_1.wav@65 violas/violas_69_1.wav@69 violas/violas_72_1.wav@72 violas/violas_76_1.wav@76 violas/violas_79_1.wav@79 violas/violas_83_1.wav@83 violas/violas_86_1.wav@86";
    file2 = "violas/violas_48_2.wav@48 violas/violas_50_2.wav@50 violas/violas_52_2.wav@52 violas/violas_55_2.wav@55 violas/violas_59_2.wav@59 violas/violas_62_2.wav@62 violas/violas_65_2.wav@65 violas/violas_69_2.wav@69 violas/violas_72_2.wav@72 violas/violas_76_2.wav@76 violas/violas_79_2.wav@79 violas/violas_83_2.wav@83 violas/violas_86_2.wav@86";
    split1 = 0.6;
    split2 = 1;
    gain = 0.7;
};

io ionode;
