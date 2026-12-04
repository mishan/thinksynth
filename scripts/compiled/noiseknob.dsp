# dspcompile.noiseknob's: an effect's noise whose amp is a knob, which
# would have to be run before the compiled graph runs, so it is refused.

    @level = 0.1;

node io1 { channels = 1; in0 = 0; out0 = io1->in0 + hiss->out; };
node hiss osc::noise { amp = @level; };
io io1;
