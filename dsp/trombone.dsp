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
# THE PLAYER is the brass library's (dsp/templates/brass.dspt): the
# breath library's envelope over `Breath', tongued start and late
# vibrato, on the lips and bore, the mute and the tail.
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

use "brass";

    @breath = 0.8;
    @lip = 0;
    @mute = 0;
    @noise = 0.04;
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

node ionode {
    channels = 2;
    out0 = player->out;
    out1 = player->out;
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

node player brass {
    pitch = glide->out;
    trigger = ionode->trigger;
    velocity = ionode->velocity;
    pedal = 58.3;
    cutoff = 900;
    gain = 6;
};

io ionode;
