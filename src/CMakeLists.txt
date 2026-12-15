find_package(OpenGL REQUIRED)
find_package(Vulkan REQUIRED)
if(WIN32)
  find_package(lz4 CONFIG QUIET)
  if(TARGET lz4::lz4)
    set(LZ4_LINK_LIBRARIES lz4::lz4)
    set(LZ4_INCLUDE_DIRS "")
  else()
    FetchContent_Declare(
      lz4
      URL https://github.com/lz4/lz4/archive/refs/tags/v1.10.0.tar.gz
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_GetProperties(lz4)
    if(NOT lz4_POPULATED)
      FetchContent_Populate(lz4)
    endif()
    add_library(wplz4 STATIC
      ${lz4_SOURCE_DIR}/lib/lz4.c
      ${lz4_SOURCE_DIR}/lib/lz4hc.c)
    target_include_directories(wplz4 PUBLIC ${lz4_SOURCE_DIR}/lib)
    set(LZ4_LINK_LIBRARIES wplz4)
    set(LZ4_INCLUDE_DIRS ${lz4_SOURCE_DIR}/lib)
  endif()
else()
  pkg_check_modules(LZ4 REQUIRED liblz4)
endif()
if(NOT APPLE AND NOT WIN32)
  pkg_check_modules(PANGOCAIRO REQUIRED pangocairo)
  pkg_check_modules(PANGOFT2 REQUIRED pangoft2)
  pkg_check_modules(FONTCONFIG REQUIRED fontconfig)
  pkg_check_modules(FREETYPE2 REQUIRED freetype2)
endif()

option(ENABLE_RENDERDOC "Build with renderdoc api" OFF)

if(ENABLE_RENDERDOC)
  add_compile_definitions(ENABLE_RENDERDOC_API=1)
endif()

include(TestBigEndian)
test_big_endian(ENDIAN)
if(ENDIAN)
  add_compile_definitions(WP_BIG_ENDIAN)
endif()

if(MSVC)
  set(warn_opts
      /W3 /permissive- /utf-8 /EHsc /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_USE_MATH_DEFINES /FI${CMAKE_CURRENT_SOURCE_DIR}/common/WinCompat.h
      CACHE INTERNAL "" FORCE)
  add_compile_options(/FI${CMAKE_CURRENT_SOURCE_DIR}/common/WinCompat.h /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS /D_USE_MATH_DEFINES)
else()
  set(warn_opts
      -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wno-unused-variable
      CACHE INTERNAL "" FORCE)
endif()

add_subdirectory(common)
add_subdirectory(host)
add_subdirectory(backend/scene)
add_subdirectory(backend/video)
add_subdirectory(backend/web)
add_subdirectory(render)

set(wallpaper_renderer_sources
  abi/WeRenderer.cpp
  abi/WeProjectSource.cpp
  abi/WeRendererOptions.cpp
  common/Type.cpp
  backend/BuiltinBackendFactory.cpp
  backend/BuiltinSessionFactory.cpp
  api/scene/WEScene.cpp
  api/scene/WESceneOutput.cpp
  api/scene/WESceneSource.cpp
  api/web/Web.cpp
  backend/web/WebBrowserHost.cpp
  host/HostServices.cpp
  output/OutputController.cpp
  output/TextureOutput.cpp
  runtime/WallpaperRuntime.cpp
  runtime/session/WallpaperSession.cpp)

set(InteralLib
    wpSceneBackendModule
)
if(TARGET wpWebBackend)
    list(APPEND InteralLib wpWebBackend)
endif()
if(TARGET wpWebBrowserHost)
    list(APPEND InteralLib wpWebBrowserHost)
endif()
if(TARGET wpVideoBackend)
    list(APPEND InteralLib wpVideoBackend)
endif()

add_library(${PROJECT_NAME}_obj OBJECT ${wallpaper_renderer_sources})
target_compile_definitions(
  ${PROJECT_NAME}_obj
  PRIVATE
    BUILD_WEWEB=$<BOOL:${BUILD_WEWEB}>
    BUILD_WEVIDEO=$<BOOL:${BUILD_WEVIDEO}>)
target_include_directories(
  ${PROJECT_NAME}_obj
  PUBLIC ../include common/utils/include
  PRIVATE . common ${Vulkan_INCLUDE_DIRS})
target_link_libraries(
  ${PROJECT_NAME}_obj
  PUBLIC wpUtils
  PRIVATE ${InteralLib} nlohmann_json)
if(MSVC)
  target_compile_options(${PROJECT_NAME}_obj PRIVATE ${warn_opts})
else()
  target_compile_options(
    ${PROJECT_NAME}_obj
    PRIVATE
      -fvisibility=hidden
      -fvisibility-inlines-hidden)
endif()
set_property(TARGET ${PROJECT_NAME}_obj PROPERTY POSITION_INDEPENDENT_CODE ON)

add_library(${PROJECT_NAME} SHARED $<TARGET_OBJECTS:${PROJECT_NAME}_obj>)
target_compile_definitions(
  ${PROJECT_NAME}
  PRIVATE
    BUILD_WEWEB=$<BOOL:${BUILD_WEWEB}>
    BUILD_WEVIDEO=$<BOOL:${BUILD_WEVIDEO}>)
target_link_libraries(
  ${PROJECT_NAME}
  PUBLIC wpUtils
  PRIVATE ${InteralLib})

target_include_directories(
  ${PROJECT_NAME}
  PUBLIC ../include common/utils/include
  PRIVATE . common)
if(NOT APPLE AND NOT WIN32)
  target_link_options(
    ${PROJECT_NAME}
    PRIVATE
      -Wl,--exclude-libs=ALL)
endif()
set_property(TARGET ${PROJECT_NAME} PROPERTY POSITION_INDEPENDENT_CODE ON)

install(TARGETS ${PROJECT_NAME}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})

add_library(${PROJECT_NAME}-internal STATIC $<TARGET_OBJECTS:${PROJECT_NAME}_obj>)
target_compile_definitions(
  ${PROJECT_NAME}-internal
  PRIVATE
    BUILD_WEWEB=$<BOOL:${BUILD_WEWEB}>
    BUILD_WEVIDEO=$<BOOL:${BUILD_WEVIDEO}>)
target_link_libraries(
  ${PROJECT_NAME}-internal
  PUBLIC wpUtils
  PUBLIC ${InteralLib})
target_include_directories(
  ${PROJECT_NAME}-internal
  PUBLIC
    .
    common
    ../include
    common/utils/include)
set_property(TARGET ${PROJECT_NAME}-internal PROPERTY POSITION_INDEPENDENT_CODE ON)
