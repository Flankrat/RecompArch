/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The few TurboJPEG calls libfreenect2's colour decoder makes (its
 * src/turbo_jpeg_rgb_packet_processor.cpp), answered by stb_image (turbojpeg_stb.cpp) so the
 * Kinect v2's colour camera needs no libjpeg-turbo build. RecompArch's own code; the names and
 * values are TurboJPEG's interface (tjDecompress2, TJPF_*, tjPixelSize), restated. */
#ifndef RECOMPARCH_TURBOJPEG_SHIM_H
#define RECOMPARCH_TURBOJPEG_SHIM_H

#ifdef __cplusplus
extern "C" {
#endif

typedef void* tjhandle;
enum TJPF { TJPF_RGB = 0, TJPF_BGR, TJPF_RGBX, TJPF_BGRX, TJPF_XBGR, TJPF_XRGB, TJPF_GRAY, TJPF_RGBA, TJPF_BGRA,
            TJPF_ABGR, TJPF_ARGB, TJPF_CMYK };
#define TJ_NUMPF 12
static const int tjPixelSize[TJ_NUMPF] = {3, 3, 4, 4, 4, 4, 1, 4, 4, 4, 4, 4};

tjhandle tjInitDecompress(void);
/* Decodes a whole JPEG into width x height pixels of pixelFormat (only TJPF_BGRX / TJPF_BGRA /
 * TJPF_RGBX / TJPF_RGBA / TJPF_RGB / TJPF_BGR), rows pitch bytes apart. 0 done, -1 failed. */
int tjDecompress2(tjhandle handle, const unsigned char* jpegBuf, unsigned long jpegSize, unsigned char* dstBuf, int width,
                  int pitch, int height, int pixelFormat, int flags);
int tjDestroy(tjhandle handle);
char* tjGetErrorStr(void);

#ifdef __cplusplus
}
#endif
#endif
