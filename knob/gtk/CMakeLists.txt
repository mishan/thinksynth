# The knob for GTK4 (README.md): its rules, held to the web's, the widget, and
# a window to try it in.

add_library(turnknob STATIC Rules.cpp Draw.cpp TurnKnob.cpp)
target_include_directories(turnknob PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(turnknob PUBLIC PkgConfig::GTKMM)
# A fused multiply-add, which clang makes on arm64, rounds other than the web.
set_source_files_properties(Rules.cpp PROPERTIES
                            COMPILE_OPTIONS -ffp-contract=off)

if(THINK_BUILD_HARNESSES)
  foreach(name IN ITEMS try answers widgetcheck)
    add_executable(knob${name} ${name}.cpp)
    target_link_libraries(knob${name} PRIVATE turnknob)
  endforeach()

  add_test(NAME knobwidgetcheck COMMAND knobwidgetcheck)
  # The toolkit's own leaks, as for the application's windows.
  set_tests_properties(knobwidgetcheck PROPERTIES ENVIRONMENT
      "LSAN_OPTIONS=suppressions=${PROJECT_SOURCE_DIR}/scripts/lsan.supp")

  find_program(THINK_NODE node)
  if(THINK_NODE)
    # A seed of its own, so that a run that passed passes again.
    add_test(NAME knobgtkcheck
             COMMAND "${THINK_NODE}" "${PROJECT_SOURCE_DIR}/knob/gtkcheck.mjs"
                     $<TARGET_FILE:knobanswers> 1)
  endif()
endif()
