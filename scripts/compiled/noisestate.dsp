# dspcompile.noisestate's: an effect's noise whose state another node
# writes, which the engine runs before the noise each window, and the
# compiled effect would not, so it is refused.

node io1 { channels = 1; in0 = 0; out0 = io1->in0 + hiss->out; };
node zero math::mul { in0 = 0; in1 = 0; };
node hiss osc::noise { color = 1; last = zero->out; };
io io1;
