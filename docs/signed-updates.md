# Signed updates

How the hub (Windows, Linux) and the Android app find an update and decide that it is really RecompArch's.

**State: built, waiting for its keys.** `runtime/update/update_keys.inc` has no public keys yet. Until the project's
owner puts them there, updates work as before: GitHub's list of releases and the SHA-256 GitHub gives. The first release
with keys reaches players in that way; from then on their program accepts signed updates only.

## The idea

A SHA-256 shows that a file arrived whole. It doesn't show who made it: someone who takes over the place the files come from
can publish his own file with its own SHA-256. A signature does. The owner signs with a private key only he has; the program
carries the public key, which can check a signature but not make one. Then it no longer matters where a file comes from, and
there can be more than one address.

## The signed file: `recomparch-update.txt`

One small text file per release:

```
recomparch-signed-update 1
sig <key id> <Ed25519 signature>
                                         (an empty line)
{ the manifest, as JSON }
```

The signature covers the words `RecompArch update manifest 1`, a line end, and every byte after the empty line. It is
checked before anything reads the JSON (`runtime/update/manifest.cpp`). There may be up to eight `sig` lines by different keys:
one good one by a key the program knows is enough, and a wrong one by a key it knows makes the whole file bad.

| Field | Meaning |
|---|---|
| `format` | 1 |
| `sequence` | a number that grows with every signing (the time, in seconds). A lower one than the program has seen is refused |
| `version`, `commit` | the release |
| `minimum` | the smallest allowed version: nothing older is offered again |
| `created`, `expires` | when it was signed, and until when it counts |
| `title`, `page`, `changes` | what the player is shown |
| `addresses` | where to look from now on, in order |
| `files` | per platform: name, size, SHA-256 and the time of packaging of the list of files, the zip and the APK |
| `retired` | ids of main keys that no longer count |

The large files hang on it by their SHA-256: the signature vouches for the manifest, the manifest for the release's list of files
(`tools/make_update_files.py`), the list for every single file.

## What the program does

It asks the addresses of the last signed file it accepted, then the one built in (GitHub), over https only. The check at the
program's start stops at the first good answer. A check by hand asks all of them, and so does the first check after a week (a check
that nobody answers doesn't count). A download stops at the size the release gives, and unpacking a file at the size in the list.

| Situation | What happens |
|---|---|
| no network, or no address answers | the check says so; nothing changes and games play as always |
| one address doesn't answer, or gives a wrong file | the next one is used |
| wrong signature, unknown key, or none | that answer is ignored; if there is no good one, nothing is installed and the player is told |
| an older file than one already seen | ignored |
| past its end date | nothing is installed; the player is told the date |
| two good answers | the later signed one |
| two different files with the same number | nothing is installed |
| a file of the release is changed or cut off | the next address; if none has the right one, nothing is installed |

When a check at the program's start ends in one of the "not trusted", "old" or "end date" cases, the hub's status bar says so; being
offline is only told on a check by hand.

What was learned (the number, the smallest version, retired keys, addresses) is kept in `update_state.json` beside the program.

On **Android** the APK also has its own signature, by another key, which Android checks: an app is only updated by one signed
with the same key. The signed file adds which version is the newest, where it is, and what it must look like before it is opened.

## Keys

There are two public keys in the program: the **main** key signs every release, the **spare** is kept offline. Files signed by either
are accepted, but only the spare can retire the main key. What a program learned from files signed by a retired key is
forgotten, so a thief can't shut out the owner with a huge number. To change keys, a release carries the new public keys, and its
signed file is signed with an old and a new key for as long as programs with the old ones are around. The first signing after the
change needs the old public key once (`-PreviousKey`), because the last release's file is signed with it.

After a stolen main key was retired, releases are signed with the new main key alone again. Programs from before the change don't
know that key; they need the spare's signature beside it (`-AlsoKey`).

The private keys never belong in the repository, in a message or in a log. `tools/tests/test_update_keys.py` looks for them. The
tests make their own keys at every run.

`-Retire` works with a signing program whose `update_keys.inc` still has the retired key: the stolen key's id is looked up there. So
the first file after a theft is made with the program of the release that is out, and the old line leaves `update_keys.inc` in the
release after it.

## Making a release

1. Package it (`tools/package_all.ps1 -Publish -Hub -Release <version>`, `tools/package_linux_hub.sh -v <version>`,
   `tools/package_android.sh -v <version without the v>`) and put its files into one folder. Always give the version: a release is packaged
   before its tag exists, so without it the programs call themselves by `git describe` (v0.1.52 was "v0.1.51-10-gb56f84e")
   and the updater keeps offering players the release they already have. Signing compares each zip with its list of files and stops when they don't belong together. `package_all.ps1` refuses a release without public keys unless told `-UnsignedUpdates`.
2. The owner signs it, in his own window:
   `powershell -ExecutionPolicy Bypass -File tools\sign_release.ps1 -Version <version> -Dir <folder> -Notes <notes.md> -Key <key file> -Previous <last recomparch-update.txt> -Commit <the commit it was built from>`
3. `tools\sign_release.ps1 -Version <version> -Dir <folder> -Commit <the same> -Check` checks the folder again, without a key.
4. Upload `recomparch-update.txt` **with** the release's other files.

`recomparch_update_sign --help` is the manual of the program behind it: making keys, changing them, a new end date.

An address of the kind `static` in `tools/update_addresses.txt` is a folder on a web server: `recomparch-update.txt` in it, a release's
files in `<version>/`. Other addresses are for outages, a lost account and telling players what happened. They are not for putting
back what a lawful order or notice removed: that is removed at every address.

## Trying it without the release key

`recomparch_update_test` covers the cases above; the size limit of the app's download is in `android/app/src/test`. For a whole program, make two throwaway keys with `recomparch_update_sign new-key`,
put their public lines into a file outside the repository, configure with `-DRECOMP_UPDATE_KEYS_FILE=<that file>`, and start the hub with
`RECOMP_UPDATE_ADDRESSES=file:<folder>`. What it finds there must be signed all the same.
