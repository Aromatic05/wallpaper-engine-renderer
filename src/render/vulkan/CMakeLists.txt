set(LIB_NAME wpVulkan)

find_package(Vulkan REQUIRED)
include(CheckIncludeFileCXX)
check_include_file_cxx(cuda.h HANABI_HAS_CUDA_HEADER)
if(NOT APPLE AND NOT WIN32)
  pkg_check_modules(GSTREAMER REQUIRED
      gstreamer-1.0
      gstreamer-app-1.0
      gstreamer-allocators-1.0
      gstreamer-video-1.0
      libdrm
      libva
      gio-2.0)
  pkg_check_modules(GSTREAMER_VA QUIET gstreamer-va-1.0)
  pkg_check_modules(GSTREAMER_CUDA QUIET gstreamer-cuda-1.0)
  set(HANABI_VIDEO_TEXTURE_CACHE_SRC VideoTextureCache.cpp)
elseif(WIN32)
  set(HANABI_VIDEO_TEXTURE_CACHE_SRC VideoTextureCacheWin.cpp)
else()
  set(HANABI_VIDEO_TEXTURE_CACHE_SRC VideoTextureCacheMac.mm)
  set_source_files_properties(VideoTextureCacheMac.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
endif()

add_library(${LIB_NAME}
STATIC
Instance.cpp
Device.cpp
GraphicsPipeline.cpp
Shader.cpp
StagingBuffer.cpp
Swapchain.cpp
TextureCache.cpp
${HANABI_VIDEO_TEXTURE_CACHE_SRC}
Parameters.cpp
Vma.cpp
vulkan_wrapper.cpp
)

target_link_libraries(${LIB_NAME}
PUBLIC
	glslang
    spirv-reflect-static
	${Vulkan_LIBRARIES}
    wpScene
PRIVATE
	SPIRV
    $<$<BOOL:${GSTREAMER_FOUND}>:${GSTREAMER_LIBRARIES}>
    $<$<BOOL:${GSTREAMER_VA_FOUND}>:${GSTREAMER_VA_LIBRARIES}>
    $<$<BOOL:${GSTREAMER_CUDA_FOUND}>:${GSTREAMER_CUDA_LIBRARIES}>
)
if(APPLE)
  target_link_libraries(${LIB_NAME} PRIVATE
      "-framework AVFoundation"
      "-framework CoreMedia"
      "-framework CoreVideo"
      "-framework Foundation")
elseif(WIN32)
  target_link_libraries(${LIB_NAME} PRIVATE
      mfplat
      mfreadwrite
      mfuuid
      ole32)
endif()
target_include_directories(${LIB_NAME}
  PUBLIC include
         ../../../include
         ${Vulkan_INCLUDE_DIRS}
  PRIVATE
    include/vulkan
    include/vkk
    ../../common/scene
    $<$<BOOL:${GSTREAMER_FOUND}>:${GSTREAMER_INCLUDE_DIRS}>
    $<$<BOOL:${GSTREAMER_VA_FOUND}>:${GSTREAMER_VA_INCLUDE_DIRS}>
    $<$<BOOL:${GSTREAMER_CUDA_FOUND}>:${GSTREAMER_CUDA_INCLUDE_DIRS}>)
if(GSTREAMER_FOUND)
  target_compile_definitions(${LIB_NAME} PRIVATE GST_USE_UNSTABLE_API)
endif()
if(GSTREAMER_VA_FOUND)
  target_compile_definitions(${LIB_NAME} PRIVATE HANABI_HAS_GST_VA=1)
endif()
if(HANABI_HAS_CUDA_HEADER AND GSTREAMER_CUDA_FOUND)
  target_compile_definitions(${LIB_NAME} PRIVATE HANABI_HAS_CUDA_INTEROP=1)
endif()
if(HANABI_HAS_DXC)
  target_compile_definitions(${LIB_NAME} PRIVATE HANABI_HAS_DXC=1)
  if(WIN32)
    # Load dxcompiler.dll lazily via LoadLibraryExW on first HLSL compile so warm SPIR-V cache
    # startups do not map the 24+ MiB DXC/DXIL DLLs into process memory.
    target_include_directories(${LIB_NAME} PRIVATE
        $<TARGET_PROPERTY:Hanabi::DxCompiler,INTERFACE_INCLUDE_DIRECTORIES>)
  else()
    target_link_libraries(${LIB_NAME} PRIVATE Hanabi::DxCompiler)
  endif()
  if(TARGET HanabiVendoredDxc)
    add_dependencies(${LIB_NAME} HanabiVendoredDxc)
  endif()
endif()
if(MSVC)
  target_compile_options(${LIB_NAME} PRIVATE ${warn_opts})
else()
  target_compile_options(${LIB_NAME} PRIVATE ${warn_opts} -Wno-missing-field-initializers ${GSTREAMER_CFLAGS_OTHER})
endif()
set_property(TARGET ${LIB_NAME} PROPERTY POSITION_INDEPENDENT_CODE ON)
