# dspcompile.laststate's: an allpass started from a state the patch
# writes, where its compiled struct starts at zero, so it is refused.

node io1 { channels = 1; in0 = 0; out0 = ap->out; };
node ap filt::allpass { in = io1->in0; freq = 350; last = 0.5; };
io io1;
