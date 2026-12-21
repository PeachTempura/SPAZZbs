cmake_minimum_required(VERSION 3.28...3.30)

add_library(spazz-news MODULE)
add_library(OBS::spazz-news ALIAS spazz-news)

target_sources(spazz-news PRIVATE spazz-news.c)

target_link_libraries(spazz-news PRIVATE OBS::libobs $<$<PLATFORM_ID:Windows>:OBS::w32-pthreads>)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in spazz-news.rc)
  target_sources(spazz-news PRIVATE spazz-news.rc)
endif()

set_target_properties_obs(spazz-news PROPERTIES FOLDER plugins PREFIX "")
