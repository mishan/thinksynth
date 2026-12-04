# compilecheck's: an svf on a loop, which the engine runs a frame at a
# time, its high output straight out, so the sign of a zero it passes
# through reaches the comparison.
node io1 { channels = 2; in0 = 0; in1 = 0; out0 = sv->out_high; out1 = sv->out_band; };
node sv filt::svf { in = io1->in0 * (1 + sv->out_band * 0.5); cutoff = 1200; res = 0.2; };
io io1;
