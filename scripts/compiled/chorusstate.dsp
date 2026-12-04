# dspcompile.chorusstate's: a chorus whose line the patch fills, where
# its compiled line starts empty, so it is refused.

node io1 { channels = 1; in0 = 0; out0 = ch->out; };
node ch delay::chorus { in = io1->in0; rate = 1; depth = 2; delay = 20; buffer = 0.5; };
io io1;
