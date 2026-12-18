// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// From Dolphin (https://github.com/dolphin-emu/dolphin), Source/Core/Core/HW/DSPHLE/UCodes/AX.h
// and AXWii.h at commit 44f6a703cbf2c49cbb31264126afc28a0debd827, GPL-2.0-or-later.
// RecompArch changes:
// - the mail handling (HandleMail, Update, the mail states, ucode switching) and save states
//   are left out: RecompArch's DSP (hw/dsp.cpp) keeps the mailbox and calls
//   ProcessCommandList, the part of HandleMail that runs a command list;
// - the classes take the ucode's CRC instead of Dolphin's DSPHLE object, and get guest memory
//   and the mailbox from ax_hle_compat.h;
// - m_cmdlist has a few spare zero words after its 512, and the command loops stop at its end
//   (see HandleCommandList).
//
// High-level emulation for the AX GameCube UCode (AXUCode, ax_gc.cpp) and its Wii version
// (AXWiiUCode, ax.cpp).
//
// TODO:
//  * Depop support
//  * ITD support
//  * Polyphase sample interpolation support (not very useful)
//  * Dolby Pro 2 mixing with recent AX versions

#pragma once

#include <array>
#include <cstring>
#include <memory>
#include <optional>

#include "ax_hle_compat.h"

namespace DSP
{
class Accelerator;
}

namespace DSP::HLE
{
struct AXPB;
struct AXPBWii;

// We can't directly use the mixer_control field from the PB because it does
// not mean the same in all AX versions. The AX UCode converts the
// mixer_control value to an AXMixControl bitfield.
enum AXMixControl
{
  // clang-format off
  MIX_MAIN_L      = 0x000001,
  MIX_MAIN_L_RAMP = 0x000002,
  MIX_MAIN_R      = 0x000004,
  MIX_MAIN_R_RAMP = 0x000008,
  MIX_MAIN_S      = 0x000010,
  MIX_MAIN_S_RAMP = 0x000020,

  MIX_AUXA_L      = 0x000040,
  MIX_AUXA_L_RAMP = 0x000080,
  MIX_AUXA_R      = 0x000100,
  MIX_AUXA_R_RAMP = 0x000200,
  MIX_AUXA_S      = 0x000400,
  MIX_AUXA_S_RAMP = 0x000800,

  MIX_AUXB_L      = 0x001000,
  MIX_AUXB_L_RAMP = 0x002000,
  MIX_AUXB_R      = 0x004000,
  MIX_AUXB_R_RAMP = 0x008000,
  MIX_AUXB_S      = 0x010000,
  MIX_AUXB_S_RAMP = 0x020000,

  MIX_AUXC_L      = 0x040000,
  MIX_AUXC_L_RAMP = 0x080000,
  MIX_AUXC_R      = 0x100000,
  MIX_AUXC_R_RAMP = 0x200000,
  MIX_AUXC_S      = 0x400000,
  MIX_AUXC_S_RAMP = 0x800000,

  MIX_ALL_RAMPS   = 0xAAAAAA,
  // clang-format on
};

class AXUCode /* not final: subclassed by AXWiiUCode */
{
public:
  explicit AXUCode(u32 crc);
  virtual ~AXUCode();

  // RecompArch: what Dolphin's HandleMail does with the command list's address mail: copy the
  // list and run it (the DSP_YIELD mail that follows is hw/dsp.cpp's).
  void ProcessCommandList(u32 addr, u16 size);

protected:
  // The command list buffer: 512 words as in Dolphin, plus spare zero words so a command's
  // arguments read past the end are zeros instead of other memory (RecompArch).
  static constexpr u32 CMDLIST_WORDS = 512;
  static constexpr u32 CMDLIST_SPARE = 16;

  u32 m_crc;
  MailHandler m_mail_handler;

  // 32 * 5 because 32 samples per millisecond, for max 5 milliseconds.
  int m_samples_main_left[32 * 5]{};
  int m_samples_main_right[32 * 5]{};
  int m_samples_main_surround[32 * 5]{};
  int m_samples_auxA_left[32 * 5]{};
  int m_samples_auxA_right[32 * 5]{};
  int m_samples_auxA_surround[32 * 5]{};
  int m_samples_auxB_left[32 * 5]{};
  int m_samples_auxB_right[32 * 5]{};
  int m_samples_auxB_surround[32 * 5]{};

  u16 m_cmdlist[CMDLIST_WORDS + CMDLIST_SPARE]{};
  u32 m_cmdlist_size = 0;

  // Table of coefficients for polyphase sample rate conversion.
  // The coefficients aren't always available (they are part of the DSP DROM)
  // so we also need to know if they are valid or not.
  std::optional<u32> m_coeffs_checksum = std::nullopt;
  std::array<s16, 0x800> m_coeffs{};

  u16 m_compressor_pos = 0;

  std::unique_ptr<Accelerator> m_accelerator;

  // Constructs without any GC-specific state, so it can be used by the deriving AXWii.
  AXUCode(u32 crc, bool dummy);

  void InitializeShared();

  bool LoadResamplingCoefficients(bool require_same_checksum, u32 desired_checksum);

  // Copy a command list from memory to our temp buffer
  bool CopyCmdList(u32 addr, u16 size);

  // Convert a mixer_control bitfield to our internal representation for that
  // value. Required because that bitfield has a different meaning in some
  // versions of AX.
  AXMixControl ConvertMixerControl(u32 mixer_control);

  virtual void HandleCommandList();

  struct BufferDesc
  {
    int* ptr;
    int samples_per_milli;
  };

  template <int Millis, size_t BufCount>
  void InitMixingBuffers(u32 init_addr, const std::array<BufferDesc, BufCount>& buffers)
  {
    auto& memory = Memory::GetMemory();
    std::array<u16, 3 * BufCount> init_array;
    memory.CopyFromEmuSwapped(init_array.data(), init_addr, sizeof(init_array));
    for (size_t i = 0; i < BufCount; ++i)
    {
      const BufferDesc& buf = buffers[i];
      s32 value = s32((u32(init_array[3 * i]) << 16) | init_array[3 * i + 1]);
      s16 delta = init_array[3 * i + 2];
      if (value == 0)
      {
        memset(buf.ptr, 0, Millis * buf.samples_per_milli * sizeof(int));
      }
      else
      {
        for (int j = 0; j < Millis * buf.samples_per_milli; ++j)
          buf.ptr[j] = value + j * delta;
      }
    }
  }
  void SetupProcessing(u32 init_addr);
  void DownloadAndMixWithVolume(u32 addr, u16 vol_main, u16 vol_auxa, u16 vol_auxb);
  void ProcessPBList(u32 pb_addr);
  void MixAUXSamples(int aux_id, u32 write_addr, u32 read_addr);
  void UploadLRS(u32 dst_addr);
  void SetMainLR(u32 src_addr);
  void RunCompressor(u16 threshold, u16 release_stages, u32 table_addr, u32 millis);
  void OutputSamples(u32 out_addr, u32 surround_addr);
  void MixAUXBLR(u32 ul_addr, u32 dl_addr);
  void SetOppositeLR(u32 src_addr);
  void SendAUXAndMix(u32 main_auxa_up, u32 auxb_s_up, u32 main_l_dl, u32 main_r_dl, u32 auxb_l_dl,
                     u32 auxb_r_dl);

private:
  void ReadPB(Memory::MemoryManager& memory, u32 addr, AXPB& pb);
  void WritePB(Memory::MemoryManager& memory, u32 addr, const AXPB& pb);

  enum CmdType
  {
    CMD_SETUP = 0x00,
    CMD_DL_AND_VOL_MIX = 0x01,
    CMD_PB_ADDR = 0x02,
    CMD_PROCESS = 0x03,
    CMD_MIX_AUXA = 0x04,
    CMD_MIX_AUXB = 0x05,
    CMD_UPLOAD_LRS = 0x06,
    CMD_SET_LR = 0x07,
    CMD_UNK_08 = 0x08,
    CMD_MIX_AUXB_NOWRITE = 0x09,
    CMD_UNK_0A = 0x0A,
    CMD_UNK_0B = 0x0B,
    CMD_UNK_0C = 0x0C,
    CMD_MORE = 0x0D,
    CMD_OUTPUT = 0x0E,
    CMD_END = 0x0F,
    CMD_MIX_AUXB_LR = 0x10,
    CMD_SET_OPPOSITE_LR = 0x11,
    CMD_COMPRESSOR = 0x12,
    CMD_SEND_AUX_AND_MIX = 0x13,
  };
};

class AXWiiUCode final : public AXUCode
{
public:
  explicit AXWiiUCode(u32 crc);

protected:
  // Additional AUX buffers
  int m_samples_auxC_left[32 * 3]{};
  int m_samples_auxC_right[32 * 3]{};
  int m_samples_auxC_surround[32 * 3]{};

  // Wiimote buffers
  int m_samples_wm0[6 * 3]{};
  int m_samples_aux0[6 * 3]{};
  int m_samples_wm1[6 * 3]{};
  int m_samples_aux1[6 * 3]{};
  int m_samples_wm2[6 * 3]{};
  int m_samples_aux2[6 * 3]{};
  int m_samples_wm3[6 * 3]{};
  int m_samples_aux3[6 * 3]{};

  // Are we implementing an old version of AXWii which still has updates?
  bool m_old_axwii = false;

  // Late AXWii versions support Wiimote filtering and a biquad filter.
  bool m_new_filter = false;

  // Last volume values for MAIN and AUX. Used to generate volume ramps to
  // interpolate nicely between old and new volume values.
  u16 m_last_main_volume = 0;
  u16 m_last_aux_volumes[3]{};

  // Convert a mixer_control bitfield to our internal representation for that
  // value. Required because that bitfield has a different meaning in some
  // versions of AX.
  static AXMixControl ConvertMixerControl(u32 mixer_control);

  // Generate a volume ramp from vol1 to vol2, interpolating n volume values.
  // Uses floating point arithmetic, which isn't exactly what the UCode does,
  // but this gives better precision and nicer code.
  static void GenerateVolumeRamp(u16* output, u16 vol1, u16 vol2, size_t nvals);

  void HandleCommandList() override;

  void SetupProcessing(u32 init_addr);
  void AddAdd1ToLR(u32 val_addr);
  void SubAdd1ToLR(u32 val_addr);
  void AddSub2ToLR(u32 val_addr);
  void ProcessPBList(u32 pb_addr);
  void MixAUXSamples(int aux_id, u32 write_addr, u32 read_addr, u16 volume);
  void UploadAUXMixLRSC(int aux_id, u32* addresses, u16 volume);
  void OutputSamples(u32 lr_addr, u32 surround_addr, u16 volume, bool upload_auxc);
  void OutputWMSamples(u32* addresses);  // 4 addresses

private:
  void ReadPB(Memory::MemoryManager& memory, u32 addr, AXPBWii& pb);
  void WritePB(Memory::MemoryManager& memory, u32 addr, const AXPBWii& pb);

  enum CmdType
  {
    CMD_SETUP = 0x00,
    CMD_ADD_ADD_1_TO_LR = 0x01,
    CMD_SUB_ADD_1_TO_LR = 0x02,
    CMD_ADD_SUB_2_TO_LR = 0x03,
    CMD_PROCESS = 0x04,
    CMD_MIX_AUXA = 0x05,
    CMD_MIX_AUXB = 0x06,
    CMD_MIX_AUXC = 0x07,
    CMD_UPL_AUXA_MIX_LRSC = 0x08,
    CMD_UPL_AUXB_MIX_LRSC = 0x09,
    CMD_COMPRESSOR = 0x0A,
    CMD_OUTPUT = 0x0B,
    CMD_OUTPUT_DPL2 = 0x0C,
    CMD_WM_OUTPUT = 0x0D,
    CMD_END = 0x0E,
  };

  // A lot of these are similar to the new version, but there is an offset in
  // the command ids due to the PB_ADDR command (which was removed from the
  // new AXWii).
  enum CmdTypeOld
  {
    CMD_SETUP_OLD = 0x00,
    CMD_ADD_ADD_1_TO_LR_OLD = 0x01,
    CMD_SUB_ADD_1_TO_LR_OLD = 0x02,
    CMD_ADD_SUB_2_TO_LR_OLD = 0x03,
    CMD_PB_ADDR_OLD = 0x04,
    CMD_PROCESS_OLD = 0x05,
    CMD_MIX_AUXA_OLD = 0x06,
    CMD_MIX_AUXB_OLD = 0x07,
    CMD_MIX_AUXC_OLD = 0x08,
    CMD_UPL_AUXA_MIX_LRSC_OLD = 0x09,
    CMD_UPL_AUXB_MIX_LRSC_OLD = 0x0a,
    CMD_COMPRESSOR_OLD = 0x0B,
    CMD_OUTPUT_OLD = 0x0C,  // no volume!
    CMD_OUTPUT_DPL2_OLD = 0x0D,
    CMD_WM_OUTPUT_OLD = 0x0E,
    CMD_END_OLD = 0x0F
  };
};
}  // namespace DSP::HLE
