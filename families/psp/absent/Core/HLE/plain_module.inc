	// Copyright (c) 2012- PPSSPP Project.
	// SPDX-License-Identifier: GPL-2.0-or-later
	// Modified for RecompArch (2026-12; used here under GPL-3.0-or-later).
	// A program behind Sony's header is used when it is plain, which homebrew
	// tools make. An encrypted one isn't opened: a library PPSSPP has a version of its own for is taken from
	// there, by the name in the header; anything else is refused. (Adapted from the place it stands in, in
	// PPSSPP's sceKernelModule.cpp, GPL-2.0-or-later.)
	if (*magic == PSP_MAGIC && elfSize > sizeof(PSP_Header) + 4) {
		const PSP_Header *header = (const PSP_Header *)ptr;
		if (Read32(ptr + sizeof(PSP_Header)) == ELF_MAGIC) {
			ptr += sizeof(PSP_Header);
			elfSize -= sizeof(PSP_Header);
		} else {
			const std::string name(header->Name(), strnlen(header->Name(), 28));
			bool wasDisabled = false;
			if (ShouldHLEModuleForLoad(name, &wasDisabled)) {
				INFO_LOG(Log::sceModule, "Module %s: PPSSPP's own version is used", name.c_str());
				module->isFake = true;
				truncate_cpy(module->nm.name, name.c_str());
				module->nm.entry_addr = -1;
				module->nm.gp_value = -1;
				error = 0;
				return module;
			}
			*error_string = "This program is encrypted. RecompArch can only use games whose program is not encrypted.";
			module->Cleanup();
			kernelObjects.Destroy<PSPModule>(module->GetUID());
			error = SCE_KERNEL_ERROR_UNSUPPORTED_PRX_TYPE;
			return nullptr;
		}
	}
