# Contrabass Section -- four players of contrabass.dsp on one part.
#
# Not one string through a chorus: four bowed strings, each on an
# instrument of its own (dsp/templates/bowed.dspt), each a few cents from
# the others by `Detune' and wandering by `Drift', with its own vibrato,
# its own bow a little lighter or heavier and its own place on the
# string, each coming in up to `Stagger' after the key -- bows do not
# touch the string at once -- and seated across the stage by `Width',
# around the note's aux0.
#
# THE BOW is contrabass.dsp's: its speed from the expression pedal, else the
# mod wheel, else the key's velocity, its force from channel pressure,
# else Force, for every player at once.
#
# LEGATO. One part, as a section plays it: an overlapping note is a slur
# on every player's bow, a gap a new stroke. Divisi is another channel.

name "Contrabass Section";
author "Misha Nasledov";
description "Four bowed double basses on one part, each its own instrument, a few cents apart, drifting, entering a little apart and seated across the stereo field.";
category "Strings and pads";

use "bowed";

    @Pressure = -1;
    @Expression = -1;
    @ModWheel = -1;
    @decay = 2 s;

node ionode {
    channels = 2;
    out0 = player->left;
    out1 = player->right;
    play = player->play;
    mono = 1;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node player section {
    pitch = freq->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    pressure = @Pressure;
    expression = @Expression;
    modwheel = @ModWheel;
    member = 3;
    gain = 6;
    pan = ionode->aux0;
};

io ionode;
