# compilecheck's: a one-shot env::ad's `cycle', which never rises, read
# into the sound, so the compiled voice has to name it too.
name "AdCycle";
category "Experiments";

node ionode {
    channels = 1;
    out0 = vca->out;
    play = env->play;
};

node freq misc::midi2freq {
    note = ionode->note;
};

node op osc::fmop {
    freq = freq->out;
    ratio = 1;
    index = 1;
};

node env env::ad {
    a = 5 ms;
    d = 200 ms;
};

node vca math::mul {
    in0 = op->out;
    in1 = env->out + env->cycle;
};

io ionode;
