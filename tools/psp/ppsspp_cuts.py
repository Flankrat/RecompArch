# SPDX-License-Identifier: GPL-3.0-or-later
"""Which parts of PPSSPP RecompArch doesn't use, as data for tools/psp/fetch_ppsspp.py.

LEFT_OUT are files that are never downloaded. CUTS are pieces taken out of files we do use, and what stands
there instead. The reasons:

  - keys and decryption: encrypted programs, game files and disc images are not opened here. The code that
    handles them is left out, not only the keys. Programs have to be plain. Encrypted saves are handed to
    RecompArch's own copy of PPSSPP's save cipher with every key removed (families/psp/save_keys.h ->
    runtime/install/psp_save_crypt.h), which works only with the player's own key file.
  - what PPSSPP's own comments say was read out of the console's system software (tables, number lists,
    procedures). How the system behaves when it is tried out from outside stays.
  - changes to Sony's own programs while they run, and the interface of modified consoles.
  - licences that don't fit (aemu_postoffice is GPL-3.0-only), fonts and pictures of unclear origin.
  - what the PSP family doesn't need yet: PPSSPP's user interface, network play, films, other renderers.

The commit is one from before PPSSPP began to read the console's modules in earnest (fetch_ppsspp.COMMIT), so
little of the second kind is left to cut. NEVER and NAMES_A_MODULE are what the result is checked for.

families/psp/absent has headers under the same names for what the rest of PPSSPP still mentions, and
families/psp/absent.cpp the functions behind them.
"""

# git's sparse-checkout patterns (the last one that fits decides)
PATTERNS = """
/.gitmodules
/Common/
/Core/
/GPU/
/LICENSE.TXT
/ppsspp_config.h
/assets/compat.ini
/ext/*.c
/ext/*.h
/ext/*.cpp
/ext/at3_standalone/
/ext/basis_universal/
/ext/cityhash/
/ext/gason/
/ext/jpge/
/ext/libpng17/
/ext/libzip/
/ext/minimp3/
/ext/native/
/ext/sfmt19937/
/ext/sha1/
/ext/snappy/
/ext/udis86/
/ext/vma/
/ext/vulkan/
/ext/xbrz/
/ext/zlib/
"""
# libraries PPSSPP takes in as submodules, at the commits it pins
SUBMODULES = ('ext/cpu_features', 'ext/libchdr', 'ext/rapidjson', 'ext/zstd')

# (Some of these came to PPSSPP after the commit we use. They stay listed, so that a newer one can't bring
# them along unnoticed.)
LEFT_OUT = """
# keys and decryption
/ext/libkirk/
/Core/ELF/PrxDecrypter.*
/Core/HLE/sceAmctrl.*
/Core/HLE/sceChnnlsv.*
/Core/HLE/scePauth.*
/Core/HLE/scePspNpDrm_user.*
/Core/HLE/sceResmgr.*
/Core/HLE/PopsBoot.*
/Core/Util/PkgUnpack.*
/Core/Util/PSARUnpack.*
/Core/Util/KL4E.*
/Core/FileSystems/tlzrc.*
# read out of the system software, or only there for its menu and its PS1 emulator
/Core/HW/GpioMMIO.*
/Core/HW/PopsMMIO.*
/Core/HW/MeMMIO.cpp
/Core/MIPS/MeCore.cpp
/Core/HLE/sceNp2.*
/Core/HLE/sceHttp.*
/Core/HLE/sceChkreg.*
/Core/HLE/sceVshBridge.*
/Core/HLE/sceSysreg.*
/Core/HLE/sceUsbCam.*
/Core/HLE/sceAudiocodec.*
/Core/HLE/sceVideocodec.*
/Core/HLE/sceMpegbase.*
# only there for modified consoles
/Core/HLE/SystemCtrl.*
/Core/HLE/KUBridge.*
# built on those. (ATRAC music, sceAtrac with PPSSPP's older context AtracCtx.*, AtracBase.h and AtracTrack.*,
# came back on psp/atrac3: its bit-rate formula and its use of the newer context are cut below. The newer
# context reads sceAudiocodec's tables and stays out until our own replacement exists.)
/Core/HLE/AtracCtx2.*
/Core/HLE/sceMpeg.cpp
/Core/HLE/scePsmf.cpp
/Core/HLE/sceMp4.cpp
/Core/HLE/sceAac.cpp
# licence, or not needed
/Core/HLE/AdhocTransportRelay.cpp
/Core/HLE/sceNp.cpp
/Core/RetroAchievements.*
/Core/FileLoaders/HTTPFileLoader.*
/Core/LuaContext.*
"""

# (file, start of the first line, start of the last line (the first such line from there on), what stands
# there instead). A first line has to be there exactly once when its turn comes.
CUTS = [
    # --- encrypted disc images inside a PBP
    ('Core/FileSystems/BlockDevices.h', '#include "ext/libkirk', '#include', ''),
    ('Core/FileSystems/BlockDevices.h', 'struct table_info {', '};', ''),
    ('Core/FileSystems/BlockDevices.h', 'class NPDRMDemoBlockDevice', '};', ''),
    ('Core/FileSystems/BlockDevices.cpp', '#include "ext/libkirk/amctrl', '#include "ext/libkirk/kirk', ''),
    ('Core/FileSystems/BlockDevices.cpp', '\t} else if (!memcmp(buffer, "\\x00PBP"', '\t\t}', ''),
    ('Core/FileSystems/BlockDevices.cpp', 'NPDRMDemoBlockDevice::NPDRMDemo', '}', ''),
    ('Core/FileSystems/BlockDevices.cpp', 'NPDRMDemoBlockDevice::~NPDRMDemo', '}', ''),
    ('Core/FileSystems/BlockDevices.cpp', 'bool NPDRMDemoBlockDevice::ReadBlock', '}', ''),
    # --- encrypted files read by a game: only plain ones are read
    ('Core/HLE/sceIo.cpp', '#include "ext/libkirk', '#include', ''),
    ('Core/HLE/sceIo.cpp', '\t\tpgd_close(pgdInfo);', '\t\tpgd_close', ''),
    ('Core/HLE/sceIo.cpp', '\t\tbool hasPGD = pgdInfo', '\t\t}', '\t\tbool hasPGD = false;\n\t\tDo(p, hasPGD);\n\t\tif (hasPGD) {\n\t\t\tp.SetError(p.ERROR_FAILURE);\n\t\t\treturn;\n\t\t}\n'),
    ('Core/HLE/sceIo.cpp', '\tPGD_DESC *pgdInfo = nullptr;', '\tPGD_DESC', ''),
    ('Core/HLE/sceIo.cpp', 'static u32 npdrmRead', '}', ''),
    ('Core/HLE/sceIo.cpp', '\t\t\tif (f->npdrm) {', '\t\t\t}', ''),
    ('Core/HLE/sceIo.cpp', 'static u32 npdrmLseek', '}', ''),
    ('Core/HLE/sceIo.cpp', '\t\tif(f->npdrm)', '\t\t\treturn', ''),
    ('Core/HLE/sceIo.cpp', '\t// Define decryption key', '\t}', """\t// A game says that a file is encrypted (RecompArch: only one that is plain after all can be read)
\tcase 0x04100001: {
\t\tu8 start[4]{};
\t\tpspFileSystem.SeekFile(f->handle, (s32)f->pgd_offset, FILEMOVE_BEGIN);
\t\tpspFileSystem.ReadFile(f->handle, start, 4);
\t\tpspFileSystem.SeekFile(f->handle, 0, FILEMOVE_BEGIN);
\t\tf->npdrm = false;
\t\tf->pgd_offset = 0;
\t\tif (memcmp(start, "\\0PGD", 4) == 0)
\t\t\treturn hleLogError(Log::sceIo, SCE_ERROR_PGD_INVALID_HEADER, "encrypted files are not supported");
\t\treturn 0;
\t}
"""),
    ('Core/HLE/sceIo.cpp', '\t\tif (f->pgdInfo)', '\t\telse', ''),
    # --- saves: PPSSPP's save cipher isn't in here. Encrypted saves go to families/psp/save_keys.h, which hands them
    #     to RecompArch's own copy with every key removed (runtime/install/psp_save_crypt.h) and reads the player's
    #     key file at each call; without a key file (or in a build without RECOMP_PLAYER_KEYS) they fail as PPSSPP's
    #     do without keys, and saves are plain. BuildHash is only used inside UpdateHash.
    ('Core/Dialog/SavedataParam.cpp', 'int SavedataParam::EncryptData', '}', 'int SavedataParam::EncryptData(unsigned int mode, unsigned char *data, int *dataLen, int *alignedLen, unsigned char *hash, const u8 *cryptkey) { return psp_save_keys::encrypt(mode, data, dataLen, alignedLen, hash, cryptkey); }\n'),
    ('Core/Dialog/SavedataParam.cpp', 'int SavedataParam::DecryptData', '}', 'int SavedataParam::DecryptData(unsigned int mode, unsigned char *data, int *dataLen, int *alignedLen, const u8 *cryptkey, const u8 *expectedHash) { return psp_save_keys::decrypt(mode, data, dataLen, alignedLen, cryptkey, expectedHash); }\n'),
    ('Core/Dialog/SavedataParam.cpp', 'int SavedataParam::UpdateHash', '}', 'int SavedataParam::UpdateHash(u8 *sfoData, int sfoSize, int sfoDataParamsOffset, int encryptmode) { return psp_save_keys::update_hash(sfoData, sfoSize, sfoDataParamsOffset, encryptmode); }\n'),
    ('Core/Dialog/SavedataParam.cpp', 'int SavedataParam::BuildHash', '}', 'int SavedataParam::BuildHash(uint8_t *, const uint8_t *, unsigned int, unsigned int, int, const uint8_t *) { return -1; }\n'),
    # --- saves: the old one stays whole until the new one is on the disk (families/psp/save_files.h)
    ('Core/Dialog/SavedataParam.cpp', '#include "Core/HLE/sceChnnlsv.h"', '#include', '#include "save_files.h"\n#include "save_keys.h"\n'),
    ('Core/Dialog/SavedataParam.cpp', '\t\tif (!pspFileSystem.MkDir(dirPath)) {', '\t\t}', '\t\t// (RecompArch: made when the save is complete)\n'),
    ('Core/Dialog/SavedataParam.cpp', '\t\t\tWritePSPFile(sfoPath,', '\t\t\tWritePSPFile', '\t\t\tpsp_saves::Files files;\n\t\t\tfiles.add(sfoPath, sfoData, sfoSize);\n\t\t\tfiles.commit();\n'),
    ('Core/Dialog/SavedataParam.cpp', '\tWritePSPFile(sfopath,', '\tWritePSPFile', '\tpsp_saves::Files files;\n\tfiles.add(sfopath, sfoData, sfoSize);\n'),
    ('Core/Dialog/SavedataParam.cpp', '\t\t\tif (!WritePSPFile(filePath', '\t\t\t}', '\t\t\tfiles.add(filePath, data_, saveSize);\n'),
    ('Core/Dialog/SavedataParam.cpp', '\t// SAVE ICON0', '\treturn 0;', """\tconst struct { std::string name; PspUtilitySavedataFileData &file; bool evenEmpty; } more[] = {
\t\t{ ICON0_FILENAME, param->icon0FileData, true }, { ICON1_FILENAME, param->icon1FileData, false },
\t\t{ PIC1_FILENAME, param->pic1FileData, true }, { SND0_FILENAME, param->snd0FileData, false } };
\tfor (const auto &m : more) {
\t\tif (m.file.buf.IsValid() && (m.evenEmpty || m.file.size > 0)) {
\t\t\tconst u8 *bytes = m.file.buf;
\t\t\tfiles.add(dirPath + "/" + m.name, bytes, m.file.size);
\t\t}
\t}
\t// RecompArch: from here on the new save counts, or nothing has changed (save_files.h)
\tif (!files.commit()) {
\t\tERROR_LOG(Log::sceUtility, "The save could not be written; the old one is kept");
\t\treturn SCE_UTILITY_SAVEDATA_ERROR_SAVE_MS_NOSPACE;
\t}
\treturn 0;
"""),
    # (PPSSPP counts entries where it means bytes: a save with a short list of files wrote 3 KB past the buffer)
    ('Core/Dialog/SavedataParam.cpp', '\tif (tmpDataSize != 0)', '\t\tmemset(updatedList + tmpDataSize', '\tpsp_saves::copy_padded(updatedList, FILE_LIST_TOTAL_SIZE, tmpDataOrig, tmpDataSize);     // RecompArch\n'),
    # (and it believed a damaged PARAM.SFO that an entry fits into the room it names: writing the file back went past the end)
    ('Core/ELF/ParamSFO.cpp', 'void ParamSFOData::WriteSFO(', 'void ParamSFOData::WriteSFO(', """void ParamSFOData::WriteSFO(u8 **paramsfo, size_t *size) const {
\t// RecompArch: the room an entry gets: what the file said, but never less than the entry needs
\tconst auto room = [](const auto &v) -> u32 {
\t\tconst size_t needs = v.type == VT_INT ? 4 : v.type == VT_UTF8 ? v.s_value.size() + 1 : v.u_value.size();
\t\tconst size_t has = v.max_size > 0 && v.max_size < 0x10000 ? (size_t)v.max_size : 0;
\t\treturn (u32)(has < needs ? (needs + 3) & ~(size_t)3 : has);
\t};
"""),
    ('Core/ELF/ParamSFO.cpp', '\t\tdata_size += v.max_size;', '\t\tdata_size +=', '\t\tdata_size += room(v);\n'),
    ('Core/ELF/ParamSFO.cpp', '\t\tindex_ptr->param_max_len = v.max_size;', '\t\tindex_ptr->param_max_len', '\t\tindex_ptr->param_max_len = room(v);\n'),
    ('Core/ELF/ParamSFO.cpp', '\t\t\tdata_ptr[index_ptr->param_len] = 0;', '\t\t\tdata_ptr[', ''),
    ('Core/Dialog/SavedataParam.cpp', 'int SavedataParam::Load(', 'int SavedataParam::Load(', """int SavedataParam::Load(SceUtilitySavedataParam *param, const std::string &saveDirName, int saveId, bool secureMode) {
\tif (!psp_saves::finish()) {
\t\treturn SCE_UTILITY_SAVEDATA_ERROR_LOAD_ACCESS_ERROR;
\t}
"""),
    # --- modules: only plain ones
    ('Core/HLE/sceKernelModule.cpp', '#include "Core/ELF/PrxDecrypter.h"', '#include', '#include "Core/ELF/PlainHeader.h"\n'),
    ('Core/HLE/sceKernelModule.cpp', '\tif (head) {', '\t}', ''),
    ('Core/HLE/sceKernelModule.cpp', '\t{0XFEF27DC1', '\t{0XFEF27DC1', ''),
    ('Core/HLE/sceKernelModule.cpp', '\tif (*magic == PSP_MAGIC', '\t}', '#include "Core/HLE/plain_module.inc"\n'),
    ('Core/HLE/sceKernelModule.cpp', '\tconst PSP_Header *head', '\tconst PSP_Header', ''),
    ('Core/HLE/HLETables.cpp', '\t{0XC99DD47A', '\t{0XC99DD47A', ''),
    ('Core/HLE/sceKernelSemaphore.h', '#include "ext/libkirk', '#include', ''),
    ('Core/PSPLoaders.cpp', 'void DumpBlockDeviceAsync', '}', 'void DumpBlockDeviceAsync(std::shared_ptr<BlockDevice>, Path, std::string) {}\n'),
    # --- discs: only the program the console itself starts, EBOOT.BIN. No renamed ones, and not the plain second
    #     copy (BOOT.BIN) some discs have: whether that may be read is for the owner to decide
    ('Core/PSPLoaders.cpp', '// Chinese translators like to rename', '};', ''),
    ('Core/PSPLoaders.cpp', '\t// Bypass Chinese translation patches', '\t}', ''),
    ('Core/PSPLoaders.cpp', '\t// Bypass another more dangerous one', '\tstd::string id', '\tstd::string id = g_paramSFO.GetValueString("DISC_ID");\n'),
    ('Core/PSPLoaders.cpp', '\tif (id == "NPJH50624"', '\t}', ''),
    ('Core/PSPLoaders.cpp', '\tif (id == "NPJH00100"', '\t}', ''),
    ('Core/PSPLoaders.cpp', '\tbool hasEncrypted = false;', '\t}', ''),
    ('Core/PSPLoaders.cpp', '\tif (!hasEncrypted) {', '\t}', ''),
    # --- a program that lies outside the memory stick can read its folder, but writes nothing on the PC
    ('Core/PSPLoaders.cpp', '#include "Core/PSPLoaders.h"', '#include', '#include "Core/PSPLoaders.h"\n#include "game_folder.h"\n#include "read_only_folder.h"\n'),
    ('Core/PSPLoaders.cpp', '\tif (pos != std::string::npos) {', '\tif (pos', '\tif (pos != std::string::npos && File::Exists(g_Config.memStickDirectory / (path.substr(pos) + "/" + file))) {\n'),
    ('Core/PSPLoaders.cpp', '\tauto fs = std::make_shared<DirectoryFileSystem>(', '\tauto fs', '\tauto fs = std::make_shared<ReadOnlyFolder>(&pspFileSystem, dir, FileSystemFlags::SIMULATE_FAT32 | FileSystemFlags::CARD);\n'),
    # --- the memory stick: what is there isn't lost by a call that fails on a PSP. (Facts from PPSSPP's later
    #     commits 18a297b6f and 5a84f287c, which name test programs run on a PSP as their source; our code.)
    ('Core/HLE/sceIo.cpp', '\tif (pspFileSystem.MkDir(dirname))', '\tif (pspFile', '\tif (!pspFileSystem.GetFileInfo(dirname).exists && pspFileSystem.MkDir(dirname))\n'),
    ('Core/HLE/sceIo.cpp', '\tif (pspFileSystem.RmDir(dirname))', '\tif (pspFile', """\t// RecompArch: only an empty folder goes; PPSSPP deleted everything in it
\tconst PSPFileInfo folder = pspFileSystem.GetFileInfo(dirname);
\tbool empty = folder.type == FILETYPE_DIRECTORY;
\tif (folder.exists && empty) {
\t\tfor (const PSPFileInfo &entry : pspFileSystem.GetDirListing(dirname))
\t\t\tempty = empty && (entry.name == "." || entry.name == "..");
\t}
\tif (folder.exists && !empty)
\t\treturn hleDelayResult(hleLogWarning(Log::sceIo, 0x80010001, "not an empty folder"), "rmdir", 1000);
\tif (folder.exists && pspFileSystem.RmDir(dirname))
"""),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\tbool retValue = File::Rename(fullFrom, fullToPath);', '\tbool', '''	// RecompArch: a file that is there already isn't replaced (families/psp/open_files.h)
	if ((flags & FileSystemFlags::CASE_SENSITIVE) && !File::Exists(fullFrom)) {
		std::string itself = from;
		if (FixPathCase(basePath, itself, FPC_FILE_MUST_EXIST)) fullFrom = GetLocalPath(itself);
	}
	const psp_files::Done done = psp_files::rename(fullFrom.ToString(), fullToPath.ToString());
	if (done == psp_files::Done::No || (done == psp_files::Done::NotOurs && File::Exists(fullToPath)))
		return SCE_KERNEL_ERROR_ERRNO_FILE_ALREADY_EXISTS;
	bool retValue = done == psp_files::Done::Yes || File::Rename(fullFrom, fullToPath);
'''),
    # --- what a program is told about a file is the same on every PC (families/psp/file_facts.h)
    ('Core/FileSystems/DirectoryFileSystem.cpp', '#include "Core/FileSystems/DirectoryFileSystem.h"', '#include', '#include "Core/FileSystems/DirectoryFileSystem.h"\n#include "file_facts.h"\n#include "open_files.h"\n'),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\tx.type = info.isDirectory ?', '\tx.type =', '\tsame_on_every_pc(info);\n\tx.type = info.isDirectory ? FILETYPE_DIRECTORY : FILETYPE_NORMAL;\n'),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\t\tPSPFileInfo entry;', '\t\tPSPFileInfo', '\t\tsame_on_every_pc(file);\n\t\tPSPFileInfo entry;\n'),
    # --- what a game writes into a file lies beside it until it is closed (families/psp/open_files.h). On Windows a file that is
    #     open can be replaced only if everybody who has it open allows that
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\tDWORD sharemode = 0;', '\tDWORD sharemode', '\tDWORD sharemode = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;     // RecompArch\n'),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\tbool success = entry.hFile.Open(basePath, filename,', '\tbool success', '''	// RecompArch: families/psp/open_files.h
	if ((flags & FileSystemFlags::CASE_SENSITIVE) && (access & FILEACCESS_WRITE))
		FixPathCase(basePath, filename, FPC_PATH_MUST_EXIST);
	const std::string itself = GetLocalPath(filename).ToString();
	const psp_files::Way way = psp_files::way(itself, (access & FILEACCESS_WRITE) != 0, (access & FILEACCESS_CREATE) != 0, (access & FILEACCESS_TRUNCATE) != 0, (access & FILEACCESS_EXCL) != 0);
	std::string there = way.name.empty() ? filename : filename.substr(0, filename.find_last_of('/') + 1) + way.name;
	bool success = !way.refused && !way.missing && entry.hFile.Open(basePath, there, (FileAccess)(access & FILEACCESS_PSP_FLAGS), err);
	if (way.refused) err = SCE_KERNEL_ERROR_ERRNO_NO_PERM;
	if (!success) psp_files::failed(itself);
	if (way.name.empty()) filename = there;
'''),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\t\tentries[newHandle] = entry;', '\t\tentries[newHandle]', '''		entries[newHandle] = entry;
		// RecompArch: who reads this file already goes on in what is written now
		psp_files::opened(newHandle, itself, (access & FILEACCESS_WRITE) != 0, way);
		if ((access & FILEACCESS_WRITE) && !way.name.empty())
			for (auto &[handle, other] : entries)
				if (psp_files::follows(handle, itself)) {
					const s32 at = (s32)other.hFile.Seek(0, FILEMOVE_CURRENT);
					u32 ignored = 0;
					std::string now = there;
					other.hFile.Close();
					other.hFile.Open(basePath, now, other.access, ignored);
					other.hFile.Seek(at, FILEMOVE_BEGIN);
				}
'''),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\t\tsize_t bytesWritten = iter->second.hFile.Write(pointer,size);', '\t\tsize_t bytesWritten', '''		std::lock_guard<std::recursive_mutex> guard(psp_files::lock());     // RecompArch
		size_t bytesWritten = iter->second.hFile.Write(pointer,size);
		psp_files::written(handle, bytesWritten == (size_t)size, iter->second.hFile.needsTrunc_);
'''),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\t\thAlloc->FreeHandle(handle);', '\t\tentries.erase(iter);', '\t\thAlloc->FreeHandle(handle);\n\t\titer->second.hFile.Close();\n\t\tentries.erase(iter);\n\t\tpsp_files::closed(handle);     // RecompArch\n'),
    ('Core/FileSystems/DirectoryFileSystem.cpp', 'void DirectoryFileSystem::CloseAll() {', 'void DirectoryFileSystem', 'void DirectoryFileSystem::CloseAll() {\n\tconst psp_files::Together together;     // RecompArch\n'),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\t\tINFO_LOG(Log::FileSystem, "DirectoryFileSystem::CloseAll(): Force closing', '\t\titer->second.hFile.Close();', '\t\titer->second.hFile.Close();\n\t\tpsp_files::closed(iter->first);     // RecompArch\n'),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\tPath fullName = GetLocalPath(filename);', '\tPath fullName', '\tPath fullName(psp_files::real(GetLocalPath(filename).ToString()));     // RecompArch\n'),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\t\t\tfullName = GetLocalPath(filename);', '\t\t\tfullName', '\t\t\tfullName = Path(psp_files::real(GetLocalPath(filename).ToString()));     // RecompArch\n'),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\tbool retValue = File::Delete(localPath);', '\tbool retValue', '''	// RecompArch: families/psp/open_files.h
	if ((flags & FileSystemFlags::CASE_SENSITIVE) && !File::Exists(localPath)) {
		std::string itself = filename;
		if (FixPathCase(basePath, itself, FPC_FILE_MUST_EXIST)) localPath = GetLocalPath(itself);
	}
	const psp_files::Done done = psp_files::remove(localPath.ToString());
	if (done == psp_files::Done::No) return false;
	bool retValue = done == psp_files::Done::Yes || File::Delete(localPath);
'''),
    ('Core/FileSystems/DirectoryFileSystem.cpp', '\tbool hideISOFiles = PSP_CoreParameter()', '\tbool hideISOFiles', '\tpsp_files::listing(localPath.ToString(), files);     // RecompArch\n\tbool hideISOFiles = PSP_CoreParameter().compat.flags().HideISOFiles;\n'),
    # --- a plain program (PRX, ELF) is one whatever its name: an installed game is rom.bin
    ('Core/Loaders.cpp', '\t\tif (extension == ".plf" ||', '\t\tif (extension', '\t\tif (extension == ".bin" || extension == ".plf" || strstr(filename.GetFilename().c_str(), "BOOT.BIN") ||     // RecompArch\n'),
    # --- a program's own folder on the memory stick, PSP/GAME/<name>/ (families/psp/game_folder.h)
    ('Core/HLE/sceIo.cpp', '\tauto memstickSystem = std::make_shared<DirectoryFileSystem>', '\tauto memstickSystem', '\tauto memstickSystem = recomp_psp_stick(&pspFileSystem, g_Config.memStickDirectory, memstickFlags);     // RecompArch\n'),
    ('Core/HLE/sceIo.cpp', '#include "Core/HLE/sceIo.h"', '#include', '#include "Core/HLE/sceIo.h"\n#include "game_folder.h"\n'),
    ('Core/PSPLoaders.cpp', '\tstd::string finalName = ms_path + file;', '\tstd::string finalName', """\tstd::string finalName = ms_path + file;
\tif (const std::string own = recomp_psp_program_on_stick(); !own.empty()) {     // RecompArch
\t\tfinalName = own;
\t\tpspFileSystem.SetStartingDirectory(own.substr(0, own.find_last_of('/') + 1));
\t}
"""),
    # --- damaged files found by trying: a disc without a readable directory, a program whose lists lie outside it, a packed disc whose
    #     sectors are said to be shorter than the 2048 bytes that are read of each
    ('Core/FileSystems/BlockDevices.cpp', '\treadBuffer = new u8[impl_->header->hunkbytes];', '\treadBuffer', """\tif (impl_->header->unitbytes < 2048 || impl_->header->hunkbytes % impl_->header->unitbytes != 0) {     // RecompArch
\t\terrorString_ = "CHD error: its sectors are too short for a PSP disc";
\t\treturn;
\t}
\treadBuffer = new u8[impl_->header->hunkbytes];
"""),
    ('Core/FileSystems/ISOFileSystem.cpp', '\tTreeEntry *entry = treeroot;', '\tTreeEntry', '\tif (!treeroot)\n\t\treturn nullptr;\n\tTreeEntry *entry = treeroot;\n'),
    ('Core/HLE/sceKernelModule.cpp', '\tmodule->libstub = modinfo->libstub;', '\tmodule->libstub =', """\tfor (const auto &list : { std::pair<u32, u32>(modinfo->libent, modinfo->libentend), std::pair<u32, u32>(modinfo->libstub, modinfo->libstubend) }) {
\t\tif (list.second != list.first && (((list.first | list.second) & 3) || list.second < list.first || !Memory::IsValidRange(list.first, list.second - list.first))) {
\t\t\t*error_string = "ELF file corrupt: its lists of functions lie outside it";
\t\t\tdelete[] newptr;
\t\t\tmodule->Cleanup();
\t\t\tkernelObjects.Destroy<PSPModule>(module->GetUID());
\t\t\terror = SCE_KERNEL_ERROR_ILLEGAL_OBJECT;
\t\t\treturn nullptr;
\t\t}
\t}
\tmodule->libstub = modinfo->libstub;
"""),
    # (and a loop without end over an entry of size 0; it only wrote a report for PPSSPP's server, which is never sent)
    ('Core/HLE/sceKernelModule.cpp', '\tif (needReport) {', '\t}', ''),
    # (and a check that ended the whole program: a code section whose length isn't a multiple of 4)
    ('Core/MIPS/MIPSAnalyst.cpp', '\tbool ScanForFunctions(', '\t\t_assert_((endAddr', '\tbool ScanForFunctions(u32 startAddr, u32 endAddr, bool insertSymbols) {\n\t\tstartAddr = (startAddr + 3) & ~3u;\n\t\tendAddr &= ~3u;\n'),
    # --- the same program gives the same picture every time: PPSSPP changes how a surface is drawn while its
    #     threads already draw with it, so some pictures came out differently from run to run. One thread draws
    #     (PPSSPP repaired it otherwise on Oct 5 2026, f015bd11; nothing of that is used here)
    ('GPU/Software/BinManager.cpp', 'static constexpr bool FORCE_SINGLE_THREAD', 'static constexpr bool', 'static constexpr bool FORCE_SINGLE_THREAD = true;     // RecompArch\n'),
    # --- a sender that waited for room in a message pipe runs at once when a less important thread makes room,
    #     as it already is the other way round
    ('Core/HLE/sceKernelMsgPipe.cpp', '\t\t\t\tm->CheckSendThreads();', '\t\t\t\tm->CheckSendThreads', '\t\t\t\tif (m->CheckSendThreads())\n\t\t\t\t\tneedsResched = true;\n'),
    # --- the vector unit's sine, roots, logarithm and so on: the ones recompiled code uses (families/psp/vector_math.cpp).
    #     PPSSPP's read tables that aren't fetched, and without them ask the PC's C library, which is less exact and
    #     not the same on Windows and Linux
    ('Core/MIPS/MIPSVFPUUtils.cpp', '// Lookup tables.', 'void InitVFPU() {', '// (RecompArch: families/psp/vector_math.cpp)\nvoid InitVFPU() {\n'),
    ('Core/MIPS/InterpreterVFPU.cpp', 'static const bool USE_VFPU_SQRT', 'static const bool', 'static const bool USE_VFPU_SQRT = true;     // RecompArch\n'),
    #     Its dot product (also in matrix products, averages and so on) is there and exact, as measured on PSPs, but
    #     switched off for speed. Recompiled code has the exact one, and both must give the same bits
    ('Core/MIPS/InterpreterVFPU.cpp', 'static const bool USE_VFPU_DOT', 'static const bool', 'static const bool USE_VFPU_DOT = true;     // RecompArch\n'),
    #     Half floats too, and where the random numbers start: the seed is in the instruction's source field (PPSSPP's later
    #     repair), and the generator's registers keep only their low 20 bits (runtime/psp/vfpu_math.h, as measured on PSPs)
    ('Core/MIPS/InterpreterVFPU.cpp', 'union FloatBits {', 'union FloatBits {', '// RecompArch: families/psp/vector_math.cpp\nfloat recomp_psp_from_half(uint16_t half);\nuint16_t recomp_psp_to_half(float full);\n'
     '#define ExpandHalf recomp_psp_from_half\n#define Float16ToFloat32 recomp_psp_from_half\n#define ShrinkToHalf recomp_psp_to_half\n\nunion FloatBits {\n'),
    ('Core/MIPS/InterpreterVFPU.cpp', '\t\tint seed = VI(vd);', '\t\tint seed', '\t\tint seed = VI(_VS);     // RecompArch\n'),
    ('Core/MIPS/InterpreterVFPU.cpp', '\t\t\t\t\tmips->vfpuCtrl[imm - 128] = R(rt) & mask;', '\t\t\t\t\tmips->vfpuCtrl[imm', '\t\t\t\t\tmips->vfpuCtrl[imm - 128] = imm - 128 >= VFPU_CTRL_RCX0 ? (R(rt) & 0xFFFFF) | 0x3F800000 : R(rt) & mask;     // RecompArch\n'),
    ('Core/MIPS/InterpreterVFPU.cpp', '\t\t\t\tmips->vfpuCtrl[imm] = VI(vs) & mask;', '\t\t\t\tmips->vfpuCtrl[imm', '\t\t\t\tmips->vfpuCtrl[imm] = imm >= VFPU_CTRL_RCX0 ? (VI(vs) & 0xFFFFF) | 0x3F800000 : VI(vs) & mask;     // RecompArch\n'),
    #     vrot looked for its angle among four places of the result, also those a pair or triple doesn't have; they are 0,
    #     which is register S000: an angle from there gave a cosine of 1 (a free ray tracer's picture showed it)
    ('Core/MIPS/InterpreterVFPU.cpp', '\t\t\tbool written = false;', '\t\t\tfor (int i = 0;', '\t\t\tbool written = false;\n\t\t\tfor (int i = 0; i < GetNumVectorElements(sz); i++) {     // RecompArch\n'),
    # --- the console's memory: PPSSPP looks for free room, gives it back and then puts the memory there. In between another
    #     thread can have taken a piece of it. On Windows the console then didn't start ("not enough memory", once in many
    #     starts on a full PC); on Linux the other thread's memory was replaced without a word. Now a taken place is noticed
    #     on both, and another one is looked for
    ('Core/MemMap.cpp', '\t// Should return true...', '\treturn Memory_TryBase(flags);', """\tfor (int tries = 1; !Memory_TryBase(flags); tries++) {     // RecompArch
\t\tif (tries == 100 || !(base = g_arena.Find4GBBase())) {
\t\t\treturn false;
\t\t}
\t}
\treturn true;
"""),
    ('Common/MemArenaPosix.cpp', '\t\t((base == 0) ? 0 : MAP_FIXED), fd, offset);', '\t\t((base', """#if defined(MAP_FIXED_NOREPLACE)     // RecompArch
\t\t((base == 0) ? 0 : MAP_FIXED_NOREPLACE), fd, offset);
\tif (retval != MAP_FAILED && base && retval != base) {     // (a kernel that doesn't know it puts it elsewhere)
\t\tmunmap(retval, size);
\t\treturn 0;
\t}
#else
\t\t((base == 0) ? 0 : MAP_FIXED), fd, offset);
#endif
"""),
    # --- the game's recompiled code (families/psp/compiled.cpp): our loop in place of the interpreter's, and it hears of every
    #     module that is loaded and of all new code
    ('Core/MIPS/MIPS.cpp', '#include "Core/MIPS/Interpreter.h"', '#include', '#include "Core/MIPS/Interpreter.h"\n#include "compiled.h"\n'),
    ('Core/MIPS/MIPS.cpp', '\t\treturn MIPSInterpret_RunUntil(this, globalTicks);', '\t\treturn MIPSInterpret', '\t\treturn recomp_psp_run(this, globalTicks);     // RecompArch\n'),
    ('Core/MIPS/MIPS.cpp', 'void MIPSState::InvalidateICache(', 'void MIPSState::Inv', 'void MIPSState::InvalidateICache(u32 address, int length) {\n\trecomp_psp_code_changed(address, (u32)length);     // RecompArch\n'),
    ('Core/MIPS/Interpreter.cpp', '\t\t\tif (MIPSComp::jit) {', '\t\t\tif (MIPSComp', '\t\t\trecomp_psp_code_changed(addr & ~0x3F, 0x40 + (addr & 0x3F));     // RecompArch\n\t\t\tif (MIPSComp::jit) {\n'),
    ('Core/HLE/sceKernelModule.cpp', '\tINFO_LOG(Log::Loader, "Module %s: %08x %08x %08x", modinfo->name', '\tINFO_LOG', '\trecomp_psp_module_loaded(modinfo->name, modinfoaddr, module->memoryBlockAddr, module->memoryBlockSize);     // RecompArch\n'),
    ('Core/HLE/sceKernelModule.cpp', '#include "Core/HLE/sceKernelModule.h"', '#include', '#include "Core/HLE/sceKernelModule.h"\n#include "compiled.h"\n'),
    #     The float unit is the one recompiled code has (runtime/psp/fpu_ops.h): it follows the rounding a game sets, and a
    #     number too large for an integer becomes the largest one. A branch that skips its slot pays what the slot costs
    ('Core/MIPS/Interpreter.cpp', '#include "Core/MIPS/Interpreter.h"', '#include', '#include "Core/MIPS/Interpreter.h"\n#include "compiled.h"\n#include "float_unit.h"\n'),
    ('Core/MIPS/Interpreter.cpp', '\tvoid Int_FPU2op(', '\t}', '\tvoid Int_FPU2op(MIPSState *mips, MIPSOpcode op) { recomp_psp_float_one(mips, op.encoding); PC += 4; }     // RecompArch\n'),
    ('Core/MIPS/Interpreter.cpp', '\tvoid Int_FPUComp(', '\t}', '\tvoid Int_FPUComp(MIPSState *mips, MIPSOpcode op) { recomp_psp_float_compare(mips, op.encoding); PC += 4; }     // RecompArch\n'),
    ('Core/MIPS/Interpreter.cpp', '\tvoid Int_FPU3op(', '\t}', '\tvoid Int_FPU3op(MIPSState *mips, MIPSOpcode op) { recomp_psp_float_two(mips, op.encoding); PC += 4; }     // RecompArch\n'),
    ('Core/MIPS/Interpreter.cpp', '\t\t--mips->downcount;', '\t\t--mips', '\t\tmips->downcount -= MIPSGetInstructionCycleEstimate(Memory::Read_Instruction(PC - 4, true));     // RecompArch\n'),
    #     (the remainder of the one signed division that doesn't fit is 0 on a PSP: PPSSPP's later repair names its test program, cpu_div)
    ('Core/MIPS/Interpreter.cpp', '\t\t\t\t\tHI = -1;', '\t\t\t\t\tHI', '\t\t\t\t\tHI = 0;     // RecompArch\n'),
    # --- PPSSPP's own tools, and the microphone through its Windows program
    ('Core/HLE/sceUsbMic.cpp', '#define HAVE_WIN32_MICROPHONE', '#define', ''),
    ('Core/System.cpp', '#include "ext/lua', '#include', ''),
    ('Core/Debugger/SymbolMap.cpp', '#include "ext/armips', '#include', ''),
    ('Core/Debugger/SymbolMap.cpp', 'void SymbolMap::GetLabels', '}', ''),
    ('Core/CmdLine.cpp', '\t{POFF(bootVSH)', '\t{POFF(bootVSH)', ''),
    # --- only modified consoles have it
    ('Core/HLE/sceKernelModule.h', '// Expose for use by KUBridge.', '// Expose', ''),
    ('Core/HLE/HLETables.cpp', '#include "KUBridge.h"', '#include', ''),
    ('Core/HLE/HLETables.cpp', '\tRegister_KUBridge();', '\tRegister_KUBridge', ''),
    # --- read out of the system software, or named after it
    ('Core/HLE/sceGe.cpp', '\t\t\t\t// uofw says', '\t\t\t\t}', ''),
    ('Core/HLE/sceKernelInterrupt.cpp', '// http://www.google.se/', '// http', ''),
    ('Core/HLE/sceRtc.cpp', '\t{0XC2DDBEB5', '\t{0XC2DDBEB5', ''),
    # which system versions accept which numbers
    ('Core/HLE/sceKernelMemory.cpp', 'static int sceKernelSetCompiledSdkVersion(', '}', """static int SetSdkVersion(int version) {
\tsdkVersion_ = version;
\tflags_ |= SCE_KERNEL_HASCOMPILEDSDKVERSION;
\treturn hleLogDebug(Log::sceKernel, 0);
}
static int sceKernelSetCompiledSdkVersion(int version) { return SetSdkVersion(version); }
"""),
    *[('Core/HLE/sceKernelMemory.cpp', f'static int sceKernelSetCompiledSdkVersion{which}(', '}', f'static int sceKernelSetCompiledSdkVersion{which}(int version) {{ return SetSdkVersion(version); }}\n')
      for which in ('370', '380_390', '395', '600_602', '500_505', '401_402', '507', '603_605', '606')],
    # a copy of nearly all settings of one console, and a console number nobody says the origin of: our own instead
    ('Core/HLE/sceReg.cpp', '// Partial dump of the PSP registry', 'const KeyValue ROOT[]', '#include "Core/HLE/own_settings.inc"\n#if 0\n'),
    ('Core/HLE/sceReg.cpp', '// Updater checks for', '// Updater', '#endif\n'),
    ('Core/HLE/sceReg.cpp', '\tstatic_assert(numCategories == 4);', '\tstatic_assert', ''),
    ('Core/HLE/sceOpenPSID.cpp', 'SceOpenPSID dummyOpenPSID', 'SceOpenPSID dummy', "SceOpenPSID dummyOpenPSID = { 'R', 'e', 'c', 'o', 'm', 'p', 'A', 'r', 'c', 'h', ' ', 'P', 'S', 'P', 0, 0 };\n"),
    # --- ATRAC music (sceAtrac). The bit rate a stream reports: PPSSPP's formula came from a reading of the
    #     system software (its commit d822be8a, 2013), so every copy of it goes and our own stands there
    #     (families/psp/atrac_bitrate.h). The bit rate a file's own header states is still read from the file.
    ('Core/Util/AtracTrack.h', '#include "Core/HLE/AtracBase.h"', '#include', '#include "Core/HLE/AtracBase.h"\n#include "atrac_bitrate.h"     // RecompArch\n'),
    ('Core/Util/AtracTrack.h', '\tint Bitrate() const {', '\t}', '\tint Bitrate() const { return recomp_atrac_bitrate(codecType, bytesPerFrame); }     // RecompArch\n'),
    ('Core/HLE/AtracBase.h', '#include "Core/HLE/sceAudiocodec.h"', '#include', '#include "Core/HLE/sceAudiocodec.h"\n#include "atrac_bitrate.h"     // RecompArch\n'),
    ('Core/HLE/AtracBase.h', '\tint BitRate() const {', '\t}', '\tint BitRate() const { return recomp_atrac_bitrate(codec, sampleSize); }     // RecompArch\n'),
    ('Core/HLE/AtracCtx.cpp', 'void Atrac::InitLowLevel(', '\t} else {', """void Atrac::InitLowLevel(const Atrac3LowLevelParams &params, int codecType) {
\ttrack_ = Track();
\ttrack_.codecType = codecType;
\ttrack_.endSample = 0;
\ttrack_.channels = params.encodedChannels;
\toutputChannels_ = params.outputChannels;
\tbufferMaxSize_ = params.bytesPerFrame;
\ttrack_.bytesPerFrame = bufferMaxSize_;
\tfirst_.writableBytes = track_.bytesPerFrame;
\tResetData();

\tif (codecType == PSP_CODEC_AT3 || codecType == PSP_CODEC_AT3PLUS) {
\t\ttrack_.bitrate = recomp_atrac_bitrate(codecType, track_.bytesPerFrame);     // RecompArch
\t\ttrack_.jointStereo = codecType == PSP_CODEC_AT3 && IsAtrac3StreamJointStereo(codecType, params.bytesPerFrame, params.encodedChannels);
\t} else {
"""),
    #     PPSSPP's newer context (AtracCtx2) isn't fetched: the older one is always used, and a save state made
    #     with the newer one can't be loaded
    ('Core/HLE/sceAtrac.cpp', '#include "Core/HLE/AtracCtx2.h"', '#include', ''),
    ('Core/HLE/sceAtrac.cpp', '\t\t\t\tDoSubClass<AtracBase, Atrac2>(p, atracContexts[i]);', '\t\t\t\tDoSubClass', '\t\t\t\tp.SetError(p.ERROR_FAILURE);     // RecompArch: the newer context is not used\n\t\t\t\treturn;\n'),
    ('Core/HLE/sceAtrac.cpp', '\t\t\tif (!g_Config.bUseOldAtrac', '\t\t\t} else {', '\t\t\t{     // RecompArch: always the older context\n'),
    #     The ATRAC decoders' bit reader (FFmpeg's, LGPL-2.1-or-later): at3_standalone never defines
    #     CONFIG_SAFE_BITSTREAM_READER, so it ran FFmpeg's unchecked reader, and a damaged frame made it read past its
    #     buffer (found with ASan on a damaged copy of our 66 kbit/s test file). FFmpeg's own default, the checked
    #     reader, only stops at the end of the data: a good frame decodes the same, to the bit.
    ('ext/at3_standalone/get_bits.h', '#define UNCHECKED_BITSTREAM_READER !CONFIG_SAFE_BITSTREAM_READER', '#define UNCHECKED_BITSTREAM_READER',
     '#define UNCHECKED_BITSTREAM_READER 0     // RecompArch: the checked reader (FFmpeg\'s default), also for damaged frames\n'),
    #     (two remarks that name a library of the system software, put in our own words)
    ('Core/HLE/sceAtrac.cpp', '// Note: This doesn\'t seem to be part of any available', '// So we should', '// RecompArch: not in the usual list of this library\'s functions; a game may still import it.\n'),
    ('Core/HLE/sceAtrac.cpp', '// Note: This doesn\'t seem to be part of any available', '// See note', '// RecompArch: see the note above.\n'),
]

# Cuts whose first line is there several times: (file, first line) -> 'COUNT:INDEX' = there must be exactly COUNT such
# lines when the cut is made, and the INDEX-th (from 0, from the top) is taken. Kept apart from CUTS so that every CUTS
# entry stays (file, first, last, instead), as the tests read them.
PICK = {
    ('Core/HLE/sceAtrac.cpp', '// Note: This doesn\'t seem to be part of any available'): '2:0',   # (the first of the two remarks; the second cut then finds one)
}

# (pattern, why): never in the source after the cuts
NEVER = [
    (r'libkirk|kirk_engine|\bkirk_\w+\(|\bpgd_(open|close|decrypt)|pspDecryptPRX|sceSdCipher', 'decryption'),
    (r'KUBridge|kuKernel|sctrlHEN|sctrlHook|\bark_|\bARK-?[45]\b|FLASH0\.ARK', 'the interface of modified consoles'),
    (r'SYSDIR/BOOT\.BIN|SYSDIR/EBOOT\.OLD|altBootNames', 'another program than the one the console starts'),
    (r'\buofw\b|uOFW|decompiled from|disassembly of \w+\.prx', 'read out of the system software'),
]
# The bit rate an ATRAC stream reports. PPSSPP's formula is cut (CUTS above); what really stops a changed target is that
# cut() needs each cut's first line exactly once. These shapes are looked for in every fetched file as well
# (fetch_ppsspp.bitrate_findings), so a copy of the formula in a known shape elsewhere stops the fetch too. A regular
# expression can't see every possible shape: a new pin is still read by a person.
OURS = r'recomp_atrac_bitrate\('               # our own function (families/psp/atrac_bitrate.h)
# a function named for a bit rate (also "kbps", rev-171h): its body must call ours or hold no arithmetic on frame sizes,
# sample rates or numbers (so a pass-through like AtracCtx.h's `int Bitrate() const override { return track_.Bitrate(); }` is fine)
BITRATE_FUNCTION = r'(?i)^\s*[\w:<>*&\s]*?\b\w*(bit_?rate|kbps)\w*\s*\([^;]*\)\s*(const\s*)?(override\s*|final\s*)?(\{.*)?$'
FORMULA = (r'(?i)(\bbytesPerFrame\b|\bsampleSize\b|bufferMaxSize_|SamplesPerFrame|SampleRate|\b\d{3,}\b)',
           r'[\w)\]]\s*[*/]\s*[\w(]')     # (both on one line: a size or number, and a multiplication or division)
# an assignment to a rate from a frame size, anywhere, must call ours; one to a bit rate must not go on to the next line
RATE_FROM_FRAME = r'(?i)\b\w*(bit_?rate|kbps|rate)\w*\s*[-+*/]?=(?!=).*\b(bytesPerFrame|sampleSize|bufferMaxSize_|SamplesPerFrame)\b'
RATE_CONTINUED = r'(?i)\b\w*bit_?rate\w*\s*[-+*/]?=(?!=)[^;]*$'
# in the ATRAC files: arithmetic with 44,100 (the shape of a rate in a helper with another name)
ATRAC_FILES = r'Atrac'
RATE_CONSTANT = (r'\b44100\b', r'[\w)\]]\s*[*/]\s*[\w(]')
# AtracTrack.cpp's OMA header reader ("based on FFmpeg's code", FFmpeg's LGPL OMA demuxer) works the rate out from the
# header's sample-rate index and frame size: allowed there only, the table and its two uses
SAMPLE_RATE_TABLE = (r'\bat3SampleRates\[', 'Core/Util/AtracTrack.cpp', 3)
# Files that name a module of the console, and why that is all right
NAMES_A_MODULE = {
    'Core/HLE/sceKernelModule.cpp',     # which modules a game brings along, seen with a game
    'Core/HLE/sceNet_lib.cpp',          # (not built) what a library is for
    'Core/HLE/sceNetAdhoc.cpp', 'Core/HLE/sceNetAdhocMatching.cpp',     # (not built) compared from outside
    'Core/HLE/sceFont.cpp',             # a file on a game's disc
    'Core/HLE/sceGe.cpp',               # the name of a test program
}
