// SPDX-License-Identifier: GPL-3.0-or-later
// Decoding of the preview pictures the mod browser downloads (platform/image.h), with macOS's own
// ImageIO: it is part of every Mac, so no libpng or libjpeg has to be found or shipped. (Like
// Windows' decoder it shows what it can of a damaged picture instead of refusing it.)
#include "../image.h"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>

namespace
{
constexpr size_t kLongestEdgeAllowed = 4096;   // larger pictures are refused before allocating

// Gives a CoreFoundation / CoreGraphics object back when its owner goes out of scope.
template <typename T, void (*Release)(T)>
struct Owned
{
    T ref;
    ~Owned() { if (ref) Release(ref); }
    explicit operator bool() const { return ref != nullptr; }
};
void ReleaseData(CFDataRef d) { CFRelease(d); }
void ReleaseSource(CGImageSourceRef s) { CFRelease(s); }
void ReleaseDictionary(CFDictionaryRef d) { CFRelease(d); }

size_t NumberOf(CFDictionaryRef properties, CFStringRef key)
{
    long value = 0;
    const auto number = (CFNumberRef)CFDictionaryGetValue(properties, key);
    if (!number || !CFNumberGetValue(number, kCFNumberLongType, &value) || value < 0) return 0;
    return (size_t)value;
}
}   // namespace

bool Image_Decode(const void* encoded, size_t encodedSize, uint32_t& columns, uint32_t& rows,
                  std::vector<uint8_t>& rgbaBytes)
{
    Owned<CFDataRef, ReleaseData> data{ CFDataCreateWithBytesNoCopy(nullptr, (const UInt8*)encoded, (CFIndex)encodedSize,
                                                                    kCFAllocatorNull) };
    if (!data) return false;
    Owned<CGImageSourceRef, ReleaseSource> source{ CGImageSourceCreateWithData(data.ref, nullptr) };
    if (!source || CGImageSourceGetCount(source.ref) == 0) return false;
    // PNG and JPEG only, as on Linux: these files come from the internet, and every format more is
    // more code an ill-meant one could reach
    const CFStringRef type = CGImageSourceGetType(source.ref);
    if (!type || (!CFEqual(type, CFSTR("public.png")) && !CFEqual(type, CFSTR("public.jpeg")))) return false;
    // the size first, before any pixel memory is allocated
    Owned<CFDictionaryRef, ReleaseDictionary> properties{ CGImageSourceCopyPropertiesAtIndex(source.ref, 0, nullptr) };
    if (!properties) return false;
    const size_t w = NumberOf(properties.ref, kCGImagePropertyPixelWidth), h = NumberOf(properties.ref, kCGImagePropertyPixelHeight);
    if (w < 1 || w > kLongestEdgeAllowed || h < 1 || h > kLongestEdgeAllowed) return false;
    Owned<CGImageRef, CGImageRelease> image{ CGImageSourceCreateImageAtIndex(source.ref, 0, nullptr) };
    if (!image || CGImageGetWidth(image.ref) != w || CGImageGetHeight(image.ref) != h) return false;
    Owned<CGColorSpaceRef, CGColorSpaceRelease> space{ CGColorSpaceCreateWithName(kCGColorSpaceSRGB) };
    std::vector<uint8_t> pixels(w * h * 4, 0);
    {
        Owned<CGContextRef, CGContextRelease> into{ CGBitmapContextCreate(pixels.data(), w, h, 8, w * 4, space.ref,
            (uint32_t)kCGImageAlphaPremultipliedLast | (uint32_t)kCGBitmapByteOrder32Big) };
        if (!into) return false;
        CGContextSetBlendMode(into.ref, kCGBlendModeCopy);
        CGContextDrawImage(into.ref, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), image.ref);
    }
    // CoreGraphics only draws with colours already multiplied by their alpha: divided out again
    for (size_t i = 0; i < pixels.size(); i += 4)
        if (const unsigned a = pixels[i + 3]; a != 0 && a != 255)
            for (int c = 0; c < 3; c++)
            {
                const unsigned v = (pixels[i + c] * 255u + a / 2) / a;
                pixels[i + c] = (uint8_t)(v > 255 ? 255 : v);
            }
    columns = (uint32_t)w;
    rows = (uint32_t)h;
    rgbaBytes = std::move(pixels);
    return true;
}
