cmake_minimum_required(VERSION 3.20)
project(rinha_backend_cpp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(ZLIB REQUIRED)

add_executable(rinha src/main.cpp)
target_compile_options(rinha PRIVATE -O3 -march=x86-64 -flto -fno-rtti -DNDEBUG -Wall -Wextra -Wpedantic)
target_link_options(rinha PRIVATE -flto -static-libstdc++ -static-libgcc)
target_link_libraries(rinha PRIVATE ZLIB::ZLIB)
