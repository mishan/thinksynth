# Seeded decay. Notes released through play return their voice to the pool.
node io1 {
    channels = 2;
    out0 = decay->out;
    out1 = decay->out;
    play = io1->trigger;
};
node decay math::mul { in0 = decay->out; in1 = 0.9995; out = 0.75; };
io io1;
