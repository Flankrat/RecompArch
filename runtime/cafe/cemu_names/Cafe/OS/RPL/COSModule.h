// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A library of the console as Cemu's files describe themselves; cafe_start.cpp calls them in that order.
namespace coreinit { enum class RplEntryReason { Loaded = 1, Unloaded = 2 }; }
class COSModule
{
public:
    virtual std::string_view GetName() = 0;
    virtual std::vector<std::string_view> GetDependencies() { return {}; }
    virtual void RPLMapped() {}          // its memory is there: it names its functions
    virtual void RPLUnmapped() {}
    virtual void rpl_entry(uint32 module, coreinit::RplEntryReason reason) {}
};
