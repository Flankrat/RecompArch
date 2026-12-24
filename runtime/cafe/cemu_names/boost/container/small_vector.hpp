// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace boost::container
{
// (one that starts without asking for memory; here an ordinary one)
template <class T, size_t inside> using small_vector = std::vector<T>;
}
