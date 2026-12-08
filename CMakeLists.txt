cmake_minimum_required(VERSION 3.24)
project(chat_ui_backend VERSION 0.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(LogosSdk REQUIRED)
find_package(LogosViewModule REQUIRED)

set(LOGOS_GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/generated" CACHE PATH "Generated provider C++ bindings directory")
set(LOGOS_CLIENTS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/generated-clients" CACHE PATH "Generated client C++ bindings directory")
set(LOGOS_PLACEMENT "direct" CACHE STRING "Module placement (direct or hosted)")
option(LOGOS_SHARED_RUNTIME "Link liblogos_sdk dynamically" OFF)

add_library(chat_ui_backend SHARED
    "${LOGOS_GENERATED_DIR}/chat_ui_backend_module.cpp"
    src/chat_utils.cpp
    src/chat_ui_engine.cpp
    src/logos_chat_client.cpp
    src/chat_ui_module.cpp
)

target_include_directories(chat_ui_backend PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${LOGOS_GENERATED_DIR}"
    "${LOGOS_CLIENTS_DIR}"
)

target_link_libraries(chat_ui_backend PRIVATE
    LogosViewModule::view_cbor
)

target_compile_options(chat_ui_backend PRIVATE
    -Wall -Wextra -Wpedantic -Werror
)

logos_configure_module_target(
    TARGET chat_ui_backend
    EXPORTS_MAP "${LOGOS_GENERATED_DIR}/chat_ui_backend.map"
    EXPORTS_EXP "${LOGOS_GENERATED_DIR}/chat_ui_backend.exp"
    PLACEMENT "${LOGOS_PLACEMENT}"
)
