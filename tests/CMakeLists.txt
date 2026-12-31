cmake_minimum_required(VERSION 3.28...3.30)

# A project of its own on purpose: atom-core needs neither OBS nor Qt, so neither does testing it.
project(atom-core-tests LANGUAGES CXX)

enable_testing()

add_library(
  atom-core
  STATIC
  ../src/atom-core/atom-config.cpp
  ../src/atom-core/atom-modulation.cpp
  ../src/atom-core/atom-modules.cpp
  ../src/atom-core/atom-presets.cpp
  ../src/atom-core/atom-system.cpp
  ../src/atom-core/atom-value.cpp
  ../src/atom-core/atom-visual.cpp
)
target_include_directories(atom-core PUBLIC ../src)
target_compile_features(atom-core PUBLIC cxx_std_17)

add_executable(atom-core-tests atom-core-tests.cpp)
target_link_libraries(atom-core-tests PRIVATE atom-core)
add_test(NAME atom-core-tests COMMAND atom-core-tests)

# Per-frame cost of the simulation, the evaluator and modulation. Not a test: run it by hand, in
# a release configuration, before and after touching a hot path.
add_executable(atom-core-bench atom-core-bench.cpp)
target_link_libraries(atom-core-bench PRIVATE atom-core)
