set(LIB_NAME wpAudio)

set(AUDIO_SOURCES
    miniaudio-wrapper.cpp
    SoundCapturer.cpp
    SoundManager.cpp
)

if(APPLE)
    list(APPEND AUDIO_SOURCES MacAudioLoopback.mm)
    set_source_files_properties(MacAudioLoopback.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
endif()

add_library(${LIB_NAME}
    STATIC
    ${AUDIO_SOURCES}
)

target_link_libraries(${LIB_NAME}
PUBLIC
    wpUtils
PRIVATE
    wpFs
)
if(APPLE)
    target_link_libraries(${LIB_NAME} PRIVATE
        "-framework CoreAudio"
        "-framework CoreFoundation"
        "-framework Foundation"
        "-framework AudioToolbox"
    )
endif()
target_include_directories(${LIB_NAME} PUBLIC include PRIVATE include/audio)
target_compile_options(${LIB_NAME} PRIVATE ${warn_opts})
set_property(TARGET ${LIB_NAME} PROPERTY POSITION_INDEPENDENT_CODE ON)
