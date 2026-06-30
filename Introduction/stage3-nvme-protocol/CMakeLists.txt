cmake_minimum_required(VERSION 3.16)
project(stage3_nvme_protocol CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

add_executable(nvme_emu
    src/main.cpp
    src/nvme_controller.cpp
)
target_include_directories(nvme_emu PRIVATE include)

find_package(Threads REQUIRED)
target_link_libraries(nvme_emu PRIVATE Threads::Threads)
