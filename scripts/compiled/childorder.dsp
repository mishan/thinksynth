# compilecheck's: one three-node loop twice, entered at a, whose a reads
# b and c in opposite orders. The engine runs a loop's nodes in their
# child order, so the two delay different edges and sound different.
node io1 { channels = 2; in0 = 0; in1 = 0; out0 = a->out; out1 = a2->out; };
node a math::add { in0 = b->out; in1 = c->out; };
node b math::add { in0 = io1->in0; in1 = c->out * 0.5; };
node c math::add { in0 = b->out * 0.25; in1 = a->out * 0.25; };
node a2 math::add { in0 = c2->out; in1 = b2->out; };
node b2 math::add { in0 = io1->in0; in1 = c2->out * 0.5; };
node c2 math::add { in0 = b2->out * 0.25; in1 = a2->out * 0.25; };
io io1;
