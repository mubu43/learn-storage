cmake_minimum_required(VERSION 3.16)
project(rtos_zerocopy_logger LANGUAGES CXX)

# ---------------------------------------------------------------------------
#  Zero-copy multi-threaded storage logger.
#
#  Builds the desktop simulation (std::thread stands in for RTOS tasks). The
#  same sources compile for FreeRTOS/Zephyr by replacing src/main.cpp's thread
#  creation with task creation -- the ring buffer and DMA writer are portable.
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)   # lock-free code is best judged optimized
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

find_package(Threads REQUIRED)

add_executable(rtlog
  src/main.cpp
  src/dma_writer.cpp
)
target_include_directories(rtlog PRIVATE include)
target_link_libraries(rtlog PRIVATE Threads::Threads)

# A ThreadSanitizer build is invaluable for validating the lock-free ring.
# Enable with: cmake -DENABLE_TSAN=ON ..
option(ENABLE_TSAN "Build with ThreadSanitizer" OFF)
if(ENABLE_TSAN)
  target_compile_options(rtlog PRIVATE -fsanitize=thread -g -O1)
  target_link_options(rtlog PRIVATE -fsanitize=thread)
endif()
