# Three delayed reads of different ports of the same filter. The first
# frame distinguishes their declared seeds; the two channels expose
# different current outputs of that single entry node.
node io1 { channels = 2; in0 = 0; in1 = 0; out0 = sv->out_low; out1 = sv->out_band; };
node sv filt::svf {
    in = io1->in0 + sv->out_high * 0.5 + sv->out_band * 0.25 + sv->out_low * 0.125;
    cutoff = 1200; res = 0.2;
    out_low = 0.5; out_high = 0.375; out_band = -0.25;
};
io io1;
