include(CMakePackageConfigHelpers)
set(sdk_targets ChartEngine chart-pdf-export chart-camera chart-cache chart-data chart-feature-attributes
    chart-geodesics chart-platform chart-scheduler chart-serde chart-spatial-partition chart-sqlite)
foreach(lib chart-feature-store ChartEngineSDL ChartEngineVulkan chart-renderer chart-language ChartTools chart-ui-widgets ChartTestFixtures)
    if(TARGET ${lib})
        list(APPEND sdk_targets ${lib})
    endif()
endforeach()
set(sdk_dir "${CMAKE_INSTALL_LIBDIR}/cmake/chart_api")
target_include_directories(ChartEngine PUBLIC "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
install(TARGETS ${sdk_targets} EXPORT chart_apiTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Development)
install(DIRECTORY src/facade/include/chart_api DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" COMPONENT Development)
if(TARGET ChartTestFixtures)
    install(DIRECTORY tests/facade/include/chart_api/testing DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/chart_api" COMPONENT Development)
endif()
install(EXPORT chart_apiTargets NAMESPACE CHART_API:: DESTINATION "${sdk_dir}" COMPONENT Development)
file(RELATIVE_PATH SDK_RELATIVE_PREFIX "${CMAKE_CURRENT_BINARY_DIR}/${sdk_dir}" "${CMAKE_CURRENT_BINARY_DIR}")
configure_package_config_file(cmake/chart_apiConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/chart_apiConfig.cmake" INSTALL_DESTINATION "${sdk_dir}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/chart_apiConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}" COMPATIBILITY ExactVersion)
install(FILES cmake/dependencies.cmake
    "${CMAKE_CURRENT_BINARY_DIR}/chart_apiConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/chart_apiConfigVersion.cmake" DESTINATION "${sdk_dir}" COMPONENT Development)
install(DIRECTORY docs/facade DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/chart_api" COMPONENT Development)
install(DIRECTORY docs/routing DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/chart_api" COMPONENT Development)
install(FILES docs/weather.md docs/routing.md docs/packs.md DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/chart_api" COMPONENT Development)
install(DIRECTORY docs/images/weather DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/chart_api/images" COMPONENT Development)
install(DIRECTORY examples/ DESTINATION "${CMAKE_INSTALL_DATADIR}/chart_api/examples" COMPONENT Examples
    FILES_MATCHING PATTERN "CMakeLists.txt" PATTERN "*.cpp" PATTERN "*.hpp" PATTERN "*.cmake" PATTERN "/navigation.cpp" EXCLUDE)

set(sdk_assets "${CMAKE_INSTALL_DATADIR}/chart_api")
set(sdk_notices "${CMAKE_INSTALL_DATADIR}/doc/chart_api")
install(FILES "${TERRAIN_GRID_ASSET}" assets/gebco-2026-bootstrap.sqlite3 "${S101_CATALOGUE_ASSET}"
        DESTINATION "${sdk_assets}" COMPONENT ChartAssets)
install(FILES COPYING "${OPENBRIDGE_DIR}/OpenBridge-NOTICE.md" assets/GEBCO-NOTICE.md
        assets/FEATURE-PAYLOAD-NOTICE.md docs/OSEA-NOTICES.md docs/OSEA-DATA-PROVENANCE.md
        DESTINATION "${sdk_notices}" COMPONENT ChartAssets)
foreach(pair "assets/s101/LICENSE;s101-feature-catalogue" "${OPENBRIDGE_DIR}/LICENSE;openbridge"
             "src/third_party/osea/LICENSE;osea" "src/third_party/mapbox/LICENSE;mapbox-earcut"
             "src/legacy_cm93v2/NOTICE.md;cm93")
    list(GET pair 0 asset)
    list(GET pair 1 name)
    install(FILES "${asset}" DESTINATION "${sdk_notices}" COMPONENT ChartAssets RENAME "COPYING.${name}")
endforeach()
if(CHART_API_GDAL_ROOT)
    install(FILES "${CHART_API_GDAL_ROOT}/share/gdal/s57attributes.csv" "${CHART_API_GDAL_ROOT}/share/gdal/s57objectclasses.csv"
            DESTINATION "${sdk_assets}/gdal" COMPONENT ChartAssets)
    install(FILES "${CHART_API_GDAL_ROOT}/share/gdal/LICENSE.TXT" DESTINATION "${sdk_notices}" COMPONENT ChartAssets RENAME COPYING.gdal)
endif()
