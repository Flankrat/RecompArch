// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace boost::container
{
// (one with its memory inside itself; here an ordinary one)
template <class T, size_t most> using static_vector = std::vector<T>;
}
