// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch: a small stand-in for Dolphin's BitField (Common/BitField.h), which its DSP
// accelerator uses for one register (the sample format). Dolphin's needs the fmt library; this
// does what that register needs: a field of `bits` bits at `position` inside the union's
// storage, read as T (an enum or integer) and assigned from T.
#pragma once
#include <cstddef>
#include <type_traits>

template <std::size_t position, std::size_t bits, typename T, typename StorageType = typename std::conditional_t<
                                                                  std::is_enum_v<T>, std::underlying_type<T>,
                                                                  std::type_identity<T>>::type>
struct BitField
{
    using U = std::make_unsigned_t<StorageType>;
    static constexpr U Mask() { return (U)(((U)~(U)0 >> (8 * sizeof(U) - bits)) << position); }

    BitField() = default;
    BitField& operator=(T value)
    {
        storage = (storage & ~Mask()) | (((U)value << position) & Mask());
        return *this;
    }
    T Value() const { return (T)((storage & Mask()) >> position); }
    operator T() const { return Value(); }

    U storage;   // (shares the union's storage: the same integer type as the union's `hex`)
};
