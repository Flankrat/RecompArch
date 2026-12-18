// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Post-processing, as Dolphin's VideoCommon/PostProcessing.cpp does it: a shader in Dolphin's
// GLSL format run over the finished picture (Config::postProcessingShader), and Dolphin's
// colour correction pass (default_pre_post_process.glsl: the game's colour space and gamma to
// the screen's) before it. The shaders get Dolphin's header, built-in values and options, so
// a shader written for Dolphin works unchanged; they are compiled with glslang + SPIRV-Cross to
// HLSL (glsl_hlsl.h) and drawn like the renderer's other utility quads.
//
// Shaders: Dolphin's, built into the program (data/shaders/postprocess), and any .glsl in the
// shaders folder next to config.ini (Platform_UserDir()/shaders), which replaces a built-in one
// of the same name, as Dolphin's user Shaders folder does its Sys one. A shader's options
// ([configuration] at its top) are kept in postprocess.ini, in Dolphin's "<shader>-options"
// sections.
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

struct GfxTexture;
struct GraphicsModMaterial;

// One option of a shader, as its [configuration] declares it (Dolphin's
// PostProcessingConfiguration::ConfigurationOption)
struct PPOption
{
    enum class Type { Bool, Float, Integer } type = Type::Bool;
    std::string name;        // OptionName: the shader's uniform
    std::string guiName;     // GUIName
    std::string dependent;   // DependentOption: shown under that (bool) option, used while it's on
    bool boolValue = false;
    // Float and Integer: 1-4 values each, with their ranges and steps
    std::vector<float> floatValues, floatMin, floatMax, floatStep;
    std::vector<int> intValues, intMin, intMax, intStep;
};

// The shaders to pick from (built-in and the user's, by name, sorted; not the colour
// correction pass). Any thread. stereoMode (config.h stereoMode): in the Anaglyph (3) and
// Passive (4) stereo modes, the shaders of that folder instead (Dolphin's Anaglyph / Passive)
std::vector<std::string> PostProcess_ShaderList(int stereoMode = 0);
// A shader's options with their values from postprocess.ini (else the shader's defaults),
// in Dolphin's order (by name). Any thread.
std::vector<PPOption> PostProcess_LoadOptions(const std::string& shader);
// Saves a shader's option values to postprocess.ini; a running game picks them up at its next
// frame. Any thread.
void PostProcess_SaveOptions(const std::string& shader, const std::vector<PPOption>& options);
// postprocess.ini was changed by another process (the hub): read it again at the next frame
void PostProcess_OptionsChanged();

// GPU thread, each frame before it is shown: the picture with the post-processing done (a
// texture of the same size that this module owns), or src itself when there's nothing to do
// (no shader, no colour correction, or the shader doesn't compile). right: stereoscopic 3D in
// the Anaglyph / Passive modes, the right eye's picture (src the left's): the effect is then
// that mode's shader (Dolphin's dubois / horizontal when none is picked), reading both.
GfxTexture* PostProcess_Apply(GfxTexture* src, GfxTexture* right = nullptr);

// GPU thread: draws src into dst (same size) with a graphics mod's material (graphics_mods.h,
// Dolphin's custom_pipeline; TextureCacheBase::ApplyMaterialToCacheEntry), its shaders made
// from Dolphin's custom shader format as the post-processing shaders are. efbScale: the internal
// resolution's multiple (Dolphin's efb_scale). false: its shaders don't compile (in the log once).
bool PostProcess_DrawMaterial(const GraphicsModMaterial& m, GfxTexture* src, GfxTexture* dst, uint32_t efbScale);
