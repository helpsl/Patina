cmake_minimum_required(VERSION 3.25)
project(PatinaPlugin LANGUAGES CXX)

# A release's zip, unpacked, used as a host's plugin would: linked into a shared library, which a program that knows
# nothing of Patina loads and calls.
#   cmake -S tests/plugin -B DIR -DPatina_DIR=<the zip's folder>/lib/cmake/Patina && cmake --build DIR && ctest --test-dir DIR

find_package(Patina REQUIRED CONFIG)
find_package(Threads REQUIRED)

add_library(plugin MODULE plugin.cpp)
target_link_libraries(plugin PRIVATE Patina::Patina)
target_include_directories(plugin PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)   # (baked_part.hpp)
if(CMAKE_SYSTEM_NAME MATCHES "Linux|Android")
  # (nothing missing, and no code that has to be changed where it is loaded)
  target_link_options(plugin PRIVATE LINKER:-z,defs LINKER:-z,text)
endif()

if(NOT ANDROID)   # (there, that it links: the machine that builds it can't load it)
  add_executable(host host.cpp)
  target_link_libraries(host PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
  enable_testing()
  add_test(NAME patina_plugin COMMAND host $<TARGET_FILE:plugin>)
endif()
