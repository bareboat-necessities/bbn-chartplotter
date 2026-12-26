include(CMakePackageConfigHelpers)
set(sdk_targets ChartEngine chart-camera chart-cache chart-data chart-feature-attributes
    chart-geodesics chart-platform chart-scheduler chart-serde chart-spatial-partition chart-sqlite)
foreach(lib chart-feature-store ChartEngineSDL ChartEngineVulkan chart-renderer chart-language)
    if(TARGET ${lib})
        list(APPEND sdk_targets ${lib})
    endif()
endforeach()
set(sdk_dir "${CMAKE_INSTALL_LIBDIR}/cmake/BBNChartEngine")
target_include_directories(ChartEngine PUBLIC "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
install(TARGETS ${sdk_targets} EXPORT BBNChartEngineTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Development)
install(DIRECTORY src/facade/include/bbn DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" COMPONENT Development)
install(EXPORT BBNChartEngineTargets NAMESPACE BBN:: DESTINATION "${sdk_dir}" COMPONENT Development)
configure_package_config_file(cmake/BBNChartEngineConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/BBNChartEngineConfig.cmake" INSTALL_DESTINATION "${sdk_dir}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/BBNChartEngineConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}" COMPATIBILITY ExactVersion)
install(FILES cmake/dependencies.cmake
    "${CMAKE_CURRENT_BINARY_DIR}/BBNChartEngineConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/BBNChartEngineConfigVersion.cmake" DESTINATION "${sdk_dir}" COMPONENT Development)
install(DIRECTORY docs/facade DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/bbn-chart-engine" COMPONENT Development)
install(DIRECTORY examples/ DESTINATION "${CMAKE_INSTALL_DATADIR}/bbn-chart-engine/examples" COMPONENT Examples
    FILES_MATCHING PATTERN "CMakeLists.txt" PATTERN "*.cpp" PATTERN "*.hpp" PATTERN "*.cmake")
