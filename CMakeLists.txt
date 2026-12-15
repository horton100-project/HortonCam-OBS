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

# QR-kód: Windowson/macOS-en az OBS hivatalos obs-deps csomagjából; Linuxon (ahol a rendszerben ritkán van)
# a forrásból, ellenőrzött hash-sel.
if(NOT WIN32 AND NOT APPLE)
  find_package(qrcodegencpp QUIET)
endif()
if(TARGET qrcodegencpp::qrcodegencpp OR WIN32 OR APPLE)
  find_package(qrcodegencpp REQUIRED)
  set(HC_QRCODEGEN qrcodegencpp::qrcodegencpp)
else()
  include(FetchContent)
  FetchContent_Declare(
    hc_qrcodegen
    URL "https://github.com/nayuki/QR-Code-generator/archive/refs/tags/v1.8.0.tar.gz"
    URL_HASH SHA256=2ec0a4d33d6f521c942eeaf473d42d5fe139abcfa57d2beffe10c5cf7d34ae60
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_MakeAvailable(hc_qrcodegen)
  add_library(hc_qrcodegen STATIC "${hc_qrcodegen_SOURCE_DIR}/cpp/qrcodegen.cpp")
  target_include_directories(hc_qrcodegen PUBLIC "${hc_qrcodegen_SOURCE_DIR}/cpp")
  set_target_properties(hc_qrcodegen PROPERTIES POSITION_INDEPENDENT_CODE ON COMPILE_WARNING_AS_ERROR OFF)
  set(HC_QRCODEGEN hc_qrcodegen)
endif()
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE hortoncam-core ${HC_QRCODEGEN})
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # A beépített (statikus) mbedTLS és a többi könyvtár szimbólumai ne látsszanak kifelé:
  # így nem ütközhetnek az OBS folyamatában esetleg betöltött másik mbedTLS-sel.
  target_link_options(${CMAKE_PROJECT_NAME} PRIVATE "LINKER:--exclude-libs,ALL")
endif()
# A mag (és a saját mbedTLS) fejlécei előzzék meg az obs-deps-ben lévő régebbi mbedTLS-t.
target_include_directories(
  ${CMAKE_PROJECT_NAME}
  BEFORE
  PRIVATE "$<TARGET_PROPERTY:hortoncam-core,INTERFACE_INCLUDE_DIRECTORIES>"
)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})
