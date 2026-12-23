// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the console's settings, for programs that look them up by name. PPSSPP has a copy of nearly all
// settings of one console in this place; this is a short list of our own, with our own values. Only what
// homebrew is known to ask for: who the owner is, the language, which button means "yes", how dates look.
static const KeyValue own_XMB[] = {
	{ "language", ValueType::INT, "", 1 },          // English
	{ "button_assign", ValueType::INT, "", 1 },     // cross means "yes"
};
static const KeyValue own_SYSTEM[] = {
	{ "XMB", ValueType::DIR, "", ARRAY_SIZE(own_XMB), own_XMB },
	{ "owner_name", ValueType::STR, "PSP", 4 },
};
static const KeyValue own_DATE[] = {
	{ "date_format", ValueType::INT, "", 0 },       // year, month, day
	{ "time_format", ValueType::INT, "", 0 },       // 24 hours
};
static const KeyValue own_CONFIG[] = {
	{ "SYSTEM", ValueType::DIR, "", ARRAY_SIZE(own_SYSTEM), own_SYSTEM },
	{ "DATE", ValueType::DIR, "", ARRAY_SIZE(own_DATE), own_DATE },
};
const KeyValue ROOT[] = {
	{ "CONFIG", ValueType::DIR, "", ARRAY_SIZE(own_CONFIG), own_CONFIG },
};
