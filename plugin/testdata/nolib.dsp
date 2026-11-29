# A fixture for controlsgen: a graph naming a library there is none of,
# which is refused rather than built into a plugin that does not load.

name "No library (test)";
use "absent";
node ionode { channels = 1; out0 = 0; play = 1; };
io ionode;
