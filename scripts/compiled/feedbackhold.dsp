# Cassette's peak hold with a fixed decay, one independent loop per channel.
node io1 {
    channels = 2;
    in0 = 0;
    in1 = 0;
    out0 = left->out;
    out1 = right->out;
};
node left math::max { in0 = io1->in0; in1 = left->out * 0.999; };
node right math::max { in0 = io1->in1; in1 = right->out * 0.999; };
io io1;
