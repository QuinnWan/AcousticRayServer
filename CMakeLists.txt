cmake_minimum_required(VERSION 3.15)
project(AcousticRayServer VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall "$<$<CONFIG:Release>:-O3>")
find_package(Threads REQUIRED)
find_package(GDAL CONFIG REQUIRED HINTS
    "$ENV{CONDA_PREFIX}/lib/cmake/gdal"
    "$ENV{HOME}/miniforge3/envs/geo/lib/cmake/gdal")
message(STATUS "GDAL configuration: ${GDAL_DIR}")
get_filename_component(_gdal_prefix "${GDAL_DIR}/../../.." ABSOLUTE)
find_path(NETCDF_INCLUDE_DIR netcdf.h HINTS "${_gdal_prefix}/include" "$ENV{CONDA_PREFIX}/include")
find_library(NETCDF_LIBRARY NAMES netcdf HINTS "${_gdal_prefix}/lib" "$ENV{CONDA_PREFIX}/lib")
if(NOT NETCDF_INCLUDE_DIR OR NOT NETCDF_LIBRARY)
    message(FATAL_ERROR "Native NetCDF development library not found. Install libnetcdf in your GDAL environment or set NETCDF_INCLUDE_DIR and NETCDF_LIBRARY.")
endif()
add_library(NetCDF::NetCDF UNKNOWN IMPORTED)
set_target_properties(NetCDF::NetCDF PROPERTIES IMPORTED_LOCATION "${NETCDF_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${NETCDF_INCLUDE_DIR}")

add_library(OceanEnvironment STATIC src/environment/OceanEnvironment.cpp)
target_include_directories(OceanEnvironment PUBLIC src/environment)
target_link_libraries(OceanEnvironment PUBLIC Threads::Threads GDAL::GDAL NetCDF::NetCDF)
target_compile_definitions(OceanEnvironment PRIVATE OCEAN_DEFAULT_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/woa23")
# Missing-value masks must remain IEEE compliant even in optimized builds.
target_compile_options(OceanEnvironment PRIVATE "$<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-fno-fast-math>")

add_library(AcousticModels STATIC
    src/acoustics/model/RaySolver.cpp src/acoustics/model/Environment.cpp
    src/acoustics/model/TerrainReader.cpp src/acoustics/model/AcousticModel.cpp)
target_include_directories(AcousticModels PUBLIC src/acoustics/model)
target_link_libraries(AcousticModels PUBLIC OceanEnvironment)
target_compile_options(AcousticModels PRIVATE "$<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-fno-fast-math>")
add_library(AcousticPresentation STATIC
    src/acoustics/presentation/AcousticDisplay.cpp
    src/acoustics/presentation/AcousticMapper.cpp)
target_include_directories(AcousticPresentation PUBLIC src/acoustics/presentation)
target_link_libraries(AcousticPresentation PUBLIC AcousticModels)

add_library(SimulationCore STATIC
    src/simulation/core/SimulationCore.cpp
    src/simulation/core/SimulationBehavior.cpp
    src/simulation/core/SimulationConditions.cpp
    src/simulation/core/SimulationModelRegistry.cpp
    src/simulation/core/SimulationMissions.cpp
    src/simulation/core/SimulationGeometry.cpp
    src/simulation/core/SimulationResources.cpp
    src/simulation/core/SimulationInteractions.cpp
    src/simulation/core/SimulationPersistence.cpp)
target_include_directories(SimulationCore PUBLIC src/simulation/core)
add_library(SimulationAdapters STATIC src/simulation/adapters/SimulationModels.cpp)
target_include_directories(SimulationAdapters PUBLIC src/simulation/adapters)
target_link_libraries(SimulationAdapters PUBLIC SimulationCore AcousticModels)
add_library(SimulationScenario STATIC src/simulation/scenario/ScenarioLoader.cpp)
target_include_directories(SimulationScenario PUBLIC src/simulation/scenario)
target_link_libraries(SimulationScenario PUBLIC SimulationAdapters)
target_compile_definitions(SimulationScenario PRIVATE
    ACOUSTIC_DEFAULT_TERRAIN_FILE="${CMAKE_CURRENT_SOURCE_DIR}/data/ocean_terrain.tif"
    ACOUSTIC_DEFAULT_OCEAN_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/woa23")
add_library(SimulationTasks STATIC src/simulation/tasks/SimulationTaskManager.cpp)
target_include_directories(SimulationTasks PUBLIC src/simulation/tasks)
target_link_libraries(SimulationTasks PUBLIC SimulationScenario Threads::Threads)

add_library(HttpCommon STATIC src/http/common/HttpServerConfig.cpp
    src/http/common/HttpRequestSupport.cpp)
target_include_directories(HttpCommon PUBLIC src/http/common third_party/httplib)
target_link_libraries(HttpCommon PUBLIC GDAL::GDAL)
add_library(OceanData STATIC src/http/routes/OceanRoutes.cpp)
target_include_directories(OceanData PUBLIC src/http/routes)
target_link_libraries(OceanData PUBLIC HttpCommon OceanEnvironment)
add_library(OceanHttp ALIAS OceanData)
add_library(AcousticHttp STATIC src/http/routes/AcousticRoutes.cpp)
target_include_directories(AcousticHttp PUBLIC src/http/routes)
target_link_libraries(AcousticHttp PUBLIC HttpCommon AcousticPresentation)
add_library(SimulationHttp STATIC src/http/routes/SimulationTaskRoutes.cpp)
target_include_directories(SimulationHttp PUBLIC src/http/routes)
target_link_libraries(SimulationHttp PUBLIC HttpCommon SimulationTasks)

add_executable(SimulationRunner src/apps/SimulationRunner.cpp)
target_link_libraries(SimulationRunner PRIVATE SimulationScenario)
add_executable(SimulationAnalysis src/apps/SimulationAnalysis.cpp)
target_link_libraries(SimulationAnalysis PRIVATE SimulationScenario)
add_executable(SimulationBenchmark src/apps/SimulationBenchmark.cpp)
target_link_libraries(SimulationBenchmark PRIVATE SimulationAdapters)
add_executable(SimulationScenarioTool src/apps/SimulationScenarioTool.cpp)
target_link_libraries(SimulationScenarioTool PRIVATE SimulationScenario)
add_executable(OceanDataServer src/apps/OceanServerMain.cpp)
target_link_libraries(OceanDataServer PRIVATE OceanHttp)
option(BUILD_ACOUSTIC_SERVER "Build acoustic and terrain service" ON)
if(BUILD_ACOUSTIC_SERVER)
    add_executable(${PROJECT_NAME} src/apps/AcousticServerMain.cpp)
    target_link_libraries(${PROJECT_NAME} PRIVATE AcousticHttp OceanHttp SimulationHttp)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        ACOUSTIC_DEFAULT_TERRAIN_FILE="${CMAKE_CURRENT_SOURCE_DIR}/data/ocean_terrain.tif"
        SIMULATION_DEFAULT_SCENARIO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scenarios")
endif()

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_executable(OceanNativeTests tests/test_ocean_native.cpp)
    target_link_libraries(OceanNativeTests PRIVATE OceanHttp)
    target_compile_definitions(OceanNativeTests PRIVATE OCEAN_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/woa23")
    target_compile_options(OceanNativeTests PRIVATE "$<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-fno-fast-math>")
    add_test(NAME OceanNativeTests COMMAND OceanNativeTests)
    add_executable(ModelTests tests/test_models.cpp)
    target_link_libraries(ModelTests PRIVATE AcousticPresentation)
    add_test(NAME ModelTests COMMAND ModelTests)
    add_executable(ModelValidation tests/model_validation.cpp)
    target_link_libraries(ModelValidation PRIVATE AcousticModels)
    target_compile_definitions(ModelValidation PRIVATE
        VALIDATION_PROJECT_VERSION="${PROJECT_VERSION}")
    add_test(NAME ModelValidationTests COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_model_validation.py
        $<TARGET_FILE:ModelValidation>
        ${CMAKE_CURRENT_BINARY_DIR}/model-validation.json)
    add_executable(AcousticHttpTests tests/test_acoustic_http.cpp)
    target_link_libraries(AcousticHttpTests PRIVATE AcousticHttp OceanHttp)
    add_test(NAME AcousticHttpTests COMMAND AcousticHttpTests)
    add_executable(SimulationTests tests/test_simulation.cpp)
    target_link_libraries(SimulationTests PRIVATE SimulationAdapters)
    add_test(NAME SimulationTests COMMAND SimulationTests)
    add_executable(SimulationRegistryTests verification/test_simulation_registry.cpp)
    target_link_libraries(SimulationRegistryTests PRIVATE SimulationScenario)
    target_compile_definitions(SimulationRegistryTests PRIVATE
        SIMULATION_REGISTRY_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/scenarios/p1_conditions.json"
        SIMULATION_ENVIRONMENT_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/scenarios/p1_environment.json"
        OCEAN_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/woa23")
    add_test(NAME SimulationRegistryTests COMMAND SimulationRegistryTests)
    add_test(NAME SimulationResumeTests COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_simulation_resume.py
        $<TARGET_FILE:SimulationRunner>
        ${CMAKE_CURRENT_SOURCE_DIR}/scenarios/first_phase.json)
    add_test(NAME SimulationConditionsTests COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/verification/test_simulation_conditions.py
        $<TARGET_FILE:SimulationRunner>
        ${CMAKE_CURRENT_SOURCE_DIR}/scenarios/p1_conditions.json)
    add_test(NAME SimulationAnalysisTests COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/verification/test_simulation_analysis.py
        $<TARGET_FILE:SimulationAnalysis> $<TARGET_FILE:SimulationRunner>
        ${CMAKE_CURRENT_SOURCE_DIR}/scenarios/p1_conditions.json)
    add_test(NAME SimulationMissionsTests COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/verification/test_simulation_missions.py
        $<TARGET_FILE:SimulationRunner>
        ${CMAKE_CURRENT_SOURCE_DIR}/scenarios/p1_missions.json)
    add_test(NAME SimulationBenchmarkTests COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/verification/test_simulation_benchmark.py
        $<TARGET_FILE:SimulationBenchmark>)
    add_test(NAME SimulationScenarioToolTests COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/verification/test_simulation_scenario_tool.py
        $<TARGET_FILE:SimulationScenarioTool>
        ${CMAKE_CURRENT_SOURCE_DIR}/scenarios/first_phase.json)
    add_test(NAME SimulationResourcesTests COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/verification/test_simulation_resources.py
        $<TARGET_FILE:SimulationAnalysis> $<TARGET_FILE:SimulationRunner>
        ${CMAKE_CURRENT_SOURCE_DIR}/scenarios/p1_resources.json)
    add_test(NAME SimulationMultisideTests COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/verification/test_simulation_multiside.py
        $<TARGET_FILE:SimulationRunner>
        ${CMAKE_CURRENT_SOURCE_DIR}/scenarios/multiside_demo.json
        ${CMAKE_CURRENT_SOURCE_DIR}/scenarios/p0_closure.json)
    if(BUILD_ACOUSTIC_SERVER)
        add_test(NAME SimulationHttpTests COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_simulation_http.py
            $<TARGET_FILE:${PROJECT_NAME}> $<TARGET_FILE:SimulationRunner>
        ${CMAKE_CURRENT_SOURCE_DIR}/scenarios/first_phase.json
        ${CMAKE_CURRENT_SOURCE_DIR}/scenarios/p0_closure.json)
        set_tests_properties(SimulationHttpTests PROPERTIES TIMEOUT 60)
    endif()
    set_tests_properties(OceanNativeTests ModelTests ModelValidationTests AcousticHttpTests SimulationTests SimulationRegistryTests SimulationResumeTests SimulationConditionsTests SimulationAnalysisTests SimulationMissionsTests SimulationBenchmarkTests SimulationScenarioToolTests SimulationResourcesTests SimulationMultisideTests PROPERTIES TIMEOUT 60)
endif()
