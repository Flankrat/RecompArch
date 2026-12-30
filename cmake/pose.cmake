# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- webcam body tracking (batch 14)
# What runtime/motion/pose_onnx.cpp needs to find a body in a camera picture, downloaded at
# configure time and pinned by SHA-256 (the same files and pins as Free Riders Recompiled's
# scripts/fetch_pose_model.py, commit e2ea76b3):
#   ONNX Runtime 1.30.0 (MIT, Microsoft; its ThirdPartyNotices ship with it): the library that runs
#     the models. NEVER LINKED: the program only has its headers and loads the library itself
#     (dlopen / LoadLibrary) once the player picks a camera mode (owner ruling K1), from the
#     program's pose/ folder (Android: the app's native library folder).
#   The MediaPipe person detector and pose model (Apache-2.0, Google's MediaPipe, converted by
#     OpenCV Zoo at commit 47534e27), with OpenCV Zoo's licence file for them.
# Everything lands in ${RECOMP_OUT_DIR}/pose/ (Android: the runtime as ${RECOMP_OUT_DIR}/
# libonnxruntime.so for the app's jniLibs; tools/package_android.sh) and the notices in
# ${RECOMP_OUT_DIR}/licenses/, which the packages ship (tools/package.ps1, package_linux*.sh).
#
# Sets RECOMP_POSE_INCLUDE (ONNX Runtime's headers) and RECOMP_POSE_DIR (the pose/ folder of the
# build's out folder); RECOMP_POSE_INCLUDE is empty when the downloads failed (the camera mode then
# says "no pose model" and the rest of the program is unaffected).
set(RECOMP_POSE_CACHE ${CMAKE_BINARY_DIR}/pose-downloads)
set(_ort_version 1.30.0)
# (FRR keeps byte-for-byte copies of Microsoft's archives as release assets: Microsoft's GitHub
# releases went missing for a while in Nov 2026. A copy is only used if it has the pinned hash.)
set(_ort_mirror https://github.com/YuutaTsubasa/Free-Riders-Recompiled/releases/download/deps-onnxruntime-${_ort_version})
set(_zoo https://media.githubusercontent.com/media/opencv/opencv_zoo/47534e27c9851bb1128ccc0102f1145e27f23f98/models)
set(_zoo_raw https://raw.githubusercontent.com/opencv/opencv_zoo/47534e27c9851bb1128ccc0102f1145e27f23f98/models)

# recomp_pose_fetch(<file name> <sha256> <url> [<url>...]): the first URL that gives the pinned
# file; result in RECOMP_POSE_CACHE/<file name>. Sets <file name>_OK.
function(recomp_pose_fetch name sha)
    set(dest ${RECOMP_POSE_CACHE}/${name})
    if(EXISTS ${dest})
        file(SHA256 ${dest} have)
        if(have STREQUAL sha)
            set(${name}_OK TRUE PARENT_SCOPE)
            return()
        endif()
    endif()
    foreach(url ${ARGN})
        message(STATUS "pose: fetching ${url}")
        file(DOWNLOAD ${url} ${dest}.partial STATUS st TLS_VERIFY ON)
        list(GET st 0 code)
        if(code EQUAL 0)
            file(SHA256 ${dest}.partial have)
            if(have STREQUAL sha)
                file(RENAME ${dest}.partial ${dest})
                set(${name}_OK TRUE PARENT_SCOPE)
                return()
            endif()
            message(WARNING "pose: ${url} has SHA-256 ${have}, not the pinned ${sha}")
        endif()
        file(REMOVE ${dest}.partial)
    endforeach()
    message(WARNING "pose: no source gave ${name}: webcam body tracking is left out of this build")
    set(${name}_OK FALSE PARENT_SCOPE)
endfunction()

set(RECOMP_POSE_INCLUDE "")
set(RECOMP_POSE_DIR ${RECOMP_OUT_DIR}/pose)
set(_ort_ok FALSE)
if(MACOS)
    # (no camera backend there yet, so no pose model either: nothing is downloaded)
elseif(WIN32)
    recomp_pose_fetch(onnxruntime-win-x64-${_ort_version}.zip
        c6ba983baf5681af108599675d2a89c2d145512d02de28aed0bff177cd0ba949
        https://github.com/microsoft/onnxruntime/releases/download/v${_ort_version}/onnxruntime-win-x64-${_ort_version}.zip
        ${_ort_mirror}/onnxruntime-win-x64-${_ort_version}.zip)
    set(_ort_archive onnxruntime-win-x64-${_ort_version}.zip)
    set(_ort_root onnxruntime-win-x64-${_ort_version})
    set(_ort_ok ${onnxruntime-win-x64-${_ort_version}.zip_OK})
else()
    # Linux's package; on Android also its notices (the Android AAR carries none; the release's
    # notices are the same)
    recomp_pose_fetch(onnxruntime-linux-x64-${_ort_version}.tgz
        a5ed5a3cac51fbb2e90da632ae43d19212faaa20e76484e62bcb7c23ddb3b3fd
        https://github.com/microsoft/onnxruntime/releases/download/v${_ort_version}/onnxruntime-linux-x64-${_ort_version}.tgz
        ${_ort_mirror}/onnxruntime-linux-x64-${_ort_version}.tgz)
    set(_ort_archive onnxruntime-linux-x64-${_ort_version}.tgz)
    set(_ort_root onnxruntime-linux-x64-${_ort_version})
    set(_ort_ok ${onnxruntime-linux-x64-${_ort_version}.tgz_OK})
    if(ANDROID)
        recomp_pose_fetch(onnxruntime-android-${_ort_version}.aar
            e7fb945e402205f6db858d65bb78d2bdb0812317b383976c9e3bceb4862c73f1
            https://repo1.maven.org/maven2/com/microsoft/onnxruntime/onnxruntime-android/${_ort_version}/onnxruntime-android-${_ort_version}.aar)
        if(NOT onnxruntime-android-${_ort_version}.aar_OK)
            set(_ort_ok FALSE)
        endif()
    endif()
endif()
if(NOT MACOS)
recomp_pose_fetch(pose_estimation_mediapipe_2023mar.onnx
    9d89c599319a18fb7d2e28451a883476164543182bafca5f09eb2cf767ed2f3f
    ${_zoo}/pose_estimation_mediapipe/pose_estimation_mediapipe_2023mar.onnx)
recomp_pose_fetch(person_detection_mediapipe_2023mar.onnx
    47fd5599d6fa17608f03e0eb0ae230baa6e597d7e8a2c8199fe00abea55a701f
    ${_zoo}/person_detection_mediapipe/person_detection_mediapipe_2023mar.onnx)
recomp_pose_fetch(mediapipe-LICENSE
    58d1e17ffe5109a7ae296caafcadfdbe6a7d176f0bc4ab01e12a689b0499d8bd
    ${_zoo_raw}/pose_estimation_mediapipe/LICENSE)
endif()

if(_ort_ok AND pose_estimation_mediapipe_2023mar.onnx_OK AND person_detection_mediapipe_2023mar.onnx_OK AND mediapipe-LICENSE_OK)
    # unpacked once per archive (the folder named after it)
    set(_ort ${RECOMP_POSE_CACHE}/unpacked/${_ort_root})
    if(NOT EXISTS ${_ort}/include/onnxruntime_cxx_api.h)
        file(ARCHIVE_EXTRACT INPUT ${RECOMP_POSE_CACHE}/${_ort_archive} DESTINATION ${RECOMP_POSE_CACHE}/unpacked)
    endif()
    set(RECOMP_POSE_INCLUDE ${_ort}/include)
    file(MAKE_DIRECTORY ${RECOMP_POSE_DIR} ${RECOMP_OUT_DIR}/licenses)
    if(WIN32)
        # (onnxruntime_providers_shared.dll: the runtime looks for it beside itself)
        file(COPY ${_ort}/lib/onnxruntime.dll ${_ort}/lib/onnxruntime_providers_shared.dll DESTINATION ${RECOMP_POSE_DIR})
    elseif(ANDROID)
        set(_aar ${RECOMP_POSE_CACHE}/unpacked/onnxruntime-android-${_ort_version})
        if(NOT EXISTS ${_aar}/jni/arm64-v8a/libonnxruntime.so)
            file(ARCHIVE_EXTRACT INPUT ${RECOMP_POSE_CACHE}/onnxruntime-android-${_ort_version}.aar DESTINATION ${_aar})
        endif()
        # the AAR's own headers (the same API as the desktop package's)
        set(RECOMP_POSE_INCLUDE ${_aar}/headers)
        file(COPY ${_aar}/jni/arm64-v8a/libonnxruntime.so DESTINATION ${RECOMP_OUT_DIR})
    else()
        # the library under the name it asks for (its soname), not the symlink chain
        configure_file(${_ort}/lib/libonnxruntime.so.${_ort_version} ${RECOMP_POSE_DIR}/libonnxruntime.so.1 COPYONLY)
    endif()
    file(COPY ${RECOMP_POSE_CACHE}/pose_estimation_mediapipe_2023mar.onnx
              ${RECOMP_POSE_CACHE}/person_detection_mediapipe_2023mar.onnx DESTINATION ${RECOMP_POSE_DIR})
    configure_file(${_ort}/LICENSE ${RECOMP_OUT_DIR}/licenses/onnxruntime-LICENSE.txt COPYONLY)
    configure_file(${_ort}/ThirdPartyNotices.txt ${RECOMP_OUT_DIR}/licenses/onnxruntime-ThirdPartyNotices.txt COPYONLY)
    configure_file(${RECOMP_POSE_CACHE}/mediapipe-LICENSE ${RECOMP_OUT_DIR}/licenses/mediapipe-pose-models-LICENSE.txt COPYONLY)
    message(STATUS "pose: ONNX Runtime ${_ort_version} headers ${RECOMP_POSE_INCLUDE}; runtime and models in ${RECOMP_POSE_DIR}")
endif()

# runtime/motion's per-platform files in a source list: one camera backend (win32 / v4l2 /
# android / none) and the ONNX estimator when the headers are here.
function(recomp_motion_sources var capture)
    set(s ${${var}})
    list(FILTER s EXCLUDE REGEX "/runtime/motion/(camera_capture_(win32|v4l2|android|none)|pose_onnx)[.]cpp$")
    list(APPEND s ${CMAKE_SOURCE_DIR}/runtime/motion/camera_capture_${capture}.cpp)
    if(RECOMP_POSE_INCLUDE)
        list(APPEND s ${CMAKE_SOURCE_DIR}/runtime/motion/pose_onnx.cpp)
    endif()
    set(${var} ${s} PARENT_SCOPE)
endfunction()
# A target that has the estimator: ONNX Runtime's headers (only headers: the library is loaded at
# run time) and the dynamic loader.
function(recomp_pose_target target)
    if(RECOMP_POSE_INCLUDE)
        target_include_directories(${target} SYSTEM PRIVATE ${RECOMP_POSE_INCLUDE})
        target_compile_definitions(${target} PRIVATE RECOMP_HAS_POSE)
        if(NOT WIN32)
            target_link_libraries(${target} PRIVATE dl)
        endif()
    endif()
endfunction()
