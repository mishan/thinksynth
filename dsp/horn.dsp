# Horn -- osc::lip on a French horn's bore.
#
# Nothing here draws a wave: the tone is what buzzing lips and a bore
# make of the breath, so this graph only blows. `pedal' 43.7 is the
# open French horn's lowest resonance, and each note is played as the partial
# of it that a player would take.
#
# THE PLAYER is the brass library's (dsp/templates/brass.dspt): the
# breath library's envelope over `Breath', tongued start and late
# vibrato, on the lips and bore, the mute and the tail.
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

use "brass";

    @breath = 0.8;
    @lip = 0;
    @mute = 0;
    @noise = 0.04;
    @vibrato = 0;
    @vibrate = 5;
    @attack = 5 ms;
    @release = 120 ms;
    @level = 1;

node ionode {
    channels = 2;
    out0 = player->out;
    out1 = player->out;
    play = player->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node player brass {
    pitch = freq->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    pedal = 43.7;
    cutoff = 700;
    gain = 7;
};

io ionode;
