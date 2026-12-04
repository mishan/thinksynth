# One allpass at a fixed frequency, one whose frequency the left input
# moves at audio rate.
node io1 { channels = 2; in0 = 0; in1 = 0; out0 = fixed->out; out1 = swept->out; };
node fixed filt::allpass { in = io1->in0; freq = 350; };
node swept filt::allpass { in = io1->in1; freq = 1200 + io1->in0 * 300; };
io io1;
