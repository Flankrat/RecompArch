// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.flankrat.recomparch

/**
 * A name another app gives for a file (a document provider's display name), as one plain name in
 * the folder it is copied to: it never leads to another folder. (runtime/install/file_names.h is
 * the same for the names in discs and archives.)
 */
fun plainFileName(name: String): String {
    val plain = name.replace(Regex("[/\\\\:\\x00-\\x1f\\x7f]"), "_")
    return if (plain.isEmpty() || plain == "." || plain == "..") "_" else plain
}
