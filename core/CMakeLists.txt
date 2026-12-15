# Horton Cam magkönyvtár (hortoncam-core) – platformfüggetlen C
# Használja: az OBS-plugin (add_subdirectory) és a Horton Cam Desktop.
# Önállóan is fordítható (tesztekhez): cmake -S core -B build-core -DHC_CORE_TESTS=ON
cmake_minimum_required(VERSION 3.22...3.30)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(hortoncam-core LANGUAGES C)
  set(CMAKE_C_STANDARD 17)
  set(CMAKE_C_STANDARD_REQUIRED TRUE)
endif()

option(HC_CORE_TESTS "A magkönyvtár tesztjeinek fordítása" OFF)
option(HC_CORE_DECODER "Videódekóder (FFmpeg) a magban" ON)

# ---- TLS 1.3: saját, statikusan beépített Mbed TLS 3.6.8 (biztonsági javítások + szálbiztos PSA kulcstár).
# A rendszerben/OBS-ben lévő mbedTLS régebbi lehet és szálbiztonság nélkül készülhetett, ezért nem azt használjuk.
# A forrás ellenőrzött hash-sel: ha helyben megvan (.deps), onnan; különben a hivatalos GitHub-kiadásból.
include(FetchContent)
set(HC_MBEDTLS_VERSION 3.6.8)
set(HC_MBEDTLS_SHA256 bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b)
if(NOT HC_MBEDTLS_TARBALL)
  set(HC_MBEDTLS_TARBALL "${CMAKE_CURRENT_SOURCE_DIR}/../.deps/mbedtls-${HC_MBEDTLS_VERSION}.tar.bz2")
endif()
if(EXISTS "${HC_MBEDTLS_TARBALL}")
  set(HC_MBEDTLS_URL "${HC_MBEDTLS_TARBALL}")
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
  "${CMAKE_CURRENT_SOURCE_DIR}/mbedtls-config/hc-mbedtls-user-config.h"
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
foreach(_hc_t IN ITEMS mbedtls mbedx509 mbedcrypto everest p256m)
  if(TARGET ${_hc_t})
    set_target_properties(${_hc_t} PROPERTIES COMPILE_WARNING_AS_ERROR OFF POSITION_INDEPENDENT_CODE ON)
  endif()
endforeach()
# A threading_alt.h a könyvtárnak és a magnak is kell.
target_include_directories(mbedcrypto PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/mbedtls-config")

# ---- JSON: jansson (ugyanaz, amit az OBS is használ)
find_package(jansson CONFIG QUIET)
if(TARGET jansson::jansson)
  set(HC_JANSSON jansson::jansson)
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(HC_JANSSON_PC REQUIRED IMPORTED_TARGET jansson)
  set(HC_JANSSON PkgConfig::HC_JANSSON_PC)
endif()

# ---- a mag
add_library(hortoncam-core STATIC)
target_sources(
  hortoncam-core
  PRIVATE
    src/hc-log.c
    src/hc-util.c
    src/hc-pair.c
    src/hc-net.c
    src/hc-conn.c
    src/hc-identity.c
    src/hc-threading.c
    src/hc-client.c
    src/hc-mdns-table.c
    src/hc-keywrap.c
)
if(WIN32)
  target_sources(hortoncam-core PRIVATE src/platform/hc-platform-win.c src/platform/hc-mdns-win.c)
  target_link_libraries(hortoncam-core PUBLIC ws2_32 dnsapi crypt32 bcrypt)
  target_compile_definitions(hortoncam-core PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
else()
  target_sources(hortoncam-core PRIVATE src/platform/hc-platform-posix.c)
  find_package(Threads REQUIRED)
  target_link_libraries(hortoncam-core PUBLIC Threads::Threads)
  # Kulcstár: Linuxon Secret Service (libsecret, futásidőben betöltve), macOS: Keychain – később
  if(APPLE)
    target_sources(hortoncam-core PRIVATE src/platform/hc-keyring-none.c)
  else()
    target_sources(hortoncam-core PRIVATE src/platform/hc-keyring-linux.c)
    target_link_libraries(hortoncam-core PUBLIC ${CMAKE_DL_LIBS})
  endif()
  # mDNS: Linuxon Avahi (ha nincs, csak kézi cím); macOS: dns_sd – később
  find_package(PkgConfig QUIET)
  if(PKG_CONFIG_FOUND AND NOT APPLE)
    pkg_check_modules(HC_AVAHI IMPORTED_TARGET avahi-client)
  endif()
  if(HC_AVAHI_FOUND)
    target_sources(hortoncam-core PRIVATE src/platform/hc-mdns-avahi.c)
    target_link_libraries(hortoncam-core PRIVATE PkgConfig::HC_AVAHI)
  else()
    message(WARNING "Horton Cam: Avahi (avahi-client) nem található – mDNS-felderítés nélkül, csak kézi cím")
    target_sources(hortoncam-core PRIVATE src/platform/hc-mdns-none.c)
  endif()
endif()
set_target_properties(hortoncam-core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(hortoncam-core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# A saját mbedTLS fejlécei előzzék meg a máshonnan (pl. obs-deps) elérhető régebbieket.
target_include_directories(
  hortoncam-core
  BEFORE
  PUBLIC "${hc_mbedtls_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/mbedtls-config"
)
target_link_libraries(hortoncam-core PUBLIC mbedtls mbedx509 mbedcrypto PRIVATE ${HC_JANSSON})

if(HC_CORE_DECODER)
  find_path(HC_FFMPEG_INCLUDE_DIR libavcodec/avcodec.h REQUIRED)
  find_library(HC_AVCODEC_LIBRARY avcodec REQUIRED)
  find_library(HC_AVUTIL_LIBRARY avutil REQUIRED)
  target_sources(hortoncam-core PRIVATE src/hc-decoder.c)
  target_include_directories(hortoncam-core PRIVATE "${HC_FFMPEG_INCLUDE_DIR}")
  target_link_libraries(hortoncam-core PUBLIC "${HC_AVCODEC_LIBRARY}" "${HC_AVUTIL_LIBRARY}")
else()
  target_sources(hortoncam-core PRIVATE src/hc-decoder-none.c)
endif()

if(HC_CORE_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
