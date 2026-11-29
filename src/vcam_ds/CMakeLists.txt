add_library(vtc_ds SHARED vtc_ds.cpp vtc_ds.def)
target_link_libraries(vtc_ds PRIVATE baseclasses vtc_win)
set_target_properties(vtc_ds PROPERTIES OUTPUT_NAME $<IF:$<EQUAL:${CMAKE_SIZEOF_VOID_P},8>,vtc_ds,vtc_ds32>)
if(MSVC)
  target_compile_options(vtc_ds PRIVATE /W3 /permissive)  # base class headers are not /permissive- clean
endif()

# Self-contained smoke test: loads the registered filter into a graph and counts delivered samples.
add_executable(vtc_ds_smoke ds_smoke.cpp)
target_link_libraries(vtc_ds_smoke PRIVATE baseclasses vtc_win)
if(MSVC)
  target_compile_options(vtc_ds_smoke PRIVATE /W3 /permissive)
endif()
