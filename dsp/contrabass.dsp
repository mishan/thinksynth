# Contrabass -- osc::bow through a double bass's body.
#
# Nothing here draws a wave: the tone is a waveguide string the bow
# sticks to and slips off once a period, its bridge's force through the
# wood and air of a violin (dsp/templates/bowed.dspt), so this graph only
# bows.
#
# THE BOW. Its speed is the dynamic: the expression pedal (CC 11) if one
# has moved, else the mod wheel (CC 1), else the key's velocity. Its force
# is channel pressure if the keyboard sends it, else Force, and follows
# the speed, so a soft note and a loud one both catch. Pan stays on the
# note's aux0. `Bow Position' is where it crosses the string: toward the
# bridge brighter and harder to hold, toward the fingerboard rounder. It
# sits between a tenth and a ninth of the string: at a simple fraction a
# string can settle into slipping twice a period.
#
# LEGATO. An overlapping note is a slur on the same bow: a finger stops
# the string at the new length, knocking the bow loose for a few periods,
# lands a little past the note and settles, and the vibrato starts again;
# `Slur' scales all of it. Or the string slides there over `Slide' when
# it is turned up. A gap is a new stroke.

name "Contrabass";
author "Misha Nasledov";
description "A bowed double bass: a waveguide string, bow and body, its speed from expression, mod wheel or velocity, its force from aftertouch.";
category "Strings and pads";

use "bowed";

    @Pressure = -1;
    @Expression = -1;
    @ModWheel = -1;
    @decay = 2 s;

    @slide = 0;
    @slide.widget = 1;
    @slide.min = 0;
    @slide.max = 1000ms;
    @slide.label = "Slide";

node ionode {
    channels = 2;
    out0 = pan->out0;
    out1 = pan->out1;
    play = player->play;
    mono = 1;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node glide misc::slew {
    in = freq->out;
    time = @slide;
};

node player bowed {
    pitch = glide->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    pressure = @Pressure;
    expression = @Expression;
    modwheel = @ModWheel;
    member = 3;
    gain = 6;
};

node pan mixer::pan {
    in = player->out;
    pan = ionode->aux0;
};

io ionode;
