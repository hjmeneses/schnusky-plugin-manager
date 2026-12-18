cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" ON)
option(ENABLE_QT "Use Qt functionality" ON)

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

# Para consultar GitHub, el catálogo y el foro (hito 2): OBS ya trae libcurl (Windows) o la usa del sistema (macOS, Linux)
find_package(CURL REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE CURL::libcurl)

if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_QT)
  find_package(Qt6 COMPONENTS Widgets Core)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
  target_compile_options(
    ${CMAKE_PROJECT_NAME}
    PRIVATE $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
  )
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON
  )
  if(APPLE)
    # moc asks the compiler for its predefined macros; on the macOS runners that call fails with
    # "conflicting deployment targets", and the plugin does not need them
    set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES AUTOMOC_COMPILER_PREDEFINES OFF)
  endif()
endif()

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    src/plugin-main.cpp
    src/inventory.cpp
    src/manager-dialog.cpp
    src/version.cpp
    src/http.cpp
    src/store.cpp
    src/checker.cpp
    src/updater.cpp
    src/health-fix.cpp
)

if(WIN32)
  # VERSIONINFO de las DLL (versión instalada, SPEC.md sección 6)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE version)
endif()

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

configure_file(cmake/manifest.json.in manifest.json @ONLY)
target_add_resource(${CMAKE_PROJECT_NAME} "${CMAKE_CURRENT_BINARY_DIR}/manifest.json")

if(WIN32)
  # Aplica las actualizaciones con OBS cerrado (SPEC.md, sección 9.4); sin Qt
  add_executable(schnusky-pm-apply WIN32 src/apply/apply-main.cpp src/apply/apply.manifest)
  target_compile_features(schnusky-pm-apply PRIVATE cxx_std_17)
  target_compile_definitions(schnusky-pm-apply PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00)
  target_link_libraries(
    schnusky-pm-apply
    PRIVATE shell32 ole32 user32 gdi32 advapi32
  )
  add_dependencies(${CMAKE_PROJECT_NAME} schnusky-pm-apply)
  install(TARGETS schnusky-pm-apply RUNTIME DESTINATION "${CMAKE_PROJECT_NAME}")
endif()
