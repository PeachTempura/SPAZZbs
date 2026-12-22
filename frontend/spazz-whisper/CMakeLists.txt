# SPAZZbs voice commands: whisper.cpp (speech to text, runs on this PC).
# Built here, in its own directory, so OBS's own build settings (UNICODE,
# warnings as errors) don't get applied to someone else's code.

include(FetchContent)

get_property(_spazz_defs DIRECTORY PROPERTY COMPILE_DEFINITIONS)
list(REMOVE_ITEM _spazz_defs UNICODE _UNICODE)
set_property(DIRECTORY PROPERTY COMPILE_DEFINITIONS "${_spazz_defs}")

block(SCOPE_FOR VARIABLES)
  set(CMAKE_COMPILE_WARNING_AS_ERROR OFF)
  # whisper.cpp asks for CMake 3.5 behaviour, where option() throws away a
  # plain variable, so without this policy it ignores BUILD_SHARED_LIBS and
  # makes a whisper.dll that never gets packaged.
  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
  set(BUILD_SHARED_LIBS OFF)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(WHISPER_BUILD_SERVER OFF CACHE BOOL "" FORCE)
  set(WHISPER_CURL OFF CACHE BOOL "" FORCE)
  set(WHISPER_SDL2 OFF CACHE BOOL "" FORCE)
  set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
  set(GGML_AVX ON CACHE BOOL "" FORCE)
  set(GGML_AVX2 ON CACHE BOOL "" FORCE)
  set(GGML_FMA ON CACHE BOOL "" FORCE)
  set(GGML_F16C ON CACHE BOOL "" FORCE)
  set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
  set(GGML_BACKEND_DL OFF CACHE BOOL "" FORCE)
  set(GGML_CPU_ALL_VARIANTS OFF CACHE BOOL "" FORCE)
  set(GGML_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(GGML_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

  FetchContent_Declare(
    spazz_whisper
    GIT_REPOSITORY https://github.com/ggml-org/whisper.cpp.git
    GIT_TAG v1.9.6
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL
  )
  FetchContent_MakeAvailable(spazz_whisper)
endblock()

# It has to end up inside SPAZZbs.exe
foreach(_spazz_lib IN ITEMS whisper ggml ggml-base ggml-cpu)
  if(TARGET ${_spazz_lib})
    get_target_property(_spazz_type ${_spazz_lib} TYPE)
    if(NOT _spazz_type STREQUAL "STATIC_LIBRARY")
      message(FATAL_ERROR "${_spazz_lib} must be a static library, but it is ${_spazz_type}")
    endif()
  endif()
endforeach()
