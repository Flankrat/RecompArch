// SPDX-License-Identifier: GPL-3.0-or-later
// TurboJPEG's decompress calls (turbojpeg.h) on stb_image (public domain / MIT, Sean Barrett and
// contributors; fetched at a pinned commit, cmake/kinect.cmake): the Kinect v2's colour camera
// sends 1920x1080 JPEG pictures, libfreenect2 hands each to tjDecompress2. RecompArch's own code.
// The pictures come from the sensor on the player's own USB port, never from a file or the net.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include <stb_image.h>

#include "turbojpeg.h"

#include <cstring>

namespace
{
thread_local char t_error[128] = "";
int s_handle;   // (stb_image keeps no state: one dummy handle)
}  // namespace

extern "C" tjhandle tjInitDecompress(void) { return &s_handle; }

extern "C" int tjDestroy(tjhandle) { return 0; }

extern "C" char* tjGetErrorStr(void) { return t_error; }

extern "C" int tjDecompress2(tjhandle, const unsigned char* jpegBuf, unsigned long jpegSize, unsigned char* dstBuf, int width,
                             int pitch, int height, int pixelFormat, int)
{
    if (!jpegBuf || !dstBuf || width <= 0 || height <= 0 || jpegSize > 0x7FFFFFFFul)
    {
        std::strcpy(t_error, "bad arguments");
        return -1;
    }
    int w = 0, h = 0, n = 0;
    unsigned char* rgb = stbi_load_from_memory(jpegBuf, int(jpegSize), &w, &h, &n, 3);
    if (!rgb)
    {
        const char* why = stbi_failure_reason();
        std::strncpy(t_error, why ? why : "not a JPEG", sizeof(t_error) - 1);
        return -1;
    }
    if (w != width || h != height)
    {
        stbi_image_free(rgb);
        std::strcpy(t_error, "unexpected picture size");
        return -1;
    }
    const int size = tjPixelSize[pixelFormat >= 0 && pixelFormat < TJ_NUMPF ? pixelFormat : 0];
    const bool bgr = pixelFormat == TJPF_BGR || pixelFormat == TJPF_BGRX || pixelFormat == TJPF_BGRA;
    const bool supported = pixelFormat == TJPF_RGB || pixelFormat == TJPF_BGR || pixelFormat == TJPF_RGBX ||
                           pixelFormat == TJPF_BGRX || pixelFormat == TJPF_RGBA || pixelFormat == TJPF_BGRA;
    if (!supported)
    {
        stbi_image_free(rgb);
        std::strcpy(t_error, "pixel format not supported");
        return -1;
    }
    if (pitch <= 0) pitch = width * size;
    for (int y = 0; y < height; ++y)
    {
        const unsigned char* in = rgb + size_t(y) * width * 3;
        unsigned char* out = dstBuf + size_t(y) * pitch;
        for (int x = 0; x < width; ++x, in += 3, out += size)
        {
            out[0] = bgr ? in[2] : in[0];
            out[1] = in[1];
            out[2] = bgr ? in[0] : in[2];
            if (size == 4) out[3] = 255;
        }
    }
    stbi_image_free(rgb);
    return 0;
}
