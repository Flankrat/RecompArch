// SPDX-License-Identifier: GPL-3.0-or-later
// The public keys updates are checked with (update_keys.cpp), one line each:
//
//   { "<64 hex digits>", false },   // main:  signs every release
//   { "<64 hex digits>", true },    // spare: kept offline, for when the main key is lost or stolen
//
// PUBLIC keys only: `recomparch_update_sign new-key` prints the line to put here. The private keys
// are the project owner's alone and never belong in the repository, in a message or in a log.
// With no lines here the program has no signed updates and works as it did before them; with
// one line or more it installs nothing that isn't signed.
// tools/tests/test_update_keys.py checks this file.
