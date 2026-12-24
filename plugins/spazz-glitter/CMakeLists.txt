cmake_minimum_required(VERSION 3.28...3.30)

add_library(spazz-glitter MODULE)
add_library(OBS::spazz-glitter ALIAS spazz-glitter)

target_sources(spazz-glitter PRIVATE spazz-glitter.c)

target_link_libraries(spazz-glitter PRIVATE OBS::libobs $<$<PLATFORM_ID:Windows>:OBS::w32-pthreads>)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in spazz-glitter.rc)
  target_sources(spazz-glitter PRIVATE spazz-glitter.rc)
endif()

set_target_properties_obs(spazz-glitter PROPERTIES FOLDER plugins PREFIX "")
