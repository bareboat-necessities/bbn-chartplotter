cmake_minimum_required(VERSION 3.25)
project(bbn-chartplotter VERSION 0.1.0
    DESCRIPTION "Vulkan chartplotter for NOAA electronic navigational charts"
    HOMEPAGE_URL "https://github.com/bareboat-necessities/bbn-chartplotter"
    LANGUAGES CXX)

# A plain `cmake -B build` should still produce an optimised chartplotter.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(CTest)
include(GNUInstallDirs)
find_package(PkgConfig REQUIRED)
find_package(Vulkan REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(Threads REQUIRED)
find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)
pkg_check_modules(CHART_DATA REQUIRED IMPORTED_TARGET
    gdal>=3.6 geos>=3.10 libcurl>=7.68 libarchive libxml-2.0 cairo libpng)
pkg_check_modules(SDL REQUIRED IMPORTED_TARGET sdl2>=2.0.18)
pkg_check_modules(CATALOGUE REQUIRED IMPORTED_TARGET librsvg-2.0 lua5.4)
pkg_check_modules(PDF REQUIRED IMPORTED_TARGET cairo-pdf)
pkg_check_modules(ZSTD REQUIRED IMPORTED_TARGET libzstd)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
add_compile_options(-Wall -Wextra -Wpedantic)

set(SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
foreach(SHADER chart.vert chart.frag raster.vert raster.frag relief.vert relief.frag)
    string(REPLACE "." "_" SYMBOL "${SHADER}")
    set(SPV "${SHADER_DIR}/${SHADER}.spv")
    set(HEADER "${SHADER_DIR}/${SYMBOL}_spv.hpp")
    set(INPUT "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${SHADER}")
    add_custom_command(
        OUTPUT "${HEADER}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${SHADER_DIR}"
        COMMAND "${GLSLANG_VALIDATOR}" -V --target-env vulkan1.0 -o "${SPV}" "${INPUT}"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${SPV}" "-DOUTPUT=${HEADER}"
            "-DSYMBOL=${SYMBOL}_spv" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_spirv.cmake"
        DEPENDS "${INPUT}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_spirv.cmake"
        BYPRODUCTS "${SPV}"
        VERBATIM)
    list(APPEND SHADER_HEADERS "${HEADER}")
endforeach()

# NOAA VDatum separation grids built into the relief datum model.
file(GLOB DATUM_GRIDS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/data/datum/*.vgrid")
list(SORT DATUM_GRIDS)
set(DATUM_GRID_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/datum_grids.hpp")
add_custom_command(
    OUTPUT "${DATUM_GRID_HEADER}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
    COMMAND "${CMAKE_COMMAND}" "-DINPUTS=${DATUM_GRIDS}" "-DOUTPUT=${DATUM_GRID_HEADER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_datum_grids.cmake"
    DEPENDS ${DATUM_GRIDS} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_datum_grids.cmake"
    VERBATIM)

# S-101 portrayal engine: reads S-57 cells and runs the IHO catalogue's rules.
set(PORTRAYAL_SOURCES
    src/portrayal/chart1_instructions.cpp src/portrayal/chart1_patterns.cpp src/portrayal/chart1_scene.cpp
    src/portrayal/enc.cpp
    src/portrayal/feature_info.cpp src/portrayal/palette.cpp src/portrayal/point_portrayal.cpp
    src/portrayal/portrayal.cpp src/portrayal/portrayal_dates.cpp src/portrayal/safety_edges.cpp)
# Terrain sampling: elevation rasters and ENC soundings, contours and land areas.
set(TERRAIN_SOURCES
    src/terrain/elevation_raster.cpp src/terrain/enc_features.cpp src/terrain/terrain.cpp)

add_library(chart-data STATIC
    ${PORTRAYAL_SOURCES}
    ${TERRAIN_SOURCES}
    src/core/navigation.cpp
    src/util/cache_file.cpp src/util/gdal_registration.cpp src/util/png_snapshot.cpp src/util/zstd_codec.cpp
    src/scheduler/scheduler.cpp src/scheduler/worker_pool.cpp
    src/downloader/downloads.cpp src/downloader/enc_archive.cpp src/downloader/enc_sources.cpp
    src/downloader/http_fetch.cpp
    src/noaa/noaa_catalog.cpp src/noaa/noaa_cell.cpp src/noaa/noaa_raster.cpp
    src/enc/catalogue.cpp src/enc/enc.cpp src/enc/enc_signals.cpp src/enc/enc_text.cpp
    src/charts/cache.cpp src/charts/cache_pruning.cpp src/charts/chart_plan.cpp src/charts/charts.cpp
    src/relief/enc_relief.cpp src/relief/relief_coast.cpp src/relief/relief_loader.cpp
    src/relief/relief_mesh.cpp src/relief/relief_profile.cpp src/relief/vertical_datum.cpp
    "${DATUM_GRID_HEADER}")
target_include_directories(chart-data PUBLIC src PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(chart-data PRIVATE PkgConfig::CHART_DATA PkgConfig::CATALOGUE PkgConfig::ZSTD OpenSSL::Crypto
    Threads::Threads)

# Bump the mesh generation when the stored format, projection or portrayal changes.
set(CACHE_VERSION "s57-catalogue-4")
target_compile_definitions(chart-data PRIVATE "CHART_CACHE_VERSION=\"${CACHE_VERSION}\"")
# Bump the relief mesh generation when relief sampling or meshing changes.
set(RELIEF_MESH_VERSION "relief-mesh-3")
target_compile_definitions(chart-data PRIVATE "RELIEF_MESH_VERSION=\"${RELIEF_MESH_VERSION}\"")

add_library(chart-renderer STATIC src/render/renderer.cpp ${SHADER_HEADERS})
target_include_directories(chart-renderer PRIVATE "${SHADER_DIR}")
target_link_libraries(chart-renderer PUBLIC chart-data Threads::Threads Vulkan::Vulkan PkgConfig::SDL)

add_executable(chartplotter src/app/main.cpp src/app/background_loader.cpp src/app/noaa_view_loader.cpp
    src/app/palette_loader.cpp)
target_link_libraries(chartplotter PRIVATE chart-renderer)

# Vector PDF export of portrayed charts: paper layout, chart furniture and tables.
add_library(chart-pdf-export STATIC
    src/pdf/chart_furniture_data.cpp src/pdf/chart_reference_services.cpp src/pdf/pdf_caution_notes.cpp
    src/pdf/pdf_chart_furniture.cpp src/pdf/pdf_export.cpp src/pdf/pdf_graticule.cpp src/pdf/pdf_isogonic.cpp
    src/pdf/pdf_symbols.cpp src/pdf/pdf_tide_tables.cpp src/pdf/scene_cache.cpp)
target_link_libraries(chart-pdf-export
    PUBLIC chart-data PkgConfig::PDF
    PRIVATE PkgConfig::CHART_DATA PkgConfig::CATALOGUE OpenSSL::Crypto)

# Prepared PDF scenes are reused while the sources that build them are unchanged.
set(SCENE_INPUTS
    src/portrayal/scene.hpp src/portrayal/enc.cpp src/portrayal/feature_names.hpp
    src/portrayal/chart_projection.hpp src/portrayal/chart1_scene.cpp src/portrayal/safety_edges.cpp
    src/portrayal/safety_edges.hpp src/portrayal/point_portrayal.cpp src/portrayal/chart1_instructions.cpp
    src/portrayal/chart1_instructions.hpp src/portrayal/chart1_patterns.cpp src/portrayal/chart1_patterns.hpp
    src/portrayal/portrayal.cpp src/portrayal/portrayal.hpp src/portrayal/portrayal_bundle.hpp
    src/portrayal/palette.cpp src/portrayal/palette.hpp src/portrayal/feature_info.cpp
    src/portrayal/portrayal_settings.hpp src/portrayal/portrayal_dates.cpp src/portrayal/portrayal_dates.hpp)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SCENE_INPUTS})
foreach(INPUT IN LISTS SCENE_INPUTS)
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${INPUT}" INPUT_HASH)
    string(APPEND SCENE_INPUT_HASHES "${INPUT_HASH}")
endforeach()
string(SHA256 SCENE_VERSION "${SCENE_INPUT_HASHES}")

add_executable(chart-pdf src/pdf/chart_pdf.cpp)
target_link_libraries(chart-pdf PRIVATE chart-pdf-export PkgConfig::CHART_DATA)
target_compile_definitions(chart-pdf PRIVATE "CHART_SCENE_VERSION=\"${SCENE_VERSION}\"")

# Opt-in offline relief benchmark: cmake --build build --target relief-bench
add_executable(relief-bench EXCLUDE_FROM_ALL tools/relief_bench.cpp)
target_link_libraries(relief-bench PRIVATE chart-data)

install(TARGETS chartplotter chart-pdf RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES COPYING COPYING.LESSER DESTINATION "${CMAKE_INSTALL_DOCDIR}")

set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGE_CONTACT "Bareboat Necessities <mgrouch@users.noreply.github.com>")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION science)
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/COPYING.LESSER")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS "ca-certificates, fonts-dejavu-core")
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "mesa-vulkan-drivers")
include(CPack)

if(BUILD_TESTING)
    add_executable(chart-tests tests/chart_tests.cpp)
    target_link_libraries(chart-tests PRIVATE chart-data)
    add_test(NAME chart-tests COMMAND chart-tests)
    add_executable(enc-signals-tests tests/enc_signals_tests.cpp)
    target_link_libraries(enc-signals-tests PRIVATE chart-data PkgConfig::CHART_DATA)
    add_test(NAME enc-signals-tests COMMAND enc-signals-tests)
    add_executable(enc-features-tests tests/enc_features_tests.cpp)
    target_link_libraries(enc-features-tests PRIVATE chart-data PkgConfig::CHART_DATA)
    add_test(NAME enc-features-tests COMMAND enc-features-tests)
    add_executable(relief-tests tests/relief_tests.cpp)
    target_link_libraries(relief-tests PRIVATE chart-data PkgConfig::CHART_DATA)
    add_test(NAME relief-tests COMMAND relief-tests)
    add_executable(relief-datum-tests tests/relief_datum_tests.cpp)
    target_link_libraries(relief-datum-tests PRIVATE chart-data PkgConfig::CHART_DATA)
    add_test(NAME relief-datum-tests COMMAND relief-datum-tests)
    add_executable(relief-render-tests tests/relief_render_tests.cpp)
    target_link_libraries(relief-render-tests PRIVATE chart-renderer)
    add_executable(scheduler-tests tests/scheduler_tests.cpp)
    target_link_libraries(scheduler-tests PRIVATE chart-data Threads::Threads)
    add_test(NAME scheduler-tests COMMAND scheduler-tests)
    set_tests_properties(scheduler-tests PROPERTIES TIMEOUT 15)
    add_executable(chart-plan-tests tests/chart_plan_tests.cpp)
    target_link_libraries(chart-plan-tests PRIVATE chart-data)
    add_test(NAME chart-plan-tests COMMAND chart-plan-tests)
    set_tests_properties(chart-plan-tests PROPERTIES TIMEOUT 15)
endif()
