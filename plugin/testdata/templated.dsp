# A fixture for the plugin build, not an instrument anyone plays: a graph
# whose voice, a knob and a sample come from a library beside it,
# templates/tdlib.dspt, which the plugin has to carry -- the library
# compiled in, its knob a parameter, its sample embedded -- and a
# template of its own, whose description is not the plugin's.

name "Templated (test)";
author "thinksynth";
category "Drums";

use "tdlib";

# A template of its own, unused, whose description is not the patch's.
template quiet {
    description "Not the patch's.";
    node m math::mul { in0 = 1; };
    port o = m->out;
};

description "A library's voice, knob and sample.";

    @mix = 0.5;
    @mix.widget = 1;
    @mix.min = 0;
    @mix.max = 1;
    @mix.label = "Mix";

node v hit { trigger = ionode->trigger; };

node ionode {
    channels = 2;
    out0 = v->out * @mix;
    out1 = v->out * @mix;
    play = v->play;
};

io ionode;
