cmake_minimum_required(VERSION 3.28...3.30)

add_library(spazz-voice MODULE)
add_library(OBS::spazz-voice ALIAS spazz-voice)

target_sources(spazz-voice PRIVATE spazz-voice.c voice-dsp.c voice-dsp.h)

target_link_libraries(spazz-voice PRIVATE OBS::libobs $<$<PLATFORM_ID:Windows>:OBS::w32-pthreads>)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in spazz-voice.rc)
  target_sources(spazz-voice PRIVATE spazz-voice.rc)
endif()

set_target_properties_obs(spazz-voice PROPERTIES FOLDER plugins PREFIX "")
