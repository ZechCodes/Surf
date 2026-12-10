cmake_minimum_required(VERSION 3.20)
project(surf_sync LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(SURF_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)

# Portable core: standard library only. Shared by Linux and macOS.
add_library(surf_sync_core json.cc client.cc helper_ports.cc)
target_include_directories(surf_sync_core PUBLIC ${SURF_ROOT})
target_compile_options(surf_sync_core PRIVATE -Wall -Wextra -Wpedantic -Werror)

enable_testing()
add_executable(sync-tests ${SURF_ROOT}/tests/sync/client_test.cc)
target_link_libraries(sync-tests PRIVATE surf_sync_core)
add_test(NAME sync-tests COMMAND sync-tests)
add_executable(helper-ports-tests ${SURF_ROOT}/tests/sync/helper_ports_test.cc)
target_link_libraries(helper-ports-tests PRIVATE surf_sync_core)
add_test(NAME helper-ports-tests COMMAND helper-ports-tests)

# Store adapter and the two-client driver need the #7 history Store sources
# (native/history at the accepted commit; tests/sync/prepare.sh extracts it).
set(SURF_HISTORY_SOURCE "" CACHE PATH "Root holding native/history/store.cc")
if(SURF_HISTORY_SOURCE)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SQLITE REQUIRED IMPORTED_TARGET sqlite3)
  add_library(surf_sync_history store_history.cc
              ${SURF_HISTORY_SOURCE}/native/history/store.cc)
  target_include_directories(surf_sync_history PUBLIC ${SURF_HISTORY_SOURCE})
  target_link_libraries(surf_sync_history PUBLIC surf_sync_core)
  add_executable(sync-integration-driver ${SURF_ROOT}/tests/sync/sync_driver.cc)
  target_link_libraries(sync-integration-driver PRIVATE surf_sync_history
                        PkgConfig::SQLITE)
  add_executable(store-history-tests
                 ${SURF_ROOT}/tests/sync/store_history_test.cc)
  target_link_libraries(store-history-tests PRIVATE surf_sync_history
                        PkgConfig::SQLITE)
  add_test(NAME store-history-tests COMMAND store-history-tests)
endif()
