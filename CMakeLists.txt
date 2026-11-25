cmake_minimum_required(VERSION 4.2)

set(NAME "ROCK_Emitters")
set(FRIENDLY_NAME "ROCK Emitters")
set(VERSION 0.7.4)

set(ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(SOURCE_DIR "${ROOT_DIR}/src")
set(BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}")
get_filename_component(WORKSPACE_ROOT "${ROOT_DIR}/../../PROJECT_ROCK_V2" ABSOLUTE)

if(PROJECT_SOURCE_DIR STREQUAL PROJECT_BINARY_DIR)
  message(FATAL_ERROR "In-source builds are not allowed")
endif()

macro(set_from_environment VARIABLE)
  if(NOT DEFINED ${VARIABLE} AND DEFINED ENV{${VARIABLE}})
    set(${VARIABLE} $ENV{${VARIABLE}})
  endif()
endmacro()

set_from_environment(VCPKG_ROOT)
if(DEFINED VCPKG_ROOT)
  set(CMAKE_TOOLCHAIN_FILE
    "${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake"
    CACHE STRING "")
  set(VCPKG_TARGET_TRIPLET "x64-windows-static" CACHE STRING "")
  set(CMAKE_MSVC_RUNTIME_LIBRARY
    "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    CACHE STRING "")
else()
  message(FATAL_ERROR "VCPKG_ROOT is not set")
endif()

if(DEFINED COMMON_LIB_F4VR_PATH AND
    NOT COMMON_LIB_F4VR_PATH STREQUAL "")
  set(COMMON_LIB_F4VR_PATH_SELECTED
    "${COMMON_LIB_F4VR_PATH}"
    CACHE PATH "" FORCE)
else()
  set(COMMON_LIB_F4VR_PATH_SELECTED
    "${WORKSPACE_ROOT}/libraries_and_tools/CommonLibF4VR"
    CACHE PATH "" FORCE)
endif()
if(NOT EXISTS
    "${COMMON_LIB_F4VR_PATH_SELECTED}/CommonLibF4/include/REL/Relocation.h")
  message(FATAL_ERROR
    "CommonLibF4VR path not found in '${COMMON_LIB_F4VR_PATH_SELECTED}'")
endif()

# ROCK publishes its provider API from its own include/ directory.
set(ROCK_INCLUDE_DIR "${WORKSPACE_ROOT}/main_projects/ROCK/include"
  CACHE PATH "ROCK public include directory")
if(NOT EXISTS "${ROCK_INCLUDE_DIR}/ROCK/Client.h")
  message(FATAL_ERROR "ROCK headers not found in '${ROCK_INCLUDE_DIR}'; set ROCK_INCLUDE_DIR.")
endif()
# RPS UI Framework draws the optional debug visualizer.
set(RPSUI_INCLUDE_DIR "${WORKSPACE_ROOT}/../ui_mods/RPS_UI_Framework/include"
  CACHE PATH "RPS UI Framework public include directory")
if(NOT EXISTS "${RPSUI_INCLUDE_DIR}/RPS_UI_Framework/WorldDraw.h")
  message(FATAL_ERROR "RPS UI Framework headers not found in '${RPSUI_INCLUDE_DIR}'; set RPSUI_INCLUDE_DIR.")
endif()
# RPS Framework's staged package: the settings file (RPS::Settings) and the
# header-only hook chaining (RPS/Runtime/HookChain.h).
set(RPSFramework_DIR "${WORKSPACE_ROOT}/my_frameworks_and_sdks/RPS_Framework/build-fast/stage/lib/cmake/RPSFramework"
  CACHE PATH "RPS Framework staged package")

project(${NAME} VERSION ${VERSION} LANGUAGES CXX)

add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_DEBUG OFF)
set(F4SE_SUPPORT_XBYAK ON CACHE BOOL "" FORCE)
set(ENABLE_FALLOUT_NG OFF CACHE BOOL "" FORCE)
set(ENABLE_FALLOUT_F4 OFF CACHE BOOL "" FORCE)
set(ENABLE_FALLOUT_VR ON CACHE BOOL "" FORCE)

add_subdirectory(
  "${COMMON_LIB_F4VR_PATH_SELECTED}"
  "CommonLibF4"
  EXCLUDE_FROM_ALL)

configure_file(
  "${ROOT_DIR}/cmake/version.rc.in"
  "${BUILD_DIR}/version.rc"
  @ONLY)
configure_file(
  "${ROOT_DIR}/cmake/Version.h.in"
  "${BUILD_DIR}/include/Version.h"
  @ONLY)

set(ROCK_EMITTERS_CRASH_CAPTURE_DIRECTORY "" CACHE PATH
  "Opt-in automatic crash capture output directory; empty disables capture.")
configure_file("${ROOT_DIR}/cmake/CrashCaptureConfig.h.in"
  "${BUILD_DIR}/include/CrashCaptureConfig.h" @ONLY)
add_library(ROCKEmittersCrashCapture STATIC "${SOURCE_DIR}/support/CrashCapture.cpp")
target_include_directories(ROCKEmittersCrashCapture PUBLIC "${SOURCE_DIR}")
target_compile_features(ROCKEmittersCrashCapture PUBLIC cxx_std_23)
target_compile_definitions(ROCKEmittersCrashCapture PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
add_executable(ROCK_Emitters_CrashCapture "${SOURCE_DIR}/support/CrashCaptureHelper.cpp")
target_include_directories(ROCK_Emitters_CrashCapture PRIVATE "${SOURCE_DIR}")
target_compile_features(ROCK_Emitters_CrashCapture PRIVATE cxx_std_23)
target_compile_definitions(ROCK_Emitters_CrashCapture PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(ROCK_Emitters_CrashCapture PRIVATE dbghelp.lib)

add_library(ROCKEmittersCore STATIC
  "${SOURCE_DIR}/runtime/ReticleQualification.cpp"
  "${SOURCE_DIR}/runtime/ReticleQualification.h"
  "${SOURCE_DIR}/runtime/ReticleCachePolicy.h"
  "${SOURCE_DIR}/runtime/ReticlePolicy.cpp"
  "${SOURCE_DIR}/runtime/ReticlePolicy.h"
  "${SOURCE_DIR}/runtime/LaserDotPolicy.cpp"
  "${SOURCE_DIR}/runtime/LaserDotPolicy.h"
  "${SOURCE_DIR}/runtime/MuzzleRayPolicy.cpp"
  "${SOURCE_DIR}/runtime/MuzzleRayPolicy.h"
)
target_compile_features(ROCKEmittersCore PUBLIC cxx_std_23)
target_include_directories(ROCKEmittersCore PUBLIC "${SOURCE_DIR}")
target_compile_options(ROCKEmittersCore PRIVATE
  /sdl
  /utf-8
  /permissive-
  /Zc:__cplusplus
  /Zc:preprocessor
  /W4
)

add_library(${PROJECT_NAME} SHARED
  "${SOURCE_DIR}/PCH.h"
  "${SOURCE_DIR}/ROCKEmittersMain.cpp"
  "${SOURCE_DIR}/exports.def"
  "${SOURCE_DIR}/mods-config/ModsConfigClient.cpp"
  "${SOURCE_DIR}/mods-config/ModsConfigClient.h"
  "${SOURCE_DIR}/mods-config/ModsConfigFO4Api.h"
  "${SOURCE_DIR}/runtime/EmitterConfig.cpp"
  "${SOURCE_DIR}/runtime/EmitterConfig.h"
  "${SOURCE_DIR}/runtime/EmitterSettingsFile.cpp"
  "${SOURCE_DIR}/runtime/Fo4VrScene.h"
  "${SOURCE_DIR}/runtime/LaserDotScene.cpp"
  "${SOURCE_DIR}/runtime/LaserDotScene.h"
  "${SOURCE_DIR}/runtime/LaserHitLightScene.cpp"
  "${SOURCE_DIR}/runtime/LaserHitLightScene.h"
  "${SOURCE_DIR}/runtime/WeaponEmitterScene.cpp"
  "${SOURCE_DIR}/runtime/LaserRuntime.cpp"
  "${SOURCE_DIR}/runtime/LaserRuntime.h"
  "${SOURCE_DIR}/runtime/RockConnection.h"
  "${SOURCE_DIR}/runtime/RenderPassLifetimeTrace.cpp"
  "${SOURCE_DIR}/runtime/RenderPassLifetimeTrace.h"
  "${SOURCE_DIR}/runtime/ReticleRenderer.cpp"
  "${SOURCE_DIR}/runtime/ReticleRenderer.h"
  "${SOURCE_DIR}/runtime/ReticleDrawHook.h"
  "${SOURCE_DIR}/runtime/ReticleRunPass.h"
  "${SOURCE_DIR}/runtime/ReticleFramePublication.h"
  "${SOURCE_DIR}/runtime/ReticleBatchRouting.h"
  "${SOURCE_DIR}/runtime/ReticlePassSubmission.h"
  "${SOURCE_DIR}/runtime/ReticleShaders.h"
  "${SOURCE_DIR}/runtime/ReticleMeshReadback.h"
  "${SOURCE_DIR}/runtime/ReticleVisibilityProbe.h"
  "${SOURCE_DIR}/runtime/ReticleVertexColor.h"
  "${SOURCE_DIR}/support/Logger.h"
  "${BUILD_DIR}/include/Version.h"
  "${BUILD_DIR}/version.rc"
)

target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)
target_compile_definitions(${PROJECT_NAME} PRIVATE
  UNICODE
  _UNICODE
  WIN32_LEAN_AND_MEAN
  NOMINMAX
  NOMMNOSOUND
)
target_include_directories(${PROJECT_NAME} PRIVATE
  "${BUILD_DIR}/include"
  "${ROCK_INCLUDE_DIR}"
  "${RPSUI_INCLUDE_DIR}"
  "${SOURCE_DIR}"
)

find_package(spdlog CONFIG REQUIRED)
find_package(RPSFramework CONFIG REQUIRED)
target_link_libraries(${PROJECT_NAME} PRIVATE
  RPS::Settings
  ROCKEmittersCore
  ROCKEmittersCrashCapture
  CommonLibF4::CommonLibF4
  spdlog::spdlog
  shell32.lib
  d3d11.lib
  d3dcompiler.lib
)
add_dependencies(${PROJECT_NAME} ROCK_Emitters_CrashCapture)

target_precompile_headers(${PROJECT_NAME} PRIVATE "${SOURCE_DIR}/PCH.h")
target_compile_options(${PROJECT_NAME} PRIVATE
  /sdl
  /utf-8
  /Zi
  /permissive-
  /Zc:__cplusplus
  /Zc:preprocessor
  /W4
  "$<$<CONFIG:RELEASE>:/Zc:inline;/JMC-;/Ob3>"
)
target_link_options(${PROJECT_NAME} PRIVATE
  "/DEF:${SOURCE_DIR}/exports.def"
  "$<$<CONFIG:DEBUG>:/INCREMENTAL;/OPT:NOREF;/OPT:NOICF>"
  "$<$<CONFIG:RELEASE>:/INCREMENTAL:NO;/OPT:REF;/OPT:ICF;/DEBUG:FULL>"
)
string(REPLACE
  "/Ob2"
  "/Ob3"
  CMAKE_CXX_FLAGS_RELEASE
  "${CMAKE_CXX_FLAGS_RELEASE}")

option(
  POST_BUILD_COPY_PLUGIN
  "Copy ROCK Emitters to a mod root."
  OFF)
set(
  COPY_PLUGIN_BASE_PATH
  ""
  CACHE STRING
  "Semicolon-separated mod roots containing F4SE/Plugins.")
if(POST_BUILD_COPY_PLUGIN)
  if(COPY_PLUGIN_BASE_PATH STREQUAL "")
    message(FATAL_ERROR
      "COPY_PLUGIN_BASE_PATH is required when POST_BUILD_COPY_PLUGIN is enabled")
  endif()
  foreach(copy_path IN LISTS COPY_PLUGIN_BASE_PATH)
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory
        "${copy_path}/F4SE/Plugins"
      COMMAND ${CMAKE_COMMAND} -E copy
        "$<TARGET_FILE:${PROJECT_NAME}>"
        "${copy_path}/F4SE/Plugins/"
      COMMAND ${CMAKE_COMMAND} -E copy
        "$<TARGET_PDB_FILE:${PROJECT_NAME}>"
        "${copy_path}/F4SE/Plugins/"
      COMMAND ${CMAKE_COMMAND} -E copy
        "$<TARGET_FILE:ROCK_Emitters_CrashCapture>"
        "${copy_path}/F4SE/Plugins/"
      COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${ROOT_DIR}/data/mod"
        "${copy_path}"
      COMMENT "Deploying ${PROJECT_NAME} to '${copy_path}'"
    )
  endforeach()
endif()

option(
  BUILD_ROCK_EMITTERS_TESTS
  "Build focused ROCK Emitters tests."
  OFF)
if(BUILD_ROCK_EMITTERS_TESTS)
  enable_testing()

  add_executable(ROCKEmittersCrashCaptureTests "${ROOT_DIR}/tests/CrashCaptureTests.cpp")
  target_link_libraries(ROCKEmittersCrashCaptureTests PRIVATE ROCKEmittersCrashCapture dbghelp.lib)
  add_dependencies(ROCKEmittersCrashCaptureTests ROCK_Emitters_CrashCapture)
  add_test(NAME ROCKEmittersCrashCaptureTests COMMAND "$<TARGET_FILE:ROCKEmittersCrashCaptureTests>"
    "$<TARGET_FILE:ROCK_Emitters_CrashCapture>" "${BUILD_DIR}/crash-capture-tests")
  add_test(NAME ROCKEmittersCleanupReadCaptureTests COMMAND "$<TARGET_FILE:ROCKEmittersCrashCaptureTests>"
    "$<TARGET_FILE:ROCK_Emitters_CrashCapture>" "${BUILD_DIR}/crash-capture-tests" --read-test)
  add_test(NAME ROCKEmittersLargeProcessCaptureTests COMMAND "$<TARGET_FILE:ROCKEmittersCrashCaptureTests>"
    "$<TARGET_FILE:ROCK_Emitters_CrashCapture>" "${BUILD_DIR}/crash-capture-tests" --large-test)

  add_executable(ROCKEmittersWeaponEmitterTests "${ROOT_DIR}/tests/WeaponEmitterPolicyTests.cpp")
  target_compile_features(ROCKEmittersWeaponEmitterTests PRIVATE cxx_std_23)
  target_include_directories(ROCKEmittersWeaponEmitterTests PRIVATE "${SOURCE_DIR}")
  add_test(NAME ROCKEmittersWeaponEmitterTests COMMAND "$<TARGET_FILE:ROCKEmittersWeaponEmitterTests>")

  add_executable(ROCKEmittersSettingsTests "${ROOT_DIR}/tests/SettingsFileTests.cpp"
    "${SOURCE_DIR}/runtime/EmitterSettingsFile.cpp")
  target_compile_features(ROCKEmittersSettingsTests PRIVATE cxx_std_23)
  target_include_directories(ROCKEmittersSettingsTests PRIVATE "${SOURCE_DIR}")
  target_link_libraries(ROCKEmittersSettingsTests PRIVATE RPS::Settings)
  target_compile_options(ROCKEmittersSettingsTests PRIVATE /UNDEBUG /utf-8)
  target_compile_definitions(ROCKEmittersSettingsTests PRIVATE NOMINMAX
    ROCK_EMITTERS_SETTINGS_TEST_DIR="${BUILD_DIR}/settings-test")
  add_test(NAME ROCKEmittersSettingsTests COMMAND "$<TARGET_FILE:ROCKEmittersSettingsTests>" "${ROOT_DIR}/data/config")

  find_package(nlohmann_json CONFIG REQUIRED)
  add_executable(ROCKEmittersModsConfigSpecTests "${ROOT_DIR}/tests/ModsConfigSpecTests.cpp"
    "${SOURCE_DIR}/runtime/EmitterSettingsFile.cpp")
  target_compile_features(ROCKEmittersModsConfigSpecTests PRIVATE cxx_std_23)
  target_include_directories(ROCKEmittersModsConfigSpecTests PRIVATE "${SOURCE_DIR}")
  target_link_libraries(ROCKEmittersModsConfigSpecTests PRIVATE RPS::Settings nlohmann_json::nlohmann_json)
  target_compile_options(ROCKEmittersModsConfigSpecTests PRIVATE /utf-8)
  target_compile_definitions(ROCKEmittersModsConfigSpecTests PRIVATE NOMINMAX
    ROCK_EMITTERS_MODS_CONFIG_SPEC="${ROOT_DIR}/data/mod/ModsConfigFO4/Config/ROCK_Emitters/spec.json"
    ROCK_EMITTERS_MODS_CONFIG_TEST_DIR="${BUILD_DIR}/mods-config-spec-test")
  add_test(NAME ROCKEmittersModsConfigSpecTests COMMAND "$<TARGET_FILE:ROCKEmittersModsConfigSpecTests>")

  add_executable(ROCKEmittersReticleTests "${ROOT_DIR}/tests/ReticleTests.cpp")
  target_compile_features(ROCKEmittersReticleTests PRIVATE cxx_std_23)
  target_link_libraries(ROCKEmittersReticleTests PRIVATE ROCKEmittersCore d3d11.lib d3dcompiler.lib)
  target_compile_definitions(ROCKEmittersReticleTests PRIVATE NOMINMAX)
  add_test(NAME ROCKEmittersReticleTests COMMAND "$<TARGET_FILE:ROCKEmittersReticleTests>")

  add_executable(ROCKEmittersMuzzleRayPolicyTests
    "${ROOT_DIR}/tests/MuzzleRayPolicyTests.cpp")
  target_compile_features(
    ROCKEmittersMuzzleRayPolicyTests
    PRIVATE cxx_std_23)
  target_link_libraries(
    ROCKEmittersMuzzleRayPolicyTests
    PRIVATE ROCKEmittersCore)
  target_compile_options(ROCKEmittersMuzzleRayPolicyTests PRIVATE
    /sdl
    /utf-8
    /permissive-
    /Zc:__cplusplus
    /Zc:preprocessor
    /W4
  )
  add_test(
    NAME ROCKEmittersMuzzleRayPolicyTests
    COMMAND "$<TARGET_FILE:ROCKEmittersMuzzleRayPolicyTests>")

  add_executable(ROCKEmittersConnectionTests
    "${ROOT_DIR}/tests/RockConnectionTests.cpp")
  target_compile_features(ROCKEmittersConnectionTests PRIVATE cxx_std_23)
  target_include_directories(ROCKEmittersConnectionTests PRIVATE
    "${SOURCE_DIR}"
    "${ROCK_INCLUDE_DIR}")
  target_compile_options(ROCKEmittersConnectionTests PRIVATE
    /sdl /utf-8 /permissive- /Zc:__cplusplus /Zc:preprocessor /W4)
  add_test(
    NAME ROCKEmittersConnectionTests
    COMMAND "$<TARGET_FILE:ROCKEmittersConnectionTests>")
endif()

# Tests share build-fast but stay out of the default build, so building and deploying the
# plugin never compiles them. Build them with `--target build_tests`, then run ctest.
function(fo4dev_collect_targets directory result)
  get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
  get_property(children DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
  foreach(child IN LISTS children)
    cmake_path(IS_PREFIX CMAKE_SOURCE_DIR "${child}" NORMALIZE child_is_ours)
    if(child_is_ours)
      fo4dev_collect_targets("${child}" child_targets)
      list(APPEND targets ${child_targets})
    endif()
  endforeach()
  set(${result} ${targets} PARENT_SCOPE)
endfunction()
fo4dev_collect_targets("${CMAKE_SOURCE_DIR}" fo4dev_targets)
add_custom_target(build_tests)
foreach(fo4dev_target IN LISTS fo4dev_targets)
  get_target_property(fo4dev_target_type ${fo4dev_target} TYPE)
  string(TOLOWER "${fo4dev_target}" fo4dev_target_name)
  if(fo4dev_target_name MATCHES "test" AND fo4dev_target_type MATCHES "^(EXECUTABLE|STATIC_LIBRARY|OBJECT_LIBRARY)$")
    set_target_properties(${fo4dev_target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
    if(fo4dev_target_type STREQUAL "EXECUTABLE")
      add_dependencies(build_tests ${fo4dev_target})
    endif()
  endif()
endforeach()
