# A fixture for gatherercheck: a graph whose voice is a library's.

use "graphlib";

node v quiet { };
node ionode { channels = 1; out0 = v->o; play = 1; };
io ionode;
