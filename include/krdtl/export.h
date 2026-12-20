#pragma once

// Cross-platform symbol visibility / DLL export macros
// Include this header in public APIs that need to be exported from the runtime DLL

#if defined(_WIN32) || defined(__CYGWIN__)
  #if defined(KRTDL_RUNTIME_EXPORTS)
    #define KRTDL_API __declspec(dllexport)
  #elif defined(KRTDL_STATIC_LIB)
    #define KRTDL_API
  #else
    #define KRTDL_API __declspec(dllimport)
  #endif
  #define KRTDL_API_LOCAL
#else
  #if __GNUC__ >= 4
    #define KRTDL_API __attribute__((visibility("default")))
    #define KRTDL_API_LOCAL __attribute__((visibility("hidden")))
  #else
    #define KRTDL_API
    #define KRTDL_API_LOCAL
  #endif
#endif

// For C linkage functions
#if defined(__cplusplus)
  #define KRTDL_C_API extern "C" KRTDL_API
#else
  #define KRTDL_C_API KRTDL_API
#endif