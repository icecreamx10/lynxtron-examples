cmake_minimum_required(VERSION 3.20)
project(lynx_scintilla_module LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Scintilla Support (static lib, independent of napi)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)
  set(GTK4_SCINTILLA_ROOT "" CACHE PATH "Pinned Gtk4Scintilla source/build directory")
  find_library(GTK4_SCINTILLA_LIBRARY gtk4scintilla HINTS "${GTK4_SCINTILLA_ROOT}" REQUIRED)
  if(NOT EXISTS "${GTK4_SCINTILLA_ROOT}/scintilla/include/ScintillaWidget.h")
    message(FATAL_ERROR "Set GTK4_SCINTILLA_ROOT to the pinned GTK4 Scintilla checkout")
  endif()
else()
  add_subdirectory(scintilla)
endif()

option(LYNXTRON_EDITOR_TESTS "Build native editor regression tests" OFF)
if(WIN32 AND LYNXTRON_EDITOR_TESTS)
    enable_testing()
    add_executable(document_load_test module/document_load_win_test.cc)
    target_include_directories(document_load_test PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(document_load_test PRIVATE scintilla)
    add_test(NAME document_load COMMAND document_load_test)
endif()

set(LYNX_HEADERS_INCLUDE "${CMAKE_SOURCE_DIR}/node_modules/@lynx-js/lynx-library-headers/include" CACHE PATH "Lynx public headers")

# ---------------------------------------------------------------------------
# 1. bindings_lib — uses standard napi.h (no namespace remap)
# ---------------------------------------------------------------------------
add_library(bindings_lib OBJECT
  bindings/bind_napi.cc
)
target_include_directories(bindings_lib PRIVATE
  ${CMAKE_JS_INC}
  ${CMAKE_SOURCE_DIR}
  "${LYNX_HEADERS_INCLUDE}"
)

# ---------------------------------------------------------------------------
# 2. module_lib — uses weak-node-api namespace remap
#    Contains the C++ module class and the platform native view.
# ---------------------------------------------------------------------------
set(SCINTILLA_VIEW_SOURCES
  module/scintilla_extension_module.cc
  module/scintilla_extension_module.h
  module/scintilla_view.h
)
if(APPLE)
  list(APPEND SCINTILLA_VIEW_SOURCES module/scintilla_view.mm)
elseif(WIN32)
  list(APPEND SCINTILLA_VIEW_SOURCES module/scintilla_view_win.cc)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  list(APPEND SCINTILLA_VIEW_SOURCES module/scintilla_view_linux.cc)
else()
  message(FATAL_ERROR "Unsupported native editor platform")
endif()

add_library(module_lib OBJECT
  ${SCINTILLA_VIEW_SOURCES}
)
target_include_directories(module_lib PRIVATE
  ${CMAKE_JS_INC}
  ${CMAKE_SOURCE_DIR}
  "${LYNX_HEADERS_INCLUDE}"
  "${CMAKE_SOURCE_DIR}/scintilla/include"
  "${CMAKE_SOURCE_DIR}/scintilla/src"
  "${CMAKE_SOURCE_DIR}/scintilla/lexlib"
  "${CMAKE_SOURCE_DIR}/scintilla/call"
)
if(APPLE)
  target_include_directories(module_lib PRIVATE "${CMAKE_SOURCE_DIR}/scintilla/cocoa")
elseif(WIN32)
  target_include_directories(module_lib PRIVATE "${CMAKE_SOURCE_DIR}/scintilla/win32")
endif()
target_compile_definitions(module_lib PRIVATE
  NAPI_CPP_CUSTOM_NAMESPACE=weak_node_api
  USE_WEAK_SUFFIX_NAPI
  NAPI_DISABLE_CPP_RTTI
  NAPI_DISABLE_CPP_EXCEPTIONS
  SCI_NAMESPACE
)
if(MSVC)
  target_compile_options(module_lib PRIVATE /EHsc /bigobj)
else()
  target_compile_options(module_lib PRIVATE -fPIC -fvisibility=hidden)
endif()
if(APPLE)
  set_source_files_properties(module/scintilla_view.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
endif()

# ---------------------------------------------------------------------------
# 3. Main shared lib — links objects from both
# ---------------------------------------------------------------------------
add_library(${PROJECT_NAME} SHARED
  ${CMAKE_JS_SRC}
  $<TARGET_OBJECTS:bindings_lib>
  $<TARGET_OBJECTS:module_lib>
)

set_target_properties(${PROJECT_NAME} PROPERTIES
  PREFIX ""
  SUFFIX ".node"
)

target_include_directories(${PROJECT_NAME} PRIVATE
  ${CMAKE_JS_INC}
  ${CMAKE_SOURCE_DIR}
  "${LYNX_HEADERS_INCLUDE}"
)

target_compile_definitions(${PROJECT_NAME} PRIVATE
  SCI_NAMESPACE
)

if(MSVC)
  target_compile_options(${PROJECT_NAME} PRIVATE /EHsc /bigobj)
else()
  target_compile_options(${PROJECT_NAME} PRIVATE -fPIC -fvisibility=hidden)
endif()

if(APPLE)
  set_target_properties(${PROJECT_NAME} PROPERTIES
    MACOSX_RPATH ON
    LINK_FLAGS "-undefined dynamic_lookup"
  )
  find_library(CORE_FOUNDATION_FRAMEWORK CoreFoundation)
  find_library(IO_SURFACE_FRAMEWORK IOSurface)
  find_library(CORE_GRAPHICS_FRAMEWORK CoreGraphics)
  find_library(CORE_TEXT_FRAMEWORK CoreText)
  find_library(COCOA_FRAMEWORK Cocoa)
  find_library(QUARTZ_FRAMEWORK QuartzCore)
  find_library(IMAGE_IO_FRAMEWORK ImageIO)
  find_library(CORE_SERVICES_FRAMEWORK CoreServices)

  target_link_libraries(${PROJECT_NAME} PRIVATE
    scintilla
    ${CORE_FOUNDATION_FRAMEWORK}
    ${IO_SURFACE_FRAMEWORK}
    ${CORE_GRAPHICS_FRAMEWORK}
    ${CORE_TEXT_FRAMEWORK}
    ${COCOA_FRAMEWORK}
    ${QUARTZ_FRAMEWORK}
    ${IMAGE_IO_FRAMEWORK}
    ${CORE_SERVICES_FRAMEWORK}
  )
elseif(WIN32)
  # Lynxtron runtime layout changed: import libs now live directly under `dist/`.
  set(LYNXTRON_RUNTIME_DIR "${CMAKE_SOURCE_DIR}/../node_modules/@lynx-js/lynxtron/dist")
  set(LYNXTRON_IMPORT_LIB "${LYNXTRON_RUNTIME_DIR}/lynxtron.dll.lib")
  if(NOT EXISTS "${LYNXTRON_IMPORT_LIB}")
    set(LYNXTRON_RUNTIME_DIR "${CMAKE_SOURCE_DIR}/../node_modules/@lynx-js/lynxtron/dist/devtool")
    set(LYNXTRON_IMPORT_LIB "${LYNXTRON_RUNTIME_DIR}/lynxtron.dll.lib")
  endif()
  if(NOT EXISTS "${LYNXTRON_IMPORT_LIB}")
    set(LYNXTRON_RUNTIME_DIR "${CMAKE_SOURCE_DIR}/../node_modules/@lynx-js/lynxtron/dist/win32/x64")
    set(LYNXTRON_IMPORT_LIB "${LYNXTRON_RUNTIME_DIR}/lynxtron.dll.lib")
  endif()
  if(NOT EXISTS "${LYNXTRON_IMPORT_LIB}")
    message(FATAL_ERROR "Lynxtron Windows import library not found: ${LYNXTRON_IMPORT_LIB}")
  endif()

  target_compile_definitions(${PROJECT_NAME} PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _CRT_SECURE_NO_WARNINGS
  )
  target_link_libraries(${PROJECT_NAME} PRIVATE
    ${CMAKE_JS_LIB}
    "${LYNXTRON_IMPORT_LIB}"
    scintilla
    user32
    gdi32
    imm32
    ole32
    oleaut32
    advapi32
    comctl32
    d2d1
    dwrite
    d3d11
  )
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set_target_properties(bindings_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_compile_definitions(module_lib PRIVATE GTK)
  target_include_directories(module_lib BEFORE PRIVATE "${GTK4_SCINTILLA_ROOT}/scintilla/include")
  target_link_libraries(module_lib PRIVATE PkgConfig::GTK4)
  target_link_libraries(${PROJECT_NAME} PRIVATE PkgConfig::GTK4 "${GTK4_SCINTILLA_LIBRARY}")
  set_target_properties(${PROJECT_NAME} PROPERTIES
    BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "$ORIGIN")
  add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GTK4_SCINTILLA_LIBRARY}" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GTK4_SCINTILLA_ROOT}/LICENSE" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/Gtk4Scintilla-LICENSE.txt"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GTK4_SCINTILLA_ROOT}/scintilla/License.txt" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/Scintilla-LICENSE.txt")
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND LYNXTRON_EDITOR_TESTS)
  enable_testing()
  add_executable(gtk_editor_dispatch_test module/gtk_editor_dispatch_test.cc)
  target_include_directories(gtk_editor_dispatch_test PRIVATE "${CMAKE_SOURCE_DIR}")
  target_link_libraries(gtk_editor_dispatch_test PRIVATE PkgConfig::GTK4)
  add_test(NAME gtk_editor_dispatch COMMAND gtk_editor_dispatch_test)
endif()
