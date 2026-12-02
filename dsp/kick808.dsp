# Kick 808 -- a sine that rings for a second and a half.
#
# The other dance-floor kick, and the opposite bargain from `kick909':
# where the 909 drops fast and hard and is over in a third of a second,
# this one barely moves and does not stop. What the 808 actually had was
# a bridged-T network kicked by a pulse -- a resonator rung once, so the
# pitch sits still and the amplitude decays for as long as the decay
# knob allows. A sine with a long envelope is that, exactly; there is no
# approximation here beyond the click.
#
# THE DECAY IS THE INSTRUMENT. At 200 ms it is a tight kick that sits
# under a bass line; at two seconds it is the 808 everybody means -- the
# note that swallows the bar and has to be arranged around, because a
# kick that rings that long *is* the bass part. There is no setting in
# between that is wrong.
#
# `Tune' is in hertz and the note number is ignored, the way `kick909'
# ignores it: a kick is a kick, and a channel that plays it wants the
# note number free for something else. Around 50 Hz is the record; the
# slider goes low enough to be a pressure wave and high enough to be a
# tom.
#
# The click is two milliseconds of noise, high-passed so it is a tick
# and not a thud -- the trigger pulse leaking through, which on the
# original was a fault and on every record since has been half the
# sound. `Drive' is much gentler than the 909's: this kick is a sine and
# is supposed to stay one, and the saturation is only there to round the
# very top of the attack.
#
# The drum is the drum808 library's tunedDrum (dsp/templates/drum808.dspt).

name "Kick 808";
author "Misha Nasledov";
description "A low sine with a long decay and a click: the 808 bass drum.";
category "Drums";

use "drum808";

    @tune = 52;
    @tune.widget = 1;
    @tune.min = 25;
    @tune.max = 200;
    @tune.label = "Tune (Hz)";

    # A fifth or so above the note for a few tens of milliseconds. The
    # 808's own sweep is small -- the network is rung, not swept -- and
    # this is what stops the attack sounding like a sine fading in.
    @drop = 0.5;
    @drop.max = 3;
    @sweep = 45 ms;
    @sweep.max = 400ms;
    @decay = 900 ms;
    @decay.min = 100ms;
    @click = 0.3;
    @drive = 1.3;

node ionode {
    channels = 2;
    out0 = drum->out;
    out1 = drum->out;
    play = drum->play;
};

# The click through a high-pass: what leaks past the network on a real
# one is the edge of the trigger and nothing below it.
node drum tunedDrum {
    pitch = @tune;
    velocity = ionode->velocity;
    attack = 0.5 ms;
    length = 2 ms;
    corner = 2500;
};

io ionode;
