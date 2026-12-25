# The native half of the Android app: Rigface's operating logic (src/, shared
# with the desktop and the iPad) and what Android does its own way: audio,
# the QMX's USB port, spots, and the bridge to Kotlin.
cmake_minimum_required(VERSION 3.22.1)
project(rigface LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CORE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../src)

add_library(rigface SHARED
    # shared: everything in src/ that needs neither GTK, GStreamer nor GIO
    ${CORE}/core.cpp
    ${CORE}/dsp.cpp
    ${CORE}/flrig.cpp
    ${CORE}/hamlib.cpp
    ${CORE}/hamlib_ctl.cpp
    ${CORE}/json.cpp
    ${CORE}/keyer.cpp
    ${CORE}/protocol.cpp
    ${CORE}/qmx.cpp
    ${CORE}/qmx_cat.cpp
    ${CORE}/radio.cpp
    ${CORE}/rigctl.cpp
    ${CORE}/scope_model.cpp
    ${CORE}/sim.cpp
    ${CORE}/spots.cpp
    # Android's own
    audio_android.cpp
    jni_util.cpp
    panel_jni.cpp
    qmx_usb_android.cpp
    rigctl_server_android.cpp
    spot_feed_android.cpp)

target_include_directories(rigface PRIVATE ${CORE} ${CMAKE_CURRENT_SOURCE_DIR})
# the demo's simulated band runs as a thread: an app cannot start a program
target_compile_definitions(rigface PRIVATE RIGFACE_SIM_THREAD=1)
# Optimised in debug builds too, as the Makefile's -O2 -g: the DSP has to keep
# up with the radio. audio.h's private fields are the desktop's (GStreamer);
# not all are used here.
target_compile_options(rigface PRIVATE -O2 -g -Wall -Wextra -Wno-unused-private-field)
target_link_libraries(rigface PRIVATE aaudio android jnigraphics log)
