// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// A muted Xbox 360 program that still hears itself: a ReXGlue audio driver named "recomparch",
// compiled into each game's program as a module of its own ("rexapu-recomparch"). The program
// selects it (apu.driver=recomparch) only when RECOMP_MUTE=1 (templates/main.cpp.in); otherwise
// ReXGlue's own SDL3 driver plays the sound as before.
//
// Why a driver of our own: a muted run must prove that the game's sound works, and the
// GameCube/Wii runtime does it by running its whole audio chain and reading the loudest sample
// of what it mixed (the "peak" of its status line, runtime/kernel/crash.cpp) while the output
// volume is zero. ReXGlue has no such readout, and its apu.mute setting zeroes the samples
// before any code of ours sees them. A ReXGlue audio driver is the one place that receives the
// FINAL mix (all streams, gain, mute, and the player's settings applied): the mix thread calls
// the driver's fill function for every period the "device" needs. This driver
//   * opens no device at all (no SDL audio, no WASAPI session: nothing can reach a speaker),
//   * asks for one period (256 sample frames at 48 kHz, the size of one game frame of audio)
//     every 256/48000 s of real time, exactly the pace a real device would pull at, so the
//     game's timing is the same as with sound (the same job SDL's dummy driver did before),
//   * measures the loudest sample of every period it receives, then throws the samples away.
// The apu.mute setting is NOT used: it would zero the mix and the meter would read 0 always.
//
// Every 3 seconds one line goes to the program's log (category apu), in the words of the
// GameCube/Wii status line so the same tools read it (tools: audio_stats.ps1):
//   audio out 47995 frames/s, peak 8123, 0 underruns, 0 dropped, 0 repeated (muted, no audio device opened)
// peak = the loudest sample of the final mix since the last line, on 16-bit scale (0..32767;
// the mix is float, -1..1); underruns = periods in which a stream had nothing queued (ReXGlue's
// own counter); dropped/repeated are there for the same columns (always 0 here).
// ReXGlue clamps the final mix to -1..1 before any driver gets it (src/apu/mix.cpp, MixSurround /
// MixStereo: the sum of the game's streams times the gain), so peak can't go above 32767, and
// 32767 means the mix REACHED full scale: the streams added up to 1.0 or more and were clipped,
// as a real device would clip them. To tell a loud mix from a clipping one, the line ends with
// how many samples sat at full scale since the last line (Dec 19 2026):
//   ... 0 repeated (muted, no audio device opened, 0 samples at full scale)
//
// Inside RecompArch's hub child (the Xbox 360 console family, x360_family.cpp, batch 7) the same
// driver hands every period of the final mix to a sink (SetAudioMixSink) instead of throwing it
// away: the host plays it (or not, when muted) and measures its level for the hub's status line,
// so the driver writes no "audio out" line of its own then. The pacing is the same either way.
//
// Use: return &RecompArchAudioModule() from the title app's OnRegisterModules (templates/main.cpp.in).
#pragma once

#include <rex/apu/audio_driver.h>
#include <rex/apu/audio_system.h>
#include <rex/driver_context.h>
#include <rex/driver_module.h>
#include <rex/logging/log_category.h>
#include <rex/module.h>
#include <rex/result.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

namespace recomparch {

// Where the final mix goes instead of nowhere (the hub child's sound output): interleaved floats,
// -1..1, `frames` frames of `channels` channels at `rate` frames per second. Set before the
// title starts; called on the driver's thread.
using AudioMixSink = void (*)(const float* samples, uint32_t frames, uint32_t channels, uint32_t rate);
inline std::atomic<AudioMixSink> g_audioMixSink{nullptr};
inline void SetAudioMixSink(AudioMixSink sink) { g_audioMixSink = sink; }

class AudioMeterDriver final : public rex::apu::IAudioDriver {
 public:
  std::string_view GetName() const override { return "recomparch"; }

  rex::Result<void> Initialize(rex::IDriverContext&) override { return rex::Ok(); }

  void Shutdown() override { CloseDevice(); }

  // "Opens" the muted device: no device, only the thread that pulls the mix at real-time pace.
  rex::Result<rex::u32> OpenDevice(rex::u32 channels, rex::apu::AudioFill fill) override {
    CloseDevice();
    channels_ = (channels == 2) ? 2 : rex::apu::kAudioFrameChannels;
    fill_ = std::move(fill);
    run_ = true;
    thread_ = std::thread([this] { Run(); });
    return channels_;
  }

  // Returns once the thread (the only caller of the fill function) has stopped
  void CloseDevice() override {
    run_ = false;
    if (thread_.joinable()) thread_.join();
    fill_ = nullptr;
  }

  bool IsDeviceLost() const override { return false; }

 private:
  void Run() {
    using clock = std::chrono::steady_clock;
    constexpr rex::u32 kPeriodFrames = rex::apu::kAudioChannelSamples;   // 256
    const auto period = std::chrono::nanoseconds(1000000000LL * kPeriodFrames / rex::apu::kAudioSampleRate);
    std::vector<rex::f32> buffer(size_t{kPeriodFrames} * channels_);
    auto due = clock::now();                 // when the next period is due
    auto lineAt = due + std::chrono::seconds(3);
    auto lastLine = due;
    uint64_t frames = 0, lastUnderruns = 0;
    float peak = 0.0f;                       // loudest |sample| since the last line
    uint64_t fullScale = 0;                  // samples at full scale (clipped by the mix) since then
    bool haveUnderruns = false;
    while (run_) {
      std::fill(buffer.begin(), buffer.end(), 0.0f);
      fill_(std::span<rex::f32>(buffer), channels_);
      if (const AudioMixSink sink = g_audioMixSink.load()) {
        // (the host measures, plays and reports it: no line of our own)
        sink(buffer.data(), kPeriodFrames, channels_, rex::apu::kAudioSampleRate);
        due += period;
        const auto now = clock::now();
        if (now < due) std::this_thread::sleep_until(due);
        else if (now - due > std::chrono::milliseconds(200)) due = now;
        continue;
      }
      for (const rex::f32 s : buffer) {
        const rex::f32 a = std::fabs(s);
        if (a > peak) peak = a;               // (NaN never wins the comparison; the mix already turns it to silence)
        if (a >= 1.0f) fullScale++;
      }
      frames += kPeriodFrames;
      due += period;
      const auto now = clock::now();
      if (now >= lineAt) {
        const double secs = std::chrono::duration<double>(now - lastLine).count();
        uint64_t underruns = 0;
        if (auto* audio = REX_INTERFACE(rex::apu::IAudioSystem)) underruns = audio->GetStats().underruns;
        if (!haveUnderruns) { lastUnderruns = 0; haveUnderruns = true; }
        const int peak16 = (int)std::min(32767.0, std::ceil(peak * 32767.0));
        REXAPU_INFO("audio out {:.0f} frames/s, peak {}, {} underruns, 0 dropped, 0 repeated (muted, no audio device opened, "
                    "{} samples at full scale)",
                    double(frames) / secs, peak16, underruns - lastUnderruns, fullScale);
        lastUnderruns = underruns;
        frames = 0;
        peak = 0.0f;
        fullScale = 0;
        lastLine = now;
        lineAt = now + std::chrono::seconds(3);
      }
      if (now < due) std::this_thread::sleep_until(due);
      else if (now - due > std::chrono::milliseconds(200)) due = now;   // far behind (the PC stalled): don't burst
    }
  }

  rex::apu::AudioFill fill_;
  rex::u32 channels_ = 2;
  std::thread thread_;
  std::atomic<bool> run_{false};
};

// The module ReXGlue finds the driver in: named rexapu-<driver>, as its own rexapu-sdl3 is.
// (ReXGlue 0.15: a rex::Module that declares its name and what it serves in its class body.)
class AudioMeterModule final : public rex::Module, public rex::IDriverModule {
 public:
  REX_MODULE_NAME("rexapu-recomparch")
  REX_SERVES(rex::IDriverModule)

  std::span<const rex::DriverRegistration> GetDrivers() const override {
    static const rex::DriverRegistration kDrivers[] = {
        {rex::DriverType::kAudio, "recomparch", rex::GraphicsFamily::kNone,
         []() -> std::unique_ptr<rex::IDriver> { return std::make_unique<AudioMeterDriver>(); }},
    };
    return kDrivers;
  }
};

inline AudioMeterModule& RecompArchAudioModule() {
  static AudioMeterModule module;
  return module;
}

}  // namespace recomparch
