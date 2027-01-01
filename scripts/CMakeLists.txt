# The headless harnesses.
#
# These need no audio backend and no plugins beyond the ones in the build
# tree, which is what makes them usable as CI gates on all three platforms.
# Nine are registered with add_test below; the rest take a corpus argument or
# their own build tree and are run by hand.
#
# editorcheck and composercheck are the exceptions to "no display": they build
# real widgets and skip themselves loudly without one, which is why CI runs the
# Linux suite under xvfb-run. On Linux every test here runs under
# scripts/headless.sh as well (THINK_TEST_HEADLESS), so on a desktop those
# widgets go to a private Xvfb rather than onto the screen.

# think_harness(<name> [EXTRA <source>...])
function(think_harness name)
  cmake_parse_arguments(H "NODEMODEL;THREADS;VISUALHOST;COMPOSERHOST;HID;NODECANVAS;COMPOSERCANVAS;ROLLCANVAS;PANEL;STAGEPANEL;PATCH;DSPCATALOG;GENCATALOG" ""
                        "EXTRA" ${ARGN})

  set(sources "${name}.cpp" ${H_EXTRA})

  if(H_NODEMODEL)
    list(APPEND sources $<TARGET_OBJECTS:think_nodemodel>)
  endif()

  if(H_VISUALHOST)
    list(APPEND sources $<TARGET_OBJECTS:think_visualhost>)
  endif()

  if(H_COMPOSERHOST)
    list(APPEND sources $<TARGET_OBJECTS:think_composerhost>)
  endif()

  # The HID controller library (hid/), on libthink alone.
  if(H_HID)
    list(APPEND sources $<TARGET_OBJECTS:think_hid>)
  endif()

  # What a parameter panel is (src/PanelModel.h) and the providers that build
  # one. No toolkit, which is the whole reason panelcheck can be a gate on
  # every platform rather than a thing editorcheck has to press a widget to
  # ask about.
  # The node canvas spells a strip's tooltip as the panels spell a value.
  if(H_PANEL OR H_NODECANVAS)
    list(APPEND sources $<TARGET_OBJECTS:think_panel>)
  endif()

  # What a .patch says (src/PatchFile.h). No synth and no filesystem, so
  # patchcheck can hold the format still on every platform without a corpus
  # directory to stand in.
  if(H_PATCH)
    list(APPEND sources $<TARGET_OBJECTS:think_patch>)
  endif()

  # What a .dsp says before anything loads it (src/DspCatalog.h). No graph
  # and no plugins, which is what lets dspcatalog check a chooser's list on
  # every platform -- and, where a corpus is at hand, against the parser.
  if(H_DSPCATALOG)
    list(APPEND sources $<TARGET_OBJECTS:think_dspcatalog>)
  endif()

  # And what a .gen says (src/GenCatalog.h), read through thcGenEdit, so a
  # harness that wants the piece list asks for this and the composer host.
  if(H_GENCATALOG)
    list(APPEND sources $<TARGET_OBJECTS:think_gencatalog>)
  endif()

  # And the fourth provider. Wanted with COMPOSERHOST, always: a stage's
  # parameters are the .gen's own text crossed with what the plugin
  # registered, and it reads both through that library.
  if(H_STAGEPANEL)
    list(APPEND sources $<TARGET_OBJECTS:think_stagepanel>)
  endif()

  # A canvas's content (src/CanvasContent.h): the base and the one canvas
  # asked for. The widget shell around it is gtkmm and comes in through
  # EXTRA, since a harness that wants a widget links GTKMM itself.
  if(H_NODECANVAS OR H_COMPOSERCANVAS OR H_ROLLCANVAS)
    list(APPEND sources $<TARGET_OBJECTS:think_canvas>)
  endif()

  if(H_NODECANVAS)
    list(APPEND sources $<TARGET_OBJECTS:think_nodecanvas>)
  endif()

  if(H_COMPOSERCANVAS)
    list(APPEND sources $<TARGET_OBJECTS:think_composercanvas>)
  endif()

  if(H_ROLLCANVAS)
    list(APPEND sources $<TARGET_OBJECTS:think_rollcanvas>)
  endif()

  add_executable(${name} ${sources})

  target_include_directories(${name} PRIVATE
      "${PROJECT_SOURCE_DIR}"
      "${PROJECT_SOURCE_DIR}/src")

  target_link_libraries(${name} PRIVATE think)

  if(H_VISUALHOST)
    target_include_directories(${name} PRIVATE "${PROJECT_SOURCE_DIR}/libthink")
    target_link_libraries(${name} PRIVATE PkgConfig::CAIRO)
  endif()

  if(H_COMPOSERHOST)
    target_include_directories(${name} PRIVATE "${PROJECT_SOURCE_DIR}/libthink")
  endif()

  if(H_HID)
    target_include_directories(${name} PRIVATE "${PROJECT_SOURCE_DIR}/hid")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      target_link_libraries(${name} PRIVATE ZLIB::ZLIB)
    endif()
  endif()

  if(H_NODECANVAS OR H_COMPOSERCANVAS OR H_ROLLCANVAS)
    target_link_libraries(${name} PRIVATE PkgConfig::CAIROMM)
  endif()

  # $<TARGET_OBJECTS:> carries no link requirements, and the node model, the
  # composer host and the HID library's reader start threads.
  if(H_THREADS OR H_NODEMODEL OR H_COMPOSERHOST OR H_HID)
    find_package(Threads REQUIRED)
    target_link_libraries(${name} PRIVATE Threads::Threads)
  endif()

  set_target_properties(${name} PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/scripts")

  # The harnesses live in their own directory and link libthink, so on Windows
  # each one needs its own copy of the DLL beside it for the same reason the
  # application does.
  think_copy_runtime_dlls(${name})
endfunction()

# gthPatchfile.cpp lives in the binary rather than in libthink, so dspcheck
# pulls it in directly to cover the .patch path. It needs sigc++ but not
# gtkmm. Every harness that names it also asks for PATCH: what a .patch says
# is src/PatchFile.cpp's now, and the shell is what is left over.
# Data-file lookup: the answers have to stay true after the working directory
# moves. See the header of pathcheck.cpp for the bug that was not caught.
think_harness(pathcheck)

# MIDI output through recording ports: routing, timing, retriggers,
# controllers and flushes, with no device or MIDI system needed. RtMidi is
# the application's, so this comes with THINK_GUI.
if(THINK_GUI)
  think_harness(midioutcheck COMPOSERHOST
                EXTRA "${PROJECT_SOURCE_DIR}/src/gthMidiOut.cpp")
  target_link_libraries(midioutcheck PRIVATE ${THINK_RTMIDI_LIB})

  # gthMidiOut's timeBeginPeriod, in every harness that compiles it.
  if(WIN32)
    target_link_libraries(midioutcheck PRIVATE winmm)
  endif()
endif()

# Which libthink headers stand on their own. The test is the compile; see the
# header of includecheck.cpp for why the list is short and why it grows.
think_harness(includecheck)

# The first-run configuration. Needs gthPrefs and gthPatchfile, which live in
# the binary rather than in libthink, and glibmm for the config directory --
# but not gtkmm: none of this draws anything.
if(THINK_GUI)
  think_harness(configcheck PATCH COMPOSERHOST
                EXTRA "${PROJECT_SOURCE_DIR}/src/gthPatchfile.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gthPrefs.cpp")
  target_link_libraries(configcheck PRIVATE PkgConfig::GLIBMM PkgConfig::SIGC)
endif()

# The light/dark decision. Only the Linux half of the platform readers can be
# run here at all, so what gets pinned is the part that is the same on all
# three -- and that part lives in its own file precisely so this harness needs
# neither gtkmm nor, on macOS, CoreFoundation. Compiling all of gthTheme.cpp
# to reach it is what broke the macOS build.
think_harness(themecheck EXTRA "${PROJECT_SOURCE_DIR}/src/gthThemePolicy.cpp")

think_harness(dspcheck PATCH EXTRA "${PROJECT_SOURCE_DIR}/src/gthPatchfile.cpp")

think_harness(dsplevel)
think_harness(motioncheck)
think_harness(videofilecheck)
think_harness(envcheck)
think_harness(templatecheck NODEMODEL PANEL DSPCATALOG)
think_harness(dspexpand)
think_harness(signalcheck)
think_harness(namecheck)
think_harness(widthcheck)
think_harness(scancheck)
think_harness(videosynthcheck)

if(TARGET think_camera)
  think_harness(cameracheck)
  target_link_libraries(cameracheck PRIVATE think_camera)
  think_harness(camaxes)
  target_link_libraries(camaxes PRIVATE think_camera)
endif()
think_harness(dspab)

# Numbers read and written the same under a comma-decimal LC_NUMERIC.
think_harness(localecheck THREADS)

# think_embedded inside a module, and whether dlclose really unloads it.
# RTLD_NOLOAD and the rules for what pins a module are glibc's. The module
# exports its one function and nothing else, as a plugin's version script
# would have it; a C++ module that exports its std::string instantiations
# is pinned by libstdc++ binding to them, whatever libthink does.
if(THINK_EMBEDDED AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(_exports "${CMAKE_CURRENT_BINARY_DIR}/unloadcheck-module.map")
  file(WRITE "${_exports}" "{ global: unloadcheck_probe; local: *; };\n")

  add_library(unloadcheck-module MODULE unloadcheck-module.cpp)
  target_include_directories(unloadcheck-module PRIVATE "${PROJECT_SOURCE_DIR}")
  target_link_libraries(unloadcheck-module PRIVATE think_embedded)
  target_link_options(unloadcheck-module PRIVATE
                      "-Wl,--version-script=${_exports}")
  set_target_properties(unloadcheck-module PROPERTIES
      PREFIX ""
      LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/scripts")

  add_executable(unloadcheck unloadcheck.cpp)
  target_link_libraries(unloadcheck PRIVATE ${CMAKE_DL_LIBS})
  set_target_properties(unloadcheck PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/scripts")
  add_dependencies(unloadcheck unloadcheck-module)

  add_test(NAME unloadcheck
           COMMAND unloadcheck $<TARGET_FILE:unloadcheck-module>)
endif()

# The same harness twice: dlopened plugins, and think_embedded's compiled-in
# ones. See the dsphash.embedded gate below.
think_harness(dsphash)

if(THINK_EMBEDDED)
  add_executable(dsphash-embedded dsphash.cpp)
  target_include_directories(dsphash-embedded PRIVATE "${PROJECT_SOURCE_DIR}")
  target_link_libraries(dsphash-embedded PRIVATE think_embedded)
  set_target_properties(dsphash-embedded PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/scripts")
endif()
think_harness(dspbench)

# Arithmetic over signals: that a constant expression still folds, that one
# with a signal in it renders as the nodes it stands for, and that the six
# function nodes compute what they say. Its own harness because none of those
# cases is in the corpus and the first two are equivalences rather than
# loads -- dspcheck can say a file parsed and not that two files agree.
think_harness(exprcheck NODEMODEL)
think_harness(historycheck NODEMODEL)

# A .dsp compiled to a voice of kernels, run a sample at a time.
think_harness(dspcompile HID EXTRA "${PROJECT_SOURCE_DIR}/game/thgMarbles.cpp"
              "${PROJECT_SOURCE_DIR}/game/thgLife.cpp")
target_include_directories(dspcompile PRIVATE "${PROJECT_SOURCE_DIR}/game")

# Compiled voices against the engine's, to the bit: each patch compiled at
# build time by dspcompile, whose plugins it loads to read the graph, and
# the source tree's template libraries the patch's `use' lines name.
set(THINK_COMPILED "${CMAKE_CURRENT_BINARY_DIR}/compiled")
file(GLOB THINK_COMPILE_LIBRARIES CONFIGURE_DEPENDS
     "${PROJECT_SOURCE_DIR}/dsp/templates/*.dspt")
set(THINK_COMPILE ${CMAKE_COMMAND} -E env
    "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp" $<TARGET_FILE:dspcompile>)
foreach(voice "Dxbell;${PROJECT_SOURCE_DIR}/dsp/dxbell.dsp;-c;box,marbles,life"
              "Amp;${PROJECT_SOURCE_DIR}/dsp/fx/amp.dsp"
              "Filter;${PROJECT_SOURCE_DIR}/dsp/fx/filter.dsp"
              "SignalFade;${CMAKE_CURRENT_SOURCE_DIR}/compiled/signalfade.dsp"
              "Allpass;${CMAKE_CURRENT_SOURCE_DIR}/compiled/allpass.dsp"
              "SvfZero;${CMAKE_CURRENT_SOURCE_DIR}/compiled/svfzero.dsp"
              "SvfZeroLoop;${CMAKE_CURRENT_SOURCE_DIR}/compiled/svfzeroloop.dsp"
              "ChildOrder;${CMAKE_CURRENT_SOURCE_DIR}/compiled/childorder.dsp"
              "ScalarFeedback;${CMAKE_CURRENT_SOURCE_DIR}/compiled/scalarfeedback.dsp"
              "FeedbackEcho;${CMAKE_CURRENT_SOURCE_DIR}/compiled/feedbackecho.dsp"
              "FeedbackDispersion;${CMAKE_CURRENT_SOURCE_DIR}/compiled/feedbackdispersion.dsp"
              "FeedbackPorts;${CMAKE_CURRENT_SOURCE_DIR}/compiled/feedbackports.dsp"
              "Spring;${PROJECT_SOURCE_DIR}/dsp/fx/spring.dsp"
              "Cassette;${PROJECT_SOURCE_DIR}/dsp/fx/cassette.dsp"
              "Gate;${CMAKE_CURRENT_SOURCE_DIR}/compiled/gate.dsp"
              "Twice;${CMAKE_CURRENT_SOURCE_DIR}/compiled/twice.dsp"
              "Names;${CMAKE_CURRENT_SOURCE_DIR}/compiled/names.dsp"
              "Noise;${CMAKE_CURRENT_SOURCE_DIR}/compiled/noise.dsp"
              "Pd;${CMAKE_CURRENT_SOURCE_DIR}/compiled/pd.dsp"
              "AdCycle;${CMAKE_CURRENT_SOURCE_DIR}/compiled/adcycle.dsp"
              "Grab;${PROJECT_SOURCE_DIR}/dsp/grab.dsp"
              "Index;${PROJECT_SOURCE_DIR}/dsp/index.dsp"
              "Aurora;${PROJECT_SOURCE_DIR}/video/aurora.dsp;-r;1152000"
              "Constellation;${PROJECT_SOURCE_DIR}/video/constellation.dsp;-r;1152000"
              "Moire;${PROJECT_SOURCE_DIR}/video/moire.dsp;-r;1152000"
              "Pond;${PROJECT_SOURCE_DIR}/video/pond.dsp;-r;1152000"
              "Rings;${PROJECT_SOURCE_DIR}/video/rings.dsp;-r;1152000"
              "Wells;${PROJECT_SOURCE_DIR}/video/wells.dsp;-r;1152000"
              "Feedback;${PROJECT_SOURCE_DIR}/video/fx/feedback.dsp;-r;1152000"
              "Palette;${PROJECT_SOURCE_DIR}/video/fx/palette.dsp;-r;1152000"
              "Soften;${PROJECT_SOURCE_DIR}/video/fx/soften.dsp;-r;1152000"
              "Fxdelays;${CMAKE_CURRENT_SOURCE_DIR}/compiled/fxdelays.dsp;-r;1152000")
  list(GET voice 0 vname)
  list(GET voice 1 vfile)
  set(vflags "")
  list(LENGTH voice vlen)
  if(vlen GREATER 2)
    list(SUBLIST voice 2 -1 vflags)
  endif()
  add_custom_command(
      OUTPUT "${THINK_COMPILED}/thv${vname}.h"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${THINK_COMPILED}"
      COMMAND ${THINK_COMPILE} -p "${PROJECT_BINARY_DIR}/plugins/" -r 32000 ${vflags}
              "${vfile}" ${vname} > "${THINK_COMPILED}/thv${vname}.h"
      DEPENDS dspcompile plugins "${vfile}" ${THINK_COMPILE_LIBRARIES}
      VERBATIM)
  list(APPEND THINK_COMPILED_VOICES "${THINK_COMPILED}/thv${vname}.h")
endforeach()
# The shipped video patches and effects, and the instruments that compile,
# compiled for the engine to run in their trees' place (libthink/thCompiled.h):
# think_compiled, whose thCompiledInstall() a program calls to have them.
# Under -ffast-math the plugins' bits are the compiler's to choose, so there
# are none.
set(THINK_ENGINE "${CMAKE_CURRENT_BINARY_DIR}/engine")
set(THINK_ENGINE_HEADERS "")
set(THINK_ENGINE_INCLUDES "")
set(THINK_ENGINE_ADDS "")
if(NOT THINK_FAST_MATH)
  foreach(unit "Aurora;video/aurora.dsp" "Constellation;video/constellation.dsp"
               "Moire;video/moire.dsp" "Pond;video/pond.dsp" "Rings;video/rings.dsp"
               "Wells;video/wells.dsp" "Feedback;video/fx/feedback.dsp"
               "Palette;video/fx/palette.dsp" "Soften;video/fx/soften.dsp"
               "Spring;dsp/fx/spring.dsp" "Cassette;dsp/fx/cassette.dsp"
               "Dxbell;dsp/dxbell.dsp" "Glass;dsp/glass.dsp" "Rhodes;dsp/rhodes.dsp")
    list(GET unit 0 uname)
    list(GET unit 1 ufile)
    add_custom_command(
        OUTPUT "${THINK_ENGINE}/thv${uname}.h"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${THINK_ENGINE}"
        COMMAND ${THINK_COMPILE} --engine -p "${PROJECT_BINARY_DIR}/plugins/" -r 1152000
                "${PROJECT_SOURCE_DIR}/${ufile}" ${uname} > "${THINK_ENGINE}/thv${uname}.h"
        DEPENDS dspcompile plugins "${PROJECT_SOURCE_DIR}/${ufile}"
                ${THINK_COMPILE_LIBRARIES}
        VERBATIM)
    list(APPEND THINK_ENGINE_HEADERS "${THINK_ENGINE}/thv${uname}.h")
    string(APPEND THINK_ENGINE_INCLUDES "#include \"thv${uname}.h\"\n")
    string(APPEND THINK_ENGINE_ADDS
           "    thCompiledAdd(thv${uname}Engine::fingerprint(), thv${uname}Engine::make);\n")
  endforeach()
endif()
file(CONFIGURE OUTPUT "${THINK_ENGINE}/thCompiledInstall.cpp" CONTENT
     "/* The build's compiled graphs, each added by its fingerprint. */\n\n\
${THINK_ENGINE_INCLUDES}\n#include \"thCompiled.h\"\n\n\
void thCompiledInstall (void)\n{\n${THINK_ENGINE_ADDS}}\n")
add_library(think_compiled STATIC "${THINK_ENGINE}/thCompiledInstall.cpp"
            ${THINK_ENGINE_HEADERS})
target_include_directories(think_compiled PRIVATE "${THINK_ENGINE}"
                           "${PROJECT_SOURCE_DIR}/plugins")
target_link_libraries(think_compiled PRIVATE think)

# Graphs no program ships, each compiled/<name>.dsp lowercased, compiled
# for the engine: think_checkunits, whose thCheckInstall() adds them, for
# compiledcheck to hold against their nodes and fxbench --installed to time.
set(THINK_CHECK_UNITS Expression FeedbackHold FeedbackVoice FeedbackEcho SignalFade
                      FeedbackDispersion FeedbackPorts FeedbackNoise)
set(THINK_CHECK_HEADERS "")
set(THINK_CHECK_INCLUDES "")
set(THINK_CHECK_ADDS "")
foreach(uname ${THINK_CHECK_UNITS})
  string(TOLOWER "${uname}" ufile)
  add_custom_command(
      OUTPUT "${THINK_ENGINE}/thv${uname}.h"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${THINK_ENGINE}"
      COMMAND dspcompile --engine -p "${PROJECT_BINARY_DIR}/plugins/" -r 1152000
              "${CMAKE_CURRENT_SOURCE_DIR}/compiled/${ufile}.dsp" ${uname}
              > "${THINK_ENGINE}/thv${uname}.h"
      DEPENDS dspcompile plugins "${CMAKE_CURRENT_SOURCE_DIR}/compiled/${ufile}.dsp"
      VERBATIM)
  list(APPEND THINK_CHECK_HEADERS "${THINK_ENGINE}/thv${uname}.h")
  string(APPEND THINK_CHECK_INCLUDES "#include \"thv${uname}.h\"\n")
  string(APPEND THINK_CHECK_ADDS
         "    thCompiledAdd(thv${uname}Engine::fingerprint(), thv${uname}Engine::make);\n")
endforeach()
file(CONFIGURE OUTPUT "${THINK_ENGINE}/thCheckInstall.cpp" CONTENT
     "/* The check fixtures' compiled graphs, each added by its fingerprint. */\n\n\
${THINK_CHECK_INCLUDES}\n#include \"thCompiled.h\"\n\n\
void thCheckInstall (void)\n{\n${THINK_CHECK_ADDS}}\n")
add_library(think_checkunits STATIC "${THINK_ENGINE}/thCheckInstall.cpp"
            ${THINK_CHECK_HEADERS})
target_include_directories(think_checkunits PRIVATE "${THINK_ENGINE}"
                           "${PROJECT_SOURCE_DIR}/plugins")
target_link_libraries(think_checkunits PRIVATE think)

think_harness(fxbench)
target_link_libraries(fxbench PRIVATE think_compiled think_checkunits)

# The engine running compiled graphs: which graphs get one, and that a
# video synth draws the same frames with them as without.
# And random graphs (dsprandom.cpp), each compiled: the mixes of what a
# value depends on that no shipped patch has. More seeds find more.
set(THINK_RANDOM_GRAPHS 48 CACHE STRING
    "How many random graphs compiledcheck holds compiled against their nodes")
set(THINK_RANDOM "${CMAKE_CURRENT_BINARY_DIR}/random")
add_executable(dsprandom dsprandom.cpp)
set(THINK_RANDOM_HEADERS "")
set(THINK_RANDOM_INCLUDES "")
set(THINK_RANDOM_ADDS "")
if(THINK_RANDOM_GRAPHS GREATER 0)
  foreach(seed RANGE 1 ${THINK_RANDOM_GRAPHS})
    add_custom_command(
        OUTPUT "${THINK_RANDOM}/random${seed}.dsp" "${THINK_RANDOM}/thvRandom${seed}.h"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${THINK_RANDOM}"
        COMMAND dsprandom ${seed} > "${THINK_RANDOM}/random${seed}.dsp"
        COMMAND dspcompile --engine -p "${PROJECT_BINARY_DIR}/plugins/" -r 1152000
                "${THINK_RANDOM}/random${seed}.dsp" Random${seed}
                > "${THINK_RANDOM}/thvRandom${seed}.h"
        DEPENDS dsprandom dspcompile plugins
        VERBATIM)
    list(APPEND THINK_RANDOM_HEADERS "${THINK_RANDOM}/thvRandom${seed}.h")
    string(APPEND THINK_RANDOM_INCLUDES "#include \"thvRandom${seed}.h\"\n")
    string(APPEND THINK_RANDOM_ADDS
           "    thCompiledAdd(thvRandom${seed}Engine::fingerprint(), thvRandom${seed}Engine::make);\n")
  endforeach()
endif()
file(CONFIGURE OUTPUT "${THINK_RANDOM}/thRandomInstall.cpp" CONTENT
     "/* The random graphs, each added by its fingerprint. */\n\n\
${THINK_RANDOM_INCLUDES}\n#include \"thCompiled.h\"\n\n\
extern const int thRandomGraphs = ${THINK_RANDOM_GRAPHS};\n\n\
void thRandomInstall (void)\n{\n${THINK_RANDOM_ADDS}}\n")
think_harness(compiledcheck EXTRA "${THINK_RANDOM}/thRandomInstall.cpp"
              ${THINK_RANDOM_HEADERS})
target_include_directories(compiledcheck PRIVATE "${THINK_ENGINE}" "${THINK_RANDOM}"
                           "${PROJECT_SOURCE_DIR}/plugins")
target_link_libraries(compiledcheck PRIVATE think_compiled think_checkunits)

# A time in beats is refused, by name: it follows the tempo, which a
# compiled voice is not given.
add_test(NAME dspcompile.beats
         COMMAND dspcompile -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/beats.dsp" Beats)
set_tests_properties(dspcompile.beats PROPERTIES
                     PASS_REGULAR_EXPRESSION "env.d is in beats")
# A looping env::ad, which thkAd's tick does not do.
add_test(NAME dspcompile.adloop
         COMMAND dspcompile -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/adloop.dsp" AdLoop)
set_tests_properties(dspcompile.adloop PROPERTIES
                     PASS_REGULAR_EXPRESSION "env is a looping env::ad, which isn't compiled yet")
# And an effect's input past its channels, which the engine never writes.
add_test(NAME dspcompile.inpast
         COMMAND dspcompile -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/inpast.dsp" Inpast)
set_tests_properties(dspcompile.inpast PROPERTIES
                     PASS_REGULAR_EXPRESSION "m.in0 reads in1, past the effect's 1 channel")
# A loop the compiler can't carry: an echo whose ring follows a chanarg,
# and one entered at two nodes.
add_test(NAME dspcompile.feedbackechosize
         COMMAND dspcompile --engine -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/feedbackechosize.dsp" Echo)
set_tests_properties(dspcompile.feedbackechosize PROPERTIES
                     PASS_REGULAR_EXPRESSION "tank.size: feedback echo needs a fixed ring size")
add_test(NAME dspcompile.multientry
         COMMAND dspcompile -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/multientry.dsp" Effect)
set_tests_properties(dspcompile.multientry PROPERTIES
                     PASS_REGULAR_EXPRESSION "feedback has multiple entries")
# A kernel's state, read by another node or started where the patch says.
add_test(NAME dspcompile.stateread
         COMMAND dspcompile -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/stateread.dsp" StateRead)
set_tests_properties(dspcompile.stateread PROPERTIES
                     PASS_REGULAR_EXPRESSION "m.in1 reads ap.last, its state")
add_test(NAME dspcompile.laststate
         COMMAND dspcompile -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/laststate.dsp" LastState)
set_tests_properties(dspcompile.laststate PROPERTIES
                     PASS_REGULAR_EXPRESSION "ap.last is a starting state")
add_test(NAME dspcompile.chorusstate
         COMMAND dspcompile -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/chorusstate.dsp" ChorusState)
set_tests_properties(dspcompile.chorusstate PROPERTIES
                     PASS_REGULAR_EXPRESSION "ch.buffer is a starting state")
add_test(NAME dspcompile.noisestate
         COMMAND dspcompile --engine -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/noisestate.dsp" NoiseState)
set_tests_properties(dspcompile.noisestate PROPERTIES
                     PASS_REGULAR_EXPRESSION "hiss.last is a starting state")
# What the engine does that a graph compiled for it can't: a knob's glide,
# and the synth's noise but in an audio effect.
add_test(NAME dspcompile.glide
         COMMAND dspcompile --engine -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/glide.dsp" Glide)
set_tests_properties(dspcompile.glide PROPERTIES
                     PASS_REGULAR_EXPRESSION "vca.in1 glides when its knob moves")
add_test(NAME dspcompile.derivedglide
         COMMAND dspcompile --engine -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/derivedfade.dsp" DerivedFade)
set_tests_properties(dspcompile.derivedglide PROPERTIES
                     PASS_REGULAR_EXPRESSION "mix.fade glides when its knob moves")
add_test(NAME dspcompile.noise
         COMMAND dspcompile --engine -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/noise.dsp" Noise)
set_tests_properties(dspcompile.noise PROPERTIES
                     PASS_REGULAR_EXPRESSION "noise is an osc::noise, which a compiled graph can't")
add_test(NAME dspcompile.noiseknob
         COMMAND dspcompile --engine -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${CMAKE_CURRENT_SOURCE_DIR}/compiled/noiseknob.dsp" NoiseKnob)
set_tests_properties(dspcompile.noiseknob PROPERTIES
                     PASS_REGULAR_EXPRESSION "hiss is an osc::noise, which a compiled graph can't")
think_harness(compilecheck HID EXTRA ${THINK_COMPILED_VOICES})
target_include_directories(compilecheck PRIVATE "${THINK_COMPILED}"
                           "${PROJECT_SOURCE_DIR}/plugins")

# Marbles and pegs: its physics, taps and shakes (game/thgMarbles.h).
think_harness(gamecheck HID EXTRA "${PROJECT_SOURCE_DIR}/game/thgMarbles.cpp")
target_include_directories(gamecheck PRIVATE "${PROJECT_SOURCE_DIR}/game")

# Life as a step sequencer: the rule, the playhead, painting, and the
# chords its controls play (game/thgLife.h).
think_harness(lifecheck HID EXTRA "${PROJECT_SOURCE_DIR}/game/thgLife.cpp")
target_include_directories(lifecheck PRIVATE "${PROJECT_SOURCE_DIR}/game")

# The plugins' kernels against the arithmetic they stand for (thKernel.h).
think_harness(kernelcheck)
# And their guards against a NaN under -ffast-math, whatever the build's.
think_harness(kernelfastcheck)
target_compile_options(kernelfastcheck PRIVATE -ffast-math)

# A patch's controller blocks, kept as profile text (thSynthTree::controller).
think_harness(controllercheck)

# The edits a search makes to a graph (src/NodeMutate): found, parsing, and
# the saturator taken out of bass.dsp offered back where it was. No audio.
think_harness(mutatecheck NODEMODEL)

# A population of instruments bred from one graph (src/NodeBreed): nearer a
# target, the same flock from the same dice, the level kept. Renders.
think_harness(flockcheck NODEMODEL)

# How a flock does generation by generation, for comparing ways of
# breeding: JSON per champion, and the champions to listen to.
think_harness(breedreport NODEMODEL)

# The graph that runs on a channel's summed voices: that it runs when nothing
# is playing, that in0 carries the audio, that its chanargs are its own under
# `fx.', and that it comes and goes with the channel. Loads the shipped effect
# graphs too, since the note-playing corpus gates skip them.
think_harness(fxcheck)

# How a channel hands notes to voices: `poly' and `mono' on the io node, the
# held-key stack behind mono's last-note priority, and the glide a misc::slew
# carries across a retune. Listens to the channel's output rather than reaching
# into thMidiChan, and writes its own .dsp files -- every shipped graph is
# polyphonic, so the corpus cannot hold these cases.
think_harness(voicecheck)
think_harness(poolcheck)

# The three stateful nodes -- misc::slew, filt::svf, osc::noise -- measured:
# a step response, a frequency response, a spectral tilt, and for each of them
# that a window boundary is not an event. Builds its graphs in C++ rather than
# parsing them, because the inputs it needs are not things the corpus holds.
think_harness(statecheck)

# The two wav readers -- osc::sample's and thsound's -- on every format and
# layout each claims, on malformed files, and on files of changed bytes.
think_harness(wavcheck)

# Where osc::sample's `cut = 1' finds the hits: recordings made with hits at
# known frames, the principles over random ones, and the shipped break.
think_harness(samplehitscheck)

# osc::wavetable's tables: each level's harmonics, the reader's chunks, and
# how far under a note the 4-point read's images are.
think_harness(wavetablecheck)

# The .gen and .dsp readers, and what a room does with what they read, on
# changed copies of every shipped file.
think_harness(parsecheck COMPOSERHOST)

# What a HID controller's mapping block says (libthink/thHidBlock.h).
think_harness(hidblockcheck)

# What a HID controller's profile does with its controls (hid/thhMapper.h).
think_harness(hidmapcheck HID)

# One held note's pitch and aux values moved while it sounds
# (thSynth::bendNote, setNoteAux).
think_harness(notebendcheck)

# MIDI's pitch bend and an MPE controller's per-note expression
# (src/gthMidiPlay.h).
think_harness(mpecheck EXTRA "${PROJECT_SOURCE_DIR}/src/gthMidiPlay.cpp")
# Live MIDI input routes (libthink/thMidiRoutes.h), and gthMidiPlay keeping
# each held note and the pedal where they went as the routes change.
think_harness(routecheck EXTRA "${PROJECT_SOURCE_DIR}/src/gthMidiPlay.cpp")

# Loops of the notes the hands play (hid/thhLooper.h).
think_harness(hidloopcheck HID)
# The BOX's pose from its IMU, leveled where it rests (hid/thhBox.h).
think_harness(boxcheck HID)

# What the controller pane says about a profile (hid/thhPane.h).
think_harness(hidpanecheck HID)

# What the Index controller's reports mean, against a capture (hid/thhIndex.h).
think_harness(hidcheck HID)

# A webcam's motion as a controller's buttons and axes (hid/thhCamera.h).
think_harness(hidcamcheck HID)
think_harness(hidhandcheck HID)
# A phone's frames as a controller, and its profile played (hid/thhPhone.h).
think_harness(phonecheck HID)
# A player's profile edited by splicing (hid/thhProfileEdit.h).
think_harness(hideditcheck HID)
think_harness(hidformcheck HID)

# A profile found or not, and a controller's actions on a real synth
# (hid/thhPlay.h).
think_harness(hidplaycheck HID)

# One controller or a pair, as the desktop and the browser play them
# (hid/thhSession.h).
think_harness(sessioncheck HID)

# What the session asks to play for the captures, for wasm/web/hidcheck.mjs
# to hold the browser's build of it to (hid/thhHost.h).
think_harness(hidactions HID)

# Finding a controller and reading it on a thread (hid/thhReader.h), which
# is Linux's.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Whether a controller's decoded orientation is its real one, posed by
  # hand (hid/thhIndex.h); needs the controllers, so it is no test.
  think_harness(hidpose HID)
  think_harness(hidreadcheck HID)
  add_test(NAME hidreadcheck
           COMMAND hidreadcheck
                   "${PROJECT_SOURCE_DIR}/scripts/hid/index-descriptors.txt")
  # A reader that doesn't stop hangs rather than fails.
  set_tests_properties(hidreadcheck PROPERTIES TIMEOUT 60)
endif()

add_test(NAME hidplaycheck
         COMMAND hidplaycheck -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${PROJECT_SOURCE_DIR}/dsp")

# The non-finite gate: every graph at the corners of every control it
# declares, plus the engine guard's own claim about what one bad voice costs.
# See the header of dspsweep.cpp for why the corners are swept one control at
# a time, and scripts/guard/ for the two fixtures the guard's gate uses.
think_harness(dspsweep)
# dspstress runs each level in a forked child with an alarm(2) watchdog, so
# that a level which segfaults or wedges does not take the run with it. That
# is fork(), waitpid() and SIGALRM -- none of which Windows has, and the
# obvious rewrite (threads, no isolation) would lose the property that makes
# the harness useful. It is also a ThreadSanitizer harness, and there is no
# TSan for MinGW. So it is simply not built there.
if(NOT WIN32)
  think_harness(dspstress THREADS)

  # The same levels over think_embedded, whose loader reads a table rather
  # than calling dlopen: the loader level 7 exercises is that one.
  if(THINK_EMBEDDED)
    find_package(Threads REQUIRED)
    add_executable(dspstress-embedded dspstress.cpp)
    target_include_directories(dspstress-embedded PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(dspstress-embedded PRIVATE think_embedded
                                                     Threads::Threads)
    set_target_properties(dspstress-embedded PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/scripts")
  endif()
endif()

# The audio path's block-size handling, without a sound card. gthSynthSource
# is deliberately free of both gtkmm and RtAudio so this can link it directly.
think_harness(dspblock EXTRA "${PROJECT_SOURCE_DIR}/src/gthSynthSource.cpp")

# And the same path backwards: a live input accumulated from device periods
# into windows. Its own harness rather than three more block sizes in dspblock,
# because the property is not the same property -- see the head of
# dspcapture.cpp.
think_harness(dspcapture EXTRA "${PROJECT_SOURCE_DIR}/src/gthSynthSource.cpp")

# The synth following the device's rate at startup, against a device that
# insists on its own.
think_harness(ratecheck EXTRA "${PROJECT_SOURCE_DIR}/src/gthSynthSource.cpp"
                              "${PROJECT_SOURCE_DIR}/src/gthAudioRate.cpp")

# The MIDI thread handoff, without a MIDI device. gthMidiQueue needs glibmm
# for Glib::Dispatcher but not gtkmm, so this stays headless.
if(THINK_GUI)
  think_harness(dspmidi THREADS EXTRA "${PROJECT_SOURCE_DIR}/src/gthMidiQueue.cpp")
  target_link_libraries(dspmidi PRIVATE PkgConfig::GLIBMM)
endif()

# thSampleRing on its own, with no synth around it. Header-only, so this links
# libthink only for the include path.
think_harness(ringcheck THREADS)

# The visual plugins, drawn to a cairo image surface. No toolkit and no
# display, which is the practical reason the visual ABI takes a cairo_t rather
# than a widget -- it means these gate on all three CI runners.
if(THINK_GUI)
  think_harness(visualcheck VISUALHOST)
endif()

# dspprobe uses NodeGraph to enumerate output ports, so that what it checks is
# what the editor would offer rather than a second opinion about which args are
# outputs.
think_harness(dspprobe  NODEMODEL)

if(THINK_GUI)
  # The one harness here that needs a display, because what it measures is a real
  # widget's real draw path. A measuring instrument rather than a gate, so it is
  # not in the ctest list below -- run it by hand, under xvfb-run if need be.
  # The canvas's gestures and keys against a bare NodeCanvas: no widget and
  # no display, so a gate on every runner that builds the GUI.
  think_harness(canvascheck NODEMODEL NODECANVAS)

  think_harness(canvasbench NODEMODEL VISUALHOST NODECANVAS
                EXTRA "${PROJECT_SOURCE_DIR}/src/gui/GraphCanvas.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/NodeCanvasWidget.cpp")
  target_link_libraries(canvasbench PRIVATE PkgConfig::GTKMM)

  # editorcheck joins up what the other harnesses cover separately: the tap, the
  # module and the panel are three things, and NodeEditor is the only thing that
  # holds them together. It needs a display for the same reason canvasbench does
  # -- real widgets -- but unlike canvasbench it is a gate, so it is in the ctest
  # list below, guarded by whether a display can be had.
  # The panel and gthPatchfile join the list for the channel-effect panel: a
  # channel has two chanarg maps and one lookup reaches both, so the panel over
  # the second differs from the panel over the first by a prefix -- and the way
  # that fails is a slider that moves and changes nothing.
  think_harness(editorcheck NODEMODEL VISUALHOST NODECANVAS PANEL PATCH
                EXTRA "${PROJECT_SOURCE_DIR}/src/gui/GraphCanvas.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/NodeCanvasWidget.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/NodeEditor.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/NodeParamsView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/NodePalette.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/EnvelopeView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/PanelView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/ArgPanelView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/ColumnUtil.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gthPatchfile.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/Dialogs.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/SaveButton.cpp")
  target_link_libraries(editorcheck PRIVATE turnknob PkgConfig::GTKMM)
  # An index past the end of one of the editor's vectors -- a selection kept
  # across a reparse that took boxes away -- reads quietly; libstdc++'s
  # checked operator[] aborts on it.
  target_compile_definitions(editorcheck PRIVATE _GLIBCXX_ASSERTIONS)

  # The MIDI map's input routes table (src/gui/MidiRoutesView.h) into the
  # MIDI player and the configuration file.
  think_harness(midiroutescheck COMPOSERHOST PATCH
                EXTRA "${PROJECT_SOURCE_DIR}/src/gui/MidiRoutesView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gthPrefs.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gthPatchfile.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gthMidiPlay.cpp")
  target_include_directories(midiroutescheck PRIVATE
                             "${PROJECT_SOURCE_DIR}/src/gui")
  target_link_libraries(midiroutescheck PRIVATE PkgConfig::GTKMM)

  # The desktop's configurator form (src/gui/ControllerForm.h) on a
  # profile file of its own.
  think_harness(controllerformcheck HID
                EXTRA "${PROJECT_SOURCE_DIR}/src/gui/ControllerForm.cpp")
  target_include_directories(controllerformcheck PRIVATE
                             "${PROJECT_SOURCE_DIR}/src/gui")
  target_link_libraries(controllerformcheck PRIVATE PkgConfig::GTKMM)

  # The composer window, driven the way editorcheck drives the node editor.
  # Its own harness rather than more EXTRA on that one: the two share no code
  # and a link chain that pulls the whole GUI into one binary makes a failure
  # harder to attribute, which is the reason the levels in dspstress exist too.
  #
  # gthPatchfile joins the list because a piece carries its own instruments now,
  # and the window brings one up the way the Patch Selector does. Linking it is
  # what makes that path real here rather than stubbed: the harness gets an
  # actual patch manager and the instrument actually lands on a tab.
  think_harness(composercheck NODEMODEL COMPOSERHOST VISUALHOST COMPOSERCANVAS ROLLCANVAS
                PATCH GENCATALOG PANEL STAGEPANEL
                EXTRA "${PROJECT_SOURCE_DIR}/src/gui/GraphCanvas.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/Composer.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gthMidiOut.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/ItemBrowser.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/EnvelopeView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/PanelView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/StageParamsView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/ComposerCanvasWidget.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/PianoRoll.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/RingsView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/SeqView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/SessionView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/GrowthView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/Dialogs.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gthPatchfile.cpp")
  target_link_libraries(composercheck PRIVATE turnknob PkgConfig::GTKMM ${THINK_RTMIDI_LIB})

  if(WIN32)
    target_link_libraries(composercheck PRIVATE winmm)
  endif()

  # The main window, tiled: the whole GUI less main(), since the window is
  # made of all of it. Its own harness for composercheck's reason -- a failure
  # here is about how the window puts its panes together, and one binary for
  # everything would make that harder to see.
  think_harness(windowcheck NODEMODEL VISUALHOST COMPOSERHOST HID NODECANVAS
                COMPOSERCANVAS ROLLCANVAS PANEL STAGEPANEL PATCH DSPCATALOG
                GENCATALOG
                EXTRA "${PROJECT_SOURCE_DIR}/src/gthPrefs.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gthTheme.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gthThemePolicy.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gthPatchfile.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/AboutBox.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/ArgPanelView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/ColumnUtil.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/ComposerCanvasWidget.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/Composer.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gthMidiOut.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/Dialogs.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/GraphCanvas.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/ItemBrowser.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/Keyboard.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/KeyboardPanel.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/MainSynthWindow.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/MidiMap.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/MidiRoutesView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/ControllerForm.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/ControllerPane.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/NodeCanvasWidget.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/NodeEditor.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/NodePalette.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/NodeParamsView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/EnvelopeView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/PanelView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/Panes.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/PatchSelPanel.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/PianoRoll.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/RingsView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/SeqView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/SessionView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/GrowthView.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/SaveButton.cpp"
                      "${PROJECT_SOURCE_DIR}/src/gui/StageParamsView.cpp")
  target_link_libraries(windowcheck PRIVATE turnknob PkgConfig::GTKMM ${THINK_MULLION_LIB}
                                            ${THINK_RTMIDI_LIB})

  if(WIN32)
    target_link_libraries(windowcheck PRIVATE winmm)
  endif()

  # gthTheme reads the macOS appearance through CoreFoundation; see
  # src/CMakeLists.txt.
  if(APPLE)
    find_library(THINK_COREFOUNDATION CoreFoundation REQUIRED)
    target_link_libraries(windowcheck PRIVATE ${THINK_COREFOUNDATION})
  endif()
endif()

# The piano roll's drawing, with no window around it: that the future half is
# drawn at all, that a gesture moves the view, and -- through `--dump' and
# wasm/web/rollcheck.mjs -- that the browser's copy of the same class draws
# the same list at the same frame.
#
# The one binary in this tree that does not link cairo. It links
# cairo-canvas2d instead, which is the recorder the browser module draws
# through, so what comes out of a draw here is the list of ops the other side
# produces rather than pixels nothing can compare. RollCanvas.cpp and
# CanvasContent.cpp are compiled again for it, with that directory ahead of
# everything on the include path so <cairo.h> and <cairomm/context.h> resolve
# to the stand-in; the object libraries next door are the same sources against
# real cairomm, for the application.
#
# cairo-canvas2d comes from npm and lives under node_modules, which
# the browser build takes it out of by path. So this is built where it is
# there and skipped where it is not, with a line saying so: a native tree is
# not required to have run `npm ci' to build the synth, and the gate that
# needs this binary (.github/workflows/ci.yml, wasm-pieces) runs npm ci before
# the native build for exactly this reason.
set(CAIRO2D_DIR "${PROJECT_SOURCE_DIR}/node_modules/cairo-canvas2d")

if(NOT EXISTS "${CAIRO2D_DIR}/cairo2d.cpp")
  message(STATUS
    "scripts: no cairo-canvas2d, so no rollcheck. Run `npm ci' at the "
    "top and configure again; nothing else here needs it.")
else()
  think_harness(rollcheck COMPOSERHOST
                EXTRA "${PROJECT_SOURCE_DIR}/src/CanvasContent.cpp"
                      "${PROJECT_SOURCE_DIR}/src/RollCanvas.cpp"
                      "${CAIRO2D_DIR}/cairo2d.cpp")

  # BEFORE, and no PkgConfig::CAIROMM at all: the stand-in's cairo.h and
  # cairomm/context.h are the ones these three files are to see, and the
  # surest way to be sure of that is for the real ones not to be on the path.
  target_include_directories(rollcheck BEFORE PRIVATE "${CAIRO2D_DIR}")

  # gen/belfry.gen because the future half needs a piece that has one: its
  # composers queue a phrase ahead rather than a note at a time, so there
  # are scheduled notes on screen to the right of the now-line at any
  # instant. Plenty of shipped pieces emit note by note and would pass
  # every other check here while saying nothing about the half this roll
  # was built for. Seeded, so the browser can be held against it
  # (wasm/web/rollcheck.mjs).
  #
  # THINK_DSP_PATH for gencheck's reason: the piece carries its own
  # instruments and an instrument that cannot be found is a piece that
  # does not load.
  add_test(NAME rollcheck
           COMMAND rollcheck -p "${PROJECT_BINARY_DIR}/plugins/"
                   "${PROJECT_SOURCE_DIR}/gen/belfry.gen")

  set_tests_properties(rollcheck PROPERTIES
      ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")
endif()

# What a parameter *is*: the plugin's declaration, the pass that carries it to
# the control driving it, and the graph that draws the result. Builds its own
# .dsp files -- the cases that matter are ones the corpus cannot contain.
think_harness(argtype   NODEMODEL)

# What a parameter panel says, before anybody draws it: units unfolded at the
# synth's rate, decimals that suit the range, a selector's holes, the groups,
# and what a typed value is allowed to become. Those were rules inside a
# widget-building function, which meant they could only be checked on a
# machine with a display and were re-implemented, badly, for the browser.
# Needs the plugins and nothing else: it writes its own .dsp files.
think_harness(panelcheck PANEL STAGEPANEL COMPOSERHOST NODEMODEL)

# The .patch format (src/PatchFile.h): every shipped patch parses and says
# nothing the reader has to complain about, parse -> compose -> parse is
# stable, and a fixture per awkward line asserts the documented answer. Needs
# no plugins and no channel -- a document is a string, which is the whole
# point of having one.
think_harness(patchcheck PATCH)

# What a chooser would show: every shipped .dsp's title, description and kind,
# read out of the header rather than out of a built graph -- and each one put
# beside what the parser says about the same file, since a format read twice
# is a format free to drift. Fixtures for the headers the corpus cannot have.
think_harness(dspcatalog DSPCATALOG)

# The composer framework: the .gen loader's validation (each bad file is
# built on the fly and must fail with the right complaint), the shared pitch
# parser, and the replay-determinism contract -- same file, same seed, same
# delivered event stream, byte for byte. Headless: the scheduler is driven
# through its virtual clock, no Glib loop and no audio.
think_harness(gencheck COMPOSERHOST GENCATALOG NODEMODEL)

# A piece's text replaced while it plays: two peers stepped differently, the
# same edits at the same transport times, one tape; the chains no edit touched
# play on as if nothing happened; a rewind afterwards is a load of the text.
think_harness(editcheck COMPOSERHOST)

# A piece, rendered: the same virtual clock gencheck drives, with the synth
# rendering a window after every step and the windows written out as a WAV,
# the delivered events as a tape. For hearing a .gen without the window and
# for reading a level off a new instrument block. Not a test.
think_harness(genwav COMPOSERHOST NODEMODEL)
target_link_libraries(genwav PRIVATE think_compiled)

# scripts/Loudness.h, which genwav --levels reports with, against what
# BS.1770 says a known signal measures.
think_harness(lufscheck)

# Scala tunings: hand-worked pitches, the spec's own examples, refusals,
# and damaged files.
think_harness(tuningcheck)
target_include_directories(tuningcheck PRIVATE "${PROJECT_SOURCE_DIR}/libthink")

# A tuned channel, heard: frequencies measured off a sine.
think_harness(tuningplay PATCH)
target_include_directories(tuningplay PRIVATE "${PROJECT_SOURCE_DIR}/libthink")

# thSoundFeat's distance against orderings a listener gave.
think_harness(soundfeatcheck)
target_include_directories(soundfeatcheck PRIVATE "${PROJECT_SOURCE_DIR}/libthink")

# The MIDI file genwav --midi writes, read back: notes, tempo, meter,
# markers, and the overlaps a MIDI channel cannot hold.
think_harness(midicheck COMPOSERHOST)

# The lexical layer .dsp and .gen now share: kinds, lines, byte spans, what it
# refuses, and that .gen's thWordTokenize is still an adapter over that scan
# rather than a second scanner growing back.
think_harness(lexcheck THREADS)

# The two hosts, diffed. Same graph, same rate, same plugin binaries, cut into
# windows of one and into a window of two hundred -- which is the difference
# between what the composer's control-rate host does and what the audio thread
# does, and the hazard docs/UNIFICATION.md named before either host existed.
# Needs no corpus and no display: it builds its graphs in C++.
think_harness(hostcheck)

# docs/NODES.md, out of the plugins themselves. Uses the palette's catalogue walk,
# so the reference covers exactly what the editor offers.
think_harness(dspnodes  NODEMODEL)

# Every node plugin at windows of 1 and 500, driven from what it declares:
# the window-size promise, kept for plugins nobody wrote a statecheck graph
# for.
think_harness(windowlencheck NODEMODEL)

# A loop's args, resolved once a window, against resolving them at every
# sample, while knobs, chanarg swaps, a live edit and the pool move them.
think_harness(loopargcheck)

# One node played alone, its inputs held, ramped or stepped: what the MCP
# server's node_probe answers from.
think_harness(nodeprobe)

# `cmake --build <build> --target kit' fills dsp/samples/ with the wavs
# osc::sample plays, by rendering the tree's own drum graphs through
# genwav. Not a test and not part of `all': it writes into the *source*
# tree, which is a thing a build should only ever do when asked.
#
# The wavs are committed, because a clone that has to run a target before
# a piece will sound is a clone that does not work. This target is for
# regenerating them after a drum graph changes.
#
# UNIX only: it is a shell script, and the alternative -- a second copy
# of the same list in CMake -- is a list that goes stale. Nothing depends
# on it, so a Windows build is missing a convenience and not a step.
if(UNIX)
  add_custom_target(kit
      COMMAND "${CMAKE_COMMAND}" -E env
              "GENWAV=$<TARGET_FILE:genwav>"
              "PLUGINS=${PROJECT_BINARY_DIR}/plugins"
              "DSP=${PROJECT_SOURCE_DIR}/dsp"
              "OUT=${PROJECT_SOURCE_DIR}/dsp/samples"
              "${PROJECT_SOURCE_DIR}/scripts/makekit.sh"
      DEPENDS genwav plugins
      COMMENT "Rendering dsp/samples/ from the tree's own drum graphs")
endif()

# `cmake --build <build> --target nodes' after touching a plugin's arg
# declarations. The ctest below fails if anybody forgets.
add_custom_target(nodes
    COMMAND dspnodes -p "${PROJECT_BINARY_DIR}/plugins/"
            -o "${PROJECT_SOURCE_DIR}/docs/NODES.md"
    DEPENDS dspnodes plugins
    COMMENT "Regenerating docs/NODES.md from the plugins")

think_harness(dspgraph  NODEMODEL)
think_harness(dsplayout NODEMODEL)
think_harness(dsplive   NODEMODEL)
think_harness(dspnew    NODEMODEL)
think_harness(dspwrite  NODEMODEL)

# Sound matching, checked against targets the synth is known to reach. Not a
# gate: what it prints is for reading. Scores candidates in forked children,
# so like dspstress it is not built where there is no fork().
if(NOT WIN32)
  think_harness(dspmatch NODEMODEL)
  target_include_directories(dspmatch PRIVATE "${PROJECT_SOURCE_DIR}/libthink")
endif()

# One edit, printed: the reference the browser's node editor is compared
# against (wasm/web/nodecheck.mjs). Not a gate of its own -- it makes no
# claims -- which is why it is not in the ctest list below.
think_harness(dspedit   NODEMODEL)

# ---------------------------------------------------------------------------
# CTest gates. See cmake/RunHarness.cmake for why the file lists are computed
# at test time rather than at configure time.
# ---------------------------------------------------------------------------

set(_runner "${PROJECT_SOURCE_DIR}/cmake/RunHarness.cmake")

# The corpus one sample a window against the default: a graph sounds the
# same at any buffer size, including what no single plugin can see -- two
# nodes sharing a stream, a voice that ends partway through a window.
add_test(NAME dspab.windows
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:dspab>
                 -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 "-DEXTRA_ARGS=-q -B 1"
                 -P "${_runner}")

add_test(NAME dspcheck.dsp
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:dspcheck>
                 -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 "-DEXTRA_ARGS=-q --shipped --strict"
                 -P "${_runner}")

# Every .dsp parses, prints and plays the same under de_DE as under C. A
# machine with no comma-decimal locale installed skips it: the harness says
# SKIP, and the runner turns any nonzero status into a failure, so the skip
# is read off the output rather than the exit code.
add_test(NAME localecheck
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:localecheck>
                 -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 -P "${_runner}")
set_tests_properties(localecheck PROPERTIES
                     SKIP_REGULAR_EXPRESSION "SKIP  no locale")

# A graph loaded from text sounds the same as the file it was read from.
add_test(NAME dsphash.text
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:dsphash>
                 -DEXTRA_ARGS_B=-t
                 -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 "-DEXTRA_ARGS=-i ${PROJECT_SOURCE_DIR}/dsp/supersaw.dsp"
                 -P "${_runner}")

# Every plugin compiled into think_embedded sounds the same as its module:
# the corpus through both builds of dsphash, compared hash for hash.
if(THINK_EMBEDDED)
  add_test(NAME dsphash.embedded
           COMMAND "${CMAKE_COMMAND}"
                   -DHARNESS=$<TARGET_FILE:dsphash>
                   -DHARNESS_B=$<TARGET_FILE:dsphash-embedded>
                   -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                   -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                   -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                   -DMODE=dsp
                   "-DEXTRA_ARGS=-i ${PROJECT_SOURCE_DIR}/dsp/supersaw.dsp"
                   -P "${_runner}")
endif()

# The fixtures beside this harness, which are not in dsp/ and so are in no
# corpus sweep. They still have to load: divergent.dsp is the only user of
# filt::divbuf in the tree, and a fixture nothing ever loads is a fixture
# that has quietly stopped being one. Loading, with every name real, is all
# that is claimed here -- what these files do once loaded is dspsweep.guard's
# business.
add_test(NAME dspcheck.guard
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:dspcheck>
                 -DCORPUS=${PROJECT_SOURCE_DIR}/scripts/guard
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/scripts/guard
                 -DMODE=dsp
                 "-DEXTRA_ARGS=-q --strict"
                 -P "${_runner}")

add_test(NAME dspcheck.patch
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:dspcheck>
                 -DCORPUS=${PROJECT_SOURCE_DIR}/patches
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DWORKING_DIR=${PROJECT_SOURCE_DIR}/dsp
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=patch
                 -DEXTRA_ARGS=-q
                 -P "${_runner}")

# Exit status is the number of measurements still exceeding TH_MAX, which
# should be zero at every voice count. The graph and the layout block,
# over the whole corpus -- and twice over for the layout: every read and
# write is made once over a file and once over the same bytes as text,
# which is what a browser tab has instead of a file.
add_test(NAME dspgraph
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:dspgraph>
                 -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 -P "${_runner}")

# The writer, over the whole corpus -- and twice over: every edit is made
# once over a file and once over the same bytes as text, and the two have to
# be the same edit. It was never a ctest gate because it takes a corpus
# argument; RunHarness.cmake is what that objection was about, and dspcheck
# has used it all along.
#
# In four parts, run side by side by `ctest -j': under the sanitizers the
# whole corpus is past the 600 s a test is given.
foreach(part RANGE 3)
  add_test(NAME dspwrite.${part}
           COMMAND "${CMAKE_COMMAND}"
                   -DHARNESS=$<TARGET_FILE:dspwrite>
                   -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                   -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                   -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                   -DMODE=dsp
                   -DPARTS=4
                   -DPART=${part}
                   -P "${_runner}")
endforeach()

# The non-finite gate over the whole corpus: every control at its .min, its
# .max and three points between, a note at each end of the keyboard, and the
# engine's guard asked afterwards whether it caught anything. Thousands of
# renders, so slower than the other corpus gates.
add_test(NAME dspsweep
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:dspsweep>
                 -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 -DEXTRA_ARGS=-q
                 -P "${_runner}")

# The committed reference against a fresh one. A plugin whose arg
# declarations changed without docs/NODES.md being regenerated fails here, which is
# what keeps the two from drifting.
add_test(NAME dspnodes
         COMMAND dspnodes -p "${PROJECT_BINARY_DIR}/plugins/"
                 -c "${PROJECT_SOURCE_DIR}/docs/NODES.md")

# The sweep above over a graph per node the palette offers, most of which no
# shipped graph uses: each one's controls from its declared range, and its
# signal inputs fed a saw. See dspnodes -g.
add_test(NAME plugsweep.graphs
         COMMAND dspnodes -p "${PROJECT_BINARY_DIR}/plugins/"
                 -g "${PROJECT_BINARY_DIR}/plugsweep")
add_test(NAME plugsweep
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:dspsweep>
                 -DCORPUS=${PROJECT_BINARY_DIR}/plugsweep
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 -DEXTRA_ARGS=-q
                 -P "${_runner}")
set_tests_properties(plugsweep.graphs PROPERTIES FIXTURES_SETUP plugsweep)
set_tests_properties(plugsweep PROPERTIES FIXTURES_REQUIRED plugsweep)

# The guard's own claim, which no corpus file can make: one instrument that
# cannot help going non-finite and one that behaves, on two channels at once.
# Its own test rather than more EXTRA_ARGS on the sweep above, because a path
# with a space in it does not survive EXTRA_ARGS and this one is a path.
add_test(NAME dspsweep.guard
         COMMAND dspsweep -p "${PROJECT_BINARY_DIR}/plugins/"
                 -g "${PROJECT_SOURCE_DIR}/scripts/guard")

# And the same piece through genwav, for the status and the summary line a
# script asks about. See cmake/RunGuardPiece.cmake for what it checks.
# Rendered with its channels on three more threads, the same bytes as on
# one: two pieces with a dozen channels and a noise kit among them.
foreach(piece mirrorball philly)
  add_test(NAME genwav.threads.${piece}
           COMMAND "${CMAKE_COMMAND}"
                   -DGENWAV=$<TARGET_FILE:genwav>
                   -DPIECE=${PROJECT_SOURCE_DIR}/gen/${piece}.gen
                   -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                   -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                   -DOUT=${PROJECT_BINARY_DIR}/genwav-threads-${piece}
                   -DTHREADS=3
                   -DSECONDS=30
                   -P "${PROJECT_SOURCE_DIR}/cmake/RunThreadedPiece.cmake")
endforeach()

add_test(NAME genwav.nonfinite
         COMMAND "${CMAKE_COMMAND}"
                 -DGENWAV=$<TARGET_FILE:genwav>
                 -DPIECE=${PROJECT_SOURCE_DIR}/scripts/guard/nonfinite.gen
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/scripts/guard
                 -P "${PROJECT_SOURCE_DIR}/cmake/RunGuardPiece.cmake")

add_test(NAME genwav.meters
         COMMAND "${CMAKE_COMMAND}"
                 -DGENWAV=$<TARGET_FILE:genwav>
                 -DPIECE=${PROJECT_SOURCE_DIR}/scripts/guard/meters.gen
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DTAPE=${PROJECT_BINARY_DIR}/genwav-meters.tape
                 -P "${PROJECT_SOURCE_DIR}/cmake/RunGenwavMeters.cmake")

add_test(NAME genwav.channels
         COMMAND "${CMAKE_COMMAND}"
                 -DGENWAV=$<TARGET_FILE:genwav>
                 -DPIECE=${PROJECT_SOURCE_DIR}/scripts/guard/channels.gen
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/scripts/guard
                 -P "${PROJECT_SOURCE_DIR}/cmake/RunGenwavChannels.cmake")

add_test(NAME genwav.nodelevels
         COMMAND "${CMAKE_COMMAND}"
                 -DGENWAV=$<TARGET_FILE:genwav>
                 -DPIECE=${PROJECT_SOURCE_DIR}/scripts/guard/nodelevels.gen
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DWORK=${PROJECT_BINARY_DIR}/genwav-nodelevels
                 -P "${PROJECT_SOURCE_DIR}/cmake/RunGenwavNodeLevels.cmake")

# scripts/listenpage.py on a two-bar piece: the page it builds against the
# piece's own tape (listenpagecheck.py says what is checked). Skipped
# without ffmpeg, which the page's MP3s need.
find_package(Python3 COMPONENTS Interpreter)

if(Python3_Interpreter_FOUND)
  add_test(NAME listenpage
           COMMAND Python3::Interpreter
                   "${PROJECT_SOURCE_DIR}/scripts/listenpagecheck.py"
                   "${PROJECT_SOURCE_DIR}/scripts/listenpage.py"
                   $<TARGET_FILE:genwav>
                   "${PROJECT_BINARY_DIR}/plugins/"
                   "${PROJECT_SOURCE_DIR}/scripts/guard/listenpage.gen"
                   "${PROJECT_BINARY_DIR}/listenpage")
  set_tests_properties(listenpage PROPERTIES SKIP_RETURN_CODE 77
      ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")
endif()

add_test(NAME genwav.video
         COMMAND "${CMAKE_COMMAND}"
                 -DGENWAV=$<TARGET_FILE:genwav>
                 -DPIECE=${PROJECT_SOURCE_DIR}/scripts/guard/video.gen
                 -DVIDEO_DSP=${PROJECT_SOURCE_DIR}/scripts/guard/videoramp.dsp
                 -DVIDEO_DIR=${PROJECT_SOURCE_DIR}/video
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DWORK=${PROJECT_BINARY_DIR}/genwav-video
                 -P "${PROJECT_SOURCE_DIR}/cmake/RunGenwavVideo.cmake")

add_test(NAME genwav.retrigger
         COMMAND "${CMAKE_COMMAND}"
                 -DGENWAV=$<TARGET_FILE:genwav>
                 -DPIECE=${PROJECT_SOURCE_DIR}/scripts/guard/retrigger.gen
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DWORK=${PROJECT_BINARY_DIR}/genwav-retrigger
                 -P "${PROJECT_SOURCE_DIR}/cmake/RunGenwavRetrigger.cmake")

# A voice started over from the channel's pool renders as a new copy would,
# sample for sample, for every graph in the corpus.
add_test(NAME poolcheck
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:poolcheck>
                 -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 -P "${_runner}")
# A graph poolcheck cannot play it skips, so a corpus that all skipped
# would pass having checked nothing.
set_tests_properties(poolcheck PROPERTIES
    FAIL_REGULAR_EXPRESSION "(^|\n)0 identical|, 0 effects,")

# And at a window shorter than the state some plugins keep, which a voice
# has to have reserved before the audio thread runs it: the browser's is
# 128, and a host's can be 32.
add_test(NAME poolcheck.window
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:poolcheck>
                 -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 "-DEXTRA_ARGS=-l 32"
                 -P "${_runner}")
# A graph poolcheck cannot play it skips, so a corpus that all skipped
# would pass having checked nothing.
set_tests_properties(poolcheck.window PROPERTIES
    FAIL_REGULAR_EXPRESSION "(^|\n)0 identical|, 0 effects,")

add_test(NAME dsplevel
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:dsplevel>
                 -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 "-DEXTRA_ARGS=-v 4"
                 -P "${_runner}")

# Rendering each patch eight times over is slow, so this runs on a
# representative handful rather than the whole corpus: what is being tested is
# gthSynthSource, not the DSPs.
if(THINK_GUI)
  add_test(NAME dspmidi COMMAND dspmidi 200000)
endif()

add_test(NAME dspblock
         COMMAND dspblock -q -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${PROJECT_SOURCE_DIR}/dsp/ts1.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/anasync.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/mfm01.dsp")
set_tests_properties(dspblock PROPERTIES
    ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")

# Writes its own graphs, so it needs the plugins and nothing else.
add_test(NAME ratecheck
         COMMAND ratecheck -p "${PROJECT_BINARY_DIR}/plugins/")

add_test(NAME dspcapture
         COMMAND dspcapture -p "${PROJECT_BINARY_DIR}/plugins/")

# Cheap and entirely self-contained, so it runs the full sweep rather than a
# representative sample.
add_test(NAME ringcheck COMMAND ringcheck 20000)
add_test(NAME lufscheck COMMAND lufscheck)
add_test(NAME tuningcheck COMMAND tuningcheck)
add_test(NAME tuningplay COMMAND tuningplay ${PROJECT_BINARY_DIR}/plugins/)
set_tests_properties(tuningplay PROPERTIES
    ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")
add_test(NAME soundfeatcheck
         COMMAND soundfeatcheck ${PROJECT_BINARY_DIR}/plugins/ ${PROJECT_SOURCE_DIR}/dsp)
set_tests_properties(soundfeatcheck PROPERTIES
    ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")
add_test(NAME wavcheck COMMAND wavcheck "${PROJECT_BINARY_DIR}/wavcheck")
add_test(NAME samplehitscheck COMMAND samplehitscheck "${PROJECT_SOURCE_DIR}/dsp")
add_test(NAME wavetablecheck COMMAND wavetablecheck "${PROJECT_BINARY_DIR}"
                                    "${PROJECT_SOURCE_DIR}")
# A second normally; a chunk length read as a backwards seek is a loop, and
# this makes it a failure in half a minute rather than ten.
set_tests_properties(wavcheck PROPERTIES TIMEOUT 30)

add_test(NAME parsecheck
         COMMAND parsecheck -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${PROJECT_SOURCE_DIR}/gen" "${PROJECT_SOURCE_DIR}/dsp"
                 "${PROJECT_BINARY_DIR}/parsecheck")
# A hang is a text that stalls the room; fail it rather than wait.
set_tests_properties(parsecheck PROPERTIES TIMEOUT 300
    ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")

add_test(NAME pathcheck COMMAND pathcheck)

add_test(NAME midicheck COMMAND midicheck)

add_test(NAME genwav.midi
         COMMAND "${CMAKE_COMMAND}"
                 -DGENWAV=$<TARGET_FILE:genwav>
                 -DMIDICHECK=$<TARGET_FILE:midicheck>
                 -DPIECE=${PROJECT_SOURCE_DIR}/scripts/guard/midi.gen
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DOUT=${PROJECT_BINARY_DIR}/genwav-midi.mid
                 -P "${PROJECT_SOURCE_DIR}/cmake/RunGenwavMidi.cmake")

if(THINK_GUI)
  add_test(NAME midioutcheck COMMAND midioutcheck)
endif()

if(THINK_GUI)
  # Needs the plugins, because "the channel loaded" means its DSP parsed. Makes
  # its own config directory and points HOME at it, so it neither reads nor
  # writes the preferences of whoever runs it.
  #
  # THINK_PATCH_PATH and THINK_DSP_PATH for the reason RunHarness.cmake gives at
  # length: without them the only thing left pointing at a corpus is the
  # compiled-in PATCH_PATH, and on a development machine that is answered by
  # whatever was last installed to /usr/local. This test was registered without
  # them and passed here and failed on every clean runner, which is the same way
  # round the patch gate got it wrong before.
  add_test(NAME configcheck
           COMMAND configcheck -p "${PROJECT_BINARY_DIR}/plugins/")

  set_tests_properties(configcheck PROPERTIES
      ENVIRONMENT "THINK_PATCH_PATH=${PROJECT_SOURCE_DIR}/patches;THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")
endif()

add_test(NAME themecheck COMMAND themecheck)

# Registered so the log names what was covered; the assertion already fired at
# compile time.
add_test(NAME includecheck COMMAND includecheck)

# Needs no corpus and no display -- it writes its own .dsp files.
add_test(NAME argtype
         COMMAND argtype -p "${PROJECT_BINARY_DIR}/plugins/")

add_test(NAME controllercheck COMMAND controllercheck)
add_test(NAME kernelcheck COMMAND kernelcheck)
add_test(NAME kernelfastcheck COMMAND kernelfastcheck)
add_test(NAME gamecheck COMMAND gamecheck)
add_test(NAME lifecheck COMMAND lifecheck)
add_test(NAME compilecheck
         COMMAND compilecheck -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${PROJECT_SOURCE_DIR}/dsp")
# THINK_DSP_PATH for the libraries the shipped effects use.
set_tests_properties(compilecheck PROPERTIES
                     ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")
add_test(NAME exprcheck
         COMMAND exprcheck -p "${PROJECT_BINARY_DIR}/plugins/")
set_tests_properties(exprcheck PROPERTIES
                     ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")
add_test(NAME historycheck
         COMMAND historycheck -p "${PROJECT_BINARY_DIR}/plugins/")
add_test(NAME motioncheck COMMAND motioncheck)
if(TARGET think_camera)
  add_test(NAME cameracheck COMMAND cameracheck)
endif()
add_test(NAME mutatecheck
         COMMAND mutatecheck -p "${PROJECT_BINARY_DIR}/plugins/"
                 -d "${PROJECT_SOURCE_DIR}/dsp")
add_test(NAME flockcheck
         COMMAND flockcheck -p "${PROJECT_BINARY_DIR}/plugins/")

# Needs the plugins and nothing else: its graphs are built in C++.
add_test(NAME statecheck
         COMMAND statecheck -p "${PROJECT_BINARY_DIR}/plugins/")
add_test(NAME windowlencheck
         COMMAND windowlencheck -p "${PROJECT_BINARY_DIR}/plugins/")
add_test(NAME loopargcheck
         COMMAND loopargcheck -p "${PROJECT_BINARY_DIR}/plugins/")
# nodeprobe checks a node's name before the plugin manager makes a path of
# it, whatever the MCP server in front of it checks.
add_test(NAME nodeprobe.name
         COMMAND nodeprobe -p "${PROJECT_BINARY_DIR}/plugins/" --node ../../x
                 -o "${PROJECT_BINARY_DIR}/nodeprobe.wav" --json -)
add_test(NAME nodeprobe.json
         COMMAND nodeprobe -p "${PROJECT_BINARY_DIR}/plugins/" --node osc::simple
                 -o "${PROJECT_BINARY_DIR}/nodeprobe.wav" --json "${PROJECT_BINARY_DIR}/no/such/dir/x.json")
set_tests_properties(nodeprobe.json PROPERTIES PASS_REGULAR_EXPRESSION "cannot write .*no/such/dir/x.json")
set_tests_properties(nodeprobe.name PROPERTIES
                     PASS_REGULAR_EXPRESSION "\"ok\":false,\"error\":\"--node ../../x: want a node's name")

# Needs the plugins and nothing else: it writes its own .dsp files.
add_test(NAME voicecheck
         COMMAND voicecheck -p "${PROJECT_BINARY_DIR}/plugins/")

# The effect path, plus every shipped effect graph as an argument -- they are
# the ones the note-playing gates skip, so this is where they are covered.
add_test(NAME fxcheck
         COMMAND fxcheck -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/echo.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/stutter.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/reverse.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/sweep.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/cassette.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/crush.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/dub.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/spring.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/autopan.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/tapestop.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/hall.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/chorus.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/ensemble.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/limiter.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/flanger.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/gate.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/phaser.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/rotary.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/vocoder.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/comp.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/space.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/shimmer.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/detune.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/granular.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/tapeloop.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/autotune.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/eq.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/freeze.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/blur.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/sieve.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/shift.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/fx/morph.dsp")
set_tests_properties(fxcheck PROPERTIES
                     ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")

if(THINK_GUI)
  # Needs no corpus and no display -- it draws to an image surface.
  add_test(NAME visualcheck
           COMMAND visualcheck -p "${PROJECT_BINARY_DIR}/plugins/")
endif()

# The .gen loader and the replay gate. Needs the composer plugins from the
# build tree and the shipped piece; no display, no audio, no main loop.
#
# THINK_DSP_PATH because a piece now carries its own instruments and the
# instrument check loads real graphs. Without it the only thing left pointing
# at a corpus is the compiled-in DSP_PATH, which on a development machine is
# answered by whatever was last installed to /usr/local -- the same way round
# the configcheck registration got it wrong.
#
# In four parts, run side by side by `ctest -j': run whole, it is the longest
# gate there is, and under the sanitizers the tail of the whole run.
set(GENCHECK_PARTS gencheck.presets gencheck.corpus gencheck.silent
                   gencheck.rest)

foreach(test IN LISTS GENCHECK_PARTS)
  string(REPLACE "gencheck." "" part "${test}")
  add_test(NAME ${test}
           COMMAND gencheck -p "${PROJECT_BINARY_DIR}/plugins/" --part ${part}
                   "${PROJECT_SOURCE_DIR}/gen/airports.gen")
endforeach()

set_tests_properties(${GENCHECK_PARTS} PROPERTIES
    ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")

# Every seeded piece in gen/, edited four times while it plays. THINK_DSP_PATH
# for gencheck's reason: the pieces carry their own instruments.
add_test(NAME editcheck
         COMMAND editcheck -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${PROJECT_SOURCE_DIR}/gen")

set_tests_properties(editcheck PROPERTIES
    ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")

# Needs the plugins and nothing else: it writes its own .dsp files, and the
# cases that matter -- a selector with a hole in it, a group of one -- are
# ones the shipped corpus is careful not to have.
add_test(NAME panelcheck
         COMMAND panelcheck -p "${PROJECT_BINARY_DIR}/plugins/")

# The corpus, because "no shipped file changed meaning" is the claim this
# extraction rests on; the fixtures run either way.
add_test(NAME patchcheck
         COMMAND patchcheck "${PROJECT_SOURCE_DIR}/patches")

# Needs no corpus, no plugins and no display -- it writes its own source text.
add_test(NAME lexcheck COMMAND lexcheck)

add_test(NAME hidblockcheck COMMAND hidblockcheck)
add_test(NAME hidmapcheck COMMAND hidmapcheck)
add_test(NAME hidloopcheck COMMAND hidloopcheck)
add_test(NAME namecheck
         COMMAND namecheck -p "${PROJECT_BINARY_DIR}/plugins/")
add_test(NAME signalcheck COMMAND signalcheck)
add_test(NAME templatecheck
         COMMAND templatecheck -p "${PROJECT_BINARY_DIR}/plugins/")
# The shipped libraries are its, swept one by one.
set_tests_properties(templatecheck PROPERTIES
                     ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")
add_test(NAME templatecheck.fuzz COMMAND templatecheck --fuzz 300)
add_test(NAME templatecheck.corpus
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:templatecheck>
                 -DEXTRA_ARGS=--corpus
                 -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 -P "${_runner}")
add_test(NAME envcheck
         COMMAND envcheck -p "${PROJECT_BINARY_DIR}/plugins/")
add_test(NAME widthcheck
         COMMAND widthcheck -p "${PROJECT_BINARY_DIR}/plugins/")
add_test(NAME scancheck
         COMMAND scancheck -p "${PROJECT_BINARY_DIR}/plugins/")
add_test(NAME videofilecheck COMMAND videofilecheck)
add_test(NAME videosynthcheck
         COMMAND videosynthcheck -p "${PROJECT_BINARY_DIR}/plugins/")
if(NOT THINK_FAST_MATH)
  add_test(NAME compiledcheck
           COMMAND compiledcheck -p "${PROJECT_BINARY_DIR}/plugins/"
                   -v "${PROJECT_SOURCE_DIR}/video/" -d "${PROJECT_SOURCE_DIR}/dsp/"
                   -c "${CMAKE_CURRENT_SOURCE_DIR}/compiled/"
                   -g "${THINK_RANDOM}/")
  set_tests_properties(compiledcheck PROPERTIES
                       ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")
endif()
add_test(NAME notebendcheck
         COMMAND notebendcheck -p "${PROJECT_BINARY_DIR}/plugins/")
add_test(NAME mpecheck
         COMMAND mpecheck -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${PROJECT_SOURCE_DIR}/dsp/violin.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/viola.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/cello.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/contrabass.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/violin_section.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/viola_section.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/cello_section.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/contrabass_section.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/violin_pizz.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/viola_pizz.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/cello_pizz.dsp"
                 "${PROJECT_SOURCE_DIR}/dsp/contrabass_pizz.dsp")
# The bowed patches' libraries.
set_tests_properties(mpecheck PROPERTIES
                     ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")
add_test(NAME routecheck
         COMMAND routecheck -p "${PROJECT_BINARY_DIR}/plugins/")
add_test(NAME hidpanecheck COMMAND hidpanecheck)
add_test(NAME sessioncheck COMMAND sessioncheck)
add_test(NAME hidcamcheck COMMAND hidcamcheck)
add_test(NAME hidhandcheck COMMAND hidhandcheck)
add_test(NAME phonecheck COMMAND phonecheck)
add_test(NAME hideditcheck COMMAND hideditcheck)
add_test(NAME hidformcheck COMMAND hidformcheck)
add_test(NAME boxcheck COMMAND boxcheck)
add_test(NAME hidcheck
         COMMAND hidcheck "${PROJECT_SOURCE_DIR}/scripts/hid/index-input.txt"
                          "${PROJECT_SOURCE_DIR}/scripts/hid/index-descriptors.txt"
                          "${PROJECT_SOURCE_DIR}/scripts/hid/index-imu.txt"
                          "${PROJECT_SOURCE_DIR}/scripts/hid/index-wireless.txt")

# The corpus, because "a row says what loading the file would have said" is a
# claim about the shipped graphs; the fixtures run either way. The plugins are
# for the half that loads.
add_test(NAME dspcatalog
         COMMAND dspcatalog -p "${PROJECT_BINARY_DIR}/plugins/"
                 "${PROJECT_SOURCE_DIR}/dsp")
# Its libraries are the corpus's.
set_tests_properties(dspcatalog PROPERTIES
                     ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")

# Needs the plugins, because what it compares is two runs of the real ones.
add_test(NAME hostcheck
         COMMAND hostcheck -p "${PROJECT_BINARY_DIR}/plugins/")

add_test(NAME dspprobe
         COMMAND "${CMAKE_COMMAND}"
                 -DHARNESS=$<TARGET_FILE:dspprobe>
                 -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                 -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                 -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                 -DMODE=dsp
                 -DEXTRA_ARGS=-q
                 -P "${_runner}")

if(THINK_GUI)
  # Needs a display for the same reason editorcheck does, and skips itself the
  # same way.
  add_test(NAME composercheck
           COMMAND composercheck -p "${PROJECT_BINARY_DIR}/plugins/"
                   "${PROJECT_SOURCE_DIR}/gen/airports.gen")

  # Same reason as gencheck: the window opens a piece that carries its own
  # instrument, and an instrument that cannot be found is a piece that does not
  # load.
  set_tests_properties(composercheck PROPERTIES
      ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")

  # No display wanted: the canvas is driven bare.
  add_test(NAME canvascheck
           COMMAND canvascheck -p "${PROJECT_BINARY_DIR}/plugins/")

  # Needs a display too. THINK_DSP_PATH for editorcheck's reason below: the
  # patch's .dsp is named bare and resolved against a corpus.
  add_test(NAME windowcheck
           COMMAND windowcheck -p "${PROJECT_BINARY_DIR}/plugins/"
                   "${PROJECT_SOURCE_DIR}/dsp/ts1.dsp")

  set_tests_properties(windowcheck PROPERTIES
      ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")

  # Skips itself, loudly, where there is no display -- see the comment in
  # editorcheck.cpp. CI runs the whole suite under xvfb-run so that it does not.
  add_test(NAME midiroutescheck
           COMMAND midiroutescheck -p "${PROJECT_BINARY_DIR}/plugins/")

  add_test(NAME controllerformcheck COMMAND controllerformcheck)

  add_test(NAME editorcheck
           COMMAND editorcheck -p "${PROJECT_BINARY_DIR}/plugins/"
                   "${PROJECT_SOURCE_DIR}/dsp/ts1.dsp")

  # THINK_DSP_PATH for the channel-effect panel: it loads dsp/fx/echo.dsp, and
  # without this the only thing left pointing at a corpus is the compiled-in
  # DSP_PATH, which on a development machine is answered by whatever was last
  # installed to /usr/local -- the same way round the configcheck registration
  # got it wrong.
  set_tests_properties(editorcheck PROPERTIES
      ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")

  # Alone under `ctest -j': both pump the main loop a fixed number of times
  # and then read what GTK mapped, and with every core busy a popover can be
  # built but not yet shown when composercheck looks.
  set_tests_properties(composercheck editorcheck windowcheck PROPERTIES
      RUN_SERIAL TRUE)

  set_tests_properties(dspmidi visualcheck editorcheck PROPERTIES TIMEOUT 900)
endif()

# What a few instruments cost, in instructions under Valgrind, against
# instrcount.json. The counts belong to the compiler as much as to the code,
# so the toolchain names the set it is held to; one with no counts skips,
# except in CI (instrcount.py says why). Not under a sanitizer,
# whose binaries Valgrind cannot run and whose counts would say nothing about
# a release build anyway.
find_package(Python3 COMPONENTS Interpreter)

if(Python3_Interpreter_FOUND AND NOT THINK_SANITIZE)
  # The processor, the flags and LTO too: an -O3 -march=native build, or
  # one for aarch64, which contracts into FMA, is another toolchain, and
  # compared with CI's numbers it would pass or fail for nothing.
  string(TOUPPER "${CMAKE_BUILD_TYPE}" _config)
  separate_arguments(_flags UNIX_COMMAND
                     "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_config}}")
  list(JOIN _flags " " _flags)
  string(CONCAT _toolchain
         "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} "
         "${CMAKE_SYSTEM_PROCESSOR} ${CMAKE_BUILD_TYPE} [${_flags}]")

  if(THINK_FAST_MATH)
    string(APPEND _toolchain " fast-math")
  endif()

  if(CMAKE_INTERPROCEDURAL_OPTIMIZATION OR
     CMAKE_INTERPROCEDURAL_OPTIMIZATION_${_config})
    string(APPEND _toolchain " lto")
  endif()

  set(_instrcount Python3::Interpreter
                  "${PROJECT_SOURCE_DIR}/scripts/instrcount.py"
                  --toolchain "${_toolchain}")
  add_test(NAME instrcount COMMAND ${_instrcount} "${PROJECT_BINARY_DIR}")

  # Five Valgrinds at once, one a workload.
  set_tests_properties(instrcount PROPERTIES SKIP_RETURN_CODE 77
                       PROCESSORS 5)

  # A target and not a test, because it writes a baseline; this build's
  # key is the one thing it needs and nobody should have to type.
  add_custom_target(instrcount-update
                    COMMAND ${_instrcount} --update "${PROJECT_BINARY_DIR}"
                    USES_TERMINAL)
  add_dependencies(instrcount-update dspbench plugins)

  # The corpus sounds as it did when corpushash.txt was written. dspcheck
  # holds a render to itself and dsplevel to the rails; neither notices a
  # change to libthink that makes every graph a different sound, such as
  # every channel of the mix reading out0. Held to a toolchain by the same
  # key as the counts, because a render differs in its last bits from one
  # compiler or libm to the next: the committed file is CI's, and a desktop
  # holds its own with `cmake --build BUILD --target corpushash-update'. A
  # change meant to sound different commits CI's new lines, the A side of
  # its failure, or the same target's output on the linux job's image.
  set(_corpushash "${CMAKE_COMMAND}"
                  -DHARNESS=$<TARGET_FILE:dsphash>
                  -DREFERENCE=${CMAKE_CURRENT_SOURCE_DIR}/corpushash.txt
                  -DLOCAL=${PROJECT_BINARY_DIR}/corpushash.txt
                  "-DKEY=${_toolchain}"
                  -DCORPUS=${PROJECT_SOURCE_DIR}/dsp
                  -DPLUGIN_DIR=${PROJECT_BINARY_DIR}/plugins/
                  -DDSP_PATH=${PROJECT_SOURCE_DIR}/dsp
                  -DMODE=dsp
                  "-DEXTRA_ARGS=-i ${PROJECT_SOURCE_DIR}/dsp/supersaw.dsp")
  add_test(NAME dsphash.reference COMMAND ${_corpushash} -P "${_runner}")
  set_tests_properties(dsphash.reference PROPERTIES
                       SKIP_REGULAR_EXPRESSION "SKIP  no reference")

  add_custom_target(corpushash-update
                    COMMAND ${_corpushash} -DUPDATE=ON -P "${_runner}"
                    USES_TERMINAL)
  add_dependencies(corpushash-update dsphash plugins)
endif()

set_tests_properties(dspcheck.dsp dspcheck.guard dspcheck.patch dsplevel dspblock
                     ringcheck dspprobe argtype
                     exprcheck statecheck voicecheck poolcheck fxcheck
                     ${GENCHECK_PARTS} panelcheck
                     dspsweep dspsweep.guard
                     genwav.nonfinite
                     PROPERTIES TIMEOUT 900)

# The longest gates, started first. With no timing history -- which a fresh CI
# runner never has -- `ctest -j' starts tests in declaration order, and these
# started late are the whole tail of the run, worst under the sanitizers.
set_tests_properties(${GENCHECK_PARTS} poolcheck editcheck mutatecheck
                     dspprobe statecheck templatecheck templatecheck.fuzz
                     dspsweep PROPERTIES
                     COST 1000)

# The two harnesses that build real widgets need LeakSanitizer told which
# leaks are the toolkit's. See scripts/lsan.supp for what is in it and what
# is deliberately left out; the short version is that a process which draws
# one frame and exits leaves fontconfig's caches and a software GL driver
# behind, and none of it is ours.
#
# Set here rather than in the CI workflow so that `-DTHINK_SANITIZE=address'
# behaves the same on a developer's machine as it does on a runner -- a gate
# that only passes in CI teaches people to stop running it locally. Only
# under the address sanitizer, so an ordinary run carries none of it.
#
# APPEND, not a second set_tests_properties. ENVIRONMENT is one list property,
# and setting it replaces whatever was there -- so this block used to delete
# the THINK_DSP_PATH composercheck was given above, and only under the
# sanitizer. The piece it opens carries its own instrument now, so the missing
# path meant the .dsp did not resolve, the piece did not load, and seven checks
# failed on the runner while every one of them passed locally. A gate that
# disagrees with CI about what it is testing is worse than no gate.
if(THINK_GUI AND THINK_SANITIZE MATCHES "address")
  foreach(_t composercheck editorcheck windowcheck midiroutescheck controllerformcheck)
    set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT
        "LSAN_OPTIONS=suppressions=${PROJECT_SOURCE_DIR}/scripts/lsan.supp")
  endforeach()
endif()

# The JSON the MCP server reads, a test per harness flag it uses, so a
# broken flag fails here where node or mcp/node_modules is missing too.
set(_fixture "${PROJECT_SOURCE_DIR}/mcp/test/fixture.gen")
add_test(NAME genwav.json
         COMMAND genwav -q -p "${PROJECT_BINARY_DIR}/plugins/" -s 2 --json -
                 --stems "${PROJECT_BINARY_DIR}/genwav-json-stems"
                 -o "${PROJECT_BINARY_DIR}/genwav-json.wav" "${_fixture}")
add_test(NAME genwav.check
         COMMAND genwav -p "${PROJECT_BINARY_DIR}/plugins/" --check --json -
                 "${_fixture}")
add_test(NAME dspnodes.json
         COMMAND dspnodes -p "${PROJECT_BINARY_DIR}/plugins/" --json)
add_test(NAME panelcheck.describe
         COMMAND panelcheck -p "${PROJECT_BINARY_DIR}/plugins/" --describe
                 "${PROJECT_SOURCE_DIR}/dsp/kit_tom.dsp")
set_tests_properties(genwav.json genwav.check PROPERTIES
  WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
  PASS_REGULAR_EXPRESSION "\"ok\":true")
set_tests_properties(dspnodes.json PROPERTIES
  PASS_REGULAR_EXPRESSION "\\[{\"node\":")
set_tests_properties(panelcheck.describe PROPERTIES
  PASS_REGULAR_EXPRESSION "\"folded\":")

# The MCP server (mcp/), driven over stdio the way a client drives it, against
# the harnesses this directory builds. Its SDK comes from npm, so like
# rollcheck it runs where `npm ci' has been run in mcp/ and says so where not.
find_program(THINK_NODE node)

# What a room, the relay and the SDK gather of each piece against what the
# native loader opens (gatherercheck.mjs). wasm/web/uses.js imports nothing,
# so node alone runs it.
# --files is an output of its own, quiet or not.
add_test(NAME genwav.files
         COMMAND genwav -p "${PROJECT_BINARY_DIR}/plugins/" -q -s 0.1 --files -
                 "${PROJECT_SOURCE_DIR}/gen/airports.gen")
set_tests_properties(genwav.files PROPERTIES
                     PASS_REGULAR_EXPRESSION "\"amb01.dsp\""
                     ENVIRONMENT "THINK_DSP_PATH=${PROJECT_SOURCE_DIR}/dsp")

if(THINK_NODE)
  add_test(NAME gatherercheck
           COMMAND ${THINK_NODE} "${PROJECT_SOURCE_DIR}/scripts/gatherercheck.mjs"
                   $<TARGET_FILE:genwav> "${PROJECT_BINARY_DIR}/plugins/")
endif()

if(NOT THINK_NODE OR NOT EXISTS "${PROJECT_SOURCE_DIR}/mcp/node_modules")
  message(STATUS
    "scripts: no node or no mcp/node_modules, so no mcp test. Run `npm ci' "
    "in mcp/ and configure again.")
else()
  add_test(NAME mcp
           COMMAND ${THINK_NODE} --test test/server.test.mjs test/tree.test.mjs
                   test/analyze.test.mjs
           WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/mcp")
  set_tests_properties(mcp PROPERTIES
    ENVIRONMENT "THINK_BUILD=${PROJECT_BINARY_DIR}"
    TIMEOUT 900)
endif()
