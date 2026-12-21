/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Kinect driver library (batch 13): a plain C interface between the program and
 * recomparch_kinect (recomparch_kinect.dll on Windows, librecomparch_kinect.so on Linux), the one
 * part of RecompArch that talks to a Kinect. RecompArch's own code.
 *
 * Why a library of its own: it holds the open drivers (libfreenect for the Xbox 360 Kinect,
 * libfreenect2 for the Xbox One Kinect, both Apache-2.0, built from source) and links libusb
 * (LGPL-2.1) as a separate shared library (libusb-1.0.dll / libusb-1.0.so) a player can replace.
 * The program loads it only after the player chose a Kinect mode for the game being played
 * (sensor_kinect.cpp); with the default (Controller) it is never loaded, no USB device is listed
 * and no camera is opened (FRR-STUDY 5.2, owner rulings K1/K2). Never Microsoft's Kinect10.dll /
 * Kinect20.dll.
 *
 * The library hands over the cameras only: depth (millimetres) and colour, with the lens. What a
 * Kinect runtime would make of them (the skeleton, the player index, a v2's depth as a v1's) is
 * made by the program (sensor_depth.h), where it is tested without a sensor. */
#ifndef RECOMPARCH_KINECT_DRIVER_H
#define RECOMPARCH_KINECT_DRIVER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RK_DRIVER_ABI 1
#define RK_MODEL_V1 1 /* Kinect for Xbox 360 (or Kinect for Windows v1), libfreenect */
#define RK_MODEL_V2 2 /* Kinect for Xbox One (or Kinect for Windows v2), libfreenect2 */

/* One frame: the newest depth and colour pictures. Pictures are mirrored like the Kinect
 * runtime's (the player's right hand on the picture's right; RECOMP_KINECT_MIRROR=1 turns a
 * sensor's pictures round if it hands them over the other way). The pointers stay valid until the
 * next call of next() or close(). Nothing is kept or sent anywhere. */
typedef struct RkFrame
{
    uint32_t struct_size;
    uint32_t model;            /* RK_MODEL_* */
    uint64_t depth_number;     /* counts up with each new depth picture (0: none yet) */
    uint64_t colour_number;    /* the same for colour */
    /* Depth, millimetres (0: no reading), rows top first.
     * v1: 320x240 (libfreenect's 640x480 FREENECT_DEPTH_MM halved, nearest of each 2x2).
     * v2: 512x424, libfreenect2's registration's undistorted depth. */
    uint32_t depth_width, depth_height;
    const uint16_t* depth_mm;
    /* The depth camera's lens (pixel centres; v1: the nominal 285.63 at 320x240) */
    float focal_x, focal_y, centre_x, centre_y;
    /* Colour, BGRA, rows top first: v1 640x480; v2 960x540 (1920x1080 halved for the pose model) */
    uint32_t colour_width, colour_height;
    const uint8_t* colour_bgra;
    /* v2 only (else null): for each depth pixel, the FULL-size colour pixel (y * 1920 + x of
     * 1920x1080) it falls on, -1 for none (libfreenect2 Registration::apply's color_depth_map) */
    const int32_t* colour_of_depth;
    uint32_t colour_full_width, colour_full_height;
} RkFrame;

typedef struct RkDriver
{
    uint32_t struct_size;
    uint32_t abi;            /* RK_DRIVER_ABI */
    const char* name;        /* e.g. "libfreenect 0.7.5, libfreenect2 0.2.1" */
    /* Opens the first sensor of this model and starts its cameras. Null with a reason in why
     * ("no-usb": libusb has no backend or no permission; "no-sensor"; "start-failed"; ...). */
    void* (*open)(uint32_t model, char* why, uint32_t why_size);
    /* Waits up to timeout_ms for a new depth or colour picture: 1 with *out filled, 0 none in
     * time, -1 the sensor stopped (unplugged). */
    int (*next)(void* sensor, uint32_t timeout_ms, RkFrame* out);
    /* Stops the cameras and lets the sensor go. */
    void (*close)(void* sensor);
} RkDriver;

/* The library's one export */
#define RK_DRIVER_ENTRY "recomparch_kinect_driver"
typedef const RkDriver* (*RkDriverEntry)(uint32_t abi);

#ifdef __cplusplus
}
#endif
#endif /* RECOMPARCH_KINECT_DRIVER_H */
