add_executable(rocky_benchmark rocky_benchmark.cpp)
target_link_libraries(rocky_benchmark PRIVATE rocky)
install(TARGETS rocky_benchmark RUNTIME DESTINATION bin)
set_target_properties(rocky_benchmark PROPERTIES FOLDER "apps")

add_executable(rocky_dem_benchmark rocky_dem_benchmark.cpp)
target_link_libraries(rocky_dem_benchmark PRIVATE rocky)
install(TARGETS rocky_dem_benchmark RUNTIME DESTINATION bin)
set_target_properties(rocky_dem_benchmark PROPERTIES FOLDER "apps")
