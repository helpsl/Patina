# Toolchain for the WebAssembly module: an installed wasi-sdk (https://github.com/WebAssembly/wasi-sdk/releases; 25 is
# tried), named by WASI_SDK_PREFIX, a cache variable or an environment variable. Without one, 25 is fetched into the build
# folder, checked by its hash.
if(NOT WASI_SDK_PREFIX AND DEFINED ENV{WASI_SDK_PREFIX})
  set(WASI_SDK_PREFIX "$ENV{WASI_SDK_PREFIX}")
endif()
if(NOT WASI_SDK_PREFIX)
  if(CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    set(host arm64)
  else()
    set(host x86_64)
  endif()
  if(CMAKE_HOST_WIN32)
    string(APPEND host -windows)
  elseif(CMAKE_HOST_APPLE)
    string(APPEND host -macos)
  else()
    string(APPEND host -linux)
  endif()
  set(sha256_x86_64-linux 52640dde13599bf127a95499e61d6d640256119456d1af8897ab6725bcf3d89c)
  set(sha256_arm64-linux 47fccad8b2498f2239e05e1115c3ffc652bf37e7de2f88fb64b2d663c976ce2d)
  set(sha256_x86_64-macos 55e3ff3fee1a15678a16eeccba0129276c9f6be481bc9c283e7f9f65bf055c11)
  set(sha256_arm64-macos e1e529ea226b1db0b430327809deae9246b580fa3cae32d31c82dfe770233587)
  set(sha256_x86_64-windows ebd4868f95a6e764bf29283e3bdf54df0df3902a29737176da9c17da218b939b)
  if(NOT DEFINED sha256_${host})
    message(FATAL_ERROR "No wasi-sdk 25 for ${host}: set WASI_SDK_PREFIX to an installed one")
  endif()
  include(FetchContent)
  FetchContent_Populate(wasi_sdk
    URL https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-25/wasi-sdk-25.0-${host}.tar.gz
    URL_HASH SHA256=${sha256_${host}}
    SOURCE_DIR ${CMAKE_BINARY_DIR}/_deps/wasi-sdk
    SUBBUILD_DIR ${CMAKE_BINARY_DIR}/_deps/wasi-sdk-subbuild
    BINARY_DIR ${CMAKE_BINARY_DIR}/_deps/wasi-sdk-build
    QUIET)
  set(WASI_SDK_PREFIX ${CMAKE_BINARY_DIR}/_deps/wasi-sdk CACHE PATH "wasi-sdk" FORCE)
endif()
if(NOT EXISTS "${WASI_SDK_PREFIX}/share/cmake/wasi-sdk.cmake")
  message(FATAL_ERROR "Set WASI_SDK_PREFIX to an installed wasi-sdk")
endif()
# try_compile projects read this file again
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES WASI_SDK_PREFIX)
include(${WASI_SDK_PREFIX}/share/cmake/wasi-sdk.cmake)
