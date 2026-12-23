// SPDX-License-Identifier: GPL-3.0-or-later
// Names in MesenCE's NES files for parts RecompArch leaves out, as empty as the compiler allows: its picture chips for
// high-resolution packs, and a bar code reader one cartridge has.
#pragma once
#include "nes_rest.h"
#include "NES/NesPpu.h"

template <class T> class NesPpuLeftOut : public NesPpu<T>
{
public:
    explicit NesPpuLeftOut(NesConsole* console) : NesPpu<T>(console) {}
    void StoreSpriteInformation(bool, bool, uint16_t, uint8_t, NesSpriteInfo&) {}
    void StoreTileInformation() {}
    void PushTileInformation() {}
    bool RemoveSpriteLimit() { return false; }
    bool UseAdaptiveSpriteLimit() { return false; }
    void* OnBeforeSendFrame() { return nullptr; }
    void ProcessScanline() {}
    void DrawPixel() {}
};
class HdNesPpu final : public NesPpuLeftOut<HdNesPpu>
{
    using NesPpuLeftOut::NesPpuLeftOut;
};
class HdBuilderPpu final : public NesPpuLeftOut<HdBuilderPpu>
{
    using NesPpuLeftOut::NesPpuLeftOut;
};

class DatachBarcodeReader
{
public:
    explicit DatachBarcodeReader(NesConsole*) {}
    uint8_t GetOutput() { return 0; }
};
