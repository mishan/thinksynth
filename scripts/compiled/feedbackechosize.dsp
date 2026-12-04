# dspcompile.feedbackechosize's: an echo on a loop whose ring a chanarg
# sizes, where a compiled loop's ring is sized once, at bind.
@length = 100;
node io1 { channels = 1; in0 = 0; out0 = tank->out; };
node tank delay::echo { in = io1->in0 + tank->out; size = @length; delay = 3; };
io io1;
