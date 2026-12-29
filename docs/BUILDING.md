Building thinksynth
===================

The desktop program
-------------------

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build
./build/src/thinksynth
```

On Debian or Ubuntu:

```sh
sudo apt install build-essential cmake ninja-build flex pkg-config \
    libgtkmm-4.0-dev libsigc++-3.0-dev libasound2-dev
```

Optional, and each one buys something specific:

```sh
sudo apt install libjack-jackd2-dev libpulse-dev \
    adwaita-icon-theme librsvg2-common xvfb
```

`libasound2-dev` and `libjack-jackd2-dev` are there for **RtAudio**, not for
thinksynth: no source in this tree includes an ALSA or a JACK header. RtAudio
and RtMidi are the single audio and MIDI API the whole program talks to, and
they are normally *built from source* as part of the build -- a system copy is
used only when pkg-config reports 6.0.0 or newer, which Ubuntu does not ship
(24.04 has no `librtaudio-dev` at all and 22.04 has 5.2, which is a different
API). So building RtAudio's Linux backends is part of building thinksynth, and
those headers are what it needs.

Which is also why the JACK and PulseAudio ones are optional: CMake probes for
them and compiles those backends in only if they are there. ALSA is always on.
The configure summary says what you ended up with, including whether RtAudio
came from the system or from source.

The main window's tiled panes are **mullion-gtk**
(<https://github.com/mishan/mullion-gtk>), fetched the same way: no
distribution packages it yet, so it is built from source at a pinned commit and
linked in statically unless pkg-config finds `mullion-gtk-0`. It needs GTK 4.10
and GLib 2.74 or newer, and building it from source needs CMake 3.21.

The rest are runtime or test-time. `adwaita-icon-theme` and `librsvg2-common`
give the icons their intended look, and `xvfb` is needed by `ctest` because one
gate builds real widgets.

macOS and Windows builds are described in [PORTING.md](PORTING.md), and the
installable packages in [PACKAGING.md](PACKAGING.md).

### Options

| | |
|---|---|
| `-DCMAKE_BUILD_TYPE=Debug` | unoptimized, with symbols |
| `-DTHINK_ENABLE_DEBUG=ON` | the tree's own debug logging |
| `-DTHINK_SANITIZE=address,undefined` | applied to libthink and the plugins too, not just the harnesses |
| `-DTHINK_SANITIZE=thread` | needs its own build tree; cannot be combined with the above |
| `-DTHINK_GUI=OFF` | libthink, the plugins, the composer host and the harnesses that need no display; asks for only flex, pkg-config and libsigc++, with no GTK, glib, cairo or audio backend |

Running an uninstalled build works: thinksynth tries `./plugins` first and then
the directories around its own binary, and `THINK_PLUGIN_PATH` overrides both.

### Tests

On Linux `ctest` runs every test under `scripts/headless.sh`, which gives it a
private Xvfb and a private PipeWire whose only sink is a null one, so a test run
opens no windows on the desktop and plays nothing aloud. `pipewire` and
`wireplumber` complete that; without them tests get no audio server at all.
`-DTHINK_TEST_HEADLESS=OFF` turns it off.

The browser tests in `wasm/web` are run by hand with `node`, and put
themselves under `scripts/headless.sh` the same way (`wasm/web/headless.mjs`);
`THINK_TEST_HEADLESS=0 node wasm/web/pagetest.mjs build-web` runs one on the
desktop instead, to watch or hear it.

The web page
------------

The same engine compiled to WebAssembly and playing in an AudioWorklet:
libthink, the DSP plugins, the composers and the scheduler in one wasm module,
with the transport stepped by the audio clock itself rather than by a timer.
So a page and a static file server are the whole of what it takes to hear it.
Master's build is published at <https://thinksynth.org/> once the wasm gates
pass on it.

Emscripten builds it, at a pinned version -- the comparison against the
native build is only as repeatable as the compiler on the wasm side:

```sh
git clone --depth 1 https://github.com/emscripten-core/emsdk.git ~/emsdk
~/emsdk/emsdk install 6.0.9 && ~/emsdk/emsdk activate 6.0.9
```

On Debian or Ubuntu this asks for rather less than the desktop build does --
no gtkmm, no cairo, no pkg-config:

```sh
sudo apt install git cmake ninja-build flex python3 curl xz-utils
```

Then build the site and serve it. Both pages' code editors, and the room
page's CRDT, come from npm and are bundled at build time, so `npm ci` comes
once before the configure:

```sh
source ~/emsdk/emsdk_env.sh
npm ci
emcmake cmake -S wasm/web -B build-web -G Ninja
cmake --build build-web -j
node wasm/web/serve.mjs            # http://localhost:8080/
```

It has to be served, and to localhost: a worklet module will not load from
a `file://` path, and a browser counts https and localhost as secure
contexts and nothing else. To play it from another machine, forward the
port -- `ssh -L 8080:localhost:8080 host` -- rather than serving on 0.0.0.0,
which its browser will not trust.

`node` comes with the emsdk, on `PATH` after `emsdk_env.sh`; Debian's
`nodejs` package does as well. Configuring fetches sigc++, so the first
run needs the network.

### Putting it somewhere else

The build directory is the whole site and `serve.mjs` serves it where it
stands. To host it anywhere else, package it first:

```sh
cmake --build build-web --target dist
```

which writes `build-web/dist/` -- the files a server needs and no others,
every file 644 and every directory 755 -- after removing whatever an earlier
`dist` left, so a stale file cannot ride along. Copy *that*. For a destination
of your own, `cmake --install build-web --prefix DIR` is the same rules with
the prefix as the site root, putting `index.html` at `DIR/index.html`.

Not a copy of the build directory: it carries the object files and CMake's
own state, and copying keeps each file's mode from the source tree, so a
`.dsp` that is 640 here is 640 on the server and a 403 in the browser --
which the page then loads as an HTML error page and fails to parse.

### Under Node

`wasm/` is the other Emscripten build, the same engine under Node:
`wasm/genwav.mjs` renders a `.gen` the way `scripts/genwav` does, and
`wasm/compare.mjs` holds the two builds against each other piece by piece.

### The browser build's checks

- `wasm/web/check.mjs` plays every shipped patch through the module.
- `wasm/web/piececheck.mjs` composes every seeded piece in it -- at 48 kHz
  and 44.1, in windows of 256 and of 128 -- and diffs each tape against the
  one `genwav.mjs` delivers under Node, where the plugins are dlopened rather
  than linked in and the transport is stepped by a fixed clock in windows of
  1024. All four have to agree, because what a piece composes is a function
  of the file and the seed and of nothing else. It then plays every shipped
  piece the way the page plays it, defaults and all, and fails a piece that
  is silent under the page's defaults.
- `wasm/web/browsertest.mjs` runs both of those through the worklet in
  Chromium and Firefox.
- `wasm/web/pagetest.mjs` drives the solo page's own keys and knobs in
  Chromium, `linkpagetest.mjs` its Share and the links it makes, and
  `picturetest.mjs` its video picture. `npm run pagetest` in `wasm/web` runs
  the three at once, through `suites.mjs`.
- `wasm/web/pwatest.mjs` installs the page, plays it offline and updates it.
- `wasm/web/bench.mjs` reports what one 128-frame quantum costs with a piece
  running and a chord held down.

For jam rooms:

- `wasm/web/protocoltest.mjs` runs two peers in one process at different
  windows and rates over a simulated network and holds their tapes against
  each other and against `genwav.mjs`'s under the same commands.
- `relay/relaytest.mjs` drives the relay from Node.
- `wasm/web/jamtest.mjs` puts a Chromium page and a Firefox page in one room
  on a relay and does the same comparison live.

Screenshots
-----------

The README's pictures are taken by `scripts/screenshots.py` (the desktop) and
`wasm/web/screenshots.mjs` (the browser), with
[shotbox](https://github.com/mishan/shotbox) in a sealed session: a first
run's window, GTK's and Chromium's own defaults, and nothing of the desktop
they run on.
