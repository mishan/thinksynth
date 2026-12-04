# dspcompile --engine's refusal: an effect's fade glided from arithmetic
# on a knob, which only a knob fed directly is glided as.
@mix = 0.25;
node io1 { channels = 1; in0 = 0; out0 = mix->out; };
node mix mixer::fade { in0 = io1->in0; in1 = 0; fade = @mix * 2; };
io io1;
