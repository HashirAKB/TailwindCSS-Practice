add_subdirectory(${CMAKE_SOURCE_DIR}/third_party/imgui ${CMAKE_BINARY_DIR}/third_party/imgui)

add_executable(vtc_controller WIN32
  main.cpp frame_sink.cpp settings.cpp dialogs.cpp playlist_io.cpp util.cpp audio_out.cpp)
target_include_directories(vtc_controller PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(vtc_controller PRIVATE NOMINMAX)
target_link_libraries(vtc_controller PRIVATE vtc_decoder vtc_win imgui ole32 oleaut32 shell32 shlwapi uuid avrt winmm user32 gdi32)
if(MSVC)
  target_compile_options(vtc_controller PRIVATE /W4 /wd4100)
endif()

# Copy FFmpeg runtime DLLs next to the controller.
add_custom_command(TARGET vtc_controller POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${VTC_FFMPEG_DLLS} $<TARGET_FILE_DIR:vtc_controller>
  COMMAND_EXPAND_LISTS)
