// SPDX-License-Identifier: GPL-3.0-or-later
// Decoding of the preview pictures the mod browser downloads, which must be treated as
// untrusted input. PNG goes through the system's libpng16 and JPEG through the system's
// libjpeg (or libjpeg-turbo); each library is opened with dlopen the first time it is needed.
// If one is not installed, everything else keeps working and the previews simply stay blank.
// The libraries' headers are not included: the handful of types and constants this file needs
// are written out here, following the LP64 ABI.
#include "../image.h"
#include <dlfcn.h>
#include <csetjmp>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <type_traits>

namespace
{
constexpr uint32_t kLongestEdgeAllowed = 4096;   // larger pictures are refused before allocating

// ---------------------------------------------------------------- PNG (libpng's simplified API)

// libpng's png_image (png.h, PNG_IMAGE_VERSION 1).
struct SimplifiedApiControlBlock
{
    void* opaque;
    uint32_t version;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t flags;
    uint32_t colormap_entries;
    uint32_t warning_or_error;
    char message[64];
};
static_assert(sizeof(void*) != 8 || sizeof(SimplifiedApiControlBlock) == 104, "png_image is 104 bytes on LP64");
static_assert(sizeof(void*) != 8 || offsetof(SimplifiedApiControlBlock, warning_or_error) == 32, "png_image layout");
static_assert(std::is_standard_layout_v<SimplifiedApiControlBlock>, "png_image must be a plain struct");

constexpr uint32_t kRequiredStructVersion = 1;   // PNG_IMAGE_VERSION
constexpr uint32_t kEightBitRgbaFormat = 3;     // PNG_FORMAT_RGBA
constexpr uint32_t kStatusErrorBit = 2;     // PNG_IMAGE_ERROR (bit in warning_or_error)

// The libpng functions this file uses (null members: the library is missing).
struct PngLib
{
    int (*beginReadFromMemory)(SimplifiedApiControlBlock*, const void*, size_t) = nullptr;
    int (*finishRead)(SimplifiedApiControlBlock*, const void* background, void* buffer, int32_t rowStride, void* colormap) = nullptr;
    void (*free)(SimplifiedApiControlBlock*) = nullptr;
    bool ok = false;
};

// Loads libpng16 once (thread-safe); later calls get the same answer.
const PngLib& Png()
{
    static PngLib lib;
    static std::once_flag once;
    std::call_once(once, [] {
        void* h = dlopen("libpng16.so.16", RTLD_NOW | RTLD_LOCAL);
        if (!h) return;
        lib.beginReadFromMemory = (decltype(lib.beginReadFromMemory))dlsym(h, "png_image_begin_read_from_memory");
        lib.finishRead = (decltype(lib.finishRead))dlsym(h, "png_image_finish_read");
        lib.free = (decltype(lib.free))dlsym(h, "png_image_free");
        lib.ok = lib.beginReadFromMemory && lib.finishRead && lib.free;
        if (!lib.ok) dlclose(h);
    });
    return lib;
}

bool UnpackPngPicture(const void* data, size_t size, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    const PngLib& png = Png();
    if (!png.ok) return false;
    SimplifiedApiControlBlock img;
    memset(&img, 0, sizeof(img));
    img.version = kRequiredStructVersion;
    if (!png.beginReadFromMemory(&img, data, size))
    {
        png.free(&img);
        return false;
    }
    // Check the size before any pixel memory is allocated.
    if (img.width < 1 || img.width > kLongestEdgeAllowed || img.height < 1 || img.height > kLongestEdgeAllowed)
    {
        png.free(&img);
        return false;
    }
    img.format = kEightBitRgbaFormat;
    rgba.assign((size_t)img.width * img.height * 4, 0);
    // Stride 0: rows packed one after the other; no background, no colour map.
    int ok = png.finishRead(&img, nullptr, rgba.data(), 0, nullptr);
    bool failed = !ok || (img.warning_or_error & kStatusErrorBit);
    png.free(&img);
    if (failed) return false;
    w = img.width;
    h = img.height;
    return true;
}

// ---------------------------------------------------------------- JPEG (libjpeg's classic API)

// Offsets into jpeg_decompress_struct that are the same in the version 62 and 80 ABIs (LP64).
constexpr size_t kJErr = 0;               // struct jpeg_error_mgr* err
constexpr size_t kJMem = 8;               // struct jpeg_memory_mgr* mem
constexpr size_t kJImageWidth = 48;       // JDIMENSION image_width
constexpr size_t kJImageHeight = 52;      // JDIMENSION image_height
constexpr size_t kJOutColorSpace = 64;    // J_COLOR_SPACE out_color_space
constexpr size_t kJOutputWidth = 136;     // JDIMENSION output_width
constexpr size_t kJOutputHeight = 140;    // JDIMENSION output_height
constexpr size_t kJOutputComponents = 148;   // int output_components
constexpr size_t kJOutputScanline = 168;  // JDIMENSION output_scanline
// jpeg_error_mgr: 168 bytes; its first three members are function pointers.
constexpr size_t kJErrMgrSize = 168;
constexpr size_t kJErrorExit = 0;
constexpr size_t kJEmitMessage = 8;
constexpr size_t kJOutputMessage = 16;
// jpeg_memory_mgr: long max_memory_to_use
constexpr size_t kJMaxMemory = 88;
constexpr int kRgbaOutputSpace = 12;           // JCS_EXT_RGBA (libjpeg-turbo)
constexpr int kJpegHeaderOk = 1;          // JPEG_HEADER_OK
constexpr size_t kJStructBuffer = 1024;   // room for either ABI's jpeg_decompress_struct

// Reads / writes a field of an opaque libjpeg struct by its byte offset.
template <typename T> T Get(const void* base, size_t off)
{
    T v;
    memcpy(&v, (const uint8_t*)base + off, sizeof(T));
    return v;
}
template <typename T> void Put(void* base, size_t off, T v) { memcpy((uint8_t*)base + off, &v, sizeof(T)); }

// One ABI of the library: the soname, its JPEG_LIB_VERSION and the struct size it checks.
struct JpegAbi
{
    const char* soname;
    int version;
    size_t structSize;
};
constexpr JpegAbi kJpegAbis[] = {{"libjpeg.so.8", 80, 656}, {"libjpeg.so.62", 62, 632}};

struct JpegLib
{
    void* (*stdError)(void* err) = nullptr;
    void (*createDecompress)(void* cinfo, int version, size_t structSize) = nullptr;
    void (*memSrc)(void* cinfo, const unsigned char* buffer, unsigned long size) = nullptr;
    int (*readHeader)(void* cinfo, int requireImage) = nullptr;
    int (*startDecompress)(void* cinfo) = nullptr;
    unsigned (*readScanlines)(void* cinfo, unsigned char** rows, unsigned maxLines) = nullptr;
    void (*destroyDecompress)(void* cinfo) = nullptr;
    JpegAbi abi{};
    bool ok = false;
};

// Loads the first libjpeg that has every function (thread-safe, once).
const JpegLib& Jpeg()
{
    static JpegLib lib;
    static std::once_flag once;
    std::call_once(once, [] {
        for (const JpegAbi& abi : kJpegAbis)
        {
            void* h = dlopen(abi.soname, RTLD_NOW | RTLD_LOCAL);
            if (!h) continue;
            JpegLib l;
            l.stdError = (decltype(l.stdError))dlsym(h, "jpeg_std_error");
            l.createDecompress = (decltype(l.createDecompress))dlsym(h, "jpeg_CreateDecompress");
            l.memSrc = (decltype(l.memSrc))dlsym(h, "jpeg_mem_src");
            l.readHeader = (decltype(l.readHeader))dlsym(h, "jpeg_read_header");
            l.startDecompress = (decltype(l.startDecompress))dlsym(h, "jpeg_start_decompress");
            l.readScanlines = (decltype(l.readScanlines))dlsym(h, "jpeg_read_scanlines");
            l.destroyDecompress = (decltype(l.destroyDecompress))dlsym(h, "jpeg_destroy_decompress");
            if (l.stdError && l.createDecompress && l.memSrc && l.readHeader && l.startDecompress && l.readScanlines &&
                l.destroyDecompress)
            {
                l.abi = abi;
                l.ok = true;
                lib = l;
                return;
            }
            dlclose(h);   // incomplete: try the next one
        }
    });
    return lib;
}

// The error manager first (cinfo->err points at it), then where to jump on an error.
struct JpegErr
{
    alignas(16) uint8_t mgr[kJErrMgrSize];
    jmp_buf jump;
};

// Called by libjpeg for a fatal error: leave the decoder through the jump buffer.
void JpegErrorExit(void* cinfo)
{
    JpegErr* e = Get<JpegErr*>(cinfo, kJErr);
    longjmp(e->jump, 1);
}
// Warnings (level < 0) mean damaged or cut-off data: fail instead of returning half a picture.
void JpegEmitMessage(void* cinfo, int level)
{
    if (level < 0) JpegErrorExit(cinfo);
}
// No messages on stderr.
void JpegOutputMessage(void*) {}

// Each step below sets its own jump target and holds nothing that needs destroying.

bool SetUpJpegReader(const JpegLib& lib, void* cinfo, JpegErr* err)
{
    lib.stdError(err->mgr);
    Put<void (*)(void*)>(err->mgr, kJErrorExit, &JpegErrorExit);
    Put<void (*)(void*, int)>(err->mgr, kJEmitMessage, &JpegEmitMessage);
    Put<void (*)(void*)>(err->mgr, kJOutputMessage, &JpegOutputMessage);
    if (setjmp(err->jump)) return false;
    // CreateDecompress clears the struct but keeps err; set it before and after to be sure.
    Put<void*>(cinfo, kJErr, err);
    lib.createDecompress(cinfo, lib.abi.version, lib.abi.structSize);
    Put<void*>(cinfo, kJErr, err);
    // Cap libjpeg's own memory use.
    void* mem = Get<void*>(cinfo, kJMem);
    if (mem) Put<long>(mem, kJMaxMemory, 256L << 20);
    return true;
}

bool ReadJpegDimensions(const JpegLib& lib, void* cinfo, JpegErr* err, const void* data, size_t size, uint32_t& w, uint32_t& h)
{
    if (setjmp(err->jump)) return false;
    lib.memSrc(cinfo, (const unsigned char*)data, (unsigned long)size);
    if (lib.readHeader(cinfo, 1) != kJpegHeaderOk) return false;
    w = Get<uint32_t>(cinfo, kJImageWidth);
    h = Get<uint32_t>(cinfo, kJImageHeight);
    return w >= 1 && w <= kLongestEdgeAllowed && h >= 1 && h <= kLongestEdgeAllowed;
}

bool FillFromJpegRows(const JpegLib& lib, void* cinfo, JpegErr* err, uint8_t* out, uint32_t w, uint32_t h)
{
    if (setjmp(err->jump)) return false;
    Put<int>(cinfo, kJOutColorSpace, kRgbaOutputSpace);
    if (!lib.startDecompress(cinfo)) return false;
    if (Get<uint32_t>(cinfo, kJOutputWidth) != w || Get<uint32_t>(cinfo, kJOutputHeight) != h ||
        Get<int>(cinfo, kJOutputComponents) != 4)
        return false;
    // One row at a time, straight into its place in the output.
    while (Get<uint32_t>(cinfo, kJOutputScanline) < h)
    {
        unsigned char* row = out + (size_t)Get<uint32_t>(cinfo, kJOutputScanline) * w * 4;
        if (lib.readScanlines(cinfo, &row, 1) != 1) return false;
    }
    return true;
}

// Tears the decoder down; a libjpeg error here is ignored.
void JpegDestroy(const JpegLib& lib, void* cinfo, JpegErr* err)
{
    if (setjmp(err->jump)) return;
    lib.destroyDecompress(cinfo);
}

bool UnpackJpegPicture(const void* data, size_t size, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    const JpegLib& lib = Jpeg();
    if (!lib.ok) return false;
    alignas(16) uint8_t cinfo[kJStructBuffer];
    memset(cinfo, 0, sizeof(cinfo));
    JpegErr err;
    memset(&err, 0, sizeof(err));
    uint32_t width = 0, height = 0;
    bool ok = SetUpJpegReader(lib, cinfo, &err) && ReadJpegDimensions(lib, cinfo, &err, data, size, width, height);
    if (ok)
    {
        // The size is checked: now the pixels can be allocated.
        rgba.assign((size_t)width * height * 4, 0);
        ok = FillFromJpegRows(lib, cinfo, &err, rgba.data(), width, height);
    }
    JpegDestroy(lib, cinfo, &err);   // (also reached when the decompressor could not be created)
    if (!ok) return false;
    w = width;
    h = height;
    return true;
}
}  // namespace

bool Image_Decode(const void* encoded, size_t encodedSize, uint32_t& columns, uint32_t& rows, std::vector<uint8_t>& rgbaBytes)
{
    static const uint8_t kPngMagic[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    const uint8_t* b = (const uint8_t*)encoded;
    bool ok = false;
    // Pick the decoder by the file's first bytes.
    if (encoded && encodedSize >= 8 && memcmp(b, kPngMagic, 8) == 0)
        ok = UnpackPngPicture(encoded, encodedSize, columns, rows, rgbaBytes);
    else if (encoded && encodedSize >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF)
        ok = UnpackJpegPicture(encoded, encodedSize, columns, rows, rgbaBytes);
    if (!ok) rgbaBytes.clear();
    return ok;
}
