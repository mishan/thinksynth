# compiledcheck's: two noises, each read by its own path round one loop
# entered at a. The engine runs a loop's outside reads in the order of
# its members, c's before b's, where the compiled graph places b's
# first; each noise seeds itself from the synth's stream as it first
# runs, so the order is in the sound.
node io1 { channels = 2; in0 = 0; in1 = 0; out0 = a->out; out1 = a->out * 0.5; };
node a math::add { in0 = b->out; in1 = c->out; };
node b math::add { in0 = io1->in0 + nb->out * 0.1; in1 = a->out * 0.25; };
node c math::add { in0 = io1->in1 + nc->out * 0.1; in1 = a->out * 0.25; };
node nb osc::noise { color = 0; };
node nc osc::noise { color = 1; };
io io1;
