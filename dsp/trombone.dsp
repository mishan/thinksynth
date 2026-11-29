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
# THE BREATH is an envelope over `Breath', pushed past it at the start
# as far as the node's full breath, the tongue letting the air go,
# softer for a softer note: more breath is louder and brighter, as brass
# is.
#
# THE LIP. `Lip' bends the lips around the note; at its ends it slurs to
# the partial above or below.
#
# THE MUTE. `Mute' blends in a band-pass at 900 Hz after the bell, a
# mute's narrow, nasal voice.
#
# THE VIBRATO comes late, and moves the breath with the pitch.

name "Trombone";
author "Misha Nasledov";
description "A blown trombone: waveguide lips and bore, its slide gliding between overlapping notes.";
category "Leads and stabs";

    @breath = 0.8;
    @breath.widget = 1;
    @breath.min = 0.3;
    @breath.max = 1;
    @breath.label = "Breath";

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
    @vibrato.widget = 1;
    @vibrato.min = 0;
    @vibrato.max = 60;
    @vibrato.label = "Vibrato (cents)";

    @vibrate = 5;
    @vibrate.widget = 1;
    @vibrate.min = 0.5;
    @vibrate.max = 10;
    @vibrate.label = "Vibrato Rate (Hz)";

    @slide = 80 ms;
    @slide.widget = 1;
    @slide.min = 0;
    @slide.max = 1000ms;
    @slide.label = "Slide";

    @attack = 5 ms;
    @attack.widget = 1;
    @attack.min = 5ms;
    @attack.max = 1000ms;
    @attack.label = "Attack";

    @release = 80 ms;
    @release.widget = 1;
    @release.min = 20ms;
    @release.max = 2000ms;
    @release.label = "Release";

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

node vib misc::vibrato {
    in = glide->out;
    rate = @vibrate;
    depth = @vibrato;
    delay = 400 ms;
    rise = 400 ms;
};

node env env::adsr {
    a = @attack;
    d = 120 ms;
    s = 1;
    r = @release;
    p = 1.4;
    trigger = ionode->trigger;
};

# The breath follows the vibrato's bend, 4% each way at 20 cents.
node lips osc::lip {
    freq = vib->out;
    pressure = @breath * (0.6 + 0.4 * ionode->velocity) * env->out *
               (1 + (vib->out / glide->out - 1) * 3.5);
    lip = @lip;
    pedal = 58.3;
    noise = @noise;
};

node muted filt::svf {
    in = lips->out;
    cutoff = 900;
    res = 0.7;
};

# The bore rings on after the breath stops, so the voice ends on this,
# which fades the sound out over three times the release.
node tail env::adsr {
    a = 0;
    d = 0;
    s = 1;
    r = @release * 3;
    p = 1;
    trigger = ionode->trigger;
};

node mix math::mul {
    in0 = lips->out * (1 - @mute) + muted->out_band * @mute * 2;
    in1 = @level * 6 * (0.4 + 0.6 * ionode->velocity) * tail->out;
};

io ionode;
