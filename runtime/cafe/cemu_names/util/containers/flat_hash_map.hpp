// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace ska
{
template <class K, class V, class H = std::hash<K>> using flat_hash_map = std::unordered_map<K, V, H>;
}
