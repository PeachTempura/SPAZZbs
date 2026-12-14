cmake_minimum_required(VERSION 3.28...3.30)

add_library(spazz-snow MODULE)
add_library(OBS::spazz-snow ALIAS spazz-snow)

target_sources(spazz-snow PRIVATE spazz-snow.c)

target_link_libraries(spazz-snow PRIVATE OBS::libobs $<$<PLATFORM_ID:Windows>:OBS::w32-pthreads>)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in spazz-snow.rc)
  target_sources(spazz-snow PRIVATE spazz-snow.rc)
endif()

set_target_properties_obs(spazz-snow PROPERTIES FOLDER plugins PREFIX "")
