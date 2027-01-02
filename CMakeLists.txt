cmake_minimum_required(VERSION 3.25)
project(chart_api VERSION 0.1.0
    DESCRIPTION "Vulkan chartplotter for NOAA electronic navigational charts"
    HOMEPAGE_URL "https://github.com/bareboat-necessities/bbn-chartplotter"
    LANGUAGES CXX)

# A plain `cmake -B build` should still produce an optimised chartplotter.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(CTest)
include(GNUInstallDirs)
# Keep the existing distribution package name and its installed file locations.
set(chartplotter_package_name "bbn-chartplotter")
if(NOT "$CACHE{CMAKE_INSTALL_DOCDIR}" AND
   CMAKE_INSTALL_DOCDIR STREQUAL "${CMAKE_INSTALL_DATAROOTDIR}/doc/${PROJECT_NAME}")
    set(CMAKE_INSTALL_DOCDIR "${CMAKE_INSTALL_DATAROOTDIR}/doc/${chartplotter_package_name}")
endif()
find_package(Threads REQUIRED)
option(CHART_API_BUILD_CHARTPLOTTER "Build the chartplotter and associated tools" ON)
option(CHART_API_BUILD_ENGINE "Build the chart engine" ON)
option(CHART_API_BUILD_VIEWER_UI "Build the reference controls" ${CHART_API_BUILD_CHARTPLOTTER})
option(CHART_API_BUILD_SDL_ADAPTER "Build the SDL window adapter" ON)
option(CHART_API_BUILD_VULKAN_ADAPTER "Build Vulkan composition support" ${CHART_API_BUILD_SDL_ADAPTER})
option(CHART_API_BUILD_EXAMPLES "Build the SDK examples" OFF)
option(CHART_API_BUILD_TESTS "Build chart API tests" ${BUILD_TESTING})
option(CHART_API_CAMERA_ONLY "Build only the lightweight camera, navigation and event core" OFF)
set(SDK_DEFAULT ON)
if(CHART_API_BUILD_CHARTPLOTTER)
    set(SDK_DEFAULT OFF)
endif()
option(CHART_API_INSTALL_SDK "Install headers, libraries and CMake package" ${SDK_DEFAULT})
if(NOT CHART_API_BUILD_ENGINE)
    if(CHART_API_BUILD_CHARTPLOTTER)
        message(FATAL_ERROR "The viewer requires CHART_API_BUILD_ENGINE")
    endif()
    return()
endif()
if(NOT CHART_API_BUILD_TESTS)
    set(BUILD_TESTING OFF)
endif()
if(CHART_API_BUILD_CHARTPLOTTER AND (NOT CHART_API_BUILD_VIEWER_UI OR NOT CHART_API_BUILD_SDL_ADAPTER))
    message(FATAL_ERROR "The chartplotter requires the viewer UI and SDL adapter")
endif()
if(CHART_API_BUILD_VULKAN_ADAPTER AND NOT CHART_API_BUILD_SDL_ADAPTER)
    message(FATAL_ERROR "Vulkan composition requires the SDL adapter")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    # UTF-8 sources, standard preprocessor and __cplusplus, large objects,
    # and GCC's default constexpr evaluation budget for the static tables.
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/W3;/utf-8;/bigobj;/Zc:__cplusplus;/Zc:preprocessor;/Zc:inline;/constexpr:steps33554432>"
        # Implicit narrowing (C4244, C4267, C4305) and unsigned negation (C4146) are intended in many places.
        "$<$<COMPILE_LANGUAGE:CXX>:/wd4244;/wd4267;/wd4305;/wd4146>")
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
else()
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic>")
endif()
if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN SDL_MAIN_HANDLED _WIN32_WINNT=0x0A00)
endif()

set(CHART_API_SANITIZER "none" CACHE STRING "Runtime instrumentation: none, address-undefined, or thread")
set_property(CACHE CHART_API_SANITIZER PROPERTY STRINGS none address-undefined thread)
if(NOT CHART_API_SANITIZER STREQUAL "none")
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
        message(FATAL_ERROR "CHART_API_SANITIZER requires GCC or Clang")
    endif()
    if(CHART_API_SANITIZER STREQUAL "address-undefined")
        set(SANITIZER_FLAGS -fsanitize=address,undefined -fno-sanitize-recover=undefined)
    elseif(CHART_API_SANITIZER STREQUAL "thread")
        set(SANITIZER_FLAGS -fsanitize=thread)
    else()
        message(FATAL_ERROR "Unknown CHART_API_SANITIZER: ${CHART_API_SANITIZER}")
    endif()
    add_compile_options(${SANITIZER_FLAGS} -fno-omit-frame-pointer -O1 -g1)
    add_link_options(${SANITIZER_FLAGS})
endif()

add_library(chart-scheduler STATIC src/scheduler/scheduler.cpp)
target_include_directories(chart-scheduler PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")
target_link_libraries(chart-scheduler PUBLIC Threads::Threads)

add_library(chart-camera STATIC src/core/navigation.cpp src/core/coordinates.cpp)
target_include_directories(chart-camera PRIVATE src)
add_subdirectory(src/facade)
target_link_libraries(ChartEngine PRIVATE chart-camera)
if(CHART_API_CAMERA_ONLY)
    target_compile_definitions(ChartEngine PUBLIC CHART_API_CHART_CAMERA_ONLY)
    return()
endif()

find_package(PkgConfig REQUIRED)
find_package(Vulkan REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(LibLZMA REQUIRED)
find_package(SQLite3 REQUIRED)
find_path(NLOHMANN_INCLUDE_DIR nlohmann/json.hpp REQUIRED)
find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)
include(cmake/dependencies.cmake)

# The native HDF5 fast path pins a Linux file via /proc/self/fd.
# Other platforms use the existing GDAL window reader.
if(NOT WIN32)
    pkg_check_modules(TERRAIN_HDF5 QUIET IMPORTED_TARGET hdf5-serial)
endif()

option(OSEA_GERMAN_SOUNDINGS "Enable historical German OSEA point surveys (independent of contours)" OFF)
if(OSEA_GERMAN_SOUNDINGS)
    set_property(SOURCE src/downloader/osea_catalog.cpp src/enc/osea.cpp src/charts/loading/generation_inputs.cpp tests/osea_tests.cpp
                 APPEND PROPERTY COMPILE_DEFINITIONS OSEA_GERMAN_SOUNDINGS=1)
endif()
option(CHART_API_TCD "Enable local XTide reference tide calculations with libtcd" OFF)
option(CHART_API_FEATURE_DATABASE "Build the SQLite chart feature database when SQLite3 is available" ON)
option(CHART_API_CLI_SMOKE_TESTS "Enable the chartplotter CLI smoke test with Python and Xvfb" OFF)

set(SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
foreach(SHADER chart.vert solid.vert uniform.vert glyph.vert chart.frag raster.vert raster.frag terrain.vert terrain.frag
               chain.vert chain.frag night.vert night.frag radar.vert radar.frag)
    string(REPLACE "." "_" SYMBOL "${SHADER}")
    set(SPV "${SHADER_DIR}/${SHADER}.spv")
    set(HEADER "${SHADER_DIR}/${SYMBOL}_spv.hpp")
    set(INPUT "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${SHADER}")
    set(SHADER_DEFINES)
    if(SHADER MATCHES "^(solid|uniform|glyph)[.]vert$")
        string(TOUPPER "${CMAKE_MATCH_1}" VERTEX_FORMAT)
        set(INPUT "${CMAKE_CURRENT_SOURCE_DIR}/shaders/chart.vert")
        set(SHADER_DEFINES "-DFORMAT_${VERTEX_FORMAT}=1")
    endif()
    add_custom_command(
        OUTPUT "${HEADER}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${SHADER_DIR}"
        COMMAND "${GLSLANG_VALIDATOR}" ${SHADER_DEFINES} -V --target-env vulkan1.0 -o "${SPV}" "${INPUT}"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${SPV}" "-DOUTPUT=${HEADER}"
            "-DSYMBOL=${SYMBOL}_spv" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_spirv.cmake"
        DEPENDS "${INPUT}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_spirv.cmake"
        BYPRODUCTS "${SPV}"
        VERBATIM)
    list(APPEND SHADER_HEADERS "${HEADER}")
endforeach()

set(WORLD_COASTLINE_ASSET "${CMAKE_CURRENT_SOURCE_DIR}/assets/ne_50m_land.geojson")
set(WORLD_COASTLINE_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/world_coastline_data.hpp")
add_executable(build-world-coastline tools/build_world_coastline.cpp)
target_include_directories(build-world-coastline PRIVATE src)
target_link_libraries(build-world-coastline PRIVATE deps::chart-data)
add_custom_command(
    OUTPUT "${WORLD_COASTLINE_HEADER}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
    COMMAND build-world-coastline "${WORLD_COASTLINE_ASSET}" "${WORLD_COASTLINE_HEADER}"
    DEPENDS build-world-coastline "${WORLD_COASTLINE_ASSET}"
    VERBATIM)

set(NATIVE_ENC_SOURCES
    src/portrayal/native_enc/associations.cpp
    src/portrayal/native_enc/depth_and_spool.cpp
    src/portrayal/native_enc/geometry_areas.cpp
    src/portrayal/native_enc/geometry_lines.cpp
    src/portrayal/native_enc/geometry_points.cpp
    src/portrayal/native_enc/geometry_reader.cpp
    src/portrayal/native_enc/geometry_safety.cpp
    src/portrayal/native_enc/record_reader.cpp
    src/portrayal/native_enc/styles.cpp
    src/portrayal/native_enc/community.cpp
    src/portrayal/native_enc/topology.cpp)

set(POINT_PORTRAYAL_SOURCES
    src/portrayal/points/aid_associations.cpp
    src/portrayal/points/chart1_symbols.cpp
    src/portrayal/points/feature_mapping.cpp
    src/portrayal/points/label_layout.cpp
    src/portrayal/points/lua_rules.cpp
    src/portrayal/points/rule_feature.cpp
    src/portrayal/points/symbol_output.cpp
    src/portrayal/points/visibility.cpp)

set(BASIC_ENC_SOURCES
    src/enc/basic_enc/geometry.cpp
    src/enc/basic_enc/labels.cpp
    src/enc/basic_enc/mesh_builder.cpp
    src/enc/basic_enc/navigation_aids.cpp
    src/enc/basic_enc/portrayal_spool.cpp
    src/enc/basic_enc/soundings.cpp
    src/enc/basic_enc/styles.cpp
    src/enc/basic_enc/symbol_drawings.cpp
    src/enc/basic_enc/symbols.cpp)

set(CHART_LOADING_SOURCES
    src/charts/loading/background_publication.cpp
    src/charts/loading/bulk_preparation.cpp
    src/charts/loading/cell_cancellation.cpp
    src/charts/loading/chart_compiler.cpp
    src/charts/loading/chart_loading.cpp
    src/charts/loading/generation_inputs.cpp
    src/charts/loading/generation_preparation.cpp
    src/charts/loading/exchange_sets.cpp src/charts/loading/local_loading.cpp
    src/charts/loading/provider_catalogues.cpp
    src/charts/loading/provider_loading.cpp
    src/charts/loading/remote_downloads.cpp)

set(RELIEF_LOADING_SOURCES
    src/relief/loading/coverage.cpp
    src/relief/loading/raster_cache.cpp
    src/relief/loading/raster_download.cpp
    src/relief/loading/terrain_preparation.cpp
    src/relief/loading/tile_selection.cpp
    src/relief/loading/transfer_scheduler.cpp
    src/relief/loading/transfer_worker.cpp)

# ENC ingest and the IHO S-101 portrayal engine.
set(PORTRAYAL_SOURCES
    ${NATIVE_ENC_SOURCES}
    ${POINT_PORTRAYAL_SOURCES}
    src/enc/chart_row.cpp src/enc/feature_model.cpp src/enc/s101_reader.cpp src/enc/s101_updates.cpp
    src/portrayal/chart1_instructions.cpp src/portrayal/chart1_patterns.cpp src/portrayal/chart1_scene.cpp
    src/portrayal/area_geometry_cache.cpp src/portrayal/enc.cpp
    src/portrayal/feature_info.cpp src/portrayal/palette.cpp src/portrayal/point_portrayal.cpp
    src/portrayal/portrayal.cpp src/portrayal/portrayal_dates.cpp src/portrayal/safety_edges.cpp)
# Terrain sampling: elevation rasters and ENC soundings, contours and land areas.
set(TERRAIN_GRID_ASSET "${CMAKE_CURRENT_SOURCE_DIR}/assets/gebco-2026-medium.nc")
set(TERRAIN_DATA_DESTINATION "${CMAKE_INSTALL_DATADIR}/${chartplotter_package_name}")
# The IHO feature catalogue names the types and attributes of S-101 charts.
set(S101_CATALOGUE_ASSET "${CMAKE_CURRENT_SOURCE_DIR}/assets/s101/101_Feature_Catalogue_2.1.0.xml")
set(TERRAIN_SOURCES
    src/terrain/chart_depth.cpp src/terrain/lake_outlines.cpp src/terrain/elevation_raster.cpp src/terrain/terrain.cpp
    src/terrain/terrain_canvas.cpp src/terrain/terrain_engine.cpp src/terrain/terrain_source.cpp
    src/terrain/terrain_store.cpp src/terrain/world_elevation_raster.cpp src/terrain/regional_terrain.cpp
    src/terrain/regional_terrain_store.cpp src/terrain/terrain_trace.cpp)

add_library(chart-platform STATIC src/platform/files.cpp)
target_include_directories(chart-platform PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")
target_link_libraries(chart-platform PUBLIC Threads::Threads)
link_libraries(chart-platform)

add_library(chart-serde INTERFACE)
target_include_directories(chart-serde INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")

add_library(chart-sqlite INTERFACE)
target_include_directories(chart-sqlite INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")
target_link_libraries(chart-sqlite INTERFACE SQLite::SQLite3)

add_library(chart-geodesics STATIC src/core/geodesics.cpp)
target_include_directories(chart-geodesics PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")
target_link_libraries(chart-geodesics PRIVATE deps::chart-data)
target_sources(ChartEngine PRIVATE src/facade/measurement.cpp src/facade/radar.cpp
    src/weather/decoder.cpp src/weather/fields.cpp src/weather/weather.cpp src/weather/render.cpp)
target_link_libraries(ChartEngine PRIVATE deps::eccodes)
if(BUILD_TESTING)
    add_executable(radar-tests tests/radar_tests.cpp)
    target_include_directories(radar-tests PRIVATE src)
    target_link_libraries(radar-tests PRIVATE CHART_API::ChartEngine)
    add_test(NAME facade-radar COMMAND radar-tests)
    add_executable(weather-tests tests/weather_tests.cpp)
    target_include_directories(weather-tests PRIVATE src)
    target_link_libraries(weather-tests PRIVATE CHART_API::ChartEngine)
    add_test(NAME facade-weather COMMAND weather-tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/weather")
    set_tests_properties(facade-weather PROPERTIES TIMEOUT 60)
endif()
target_link_libraries(ChartEngine PRIVATE chart-geodesics)

add_library(chart-feature-attributes STATIC src/enc/feature_attributes.cpp src/enc/storage_symbols.cpp src/enc/feature_model_codec.cpp
    src/enc/s101_text.cpp src/enc/s101_vocabulary.cpp)
target_include_directories(chart-feature-attributes PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")
target_link_libraries(chart-feature-attributes PUBLIC chart-serde)

add_library(chart-spatial-partition STATIC src/charts/spatial_partition.cpp)
target_include_directories(chart-spatial-partition PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")
target_link_libraries(chart-spatial-partition PRIVATE chart-scheduler deps::chart-data)

# Only consumers get the src include path. The cache itself uses its own headers.
add_library(chart-cache STATIC
    src/cache/cache_file.cpp src/cache/freshness.cpp src/cache/source_fingerprint.cpp)
target_include_directories(chart-cache INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")
target_link_libraries(chart-cache PRIVATE OpenSSL::Crypto Threads::Threads)

add_library(chart-data STATIC
    src/packs/manager.cpp src/packs/unpack.cpp src/packs/integrity_vfs.cpp src/packs/raster.cpp
    src/hydro/norway.cpp src/hydro/canada.cpp src/hydro/harmonics.cpp
    src/hydro/noaa.cpp src/hydro/supplement.cpp src/hydro/store.cpp src/hydro/worker.cpp
    ${PORTRAYAL_SOURCES}
    ${TERRAIN_SOURCES}
    ${BASIC_ENC_SOURCES}
    ${CHART_LOADING_SOURCES}
    ${RELIEF_LOADING_SOURCES}
    src/core/graticule.cpp src/core/daylight.cpp
    src/util/gdal_registration.cpp src/util/png_snapshot.cpp src/util/zstd_codec.cpp
    src/scheduler/worker_pool.cpp
    src/downloader/downloads.cpp src/downloader/noaa_bulk.cpp src/downloader/enc_archive.cpp src/downloader/enc_sources.cpp
    src/downloader/http_fetch.cpp src/downloader/osea_catalog.cpp
    src/third_party/osea/reader.cpp src/enc/osea.cpp
    src/legacy_cm93v2/attributes.cpp src/legacy_cm93v2/catalogue.cpp src/legacy_cm93v2/cell_reader.cpp
    src/legacy_cm93v2/conversion.cpp src/legacy_cm93v2/dataset.cpp src/legacy_cm93v2/dictionary.cpp
    src/legacy_cm93v2/grid.cpp src/legacy_cm93v2/import.cpp src/legacy_cm93v2/offsets.cpp
    src/legacy_cm93v2/package.cpp
    src/downloader/chart_provider.cpp src/downloader/usace_catalog.cpp src/downloader/elwis_catalog.cpp
    src/downloader/brazil_raster_catalog.cpp src/downloader/peru_raster_catalog.cpp
    src/noaa/noaa_catalog.cpp src/noaa/noaa_cell.cpp src/noaa/noaa_raster.cpp
    src/enc/catalogue.cpp src/enc/catalogue_mark_spool.cpp src/enc/enc.cpp src/enc/enc_signals.cpp
    src/enc/enc_text.cpp src/enc/iso8211.cpp src/enc/s57_slices.cpp src/enc/tile_spool.cpp
    src/charts/cache.cpp src/charts/cache_pruning.cpp src/charts/cached_coverage.cpp src/charts/inland_overview.cpp
    src/charts/chart_inventory.cpp src/charts/chart_plan.cpp src/charts/pack_clip.cpp src/charts/charts.cpp
    src/charts/dataset_generation.cpp src/charts/geographic_coverage.cpp src/charts/inventory_store.cpp
    src/charts/safety_preparation.cpp src/charts/supporting_text.cpp
    src/charts/world_coastline.cpp "${WORLD_COASTLINE_HEADER}"
    src/charts/basemap_sources.cpp src/charts/basemap_mesh.cpp src/charts/basemap_runtime.cpp
    src/raster/bsb_chart.cpp src/raster/bsb_filter.cpp
    src/raster/bsb_projection.cpp src/raster/bsb_scanlines.cpp
    src/raster/raster_generation.cpp src/raster/raster_tile_cache.cpp
    src/raster/brazil_chart_inputs.cpp
    src/relief/enc_relief_constraints.cpp src/relief/relief_loader.cpp
    src/relief/vertical_datum.cpp src/relief/gebco_grid.cpp src/relief/world_relief.cpp
    src/relief/relief_providers.cpp src/relief/regional_relief.cpp src/relief/auxiliary_relief.cpp
    src/relief/pacific_relief.cpp src/relief/noaa_crm_relief.cpp src/relief/ibcao_relief.cpp
    src/relief/relief_cache.cpp)
if(CHART_API_TCD)
    find_path(TCD_INCLUDE_DIR tcd.h REQUIRED)
    find_library(TCD_LIBRARY tcd REQUIRED)
    target_include_directories(chart-data PRIVATE "${TCD_INCLUDE_DIR}")
    target_compile_definitions(chart-data PRIVATE CHART_API_TCD)
    target_link_libraries(chart-data PRIVATE "$<BUILD_INTERFACE:${TCD_LIBRARY}>" "$<INSTALL_INTERFACE:CHART_API::TCD>")
endif()
target_include_directories(chart-data PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>" PRIVATE src/third_party "${NLOHMANN_INCLUDE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(chart-data PRIVATE "CHART_API_PROJ_DATA_DIR=\"${PROJ_DATA_DIR}\"")
target_compile_definitions(chart-data PRIVATE
    "CHART_API_TERRAIN_GRID_PATH=\"${CMAKE_INSTALL_FULL_DATADIR}/${chartplotter_package_name}/gebco-2026-medium.nc\""
    "CHART_API_BUILD_TERRAIN_GRID_PATH=\"${TERRAIN_GRID_ASSET}\""
    "CHART_API_S101_CATALOGUE_PATH=\"${CMAKE_INSTALL_FULL_DATADIR}/${chartplotter_package_name}/101_Feature_Catalogue_2.1.0.xml\""
    "CHART_API_BUILD_S101_CATALOGUE_PATH=\"${S101_CATALOGUE_ASSET}\"")
target_link_libraries(chart-data PUBLIC chart-camera PRIVATE chart-cache chart-scheduler chart-geodesics chart-feature-attributes chart-spatial-partition deps::chart-data deps::catalogue deps::zstd OpenSSL::Crypto LibLZMA::LibLZMA chart-sqlite
    Threads::Threads)
if(TERRAIN_HDF5_FOUND)
    set_property(SOURCE src/terrain/world_elevation_raster.cpp APPEND PROPERTY COMPILE_DEFINITIONS CHART_API_TERRAIN_HDF5)
    set_property(SOURCE src/terrain/world_elevation_raster.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${TERRAIN_HDF5_INCLUDE_DIRS}")
    target_link_libraries(chart-data PRIVATE "$<LINK_ONLY:PkgConfig::TERRAIN_HDF5>")
endif()

if(CHART_API_FEATURE_DATABASE AND SQLite3_FOUND)
    # Embed the fixed payload dictionaries of schema 11 feature stores.
    foreach(DICTIONARY S57 OSEA)
        string(TOLOWER "${DICTIONARY}" DICTIONARY_NAME)
        set(DICTIONARY_PATH "${CMAKE_CURRENT_SOURCE_DIR}/assets/feature-payload-${DICTIONARY_NAME}-1.zdict")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DICTIONARY_PATH}")
        file(READ "${DICTIONARY_PATH}" DICTIONARY_BYTES HEX)
        string(REGEX REPLACE "(................................)" "\\1\n" DICTIONARY_BYTES "${DICTIONARY_BYTES}")
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," DICTIONARY_BYTES "${DICTIONARY_BYTES}")
        set(FEATURE_PAYLOAD_${DICTIONARY}_BYTES "${DICTIONARY_BYTES}")
    endforeach()
    configure_file(cmake/feature_payload_dictionaries.hpp.in generated/feature_payload_dictionaries.hpp @ONLY)
    add_library(chart-feature-store STATIC src/navigation/geography.cpp src/charts/feature_store.cpp
        src/charts/feature_store/schema.cpp src/charts/feature_store/shard_routing.cpp
        src/charts/feature_store/transactions.cpp src/charts/feature_store/maintenance.cpp
        src/charts/feature_store/index.cpp src/charts/feature_store/writer.cpp
        src/charts/feature_store/reader.cpp src/charts/feature_store/spatial_queries.cpp
        src/charts/feature_store/object_queries.cpp
        src/charts/feature_payload.cpp src/charts/navigation_queries.cpp src/charts/spatial_metadata.cpp)
    target_include_directories(chart-feature-store PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>" PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_link_libraries(chart-feature-store PRIVATE chart-scheduler chart-geodesics chart-feature-attributes
        chart-spatial-partition Threads::Threads chart-sqlite deps::chart-data deps::zstd)
    target_link_libraries(chart-data PRIVATE chart-feature-store)
    target_sources(chart-data PRIVATE src/terrain/packed_depth.cpp src/charts/feature_inspection.cpp src/navigation/contexts.cpp
        src/navigation/coarse_shore.cpp src/navigation/water.cpp)
    target_compile_definitions(chart-data PRIVATE CHART_API_HAS_FEATURE_DATABASE)
    target_sources(ChartEngine PRIVATE src/facade/queries.cpp src/routing/validation.cpp src/routing/water.cpp src/routing/planner.cpp src/routing/evidence.cpp src/routing/planning.cpp src/routing/gpx.cpp src/routing/search.cpp src/routing/track.cpp src/routing/storage.cpp src/navigation/route.cpp)
    target_compile_definitions(ChartEngine PUBLIC CHART_API_CHART_QUERIES)
    target_link_libraries(ChartEngine PRIVATE chart-data chart-feature-store deps::chart-data)
    if(CHART_API_BUILD_CHARTPLOTTER)
    add_executable(navigation-example examples/navigation.cpp)
    target_link_libraries(navigation-example PRIVATE chart-feature-store chart-data)
    add_executable(chart-query src/tools/chart_query.cpp)
    target_link_libraries(chart-query PRIVATE chart-feature-store chart-data)
    install(TARGETS chart-query RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    endif()
endif()

# Bump the mesh generation when the stored format, projection or portrayal changes.
set(CACHE_VERSION "enc-pages-18")
target_compile_definitions(chart-data PRIVATE "CHART_CACHE_VERSION=\"${CACHE_VERSION}\"")

# Embed the fixed OpenBridge subset. Runtime annotations cannot load arbitrary SVGs.
set(OPENBRIDGE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/third_party/openbridge")
set(OPENBRIDGE_ENTRIES "")
foreach(ICON sensor-gps-bad sensor-gps-full sensor-gps-medium sensor-gps-low satellite-off
             time heading-n-up-proposal heading-c-up-proposal heading-h-up-proposal
             rotate location-generic search warning-google
             alarm-pob center-iec chart-display-settings-iec chart-grid-iec
             chart-info chart-layers chart-management-proposal chart-paper-symbol-iec
             chart-safety-countour-on-proposal chart-safety-depth-proposal chart-spot-soundings-iec check-google
             current home info measure-google
             monitoring-route palette-day-bright pin-selected-google route-export-iec
             route-import-iec route-planning route screen-full-google
             settings-iec sign-exit tide undo-iec
             waypoint-add-iec waypoint-delete-iec waypoint-edit-iec
             ship ship-sailboat ship-yacht ship-highspeed ship-fishing ship-container ship-bulkcarrier
             chart-national-language-proposal-2 wifi2-google wifi2-off-google file-download-google
             database usb-stick delete close-google arrow-left-google arrow-right-google
             arrow-bidirectional-vertical arrow-bidirectional-horizontal refresh-google media-play
             pending backspace-google chart chart-search edit-google configure altitude satellite-full
             speed depth shift
             content-copy-google palette-dusk palette-night plus-minus redo-iec save-proposal widget-add-google
             screen-split-bottom chevron-left-google chevron-right-google menu-iec more-google shift-lock
             screen-full-exit-google
             anchor bridge buoy catamaran folder fuel lifebuoy lighthouse
             lock marina mooring service slipway wreck)
    # Our own icons fill the gaps in the OpenBridge set.
    set(SVG_PATH "${CMAKE_CURRENT_SOURCE_DIR}/src/render/icons/${ICON}.svg")
    if(NOT EXISTS "${SVG_PATH}")
        set(SVG_PATH "${OPENBRIDGE_DIR}/${ICON}.svg")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SVG_PATH}")
    file(READ "${SVG_PATH}" SVG_DATA)
    string(APPEND OPENBRIDGE_ENTRIES "    {\"${ICON}\", R\"svg(${SVG_DATA})svg\"},\n")
endforeach()
configure_file(src/render/openbridge.hpp.in "${SHADER_DIR}/openbridge.hpp" @ONLY)

if(CHART_API_BUILD_SDL_ADAPTER OR CHART_API_BUILD_VIEWER_UI)
add_library(chart-renderer STATIC
    src/render/overlay_scene.cpp src/render/screen_layout.cpp src/render/graticule_scene.cpp
    src/render/renderer.cpp src/render/renderer_device.cpp src/render/renderer_overlays.cpp
    src/render/renderer_terrain.cpp src/render/renderer_annotations.cpp src/render/renderer_geometry.cpp
    src/render/renderer_rasters.cpp src/render/renderer_picking.cpp src/render/renderer_frame.cpp src/render/renderer_radar.cpp
    src/render/screen_text.cpp src/render/screen_stroke.cpp ${SHADER_HEADERS})
target_include_directories(chart-renderer PRIVATE "${SHADER_DIR}")
target_link_libraries(chart-renderer PUBLIC chart-data Threads::Threads Vulkan::Vulkan deps::sdl
    PRIVATE deps::chart-data deps::screen-text deps::catalogue)

endif()
add_library(chart-pdf-export STATIC
    src/pdf/chart_furniture_data.cpp src/pdf/chart_reference_services.cpp src/pdf/pdf_caution_notes.cpp
    src/pdf/pdf_chart_furniture.cpp src/pdf/pdf_export.cpp src/pdf/pdf_graticule.cpp src/pdf/pdf_isogonic.cpp
    src/pdf/pdf_symbols.cpp src/pdf/pdf_tide_tables.cpp src/pdf/scene_cache.cpp)
target_link_libraries(chart-pdf-export
    PUBLIC chart-data deps::pdf
    PRIVATE deps::chart-data deps::catalogue OpenSSL::Crypto)

# Prepared PDF scenes are reused while the sources that build them are unchanged.
set(SCENE_INPUTS
    ${NATIVE_ENC_SOURCES} src/portrayal/native_enc/detail.hpp
    ${POINT_PORTRAYAL_SOURCES} src/portrayal/points/detail.hpp src/portrayal/points/rule_feature.hpp
    src/enc/chart_row.cpp src/enc/chart_row.hpp src/enc/feature_model.cpp src/enc/feature_model.hpp
    src/enc/s57_crosswalk.hpp src/enc/s57_vocabulary.hpp src/portrayal/point_fields.hpp
    src/enc/iso8211.cpp src/enc/s101_reader.cpp src/enc/s101_reader.hpp src/enc/s101_updates.cpp src/enc/s101_vocabulary.cpp src/enc/s101_vocabulary.hpp
    src/enc/s101_vocabulary.inc src/enc/s101_text.cpp src/enc/s101_text.hpp src/portrayal/scene.hpp src/portrayal/enc.cpp src/portrayal/feature_names.hpp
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
# These sources draw S-57 charts exactly as the previous ones did, so their
# prepared scenes stay valid. Any later source change has its own fingerprint
# and invalidates them.
if(SCENE_VERSION STREQUAL "ad959c5192b16b03391df7bfbd987f1b76f0ec3caec7381f8f163f24bb18b3a4")
    set(SCENE_VERSION "5ba5f9b661611db7f00f2961a7b15fb92201fad80911c225980cbc0c2c5bb2e1")
endif()

target_sources(ChartEngine PRIVATE src/facade/pdf.cpp)
target_link_libraries(ChartEngine PRIVATE chart-pdf-export)
set_property(SOURCE src/facade/pdf.cpp TARGET_DIRECTORY ChartEngine APPEND PROPERTY
    COMPILE_DEFINITIONS "CHART_SCENE_VERSION=\"${SCENE_VERSION}\"")

# UI targets use only peer headers and the public SDK. Keep legacy directory
# link defaults away from their include paths and the SDK adapters.
get_property(chart_api_legacy_links DIRECTORY PROPERTY LINK_LIBRARIES)
set_property(DIRECTORY PROPERTY LINK_LIBRARIES "")
add_library(chart-language STATIC src/facade/distance.cpp src/facade/language.cpp src/facade/text_layout.cpp)
target_include_directories(chart-language PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/facade/include>")
target_link_libraries(chart-language PRIVATE deps::screen-text)
target_link_libraries(ChartEngine PRIVATE chart-language)
if(CHART_API_BUILD_VIEWER_UI OR CHART_API_BUILD_SDL_ADAPTER)
# Reusable widgets, without charts, navigation or translations.
add_library(chart-ui-widgets STATIC
    src/ui_widgets/pointer.cpp src/ui_widgets/touch_controls.cpp)
target_include_directories(chart-ui-widgets PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/facade/include>")
target_link_libraries(chart-ui-widgets PUBLIC deps::sdl chart-language)

# Standalone viewer and embedding applications use the same chart tools.
add_library(ChartTools STATIC src/ui/measure_tool.cpp src/app/config/profile.cpp src/ui/setup/wizard.cpp)
add_library(CHART_API::ChartTools ALIAS ChartTools)
target_link_libraries(ChartTools PUBLIC CHART_API::ChartEngine chart-language chart-ui-widgets)
target_include_directories(ChartTools PUBLIC "$<BUILD_INTERFACE:${NLOHMANN_INCLUDE_DIR}>")
if(TARGET chart-feature-store)
    target_sources(ChartTools PRIVATE src/ui/route/overlay.cpp)
endif()
endif()

if(CHART_API_BUILD_VIEWER_UI)
add_library(chart-ui STATIC src/app/cli/weather.cpp src/ui/weather/panel.cpp
    src/ui/hydro.cpp src/ui/vessel.cpp src/ui/navigation_indicators.cpp src/ui/chart_piano.cpp src/ui/layer_menu.cpp src/ui/status_bar.cpp
    src/ui/touch_crosshair.cpp src/ui/viewer_layers.cpp src/ui/viewer_ui.cpp)
add_library(CHART_API::ChartViewerUI ALIAS chart-ui)
target_include_directories(chart-ui PRIVATE "${NLOHMANN_INCLUDE_DIR}")

target_link_libraries(chart-ui PUBLIC ChartTools)
if(TARGET chart-feature-store)
    # SelectionInspector's public header depends on the same feature configuration in every consumer.
    target_sources(chart-ui PRIVATE src/ui/geography.cpp
        src/ui/search/categories.cpp src/ui/search/object_search.cpp)
    target_compile_definitions(chart-ui PUBLIC CHART_API_HAS_FEATURE_DATABASE)
endif()

add_executable(terrain-admission-benchmark EXCLUDE_FROM_ALL tools/benchmark_terrain_admission.cpp)
target_link_libraries(terrain-admission-benchmark PRIVATE chart-renderer)

endif()
set(BACKGROUND_LOADER_SOURCES
    src/facade/runtime/background/cached_mesh_sweep.cpp
    src/facade/runtime/background/idle_preparation.cpp
    src/facade/runtime/background/provider_inventory.cpp
    src/facade/runtime/background/residency.cpp
    src/facade/runtime/background/safety_preparation.cpp
    src/facade/runtime/background/session.cpp
    src/facade/runtime/background/viewport_loading.cpp
    src/facade/runtime/background/viewport_watch.cpp)
set(CLI_SOURCES
    src/app/cli/help.cpp
    src/app/cli/options.cpp)
set(LOADER_SOURCES src/facade/runtime/background_loader.cpp src/facade/runtime/loader_selection.cpp ${BACKGROUND_LOADER_SOURCES})
set(VIEWER_MODEL_SOURCES src/facade/runtime/viewer_startup.cpp src/facade/runtime/viewer_status.cpp)
target_sources(ChartEngine PRIVATE src/facade/storage.cpp src/facade/resolve.cpp src/facade/batch.cpp
    src/facade/processing/basemap_commands.cpp src/facade/processing/maintenance.cpp src/facade/processing/resources.cpp
    src/facade/environment.cpp src/facade/runtime.cpp src/facade/runtime/viewer_startup.cpp
    src/facade/processing/cached_preparation.cpp src/facade/processing/chart_commands.cpp src/facade/processing/relief_commands.cpp
    src/facade/magnification.cpp src/facade/durable_file.cpp)
target_link_libraries(ChartEngine PRIVATE chart-data deps::chart-data deps::sdl)
if(TARGET chart-feature-store)
    target_compile_definitions(ChartEngine PRIVATE CHART_API_HAS_FEATURE_DATABASE)
endif()
if(BUILD_TESTING)
    add_executable(facade-storage-tests tests/facade_storage_tests.cpp)
    target_include_directories(facade-storage-tests PRIVATE src "${NLOHMANN_INCLUDE_DIR}")
    target_link_libraries(facade-storage-tests PRIVATE CHART_API::ChartEngine deps::zstd SQLite::SQLite3 OpenSSL::Crypto)
    add_test(NAME facade-storage COMMAND facade-storage-tests)
    set_tests_properties(facade-storage PROPERTIES TIMEOUT 30)
endif()
if(CHART_API_BUILD_SDL_ADAPTER)
add_library(ChartEngineSDL STATIC src/facade/sdl.cpp src/facade/session.cpp
    src/facade/runtime/viewer_status.cpp src/facade/runtime/cached_coverage_overlay.cpp src/facade/inspection.cpp src/facade/runtime/palette_loader.cpp src/facade/runtime/noaa_view_loader.cpp ${LOADER_SOURCES})
add_library(CHART_API::ChartEngineSDL ALIAS ChartEngineSDL)
target_link_libraries(ChartTools PUBLIC ChartEngineSDL)
target_compile_definitions(ChartTools PRIVATE CHART_API_STANDALONE_SETUP)
target_link_libraries(ChartEngineSDL PUBLIC CHART_API::ChartEngine deps::sdl PRIVATE chart-renderer chart-language deps::chart-data)
if(TARGET chart-feature-store)
    target_link_libraries(ChartEngineSDL PRIVATE chart-feature-store)
    target_compile_definitions(ChartEngineSDL PRIVATE CHART_API_HAS_FEATURE_DATABASE)
endif()
if(CHART_API_BUILD_VULKAN_ADAPTER)
add_library(ChartEngineVulkan INTERFACE)
add_library(CHART_API::ChartEngineVulkan ALIAS ChartEngineVulkan)
target_link_libraries(ChartEngineVulkan INTERFACE CHART_API::ChartEngineSDL Vulkan::Vulkan)
endif()
endif()
option(CHART_API_TEST_FIXTURES "Build the synthetic chart fixtures for SDK clients" OFF)
if(CHART_API_TEST_FIXTURES AND TARGET chart-feature-store)
    add_library(ChartTestFixtures STATIC tests/facade/harbour.cpp)
    add_library(CHART_API::ChartTestFixtures ALIAS ChartTestFixtures)
    target_include_directories(ChartTestFixtures PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/tests/facade/include>" PRIVATE src)
    target_link_libraries(ChartTestFixtures PUBLIC CHART_API::ChartEngine PRIVATE chart-feature-store deps::chart-data)
endif()
if(CHART_API_INSTALL_SDK)
    include(cmake/sdk.cmake)
endif()
if(CHART_API_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
if(BUILD_TESTING)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME facade-boundaries COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_facade.py")
endif()
if(CHART_API_BUILD_CHARTPLOTTER)
add_executable(chartplotter src/app/main.cpp src/app/viewer.cpp src/app/overlay_benchmark.cpp src/app/passage_demo.cpp
    ${CLI_SOURCES})
target_include_directories(chartplotter PRIVATE "${NLOHMANN_INCLUDE_DIR}")
target_link_libraries(chartplotter PRIVATE CHART_API::ChartEngineSDL chart-ui)
if(BUILD_TESTING AND NOT WIN32)
    add_test(NAME weather-cli COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/weather_cli.py" $<TARGET_FILE:chartplotter>)
endif()
if(CHART_API_FEATURE_DATABASE)
    target_sources(chartplotter PRIVATE src/app/cli/routing.cpp)
    if(BUILD_TESTING)
        add_executable(route-viewer EXCLUDE_FROM_ALL tests/route_viewer.cpp src/app/viewer.cpp src/app/passage_demo.cpp
            ${CLI_SOURCES})
        target_include_directories(route-viewer PRIVATE "${NLOHMANN_INCLUDE_DIR}")
        target_link_libraries(route-viewer PRIVATE CHART_API::ChartEngineSDL chart-ui)
        add_executable(object-search-tests tests/object_search_tests.cpp)
        target_link_libraries(object-search-tests PRIVATE chart-ui)
        add_test(NAME object-search-tests COMMAND object-search-tests)
    endif()
endif()
set_property(DIRECTORY PROPERTY LINK_LIBRARIES "${chart_api_legacy_links}")
if(BUILD_TESTING)
    add_executable(setup-tests tests/setup_tests.cpp src/app/config/profile.cpp)
    target_include_directories(setup-tests PRIVATE "${NLOHMANN_INCLUDE_DIR}")
    target_link_libraries(setup-tests PRIVATE CHART_API::ChartEngine)
    add_test(NAME setup-tests COMMAND setup-tests)
    add_executable(facade-cli-tests tests/facade_cli_tests.cpp src/app/cli/options.cpp)
    target_link_libraries(facade-cli-tests PRIVATE CHART_API::ChartEngineSDL chart-ui deps::chart-data)
    add_test(NAME facade-cli COMMAND facade-cli-tests)
    add_executable(passage-demo-tests tests/passage_demo_tests.cpp src/app/passage_demo.cpp)
    target_link_libraries(passage-demo-tests PRIVATE chart-ui)
    add_test(NAME passage-demo-tests COMMAND passage-demo-tests)
    set_tests_properties(passage-demo-tests PROPERTIES TIMEOUT 20)
    if(TARGET ChartEngineVulkan)
    add_executable(facade-window-tests tests/facade_window_tests.cpp)
    target_link_libraries(facade-window-tests PRIVATE CHART_API::ChartEngineVulkan)
    endif()
endif()

# Vector PDF export of portrayed charts: paper layout, chart furniture and tables.
add_executable(chart-pdf src/tools/chart_pdf.cpp)
target_link_libraries(chart-pdf PRIVATE CHART_API::ChartEngine)

install(TARGETS chartplotter chart-pdf RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES COPYING DESTINATION "${CMAKE_INSTALL_DOCDIR}")
install(FILES "${TERRAIN_GRID_ASSET}" assets/gebco-2026-bootstrap.sqlite3 "${S101_CATALOGUE_ASSET}"
    DESTINATION "${TERRAIN_DATA_DESTINATION}")
install(FILES assets/s101/LICENSE DESTINATION "${CMAKE_INSTALL_DOCDIR}" RENAME COPYING.s101-feature-catalogue)
install(FILES "${OPENBRIDGE_DIR}/LICENSE" DESTINATION "${CMAKE_INSTALL_DOCDIR}" RENAME COPYING.openbridge)
install(FILES "${OPENBRIDGE_DIR}/OpenBridge-NOTICE.md" DESTINATION "${CMAKE_INSTALL_DOCDIR}")
install(FILES assets/GEBCO-NOTICE.md DESTINATION "${CMAKE_INSTALL_DOCDIR}")
if(TARGET chart-feature-store)
    install(FILES assets/FEATURE-PAYLOAD-NOTICE.md DESTINATION "${CMAKE_INSTALL_DOCDIR}")
endif()
install(FILES src/third_party/osea/LICENSE DESTINATION "${CMAKE_INSTALL_DOCDIR}" RENAME COPYING.osea)
install(FILES docs/OSEA-NOTICES.md docs/OSEA-DATA-PROVENANCE.md DESTINATION "${CMAKE_INSTALL_DOCDIR}")
install(FILES src/legacy_cm93v2/NOTICE.md DESTINATION "${CMAKE_INSTALL_DOCDIR}" RENAME CM93-NOTICE.md)
install(FILES src/third_party/mapbox/LICENSE DESTINATION "${CMAKE_INSTALL_DOCDIR}" RENAME COPYING.mapbox-earcut)

if(CHART_API_GDAL_ROOT)
    install(FILES "${CHART_API_GDAL_ROOT}/share/gdal/s57attributes.csv" "${CHART_API_GDAL_ROOT}/share/gdal/s57objectclasses.csv"
        DESTINATION "${TERRAIN_DATA_DESTINATION}/gdal")
    install(FILES "${CHART_API_GDAL_ROOT}/share/gdal/LICENSE.TXT" DESTINATION "${CMAKE_INSTALL_DOCDIR}" RENAME COPYING.gdal)
endif()
if(CHART_API_GDAL_ROOT AND NOT WIN32) # tools/package_windows.py adds the DLL.
    # Only the chartplotter's programs find this copy. It replaces the system GDAL in the process.
    set(GDAL_LIBRARY_DESTINATION "${CMAKE_INSTALL_LIBDIR}/${chartplotter_package_name}")
    file(GLOB GDAL_SONAME RELATIVE "${CHART_API_GDAL_ROOT}/lib" "${CHART_API_GDAL_ROOT}/lib/libgdal.so.[0-9][0-9]")
    file(REAL_PATH "${CHART_API_GDAL_ROOT}/lib/${GDAL_SONAME}" GDAL_LIBRARY)
    install(FILES "${GDAL_LIBRARY}" DESTINATION "${GDAL_LIBRARY_DESTINATION}" RENAME "${GDAL_SONAME}")
    file(RELATIVE_PATH GDAL_RPATH "/${CMAKE_INSTALL_BINDIR}" "/${GDAL_LIBRARY_DESTINATION}")
    foreach(program chartplotter chart-pdf chart-query)
        if(TARGET ${program})
            set_property(TARGET ${program} PROPERTY INSTALL_RPATH "$ORIGIN/${GDAL_RPATH}")
        endif()
    endforeach()
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS_PRIVATE_DIRS "${CHART_API_GDAL_ROOT}/lib")
endif()

if(WIN32)
    set(CPACK_GENERATOR ZIP)
else()
    set(CPACK_GENERATOR DEB)
endif()
if(NOT DEFINED CPACK_PACKAGE_NAME)
    set(CPACK_PACKAGE_NAME "${chartplotter_package_name}")
endif()
set(CPACK_PACKAGE_CONTACT "Bareboat Necessities <mgrouch@users.noreply.github.com>")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION science)
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/COPYING")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS "ca-certificates, fonts-dejavu-core, fonts-noto-cjk, proj-data")
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "mesa-vulkan-drivers")
include(CPack)
endif()

if(NOT CHART_API_BUILD_CHARTPLOTTER)
    return()
endif()
if(BUILD_TESTING OR WIN32)
    add_executable(chart-glyph-tests tests/chart_glyph_tests.cpp)
    target_link_libraries(chart-glyph-tests PRIVATE chart-data)
    # The frame encoder comes from the chart generator, like the reader.
    add_executable(osea-tests EXCLUDE_FROM_ALL tests/osea_tests.cpp tests/osea/frame.cpp tests/osea/slice.cpp)
    target_include_directories(osea-tests PRIVATE tests src/third_party "${NLOHMANN_INCLUDE_DIR}")
    target_link_libraries(osea-tests PRIVATE CHART_API::ChartEngineSDL chart-data deps::sdl deps::chart-data deps::zstd OpenSSL::Crypto)
endif()

if(WIN32)
    add_executable(windows-bundle-tests EXCLUDE_FROM_ALL tests/windows_bundle_tests.cpp tests/s101_chart_tests.cpp)
    target_link_libraries(windows-bundle-tests PRIVATE chart-data deps::chart-data deps::catalogue)
    if(TARGET chart-feature-store)
        target_link_libraries(windows-bundle-tests PRIVATE chart-feature-store)
        target_compile_definitions(windows-bundle-tests PRIVATE CHART_API_HAS_FEATURE_DATABASE)
    endif()
    # The MSVC linker merges this manifest into each executable.
    foreach(target chartplotter chart-pdf chart-query windows-bundle-tests osea-tests chart-glyph-tests)
        if(TARGET ${target})
            target_sources(${target} PRIVATE src/platform/long-path-aware.manifest)
        endif()
    endforeach()
endif()
add_executable(platform-tests EXCLUDE_FROM_ALL tests/platform_tests.cpp)
target_link_libraries(platform-tests PRIVATE chart-cache)

if(BUILD_TESTING)
    set_property(TARGET platform-tests PROPERTY EXCLUDE_FROM_ALL FALSE)
    # Drive the touch panel without a live network, window or Vulkan device.
    add_executable(pack-ui-tests tests/pack_ui_tests.cpp)
    target_include_directories(pack-ui-tests PRIVATE src)
    target_link_libraries(pack-ui-tests PRIVATE chart-ui)
    add_test(NAME pack-ui-tests COMMAND pack-ui-tests)
    set_tests_properties(pack-ui-tests PROPERTIES TIMEOUT 15)
    # The test supplies the transfers. It therefore links the installer
    # sources without the libcurl client of chart-data.
    add_executable(pack-install-tests tests/pack_install_tests.cpp src/packs/manager.cpp src/packs/unpack.cpp
                   src/packs/integrity_vfs.cpp src/charts/cache.cpp src/noaa/noaa_cell.cpp)
    target_include_directories(pack-install-tests PRIVATE src "${NLOHMANN_INCLUDE_DIR}")
    target_link_libraries(pack-install-tests PRIVATE chart-scheduler chart-cache OpenSSL::Crypto SQLite::SQLite3 Threads::Threads
                          deps::zstd)
    add_test(NAME pack-install-tests COMMAND pack-install-tests)
    set_tests_properties(pack-install-tests PROPERTIES TIMEOUT 120)
    add_executable(setup-progress-tests tests/setup_progress_tests.cpp)
    target_include_directories(setup-progress-tests PRIVATE src/facade/include)
    target_link_libraries(setup-progress-tests PRIVATE chart-language)
    add_test(NAME setup-progress-tests COMMAND setup-progress-tests)
    add_executable(cart-tests tests/cart_tests.cpp)
    target_include_directories(cart-tests PRIVATE src/facade/include)
    target_link_libraries(cart-tests PRIVATE chart-language)
    add_test(NAME cart-tests COMMAND cart-tests)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(pack-network-tests tests/pack_network_tests.cpp)
        target_include_directories(pack-network-tests PRIVATE "${NLOHMANN_INCLUDE_DIR}" src/facade/include)
        target_link_libraries(pack-network-tests PRIVATE chart-data deps::chart-data deps::zstd SQLite::SQLite3 Threads::Threads)
        target_link_options(pack-network-tests PRIVATE "LINKER:--wrap=curl_multi_add_handle" "LINKER:--wrap=syncfs")
        add_test(NAME pack-network-tests COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/pack_network.py" $<TARGET_FILE:pack-network-tests>)
        set_tests_properties(pack-network-tests PROPERTIES TIMEOUT 90)
    endif()
    add_executable(indicator-tests tests/indicator_tests.cpp)
    target_include_directories(indicator-tests PRIVATE src src/facade/include)
    add_test(NAME indicator-tests COMMAND indicator-tests)
    add_test(NAME platform-tests COMMAND platform-tests)
    add_executable(serde-tests tests/serde_tests.cpp)
    target_link_libraries(serde-tests PRIVATE chart-serde)
    add_executable(navigation-state-tests tests/navigation_state_tests.cpp)
    target_include_directories(navigation-state-tests PRIVATE src)
    target_link_libraries(navigation-state-tests PRIVATE Threads::Threads)
    add_test(NAME navigation-state-tests COMMAND navigation-state-tests)
    add_executable(orientation-tests tests/orientation_tests.cpp)
    target_include_directories(orientation-tests PRIVATE src)
    add_test(NAME orientation-tests COMMAND orientation-tests)
    add_test(NAME serde-tests COMMAND serde-tests)
    add_executable(sqlite-tests tests/sqlite_tests.cpp)
    target_link_libraries(sqlite-tests PRIVATE chart-sqlite)
    add_test(NAME sqlite-tests COMMAND sqlite-tests)
    add_executable(compact-routing-tests tests/compact_routing_tests.cpp)
    target_link_libraries(compact-routing-tests PRIVATE chart-sqlite)
    add_test(NAME compact-routing-tests COMMAND compact-routing-tests)
    add_executable(norway-tests tests/norway_tests.cpp)
    target_link_libraries(norway-tests PRIVATE chart-data)
    add_test(NAME norway-tests COMMAND norway-tests)
    add_executable(hydro-tests tests/hydro_tests.cpp)
    target_link_libraries(hydro-tests PRIVATE CHART_API::ChartEngine chart-data chart-sqlite)
    add_test(NAME hydro-tests COMMAND hydro-tests)
    add_executable(navigation-benchmark EXCLUDE_FROM_ALL tests/navigation_benchmark.cpp)
    target_link_libraries(navigation-benchmark PRIVATE chart-data)
    add_executable(current-tests tests/current_tests.cpp)
    target_link_libraries(current-tests PRIVATE chart-data)
    add_test(NAME current-tests COMMAND current-tests)
    add_executable(cache-tests tests/cache_tests.cpp)
    target_link_libraries(cache-tests PRIVATE chart-cache)
    add_test(NAME cache-tests COMMAND cache-tests)
    set_tests_properties(cache-tests PROPERTIES TIMEOUT 10)

    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME terrain-lod-benchmark-tests
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/terrain_lod_benchmark_tests.py")
        add_test(NAME terrain-memory-tests
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/terrain_memory_tests.py")
        add_test(NAME terrain-trace-analysis-tests
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/terrain_trace_analysis_tests.py")
        add_test(NAME s101-vocabulary-current
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/s101_vocabulary.py" --check
                "${S101_CATALOGUE_ASSET}" "${CMAKE_CURRENT_SOURCE_DIR}/src/enc/s101_vocabulary.inc")
    endif()
    add_executable(terrain-store-tests tests/terrain_store_tests.cpp)
    target_link_libraries(terrain-store-tests PRIVATE chart-data SQLite::SQLite3)
    add_test(NAME terrain-store-tests COMMAND terrain-store-tests)
    set_tests_properties(terrain-store-tests PROPERTIES TIMEOUT 15)
    add_executable(terrain-engine-tests tests/terrain_engine_tests.cpp)
    target_link_libraries(terrain-engine-tests PRIVATE chart-data)
    add_test(NAME terrain-engine-tests COMMAND terrain-engine-tests)
    set_tests_properties(terrain-engine-tests PROPERTIES TIMEOUT 15)
    add_executable(terrain-source-tests tests/terrain_source_tests.cpp)
    target_link_libraries(terrain-source-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME terrain-source-tests COMMAND terrain-source-tests "${TERRAIN_GRID_ASSET}")
    set_tests_properties(terrain-source-tests PROPERTIES TIMEOUT 60)
    add_executable(regional-terrain-tests tests/regional_terrain_tests.cpp)
    target_link_libraries(regional-terrain-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME regional-terrain-tests COMMAND regional-terrain-tests)
    set_tests_properties(regional-terrain-tests PROPERTIES TIMEOUT 60)

    foreach(suite sources mesh runtime)
        add_executable(basemap-${suite}-tests tests/basemap_${suite}_tests.cpp)
        target_link_libraries(basemap-${suite}-tests PRIVATE chart-data chart-scheduler
            deps::chart-data OpenSSL::Crypto LibLZMA::LibLZMA SQLite::SQLite3)
        add_test(NAME basemap-${suite}-tests COMMAND basemap-${suite}-tests)
        set_tests_properties(basemap-${suite}-tests PROPERTIES TIMEOUT 60)
    endforeach()
    target_link_options(basemap-sources-tests PRIVATE "LINKER:--wrap=archive_read_open" "LINKER:--wrap=lzma_code")
    add_test(NAME basemap-cli
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/basemap_cli.sh"
                $<TARGET_FILE:chartplotter> $<TARGET_FILE:basemap-mesh-tests>)
    set_tests_properties(basemap-cli PROPERTIES TIMEOUT 60)

    add_executable(cache-reader-robustness EXCLUDE_FROM_ALL tests/cache_reader_robustness.cpp)
    target_link_libraries(cache-reader-robustness PRIVATE chart-data)

    add_executable(spatial-partition-tests tests/spatial_partition_tests.cpp)
    target_link_libraries(spatial-partition-tests PRIVATE chart-spatial-partition deps::chart-data)
    add_test(NAME spatial-partition-tests COMMAND spatial-partition-tests)
    set_tests_properties(spatial-partition-tests PROPERTIES TIMEOUT 5)

    if(TARGET chart-feature-store)
        add_executable(feature-writers EXCLUDE_FROM_ALL tools/storage/feature_writers.cpp)
        target_link_libraries(feature-writers PRIVATE chart-data chart-feature-store deps::chart-data SQLite::SQLite3)
        add_executable(feature-store-tests tests/feature_store_tests.cpp)
        target_link_libraries(feature-store-tests PRIVATE chart-data chart-feature-store deps::chart-data SQLite::SQLite3)
        add_test(NAME feature-store-tests COMMAND feature-store-tests)
        add_executable(context-tests tests/context_tests.cpp)
        target_link_libraries(context-tests PRIVATE chart-data)
        add_test(NAME context-tests COMMAND context-tests)
        add_executable(shore-tests tests/shore_tests.cpp)
        target_link_libraries(shore-tests PRIVATE chart-data)
        add_test(NAME shore-tests COMMAND shore-tests)
        add_executable(navigation-query-tests tests/navigation_query_tests.cpp)
        target_link_libraries(navigation-query-tests PRIVATE CHART_API::ChartEngine chart-feature-store deps::chart-data SQLite::SQLite3)
        add_test(NAME navigation-query-tests COMMAND navigation-query-tests)
        # Half a minute, and six times that with sanitizers.
        set_tests_properties(navigation-query-tests PROPERTIES TIMEOUT 400)
        add_executable(object-query-tests tests/object_query_tests.cpp)
        target_link_libraries(object-query-tests PRIVATE CHART_API::ChartEngine chart-feature-store deps::chart-data SQLite::SQLite3)
        add_test(NAME object-query-tests COMMAND object-query-tests)
        add_executable(routing-map-tests tests/routing_map_tests.cpp)
        target_link_libraries(routing-map-tests PRIVATE chart-feature-store deps::chart-data)
        add_test(NAME routing-map-tests COMMAND routing-map-tests)
        set_tests_properties(routing-map-tests PROPERTIES TIMEOUT 30)
        add_executable(spatial-metadata-tests tests/spatial_metadata_tests.cpp)
        target_link_libraries(spatial-metadata-tests PRIVATE chart-feature-store deps::chart-data)
        add_test(NAME spatial-metadata-tests COMMAND spatial-metadata-tests)
        set_tests_properties(spatial-metadata-tests PROPERTIES TIMEOUT 10)
        add_executable(feature-inspection-tests tests/feature_inspection_tests.cpp)
        target_link_libraries(feature-inspection-tests PRIVATE chart-data chart-feature-store deps::chart-data)
        add_test(NAME feature-inspection-tests COMMAND feature-inspection-tests)
        set_tests_properties(feature-inspection-tests PROPERTIES TIMEOUT 10)

        add_executable(normalized-relief-tests tests/normalized_relief_tests.cpp)
        target_link_libraries(normalized-relief-tests PRIVATE chart-data chart-feature-store deps::chart-data)
        add_test(NAME normalized-relief-tests COMMAND normalized-relief-tests)
        set_tests_properties(normalized-relief-tests PROPERTIES TIMEOUT 10)
    endif()
    add_test(NAME chart-glyph-tests COMMAND chart-glyph-tests)

    add_executable(chart-tests tests/chart_tests.cpp)
    target_link_libraries(chart-tests PRIVATE chart-data)
    add_test(NAME chart-tests COMMAND chart-tests)
    set_tests_properties(chart-tests PROPERTIES TIMEOUT 30)
    add_executable(supporting-text-tests tests/supporting_text_tests.cpp)
    target_link_libraries(supporting-text-tests PRIVATE chart-data deps::chart-data)
    target_link_options(supporting-text-tests PRIVATE "LINKER:--wrap=newlocale")
    add_test(NAME supporting-text-tests COMMAND supporting-text-tests)
    add_test(NAME supporting-text-locale-fallback-tests COMMAND supporting-text-tests --locale-fallback)
    add_test(NAME supporting-text-locale-unavailable-tests COMMAND supporting-text-tests --locale-unavailable)
    set_tests_properties(supporting-text-tests supporting-text-locale-fallback-tests
        supporting-text-locale-unavailable-tests PROPERTIES TIMEOUT 5)
    add_executable(bsb-chart-tests tests/bsb_chart_tests.cpp)
    target_link_libraries(bsb-chart-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME bsb-chart-tests COMMAND bsb-chart-tests)
    set_tests_properties(bsb-chart-tests PROPERTIES TIMEOUT 5)
    add_executable(bsb-render-tests tests/bsb_render_tests.cpp)
    target_link_libraries(bsb-render-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME bsb-render-tests COMMAND bsb-render-tests)
    set_tests_properties(bsb-render-tests PROPERTIES TIMEOUT 20)
    add_executable(coordinate-tests tests/coordinate_tests.cpp)
    target_link_libraries(coordinate-tests PRIVATE chart-data)
    add_test(NAME coordinate-tests COMMAND coordinate-tests)
    set_tests_properties(coordinate-tests PROPERTIES TIMEOUT 5)
    add_executable(enc-signals-tests tests/enc_signals_tests.cpp)
    target_link_libraries(enc-signals-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME enc-signals-tests COMMAND enc-signals-tests)
    add_executable(enc-features-tests tests/enc_features_tests.cpp tests/s101_chart_tests.cpp)
    target_link_libraries(enc-features-tests PRIVATE CHART_API::ChartEngineSDL chart-data deps::chart-data deps::catalogue deps::sdl)
    add_test(NAME enc-features-tests COMMAND enc-features-tests)
    add_test(NAME s101-chart-tests COMMAND enc-features-tests --s101)
    add_executable(loader-selection-tests tests/loader_selection_tests.cpp src/facade/runtime/loader_selection.cpp)
    target_include_directories(loader-selection-tests PRIVATE src/facade/include)
    target_link_libraries(loader-selection-tests PRIVATE deps::sdl chart-data)
    add_test(NAME loader-selection-tests COMMAND loader-selection-tests)
    set_tests_properties(loader-selection-tests PROPERTIES TIMEOUT 10)
    add_executable(language-tests tests/language_tests.cpp)
    target_link_libraries(language-tests PRIVATE chart-language)
    add_test(NAME language-tests COMMAND language-tests)
    add_executable(viewer-tests tests/viewer_tests.cpp ${VIEWER_MODEL_SOURCES})
    target_include_directories(viewer-tests PRIVATE src/facade/include)
    target_link_libraries(viewer-tests PRIVATE deps::sdl chart-data chart-language)
    add_test(NAME viewer-tests COMMAND viewer-tests)
    set_tests_properties(viewer-tests PROPERTIES TIMEOUT 10)
    add_executable(world-relief-tests tests/world_relief_tests.cpp)
    target_link_libraries(world-relief-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME world-relief-tests COMMAND world-relief-tests)
    set_tests_properties(world-relief-tests PROPERTIES TIMEOUT 20)
    if(TERRAIN_HDF5_FOUND)
        pkg_check_modules(TERRAIN_NETCDF QUIET IMPORTED_TARGET netcdf)
        if(TERRAIN_NETCDF_FOUND)
            add_executable(native-world-raster-tests tests/native_world_raster_tests.cpp)
            target_link_libraries(native-world-raster-tests PRIVATE chart-data deps::chart-data
                PkgConfig::TERRAIN_HDF5 PkgConfig::TERRAIN_NETCDF)
            target_link_options(native-world-raster-tests PRIVATE "LINKER:--wrap=GDALOpenEx"
                "LINKER:--wrap=pread" "LINKER:--wrap=posix_fadvise")
            add_test(NAME native-world-raster-tests COMMAND native-world-raster-tests)
            set_tests_properties(native-world-raster-tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 20)
        endif()
    endif()

    add_executable(auxiliary-relief-tests tests/auxiliary_relief_tests.cpp)
    target_link_libraries(auxiliary-relief-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME auxiliary-relief-tests COMMAND auxiliary-relief-tests)
    set_tests_properties(auxiliary-relief-tests PROPERTIES TIMEOUT 20)

    add_executable(regional-relief-grid-tests tests/regional_relief_grid_tests.cpp)
    target_include_directories(regional-relief-grid-tests PRIVATE src)
    add_test(NAME regional-relief-grid-tests COMMAND regional-relief-grid-tests)

    add_executable(noaa-crm-relief-tests tests/noaa_crm_relief_tests.cpp)
    target_link_libraries(noaa-crm-relief-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME noaa-crm-relief-tests COMMAND noaa-crm-relief-tests)

    add_executable(ibcao-relief-tests tests/ibcao_relief_tests.cpp)
    target_link_libraries(ibcao-relief-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME ibcao-relief-tests COMMAND ibcao-relief-tests)

    add_executable(relief-tests tests/relief_tests.cpp)
    target_link_libraries(relief-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME relief-tests COMMAND relief-tests)
    add_test(NAME prepare-cached-relief-cli
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/prepare_cached_relief.sh"
                $<TARGET_FILE:chartplotter> $<TARGET_FILE:relief-tests>)
    set_tests_properties(prepare-cached-relief-cli PROPERTIES TIMEOUT 60)
    add_executable(relief-datum-tests tests/relief_datum_tests.cpp)
    target_link_libraries(relief-datum-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME relief-datum-tests COMMAND relief-datum-tests)
    if(CHART_API_CLI_SMOKE_TESTS)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        find_program(XVFB_RUN xvfb-run REQUIRED)
        if(NOT TARGET chart-feature-store)
            set(cli_smoke_options --without-feature-database)
        endif()
        add_test(NAME chartplotter-cli-smoke
            COMMAND "${XVFB_RUN}" -a -s "-screen 0 1280x800x24 -noreset"
                "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/chartplotter_cli_smoke.py"
                $<TARGET_FILE:chartplotter> $<TARGET_FILE_DIR:chartplotter> "${CMAKE_CURRENT_SOURCE_DIR}/src/app/cli/options.cpp"
                ${cli_smoke_options})
        set_tests_properties(chartplotter-cli-smoke PROPERTIES TIMEOUT 180)
        find_program(XDOTOOL xdotool)
        if(XDOTOOL)
            add_test(NAME setup-wizard-cli
                COMMAND "${XVFB_RUN}" -a -s "-screen 0 800x480x24 -noreset"
                    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/setup_wizard_cli.py"
                    $<TARGET_FILE:chartplotter>)
            set_tests_properties(setup-wizard-cli PROPERTIES TIMEOUT 90)
        endif()
    endif()
    add_executable(relief-constraint-tests tests/relief_constraint_tests.cpp)
    target_link_libraries(relief-constraint-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME relief-constraint-tests COMMAND relief-constraint-tests)
    set_tests_properties(relief-constraint-tests PROPERTIES TIMEOUT 5)
    add_executable(relief-render-tests tests/relief_render_tests.cpp)
    target_link_libraries(relief-render-tests PRIVATE chart-renderer)
    target_link_options(relief-render-tests PRIVATE "LINKER:--wrap=vkAllocateMemory" "LINKER:--wrap=vkFreeMemory"
        "LINKER:--wrap=vkGetFenceStatus")
    add_executable(screen-layout-tests tests/screen_layout_tests.cpp)
    target_link_libraries(screen-layout-tests PRIVATE chart-renderer)
    add_test(NAME screen-layout-tests COMMAND screen-layout-tests)
    add_executable(screen-overlay-tests tests/screen_overlay_tests.cpp)
    target_link_libraries(screen-overlay-tests PRIVATE chart-renderer)
    add_test(NAME screen-overlay-tests COMMAND screen-overlay-tests)
    set_tests_properties(screen-overlay-tests PROPERTIES TIMEOUT 5)
    add_executable(graticule-tests tests/graticule_tests.cpp)
    target_link_libraries(graticule-tests PRIVATE chart-renderer)
    add_test(NAME graticule-tests COMMAND graticule-tests)
    set_tests_properties(graticule-tests PROPERTIES TIMEOUT 5)
    add_executable(touch-crosshair-tests tests/touch_crosshair_tests.cpp)
    target_link_libraries(touch-crosshair-tests PRIVATE chart-ui)
    add_test(NAME touch-crosshair-tests COMMAND touch-crosshair-tests)
    set_tests_properties(touch-crosshair-tests PROPERTIES TIMEOUT 5)
    add_executable(touch-controls-tests tests/touch_controls_tests.cpp)
    target_link_libraries(touch-controls-tests PRIVATE chart-ui-widgets chart-renderer)
    add_test(NAME touch-controls-tests COMMAND touch-controls-tests)
    set_tests_properties(touch-controls-tests PROPERTIES TIMEOUT 5)
    add_executable(ui-widget-tests tests/ui_widget_tests.cpp)
    target_link_libraries(ui-widget-tests PRIVATE chart-ui-widgets)
    add_test(NAME ui-widget-tests COMMAND ui-widget-tests)
    set_tests_properties(ui-widget-tests PROPERTIES TIMEOUT 5)
    add_executable(status-bar-tests tests/status_bar_tests.cpp)
    target_link_libraries(status-bar-tests PRIVATE chart-ui)
    add_test(NAME status-bar-tests COMMAND status-bar-tests)
    set_tests_properties(status-bar-tests PROPERTIES TIMEOUT 10)
    add_executable(measure-tool-tests tests/measure_tool_tests.cpp)
    target_link_libraries(measure-tool-tests PRIVATE chart-ui)
    add_test(NAME measure-tool-tests COMMAND measure-tool-tests)
    set_tests_properties(measure-tool-tests PROPERTIES TIMEOUT 20)

    add_executable(chart-piano-tests tests/chart_piano_tests.cpp)
    target_link_libraries(chart-piano-tests PRIVATE chart-ui)
    add_test(NAME chart-piano-tests COMMAND chart-piano-tests)
    set_tests_properties(chart-piano-tests PROPERTIES TIMEOUT 10)
    add_executable(layer-menu-tests tests/layer_menu_tests.cpp)
    target_link_libraries(layer-menu-tests PRIVATE chart-ui)
    add_test(NAME layer-menu-tests COMMAND layer-menu-tests)
    set_tests_properties(layer-menu-tests PROPERTIES TIMEOUT 10)
    add_executable(scheduler-tests tests/scheduler_tests.cpp)
    target_link_libraries(scheduler-tests PRIVATE chart-data Threads::Threads)
    add_test(NAME scheduler-tests COMMAND scheduler-tests)
    set_tests_properties(scheduler-tests PROPERTIES TIMEOUT 15)
    add_executable(job-window-tests tests/job_window_tests.cpp)
    target_link_libraries(job-window-tests PRIVATE chart-data Threads::Threads)
    add_test(NAME job-window-tests COMMAND job-window-tests)
    set_tests_properties(job-window-tests PROPERTIES TIMEOUT 10)
    add_executable(chart-plan-tests tests/chart_plan_tests.cpp)
    target_link_libraries(chart-plan-tests PRIVATE chart-data)
    add_test(NAME chart-plan-tests COMMAND chart-plan-tests)
    set_tests_properties(chart-plan-tests PROPERTIES TIMEOUT 15)
    set_property(TARGET osea-tests PROPERTY EXCLUDE_FROM_ALL FALSE)
    add_test(NAME osea-tests COMMAND osea-tests)
    set_tests_properties(osea-tests PROPERTIES TIMEOUT 15)

    add_executable(cm93-tests tests/cm93_tests.cpp)
    target_link_libraries(cm93-tests PRIVATE chart-data deps::chart-data LibLZMA::LibLZMA)
    add_test(NAME cm93-tests COMMAND cm93-tests)
    set_tests_properties(cm93-tests PROPERTIES TIMEOUT 30)

    add_executable(provider-catalog-tests tests/provider_catalog_tests.cpp)
    target_link_libraries(provider-catalog-tests PRIVATE chart-data deps::chart-data)
    add_test(NAME provider-catalog-tests COMMAND provider-catalog-tests)
    set_tests_properties(provider-catalog-tests PROPERTIES TIMEOUT 15)

    add_executable(chart-inventory-tests tests/chart_inventory_tests.cpp)
    target_link_libraries(chart-inventory-tests PRIVATE chart-data)
    add_test(NAME chart-inventory-tests COMMAND chart-inventory-tests)
    set_tests_properties(chart-inventory-tests PROPERTIES TIMEOUT 10)

    add_executable(elwis-catalog-tests tests/elwis_catalog_tests.cpp)
    target_link_libraries(elwis-catalog-tests PRIVATE chart-data)
    add_test(NAME elwis-catalog-tests COMMAND elwis-catalog-tests)
    set_tests_properties(elwis-catalog-tests PROPERTIES TIMEOUT 5)
    add_executable(world-coastline-tests tests/world_coastline_tests.cpp)
    target_link_libraries(world-coastline-tests PRIVATE chart-data)
    add_test(NAME world-coastline-tests COMMAND world-coastline-tests)

    if(NOT CHART_API_SANITIZER STREQUAL "none")
        get_property(SANITIZED_TESTS DIRECTORY PROPERTY TESTS)
        foreach(TEST IN LISTS SANITIZED_TESTS)
            # Instrumented code is several times slower. Scale the limits
            # instead of removing them, so that a hang still fails.
            get_test_property(${TEST} TIMEOUT TEST_LIMIT)
            if(TEST_LIMIT)
                math(EXPR TEST_LIMIT "4 * ${TEST_LIMIT}")
                set_tests_properties(${TEST} PROPERTIES TIMEOUT ${TEST_LIMIT})
            endif()
            # Without TZ, glibc reloads the time zone in every mktime call.
            # TSan cannot see the lock inside glibc and reports a race.
            if(CHART_API_SANITIZER STREQUAL "thread")
                set_property(TEST ${TEST} APPEND PROPERTY ENVIRONMENT TZ=UTC)
            endif()
        endforeach()
    endif()
endif()

add_executable(raster-tile-benchmark EXCLUDE_FROM_ALL tools/benchmark_raster_tiles.cpp)
target_link_libraries(raster-tile-benchmark PRIVATE chart-data)
add_executable(chart-memory-benchmark EXCLUDE_FROM_ALL tools/benchmark_chart_memory.cpp)
target_link_libraries(chart-memory-benchmark PRIVATE chart-data)

add_executable(osea-product-check EXCLUDE_FROM_ALL tools/storage/osea_verify.cpp)
target_link_libraries(osea-product-check PRIVATE chart-data OpenSSL::Crypto)

# Build only on the Linux generation runner. Installed clients use chart-data.
add_executable(chart_api-support-export EXCLUDE_FROM_ALL src/tools/support_export.cpp)
target_link_libraries(chart_api-support-export PRIVATE chart-data chart-sqlite)
