europa_add_library(events
  SOURCES src/event_bus.cpp
  DEPS    europa::base europa::async
  TESTS   tests/event_bus_tests.cpp)
