# dspcompile.multientry's: a loop that io reads at both of its nodes, so
# it has no one node to run it from.
node io1 { channels = 2; out0 = y->out; out1 = z->out; };
node y math::add { in0 = 1; in1 = z->out; };
node z math::mul { in0 = y->out; in1 = 0.5; };
io io1;
