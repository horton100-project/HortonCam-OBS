cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" OFF)
option(ENABLE_QT "Use Qt functionality" OFF)

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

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
endif()

target_sources(${CMAKE_PROJECT_NAME} PRIVATE src/plugin-main.c src/hc-source.c src/hc-qr.cpp)

# A Horton Cam magkönyvtár: protokoll, TLS 1.3 (saját Mbed TLS 3.6.8), párosítás, felderítés, dekódolás.
# Platformfüggetlen; a Horton Cam Desktop is ezt használja (core/CMakeLists.txt).
add_subdirectory(core)

# QR-kód – az OBS hivatalos obs-deps csomagjából
find_package(qrcodegencpp REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE hortoncam-core qrcodegencpp::qrcodegencpp)
# A mag (és a saját mbedTLS) fejlécei előzzék meg az obs-deps-ben lévő régebbi mbedTLS-t.
target_include_directories(
  ${CMAKE_PROJECT_NAME}
  BEFORE
  PRIVATE "$<TARGET_PROPERTY:hortoncam-core,INTERFACE_INCLUDE_DIRECTORIES>"
)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})
