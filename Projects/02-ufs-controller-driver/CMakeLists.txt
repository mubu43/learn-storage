cmake_minimum_required(VERSION 3.16)
project(ufs_controller_driver LANGUAGES CXX)

# ---------------------------------------------------------------------------
#  Simulated UFS/eMMC host controller + driver stack.
#
#  Single self-contained executable that runs the driver against the simulated
#  controller. No external dependencies beyond a C++17 compiler and pthreads
#  (the controller runs on its own std::thread).
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

find_package(Threads REQUIRED)

add_executable(ufs_demo
  src/main.cpp
  src/ufs_controller.cpp
  src/ufs_driver.cpp
)
target_include_directories(ufs_demo PRIVATE include)
target_link_libraries(ufs_demo PRIVATE Threads::Threads)
