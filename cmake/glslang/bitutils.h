// SPDX-License-Identifier: GPL-3.0-or-later
// Stands in for glslang's SPIRV/bitutils.h (cmake/shadercross.cmake copies it over that file):
// the original is SPIRV-Tools' Apache-2.0 header, which only hex_float.h included, and RecompArch's
// hex_float.h (next to this file) doesn't need it. glslang's CMake still lists the file as one
// of its sources, so it has to exist.
#pragma once
