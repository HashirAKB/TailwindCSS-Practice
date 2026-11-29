# Microsoft DirectShow base classes (vendored from microsoft/Windows-classic-samples, MIT).
file(GLOB BC_SRC CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
# Not needed for a source filter; videoctl depends on DirectDraw helpers (ddmm.h) we do not vendor.
list(FILTER BC_SRC EXCLUDE REGEX "(videoctl|winctrl)\\.cpp$")
add_library(baseclasses STATIC ${BC_SRC})
target_include_directories(baseclasses PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(baseclasses PUBLIC _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_link_libraries(baseclasses PUBLIC strmiids quartz winmm msvfw32 comctl32 uuid ole32 oleaut32 advapi32 user32 gdi32)
if(MSVC)
  # Legacy code: not /permissive- clean, and full of benign warnings.
  target_compile_options(baseclasses PRIVATE /permissive /W0 /wd4996)
  set_target_properties(baseclasses PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()
