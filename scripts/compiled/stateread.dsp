# dspcompile.stateread's: a node reading an allpass's state, which is the
# plugin's live buffer and not the compiled voice's, so it is refused.

node io1 { channels = 1; in0 = 0; out0 = m->out; };
node ap filt::allpass { in = io1->in0; freq = 350; };
node m math::add { in0 = ap->out; in1 = ap->last; };
io io1;
