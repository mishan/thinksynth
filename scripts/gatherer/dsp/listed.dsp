# A fixture for gatherercheck: samples named in a list, an entry each
# element's.

node s[2] osc::sample { file = ["bd10.wav", "clap.wav"]; trigger = 1; freq = 440;
                        root = 440; };
node ionode { channels = 1; out0 = s[0]->out + s[1]->out; play = 1; };
io ionode;
