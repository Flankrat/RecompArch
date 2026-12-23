// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace robin_hood
{
template <class K, class V, class H = std::hash<K>> using unordered_flat_map = std::unordered_map<K, V, H>;
template <class K, class V, class H = std::hash<K>> using unordered_node_map = std::unordered_map<K, V, H>;
}
