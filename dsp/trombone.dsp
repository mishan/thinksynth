# Trombone -- osc::lip on a trombone's bore.
#
# Nothing here draws a wave: the tone is what buzzing lips and a bore
# make of the breath, so this graph only blows. `pedal' 58.3 is the
# open trombone's lowest resonance, and each note is played as the partial
# of it that a player would take.
#
# THE SLIDE. The io node is `mono': a note arriving while another is
# held slides to it over `Slide', as a trombone's slide does between
# positions, and a note after a rest is tongued afresh.
#
# THE BREATH and THE VIBRATO are the breath library's
# (dsp/templates/breath.dspt): an envelope over `Breath', a tongued
# start, and a late vibrato that moves the breath with the pitch.
#
# THE LIP. `Lip' bends the lips around the note; at its ends it slurs to
# the partial above or below.
#
# THE MUTE. `Mute' blends in a band-pass at 900 Hz after the bell, a
# mute's narrow, nasal voice.

name "Trombone";
author "Misha Nasledov";
description "A blown trombone: waveguide lips and bore, its slide gliding between overlapping notes.";
category "Leads and stabs";

use "breath";

    @breath = 0.8;

    @lip = 0;
    @lip.widget = 1;
    @lip.min = -1;
    @lip.max = 1;
    @lip.label = "Lip";

    @mute = 0;
    @mute.widget = 1;
    @mute.min = 0;
    @mute.max = 1;
    @mute.label = "Mute";

    @noise = 0.04;
    @noise.widget = 1;
    @noise.min = 0;
    @noise.max = 0.5;
    @noise.label = "Noise";

    @vibrato = 0;
    @vibrate = 5;

    @slide = 80 ms;
    @slide.widget = 1;
    @slide.min = 0;
    @slide.max = 1000ms;
    @slide.label = "Slide";

    @attack = 5 ms;
    @release = 80 ms;

    @level = 1;
    @level.widget = 1;
    @level.min = 0;
    @level.max = 2;
    @level.label = "Level";

node ionode {
    channels = 2;
    out0 = mix->out;
    out1 = mix->out;
    play = tail->play;
    mono = 1;
};

node freq misc::midi2freq {
    note = ionode->note;
};

# The slide: misc::slew lagging the note, its state the voice's.
node glide misc::slew {
    in = freq->out;
    time = @slide;
};

node wind breath {
    pitch = glide->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
};

node lips osc::lip {
    freq = wind->freq;
    pressure = wind->pressure;
    lip = @lip;
    pedal = 58.3;
    noise = @noise;
};

node muted filt::svf {
    in = lips->out;
    cutoff = 900;
    res = 0.7;
};

node tail tail { trigger = ionode->trigger; };

node mix math::mul {
    in0 = lips->out * (1 - @mute) + muted->out_band * @mute * 2;
    in1 = @level * 6 * (0.4 + 0.6 * ionode->velocity) * tail->out;
};

io ionode;
