find_package(Threads REQUIRED)

europa_add_library(async
  SOURCES src/executor.cpp src/thread_pool.cpp src/strand.cpp
  DEPS    europa::base Threads::Threads
  TESTS   tests/executor_tests.cpp tests/task_tests.cpp)
