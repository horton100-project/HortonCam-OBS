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

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    src/plugin-main.c
    src/hc-source.c
    src/hc-net.c
    src/hc-conn.c
    src/hc-identity.c
    src/hc-mdns.c
    src/hc-qr.cpp
    src/hc-decoder.c
    src/hc-threading.c
)

# FFmpeg (az obs-deps csomagból; futásidőben az OBS saját avcodec DLL-jét használja)
find_path(FFMPEG_INCLUDE_DIR libavcodec/avcodec.h REQUIRED)
find_library(AVCODEC_LIBRARY avcodec REQUIRED)
find_library(AVUTIL_LIBRARY avutil REQUIRED)
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE "${FFMPEG_INCLUDE_DIR}")
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE "${AVCODEC_LIBRARY}" "${AVUTIL_LIBRARY}" ws2_32)

# TLS 1.3: saját, statikusan beépített mbedTLS 3.6.8 (biztonsági javítások + szálbiztos PSA kulcstár).
# Az OBS-szel szállított mbedTLS régebbi és szálbiztonság nélkül készült, ezért nem azt használjuk.
# A forrás ellenőrzött hash-sel: ha a .deps mappában megvan, onnan; különben a hivatalos GitHub-kiadásból.
include(FetchContent)
set(HC_MBEDTLS_VERSION 3.6.8)
set(HC_MBEDTLS_SHA256 bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b)
set(HC_MBEDTLS_LOCAL "${CMAKE_CURRENT_SOURCE_DIR}/.deps/mbedtls-${HC_MBEDTLS_VERSION}.tar.bz2")
if(EXISTS "${HC_MBEDTLS_LOCAL}")
  set(HC_MBEDTLS_URL "${HC_MBEDTLS_LOCAL}")
else()
  set(
    HC_MBEDTLS_URL
    "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${HC_MBEDTLS_VERSION}/mbedtls-${HC_MBEDTLS_VERSION}.tar.bz2"
  )
endif()
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(DISABLE_PACKAGE_CONFIG_AND_INSTALL ON CACHE BOOL "" FORCE)
set(
  MBEDTLS_USER_CONFIG_FILE
  "${CMAKE_CURRENT_SOURCE_DIR}/src/mbedtls-config/hc-mbedtls-user-config.h"
  CACHE FILEPATH
  ""
  FORCE
)
FetchContent_Declare(
  hc_mbedtls
  URL "${HC_MBEDTLS_URL}"
  URL_HASH SHA256=${HC_MBEDTLS_SHA256}
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(hc_mbedtls)
# A külső könyvtár figyelmeztetései ne állítsák meg a fordítást (a saját kódunkra továbbra is hiba).
set_target_properties(mbedtls mbedx509 mbedcrypto PROPERTIES COMPILE_WARNING_AS_ERROR OFF)
foreach(_hc_t IN ITEMS everest p256m)
  if(TARGET ${_hc_t})
    set_target_properties(${_hc_t} PROPERTIES COMPILE_WARNING_AS_ERROR OFF)
  endif()
endforeach()
# A threading_alt.h a könyvtárnak és a pluginnak is kell.
target_include_directories(mbedcrypto PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/mbedtls-config")
# A saját mbedTLS fejlécei előzzék meg az obs-deps-ben lévő régebbieket (az FFmpeg miatt az is az útvonalon van).
target_include_directories(
  ${CMAKE_PROJECT_NAME}
  BEFORE
  PRIVATE "${hc_mbedtls_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src/mbedtls-config"
)

# QR-kód – az OBS hivatalos obs-deps csomagjából
find_package(qrcodegencpp REQUIRED)
target_link_libraries(
  ${CMAKE_PROJECT_NAME}
  PRIVATE mbedtls mbedx509 mbedcrypto qrcodegencpp::qrcodegencpp dnsapi crypt32 bcrypt
)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})
