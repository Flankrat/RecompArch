// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): text drawn
// with Windows' own fonts. It is never ready, so there is none, as on Linux.
#pragma once
#include "Common/Render/Text/draw_text.h"
#ifdef _WIN32
class TextDrawerWin32 : public TextDrawer {
public:
	TextDrawerWin32(Draw::DrawContext *draw) : TextDrawer(draw) {}
	bool IsReady() const override { return false; }
protected:
	void EnsureFont(const FontStyle &) override {}
	void MeasureStringInternal(const FontStyle &, std::string_view, float *w, float *h) override { *w = *h = 0.0f; }
	bool DrawStringBitmap(const FontStyle &, std::vector<uint8_t> &, TextStringEntry &, Draw::DataFormat, std::string_view, int, bool) override { return false; }
	bool SupportsColorEmoji() const override { return false; }
	void ClearFonts() override {}
};
#endif
