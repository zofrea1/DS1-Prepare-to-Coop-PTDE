// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered port of src/coop/overlay.cpp. Remastered draws with Direct3D 11, and the FPS Unlock already draws pictures
// over the finished frame (its settings page) in its hook on the swap chain's Present: the boxes go there as pictures
// (overlay_draw, slots 4-7 belong to the co-op, D24) instead of PTDE's own Direct3D 9 drawing. The text is rendered
// with GDI as on PTDE; the picture is B, G, R, A in memory with straight alpha, as PTDE's A8R8G8B8 texture was. There
// is no device Reset to follow: a change of the back buffer's size renders the boxes again.
#include "overlay.h"

#include "deathtext.h"
#include "knell.h"

#include "log.h"

#include "../../../fps-unlock/src/dsr/overlay.h"  // overlay_draw (the FPS Unlock's pictures over the frame)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dxgi.h>

#pragma comment(lib, "gdi32.lib")

#include <algorithm>
#include <cstring>
#include <mutex>

namespace coop::overlay {

namespace {

// The FPS Unlock's overlay slots of the co-op's boxes (each keeps a texture there).
constexpr int kPanelSlot = 4;
constexpr int kNoticeSlot = 5;
constexpr int kPromptSlot = 6;

// One box of text: its lines (under g_mutex), and the picture they were last rendered to (Present only).
struct Box {
    std::vector<std::wstring> lines;
    bool dirty = false;
    std::vector<uint32_t> pixels;
    SettingsPageImage img;
    int text_w = 0, text_h = 0;
    bool visible = false;
    bool notice = false;  // larger, gold first line, more opaque, drawn at the top centre
    bool prompt = false;  // as a notice, drawn at the bottom centre
};

std::mutex g_mutex;
Box g_panel;
Box g_notice_box;
Box g_prompt_box;
int g_screen_w = 0, g_screen_h = 0;  // the back buffer the boxes were rendered for
bool g_notice_told = false;  // the notice's first frame since it was rendered was logged

int slot_of(const Box* box) {
    return box == &g_panel ? kPanelSlot : box == &g_notice_box ? kNoticeSlot : kPromptSlot;
}

HFONT make_font(int px) {
    return CreateFontW(-px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

// Renders the lines with GDI into the box's picture: text on a translucent dark box (white; a notice's first line
// gold). The text is sized by the height a 16:9 picture as wide as the screen would have (no more than the screen's),
// and made smaller until the box fits the screen's width: sized by the height alone, on a portrait screen (2160 x 3840,
// FixAspect) the Death Knell's prompt was some 2900 pixels wide and was not seen at all (2026-11-06).
void rebuild(Box& box, const std::vector<std::wstring>& lines, int screen_w, int screen_h) {
    box.visible = !lines.empty();
    if (!box.visible) return;
    const int ref = std::min(screen_h, screen_w * 9 / 16);
    const int min_px = 12;
    int px = std::max(box.notice ? 16 : 14, ref / (box.notice ? 38 : 54));
    HDC dc = CreateCompatibleDC(nullptr);
    HFONT font = nullptr;
    HGDIOBJ old_font = nullptr;
    int w = 0;
    for (int pass = 0; pass < 4; ++pass) {
        HFONT f = make_font(px);
        HGDIOBJ was = SelectObject(dc, f);
        if (!old_font) old_font = was;
        if (font) DeleteObject(font);
        font = f;
        w = 0;
        for (const auto& l : lines) {
            SIZE sz{};
            GetTextExtentPoint32W(dc, l.c_str(), static_cast<int>(l.size()), &sz);
            w = std::max<int>(w, sz.cx);
        }
        const int pad_now = box.notice ? px : px / 2;
        const int room = screen_w * 94 / 100 - 2 * pad_now;
        if (w <= room || px <= min_px || w <= 0) break;
        px = std::max(min_px, px * room / w);
    }
    const int line_h = px + px / 4;
    const int pad = box.notice ? px : px / 2;
    box.text_w = w + 2 * pad;
    box.text_h = static_cast<int>(lines.size()) * line_h + 2 * pad;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = box.text_w;
    bi.bmiHeader.biHeight = -box.text_h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        // out of GDI memory: no panel until the next change
        if (bmp) DeleteObject(bmp);
        SelectObject(dc, old_font);
        DeleteObject(font);
        DeleteDC(dc);
        box.visible = false;
        return;
    }
    HGDIOBJ old_bmp = SelectObject(dc, bmp);
    std::memset(bits, 0, static_cast<size_t>(box.text_w) * box.text_h * 4);
    SetBkMode(dc, TRANSPARENT);
    for (size_t i = 0; i < lines.size(); ++i) {
        SetTextColor(dc, box.notice && i == 0 ? RGB(232, 196, 104) : RGB(255, 255, 255));
        TextOutW(dc, pad, pad + static_cast<int>(i) * line_h, lines[i].c_str(), static_cast<int>(lines[i].size()));
    }
    GdiFlush();
    // PTDE's texture was a power-of-two-ish size kept between changes; the FPS Unlock's slot takes the picture as it is.
    const size_t n = static_cast<size_t>(box.text_w) * box.text_h;
    box.pixels.assign(n, 0);
    const uint32_t base = box.notice ? 175 : 110;  // the box's own opacity
    for (size_t i = 0; i < n; ++i) {
        // Text drawn on black: its brightest channel is how much of it covers the pixel.
        const uint32_t s = static_cast<const uint32_t*>(bits)[i];
        const uint32_t c = std::max({s & 0xFF, (s >> 8) & 0xFF, (s >> 16) & 0xFF});
        const uint32_t a = base + c * (255 - base) / 255;
        box.pixels[i] = (a << 24) | (s & 0xFFFFFF);
    }
    box.img.w = box.text_w;
    box.img.h = box.text_h;
    box.img.bits = box.pixels.data();
    ++box.img.version;
    SelectObject(dc, old_bmp);
    SelectObject(dc, old_font);
    DeleteObject(bmp);
    DeleteObject(font);
    DeleteDC(dc);
}

// Where a box goes on screen: the panel at the top right, a notice at the top centre, a prompt at the bottom centre
// (above the game's own action box, where its prompt would be). A box reaching past the screen's edge is cut by the
// rasterizer (PTDE cut its pre-transformed quad by hand).
void place(const Box& box, int screen_w, int screen_h, int* x0, int* y0) {
    const float margin = screen_h / 40.0f;
    if (box.prompt) {
        *x0 = (screen_w - box.text_w) / 2;
        *y0 = static_cast<int>(screen_h * 0.78f) - box.text_h;
    } else if (box.notice) {
        *x0 = (screen_w - box.text_w) / 2;
        *y0 = static_cast<int>(margin * 3.0f);
    } else {
        *x0 = screen_w - static_cast<int>(margin) - box.text_w;
        *y0 = static_cast<int>(margin * 3.0f);
    }
}

void draw(IDXGISwapChain* sc) {
    // Drawn over the whole back buffer (the FPS Unlock sets its own target and viewport and puts the game's back).
    DXGI_SWAP_CHAIN_DESC d{};
    if (FAILED(sc->GetDesc(&d)) || d.BufferDesc.Width == 0 || d.BufferDesc.Height == 0) return;
    const int w = static_cast<int>(d.BufferDesc.Width), h = static_cast<int>(d.BufferDesc.Height);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const bool resized = w != g_screen_w || h != g_screen_h;
        g_screen_w = w;
        g_screen_h = h;
        for (Box* box : {&g_panel, &g_notice_box, &g_prompt_box}) {
            if (box->dirty || (resized && !box->lines.empty())) {
                box->dirty = false;
                rebuild(*box, box->lines, w, h);
                if (box == &g_notice_box) g_notice_told = false;
            }
        }
    }
    for (Box* box : {&g_panel, &g_notice_box, &g_prompt_box}) {
        if (!box->visible || !box->img.bits) continue;
        int x = 0, y = 0;
        place(*box, w, h, &x, &y);
        overlay_draw(slot_of(box), &box->img, x, y);
    }
    if (!g_notice_told && g_notice_box.visible && g_notice_box.img.bits) {
        g_notice_told = true;
        LOG_INFO("[coop] Overlay: notice drawn (%dx%d on a %dx%d screen)", g_notice_box.text_w, g_notice_box.text_h,
                 w, h);
    }
}

}  // namespace

void attach(IDXGISwapChain* swap_chain) {
    // PTDE hooked the device's Present and Reset here; the FPS Unlock's Present hook calls present() instead.
    LOG_INFO("[coop] Player panel %s", swap_chain ? "ready" : "has no swap chain");
}

void present(IDXGISwapChain* swap_chain) {
    if (!swap_chain) return;
    deathtext::render();  // the death text's band, between two frames (deathtext.cpp)
    knell::render();      // the Death Knell's icon, once its atlas is loaded (knell.cpp)
    __try {
        draw(swap_chain);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static int reported = 0;
        if (reported++ < 3) LOG_ERROR("[coop] Overlay drawing failed");
    }
}

void set_lines(const std::vector<std::wstring>& lines) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (lines == g_panel.lines) return;
    g_panel.lines = lines;
    g_panel.dirty = true;
}

void set_notice(const std::vector<std::wstring>& lines) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_notice_box.notice = true;
    if (lines == g_notice_box.lines) return;
    g_notice_box.lines = lines;
    g_notice_box.dirty = true;
}

void set_prompt(const std::vector<std::wstring>& lines) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_prompt_box.notice = true;
    g_prompt_box.prompt = true;
    if (lines == g_prompt_box.lines) return;
    g_prompt_box.lines = lines;
    g_prompt_box.dirty = true;
}

}  // namespace coop::overlay
