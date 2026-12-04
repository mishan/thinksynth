# Spring's left tank, including its four dispersion stages.
# The right output follows an audio-rate allpass frequency.
node io1 { channels = 2; in0 = 0; in1 = 0; out0 = tank->out; out1 = swept->out; };
node tank delay::echo {
    in = io1->in0 + ap3->out * 0.8;
    size = 100 ms; delay = 33 ms; feedback = 0; dry = 0;
};
node ap0 filt::allpass { in = tank->out; freq = 350; };
node ap1 filt::allpass { in = ap0->out; freq = 350; };
node ap2 filt::allpass { in = ap1->out; freq = 350; };
node ap3 filt::allpass { in = ap2->out; freq = 350; };
node swept filt::allpass { in = io1->in1; freq = 1200 + io1->in0 * 300; };
io io1;
