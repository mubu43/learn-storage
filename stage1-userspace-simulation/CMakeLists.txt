cmake_minimum_required(VERSION 3.16)
project(stage1_userspace_simulation CXX)

# std::jthread and std::stop_token require C++20.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

add_executable(storage_sim
    src/main.cpp
    src/block_device.cpp
    src/ftl.cpp
    src/io_queue.cpp
)
target_include_directories(storage_sim PRIVATE include)

# Worker threads need the platform threading library.
find_package(Threads REQUIRED)
target_link_libraries(storage_sim PRIVATE Threads::Threads)
