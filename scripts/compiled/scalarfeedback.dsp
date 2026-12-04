# Two independent feedback components. Left accumulates the input from a
# nonzero seed. Right uses Cassette's peak hold with a fixed decay.
node io1 {
    channels = 2;
    in0 = 0;
    in1 = 0;
    out0 = acc->out;
    out1 = held->out;
};
node acc math::add { in0 = io1->in0; in1 = acc->out; out = 0.125; };
node held math::max { in0 = io1->in1; in1 = held->out * 0.9375; out = 0.625; };
io io1;
