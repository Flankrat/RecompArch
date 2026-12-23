// SPDX-License-Identifier: GPL-3.0-or-later
// dc_calls.h: our own replacements of the console's system calls (the units of runtime/dreamcast/bios/, see
// dc_bios.h), put into a machine. The disc calls aren't there yet: they answer "not available".
#pragma once
#include "dreamcast/dc_machine.h"

class DcCalls
{
public:
    explicit DcCalls(DcMachine& machine);           // the machine must live longer
    ~DcCalls();
    DcCalls(const DcCalls&) = delete;
    DcCalls& operator=(const DcCalls&) = delete;
    // As after switching the console on: memory empty, the program (null: the one on the disc) and the call entries
    // in it, the processor at its first instruction. Returns DC_START_...; unless that is DC_START_OK the machine
    // stands still, and the reason is in its log.
    int Start(const DcBiosProgram* program);

private:
    DcMachine& m_;
    DcBiosHost host_;
    DcBiosSystem* system_ = nullptr;
};
