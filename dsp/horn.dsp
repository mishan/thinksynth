# Horn -- osc::lip on a French horn's bore.
#
# Nothing here draws a wave: the tone is what buzzing lips and a bore
# make of the breath, so this graph only blows. `pedal' 43.7 is the
# open French horn's lowest resonance, and each note is played as the partial
# of it that a player would take.
#
# THE BREATH and THE VIBRATO are the breath library's
# (dsp/templates/breath.dspt): an envelope over `Breath', a tongued
# start, and a late vibrato that moves the breath with the pitch.
#
# THE LIP. `Lip' bends the lips around the note; at its ends it slurs to
# the partial above or below.
#
# THE MUTE. `Mute' blends in a band-pass at 700 Hz after the bell, a
# mute's narrow, nasal voice.

name "Horn";
author "Misha Nasledov";
description "A blown French horn: waveguide lips on a long bore, round and dark, with a lip bend and a mute.";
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
    @attack = 5 ms;
    @release = 120 ms;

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
};

node freq misc::midi2freq {
    note = ionode->note;
};

node wind breath {
    pitch = freq->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
};

node lips osc::lip {
    freq = wind->freq;
    pressure = wind->pressure;
    lip = @lip;
    pedal = 43.7;
    noise = @noise;
};

node muted filt::svf {
    in = lips->out;
    cutoff = 700;
    res = 0.7;
};

node tail tail { trigger = ionode->trigger; };

node mix math::mul {
    in0 = lips->out * (1 - @mute) + muted->out_band * @mute * 2;
    in1 = @level * 7 * (0.4 + 0.6 * ionode->velocity) * tail->out;
};

io ionode;
