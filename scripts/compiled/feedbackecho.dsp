# Spring's two fixed tanks and external feedback gains, with the
# dispersive allpasses and damping filters omitted.
node io1 { channels = 2; in0 = 0; in1 = 0; out0 = left->out; out1 = right->out; };
node left delay::echo {
    in = io1->in0 + left->out * 0.8;
    size = 100 ms; delay = 33 ms; feedback = 0; dry = 0;
};
node right delay::echo {
    in = io1->in1 + right->out * 0.75;
    size = 100 ms; delay = 41 ms; feedback = 0; dry = 0;
};
io io1;
