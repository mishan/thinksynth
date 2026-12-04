# An audio-rate fade supplied by the left input, including extrapolation.
node io1 { channels = 2; in0 = 0; in1 = 0; out0 = a->out; out1 = b->out; };
node a mixer::fade { in0 = 0.25; in1 = 0.75; fade = io1->in0; };
node b mixer::fade { in0 = io1->in1; in1 = a->out; fade = io1->in0; };
io io1;
