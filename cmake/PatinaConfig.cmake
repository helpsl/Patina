# find_package(Patina): the target Patina::Patina, with its headers and the system's libraries it needs.
include(CMakeFindDependencyMacro)
find_dependency(Threads)
include(${CMAKE_CURRENT_LIST_DIR}/PatinaTargets.cmake)
