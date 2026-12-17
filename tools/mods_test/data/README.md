Fixture files for `recomparch_mods_test`.

RAR archives
------------

The test builds most of its archives on the fly with libarchive's writer, which handles zip and 7z but
has no RAR support. For that reason the RAR cases use finished archives kept here and installed unchanged.
Each was decoded from a libarchive test file:

* `rar4.rar` comes from `test_read_format_rar.rar`. It is a RAR 4 archive whose contents are stored.
* `rar5.rar` comes from `test_read_format_rar5_compressed.rar`. It is a RAR 5 archive with compressed contents.
* `rar5_hardlink.rar` comes from `test_read_format_rar5_hardlink.rar`. It is a RAR 5 archive of 122 bytes
  (libarchive 3.8.9) holding two entries: `file.txt`, and `hardlink.txt`, which is a hard link to `file.txt`.

All three were taken from libarchive's own test suite (the `libarchive/test/*.rar.uu` files, decoded).
libarchive is under the BSD 2-clause licence, and a copy of that licence is shipped in `licenses/`
with the game.

Preview images
--------------

`preview.png` and `preview.jpg` were made for this test. Both are 64 x 48 pixels with a red top-left
corner. The image checks first decode each file unchanged, then feed the decoder damaged variants: a
truncated copy, a corrupted copy, and a copy whose declared dimensions are far too large.

GameBanana answers
------------------

The `gb_*` files are saved server answers, so the GameBanana client checks run without a network:
`gb_list.json` (a mod list), `gb_details.json` (one mod's details), `gb_list_incomplete.json` (a list
page that says more pages follow), `gb_list_nometa.json` (a list without its metadata block) and
`gb_busy.html` (an HTML page where JSON was expected).
