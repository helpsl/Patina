# Toolchain for the WebAssembly module: an installed wasi-sdk (https://github.com/WebAssembly/wasi-sdk/releases; 25 is
# tried), named by WASI_SDK_PREFIX, a cache variable or an environment variable.
if(NOT WASI_SDK_PREFIX AND DEFINED ENV{WASI_SDK_PREFIX})
  set(WASI_SDK_PREFIX "$ENV{WASI_SDK_PREFIX}")
endif()
if(NOT EXISTS "${WASI_SDK_PREFIX}/share/cmake/wasi-sdk.cmake")
  message(FATAL_ERROR "Set WASI_SDK_PREFIX to an installed wasi-sdk")
endif()
# try_compile projects read this file again
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES WASI_SDK_PREFIX)
include(${WASI_SDK_PREFIX}/share/cmake/wasi-sdk.cmake)
