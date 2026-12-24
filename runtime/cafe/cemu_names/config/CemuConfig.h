// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
template <class T> struct ConfigValue
{
    T value{};
    T GetValue() const { return value; }
    operator T() const { return value; }
    ConfigValue& operator=(T v) { value = v; return *this; }
};
enum class PrecompiledShaderOption { Auto, Enable, Disable };
enum class AccurateShaderMulOption { False, True };
enum class PositionInvariance { Auto, False, True };
enum class GraphicAPI { kOpenGL, kVulkan, kMetal };
enum UpscalingFilter { kLinearFilter, kBicubicFilter, kBicubicHermiteFilter, kNearestNeighborFilter };
enum FullscreenScaling { kKeepAspectRatio, kStretch };
struct CemuConfig
{
    ConfigValue<int> vsync, upscale_filter, downscale_filter, fullscreen_scaling;
    ConfigValue<bool> async_compile, vk_accurate_barriers{ true };
    // The PC's screen, as Cemu sets it unless the player says otherwise. Equal to the television's: the picture
    // arrives as the game drew it, unless it asks for another gamma itself. (0 would mean sRGB: darker greys)
    ConfigValue<float> userDisplayGamma{ 2.2f };
    ConfigValue<int> render_upside_down;
    std::array<uint8, 16> vk_graphic_device_uuid{}, graphic_device_uuid{};
};
inline CemuConfig& GetConfig()
{
    static CemuConfig config;
    return config;
}
