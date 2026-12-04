// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered's title.cpp (PTDE: src/title.cpp): the co-op's art in the game's menu textures, and the title screen's
// entries.
//
// The texture path (D23/D29/D68). PTDE swapped its logo through d3dx9_43's texture loader; Remastered has no D3DX and
// makes its menu textures itself, from the DDS files of its TPFs: one ID3D11Device::CreateTexture2D each, BC3 (DXT5),
// every mip level given as initial data. The game's import of d3d11!D3D11CreateDevice (the one d3d11 import, slot RVA
// 0x20185CC) is hooked from dearxan's callback, before the game makes its device (0xCD3040; 0x15D8C0 only probes the
// feature level, with no device out). On the first device the vtable's CreateTexture2D (slot 5) is swapped once; the
// slot is shared by every device of that class, so a texture of anyone's passes through, and only ours are touched.
// Both swaps take the slot's current value as the original, so tools that hooked it before us stay in the chain.
//
// A texture is recognized by its size, level count, BC3 format and a hash of its first level (FNV-1a 64 over 8-byte
// words), and its initial data gets a patch laid over it: per level a rectangle of 4 x 4 blocks with KEEP / COPY /
// FILL runs (tools/bc3patch.py, which also writes the .inc files from the game's own textures):
//   Title (menu/<language>/menu_local, the same picture in every language; menu/menu_0's NETWORK TEST VER. variant):
//     "PREPARE TO CO-OP EDITION" in place of "REMASTERED" (D20, D73; tools/build_title_dsr.py, title_logo.inc);
//   Icon21 (menu/menu_3): the cells of EquIcon_2159 and 2160, the Death Knell and the Vigil Soapstone, replaced whole
//     (D22; tools/build_icons_dsr.py, coop/icon_art.inc);
//   Menu14 (menu/ENGLISH/menu_local): the death text's band, "YOUR TEAM DIED" (D22; tools/build_team_died_dsr.py,
//     coop/team_died_art.inc). This one switches at run time (deathtext.cpp asks, title_death_band): the atlas is
//     made D3D11_USAGE_DEFAULT if the game asks for anything else, the band's own blocks are kept from the initial
//     data, and either set goes in with UpdateSubresource on the render thread.
// Every other language's Menu14 is its own picture and keeps its death text, as on PTDE.
//
// The title movie (D21): movww/frpg_title.bik through binkw64!BinkOpen (slot RVA 0x20185BC). Its opens are counted
// (title_entries: session.cpp ends a session at the title). The movie (Bink 1, 1920 x 1080, 293 frames, grey) ends on
// the logo texture's picture, and from frame 159 fades "REMASTERED" in. No new movie is made (D21: no proprietary
// tools): the game opens it without Bink's own frame buffers (0x400), registers its own set
// (BinkRegisterFrameBuffers), and its player (0x10578A0) waits for each frame's decode (BinkDoFrameAsyncWait), moves
// on, starts the next decode and only then uploads the decoded Y, Cr and Cb planes (UpdateSubresource, the texture
// class's method +0x38). In the wait's hook, as each frame's decode is done, its Y plane gets REMASTERED's rows painted
// over with the edition line at REMASTERED's own fade, scale and drift for that frame (tools/title_movie_dsr.py,
// title_logo.inc), so the movie ends on the logo the texture then shows. Anything that does not look as expected (the
// imports, the movie's size or frame count, the frame buffers' layout) leaves the movie as it is, logged.
#include "title.h"

#include "coop/startlog.h"
#include "log.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

// ---------------------------------------------------------------- the patches (tools/bc3patch.py)
struct TexturePatchLevel {
    int level, bx, by, bw, bh;    // the mip level and its rectangle, in blocks
    int first_op, op_count;       // its ops
    int first_block;              // its first block in the pool
};
struct TexturePatch {
    const char* name;
    uint32_t width, height, levels;
    uint64_t hash;                // of the first level's blocks, as the game made them
    const TexturePatchLevel* lv;
    int lv_count;
    const uint32_t* ops;          // (kind << 30) | count
    const unsigned char* blocks;  // 16 bytes each
};
constexpr uint32_t kKeep = 0, kCopy = 1, kFill = 2;
// One frame of the title movie's edition line (tools/title_movie_dsr.py): a texture point t of the line lands on movie
// pixel scale * t + (dx, dy), at alpha of its brightness.
struct MovieStep {
    float alpha, scale, dx, dy;
};

// The logo's patches (D20; the three word spaces alike, D73) and the title movie's line (D21). A tree without
// title_logo.inc builds and keeps the game's logo and movie.
#if __has_include("title_logo.inc")
#include "title_logo.inc"           // kTitleLocal, kTitleMenu0
#define PTC_TITLE_ART 1
#endif
#include "coop/icon_art.inc"       // kIcon21
#include "coop/team_died_art.inc"  // kTeamDied

constexpr uintptr_t kCreateDeviceSlot = 0x20185CC;  // the game's import of d3d11!D3D11CreateDevice
constexpr uintptr_t kBinkOpenSlot = 0x20185BC;      // binkw64!BinkOpen
constexpr uintptr_t kBinkWaitSlot = 0x201855C;      // binkw64!BinkDoFrameAsyncWait
constexpr uintptr_t kBinkRegisterSlot = 0x20185AC;  // binkw64!BinkRegisterFrameBuffers
constexpr uintptr_t kBinkCloseSlot = 0x2018534;     // binkw64!BinkClose
constexpr int kCreateTexture2D = 5;                 // ID3D11Device's vtable

using CreateTexture2DFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*,
                                                      const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
using BinkOpenFn = void*(__cdecl*)(const char*, uint32_t);

// Bink's own structures as the game uses them (RAD's public bink.h; checked against the game's binkw64.dll and its
// player, 0x1059120 / 0x1058810): a BINK starts with its size, frame count and the frame just decoded (1-based); the
// frame buffers hold up to three sets of four planes (Y, Cr, Cb, A; the game's object keeps them from + 0x68 to its
// textures at + 0x140), `total` of them in use (two for this movie), `current` the set the last decode went into.
struct BinkHead {
    uint32_t width, height, frames, frame_num;
};
struct BinkPlane {
    void* buffer;
    int32_t allocate;
    uint32_t pitch;
};
struct BinkFrameBuffers {
    int32_t total;
    uint32_t ya_width, ya_height, c_width, c_height;
    uint32_t current;
    BinkPlane sets[3][4];
};
static_assert(sizeof(BinkPlane) == 16 && offsetof(BinkFrameBuffers, sets) == 0x18 &&
                  offsetof(BinkFrameBuffers, current) == 0x14 && sizeof(BinkFrameBuffers) == 0xD8,
              "the frame buffers as the game lays them out (its object + 0x68; + 0x7C current, + 0x80 the sets)");
using BinkWaitFn = int32_t(__cdecl*)(void*, int32_t);
using BinkRegisterFn = void(__cdecl*)(void*, BinkFrameBuffers*);
using BinkCloseFn = void(__cdecl*)(void*);

PFN_D3D11_CREATE_DEVICE g_create_device = nullptr;
CreateTexture2DFn g_create_texture = nullptr;
void** g_device_vtable = nullptr;
std::mutex g_device_mutex;
BinkOpenFn g_bink_open = nullptr;
BinkWaitFn g_bink_wait = nullptr;
BinkRegisterFn g_bink_register = nullptr;
BinkCloseFn g_bink_close = nullptr;
bool g_device_hooked = false;   // the D3D11CreateDevice import
bool g_movie_hooked = false;    // the BinkOpen import
bool g_paint_hooked = false;    // the imports the movie's painting needs (wait, register, close)
std::atomic<void*> g_title_bink{nullptr};                // the open title movie
std::atomic<BinkFrameBuffers*> g_title_fb{nullptr};      // its frame buffers, as the game registered them
std::atomic<LONG> g_movie_painted{0};
std::atomic<bool> g_movie_refused{false};                // something did not match: the movie is left alone
std::atomic<bool> g_texture_hooked{false};
std::atomic<LONG> g_patched{0};
volatile LONG g_title_entries = 0;
std::atomic<bool> g_off{false};                // title_set_off: the game's own logo and movie
std::atomic<bool> g_logo_made{false};          // a logo texture was made with the co-op's art

// ---------------------------------------------------------------- imports
// The game's import slot of `name` from `dll`, or null.
void** import_slot(const char* dll, const char* name) {
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return nullptr;
    for (auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp) {
        if (_stricmp(reinterpret_cast<const char*>(base + imp->Name), dll) != 0 || !imp->OriginalFirstThunk) continue;
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->OriginalFirstThunk);
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            const auto* by_name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(by_name->Name), name) == 0) {
                return reinterpret_cast<void**>(&slots->u1.Function);
            }
        }
    }
    return nullptr;
}

// Points *slot at `hook`; what it held goes to *orig first (the global the hook calls, so a call through the slot on
// another thread always finds it).
bool swap_slot(void** slot, void* hook, void** orig) {
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    bool ok = false;
    for (int tries = 0; tries < 4 && !ok; ++tries) {
        void* cur = *static_cast<void* volatile*>(slot);
        if (cur == hook) break;
        *orig = cur;
        ok = InterlockedCompareExchangePointer(slot, hook, cur) == cur;
    }
    VirtualProtect(slot, sizeof(void*), old, &old);
    return ok;
}

uintptr_t rva_of(const void* p) {
    return reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
}

// ---------------------------------------------------------------- recognizing a texture
bool is_bc3(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_BC3_TYPELESS || f == DXGI_FORMAT_BC3_UNORM || f == DXGI_FORMAT_BC3_UNORM_SRGB;
}

uint32_t level_dim(uint32_t size, int level) { return (size >> level) ? (size >> level) : 1; }
uint32_t blocks_of(uint32_t pixels) { return (pixels + 3) / 4; }

uint32_t full_chain(uint32_t w, uint32_t h) {
    uint32_t n = 1;
    while (w > 1 || h > 1) {
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
        ++n;
    }
    return n;
}

bool desc_fits(const TexturePatch& p, const D3D11_TEXTURE2D_DESC& d) {
    const uint32_t levels = d.MipLevels ? d.MipLevels : full_chain(d.Width, d.Height);
    return d.Width == p.width && d.Height == p.height && levels == p.levels && d.ArraySize == 1 &&
           d.SampleDesc.Count == 1 && is_bc3(d.Format);
}

// FNV-1a 64 over the 8-byte words of the first level's blocks (tools/bc3patch.py fnv1a64_words); false when the data
// cannot be read.
bool hash_first_level(const D3D11_TEXTURE2D_DESC& d, const D3D11_SUBRESOURCE_DATA& data, uint64_t* out) {
    const uint32_t row = blocks_of(d.Width) * 16, rows = blocks_of(d.Height);
    if (!data.pSysMem || data.SysMemPitch < row) return false;
    uint64_t h = 0xCBF29CE484222325ull;
    __try {
        for (uint32_t r = 0; r < rows; ++r) {
            const auto* p = static_cast<const uint8_t*>(data.pSysMem) + static_cast<size_t>(r) * data.SysMemPitch;
            for (uint32_t i = 0; i < row; i += 8) {
                uint64_t w;
                std::memcpy(&w, p + i, 8);
                h = (h ^ w) * 0x100000001B3ull;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    *out = h;
    return true;
}

// The patch for this texture, or null. Only textures of a patch's size are hashed.
const TexturePatch* find_patch(const D3D11_TEXTURE2D_DESC& d, const D3D11_SUBRESOURCE_DATA* data) {
    static const TexturePatch* const kAll[] = {
#ifdef PTC_TITLE_ART
        &kTitleLocal, &kTitleMenu0,
#endif
        &kIcon21, &kTeamDied};
    uint64_t hash = 0;
    bool hashed = false;
    for (const TexturePatch* p : kAll) {
#ifdef PTC_TITLE_ART
        if ((p == &kTitleLocal || p == &kTitleMenu0) && g_off.load()) continue;  // the icons and the death text stay
#endif
        if (!desc_fits(*p, d)) continue;
        if (!hashed) {
            if (!hash_first_level(d, data[0], &hash)) return nullptr;
            hashed = true;
        }
        if (hash == p->hash) return p;
    }
    return nullptr;
}

// ---------------------------------------------------------------- laying a patch over the initial data
// The levels' data with the patch laid over it: the patched levels are copied (tightly packed) into `buffers`, the
// others still point at the game's data. False (and a reason) when the patch does not fit.
struct Patched {
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    std::vector<std::vector<uint8_t>> buffers;
};

bool copy_level(const D3D11_SUBRESOURCE_DATA& in, uint32_t row, uint32_t rows, std::vector<uint8_t>* out) {
    out->resize(static_cast<size_t>(row) * rows);
    __try {
        for (uint32_t r = 0; r < rows; ++r) {
            std::memcpy(out->data() + static_cast<size_t>(r) * row,
                        static_cast<const uint8_t*>(in.pSysMem) + static_cast<size_t>(r) * in.SysMemPitch, row);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool lay_patch(const TexturePatch& p, const D3D11_SUBRESOURCE_DATA* in, Patched* out, const char** why) {
    out->data.assign(in, in + p.levels);
    out->buffers.clear();
    out->buffers.resize(p.levels);
    for (int i = 0; i < p.lv_count; ++i) {
        const TexturePatchLevel& lv = p.lv[i];
        const uint32_t bw = blocks_of(level_dim(p.width, lv.level)), bh = blocks_of(level_dim(p.height, lv.level));
        const uint32_t row = bw * 16;
        if (lv.level < 0 || static_cast<uint32_t>(lv.level) >= p.levels || lv.bx < 0 || lv.by < 0 ||
            static_cast<uint32_t>(lv.bx + lv.bw) > bw || static_cast<uint32_t>(lv.by + lv.bh) > bh) {
            *why = "a patch level lies outside the texture";
            return false;
        }
        const D3D11_SUBRESOURCE_DATA& src = in[lv.level];
        if (!src.pSysMem || src.SysMemPitch < row) {
            *why = "the game's initial data is not laid out as expected";
            return false;
        }
        std::vector<uint8_t>& buf = out->buffers[lv.level];
        if (!copy_level(src, row, bh, &buf)) {
            *why = "the game's initial data could not be read";
            return false;
        }
        out->data[lv.level].pSysMem = buf.data();
        out->data[lv.level].SysMemPitch = row;
        out->data[lv.level].SysMemSlicePitch = row * bh;
        const uint32_t total = static_cast<uint32_t>(lv.bw * lv.bh);
        uint32_t pos = 0;
        const unsigned char* block = p.blocks + static_cast<size_t>(lv.first_block) * 16;
        for (int k = 0; k < lv.op_count; ++k) {
            const uint32_t op = p.ops[lv.first_op + k], kind = op >> 30, n = op & 0x3FFFFFFFu;
            if (pos + n > total) {
                *why = "a patch level's ops run past its rectangle";
                return false;
            }
            for (uint32_t j = 0; j < n && kind != kKeep; ++j) {
                const uint32_t at = pos + j, x = lv.bx + at % lv.bw, y = lv.by + at / lv.bw;
                std::memcpy(buf.data() + static_cast<size_t>(y) * row + x * 16, block, 16);
                if (kind == kCopy) block += 16;
            }
            if (kind == kFill) block += 16;
            pos += n;
        }
        if (pos != total) {
            *why = "a patch level's ops do not cover its rectangle";
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------- the death text's band (Menu14, D68)
struct BandLevel {
    int level, bx, by, bw, bh;
    std::vector<uint8_t> game, ours;  // the rectangle's blocks, row by row (bw * 16 bytes a row)
};
std::mutex g_band_mutex;
ID3D11Texture2D* g_band = nullptr;   // the atlas, one reference held
std::vector<BandLevel> g_band_levels;
bool g_band_team = false;            // what the band shows (and what a re-made atlas is made with)
bool g_band_broken = false;
bool g_band_said = false;

void band_rect(const TexturePatchLevel& lv, const std::vector<uint8_t>& level, uint32_t row, std::vector<uint8_t>* out) {
    out->resize(static_cast<size_t>(lv.bw) * lv.bh * 16);
    for (int y = 0; y < lv.bh; ++y) {
        std::memcpy(out->data() + static_cast<size_t>(y) * lv.bw * 16,
                    level.data() + static_cast<size_t>(lv.by + y) * row + lv.bx * 16, static_cast<size_t>(lv.bw) * 16);
    }
}

void band_failed(const char* why) {
    g_band_broken = true;
    coop::startlog::error("[coop] Death text: %s; a team wipe shows YOU DIED", why);
}

// CreateTexture2D for Menu14: made writable, the band's two sets of blocks kept, made with what the band shows now.
HRESULT create_band_atlas(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC* desc, const D3D11_SUBRESOURCE_DATA* data,
                          ID3D11Texture2D** out) {
    Patched ours;
    const char* why = nullptr;
    if (!lay_patch(kTeamDied, data, &ours, &why)) {
        std::lock_guard<std::mutex> lock(g_band_mutex);
        if (!g_band_broken) band_failed(why);
        return g_create_texture(dev, desc, data, out);
    }
    std::vector<BandLevel> levels;  // the game's blocks and ours, for each patched level's rectangle
    for (int i = 0; i < kTeamDied.lv_count; ++i) {
        const TexturePatchLevel& lv = kTeamDied.lv[i];
        const uint32_t row = blocks_of(level_dim(kTeamDied.width, lv.level)) * 16;
        const uint32_t rows = blocks_of(level_dim(kTeamDied.height, lv.level));
        std::vector<uint8_t> level;
        if (!copy_level(data[lv.level], row, rows, &level)) {
            std::lock_guard<std::mutex> lock(g_band_mutex);
            if (!g_band_broken) band_failed("the death text's atlas could not be read");
            return g_create_texture(dev, desc, data, out);
        }
        BandLevel b{lv.level, lv.bx, lv.by, lv.bw, lv.bh, {}, {}};
        band_rect(lv, level, row, &b.game);
        band_rect(lv, ours.buffers[lv.level], row, &b.ours);
        levels.push_back(std::move(b));
    }
    D3D11_TEXTURE2D_DESC d = *desc;
    const bool usage_changed = d.Usage != D3D11_USAGE_DEFAULT;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.CPUAccessFlags = 0;
    bool team = false;
    {
        std::lock_guard<std::mutex> lock(g_band_mutex);
        team = g_band_team;
    }
    // not under the lock: the device may wait on the render thread, which takes it in title_death_band
    const HRESULT hr = g_create_texture(dev, &d, team ? ours.data.data() : data, out);
    std::lock_guard<std::mutex> lock(g_band_mutex);
    if (FAILED(hr) || !out || !*out) {
        if (!g_band_broken) {
            char why2[160];
            sprintf_s(why2, "the death text's atlas could not be made writable (0x%08lX)", static_cast<unsigned long>(hr));
            band_failed(why2);
        }
        return g_create_texture(dev, desc, data, out);  // as the game asked
    }
    if (g_band) g_band->Release();
    g_band = *out;
    g_band->AddRef();
    g_band_levels = std::move(levels);
    g_band_team = team;  // what this atlas shows
    if (!g_band_said) {
        g_band_said = true;
        coop::startlog::info("[coop] Death text: the menu atlas with YOU DIED is loaded (%u x %u, %u levels%s; a team wipe "
                             "shows YOUR TEAM DIED)", desc->Width, desc->Height, kTeamDied.levels,
                             usage_changed ? ", made updatable" : "");
    }
    return hr;
}

// ---------------------------------------------------------------- the hooks
HRESULT STDMETHODCALLTYPE hk_create_texture(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC* desc,
                                            const D3D11_SUBRESOURCE_DATA* data, ID3D11Texture2D** out) {
    if (!desc || !data || !out || desc->ArraySize != 1 || !is_bc3(desc->Format)) {
        return g_create_texture(dev, desc, data, out);
    }
    const TexturePatch* p = find_patch(*desc, data);
    if (!p) return g_create_texture(dev, desc, data, out);
    if (p == &kTeamDied) return create_band_atlas(dev, desc, data, out);
    Patched patched;
    const char* why = nullptr;
    if (!lay_patch(*p, data, &patched, &why)) {
        coop::startlog::error("[coop] Textures: %s not changed: %s", p->name, why);
        return g_create_texture(dev, desc, data, out);
    }
    const HRESULT hr = g_create_texture(dev, desc, patched.data.data(), out);
    if (SUCCEEDED(hr)) {
        if (p != &kIcon21) g_logo_made = true;
        if (g_patched.fetch_add(1) < 16) coop::startlog::info("[coop] Textures: %s has the co-op's art", p->name);
        return hr;
    }
    coop::startlog::error("[coop] Textures: %s could not be made with the co-op's art (0x%08lX); the game's own is used",
                          p->name, static_cast<unsigned long>(hr));
    return g_create_texture(dev, desc, data, out);
}

void hook_device(ID3D11Device* dev) {
    void** vt = *reinterpret_cast<void***>(dev);
    std::lock_guard<std::mutex> lock(g_device_mutex);
    if (g_device_vtable) {
        if (vt != g_device_vtable) {
            coop::startlog::error("[coop] Textures: a second kind of Direct3D 11 device; its textures keep the game's art");
        }
        return;
    }
    if (!swap_slot(&vt[kCreateTexture2D], reinterpret_cast<void*>(&hk_create_texture),
                   reinterpret_cast<void**>(&g_create_texture))) {
        coop::startlog::error("[coop] Textures: the device's CreateTexture2D could not be hooked; the menus keep the "
                              "game's art");
        g_device_vtable = vt;  // once
        return;
    }
    g_device_vtable = vt;
    g_texture_hooked = true;
    coop::startlog::info("[coop] Textures: the game's device is hooked (CreateTexture2D)");
}

HRESULT WINAPI hk_create_device(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, HMODULE software, UINT flags,
                                const D3D_FEATURE_LEVEL* levels, UINT count, UINT sdk, ID3D11Device** device,
                                D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** context) {
    const HRESULT hr = g_create_device(adapter, type, software, flags, levels, count, sdk, device, level, context);
    if (SUCCEEDED(hr) && device && *device) hook_device(*device);  // the feature-level probe asks for no device
    return hr;
}

bool is_title_movie(const char* path) {
    __try {
        const char* name = path;
        for (const char* p = path; *p; ++p) {
            if (*p == '\\' || *p == '/') name = p + 1;
        }
        return _stricmp(name, "frpg_title.bik") == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---------------------------------------------------------------- the title movie's line (D21)
#ifdef PTC_TITLE_MOVIE
// The line (0..219 before the fade), unpacked from kMovieLine's zero runs; empty if the data does not add up.
const std::vector<uint8_t>& movie_line() {
    static const std::vector<uint8_t> line = [] {
        std::vector<uint8_t> out;
        out.reserve(static_cast<size_t>(kMovieLineW) * kMovieLineH);
        for (size_t i = 0; i < sizeof(kMovieLine); ++i) {
            if (kMovieLine[i] != 0) {
                out.push_back(kMovieLine[i]);
            } else if (i + 1 < sizeof(kMovieLine)) {
                out.insert(out.end(), kMovieLine[++i], 0);
            }
        }
        if (out.size() != static_cast<size_t>(kMovieLineW) * kMovieLineH) out.clear();
        return out;
    }();
    return line;
}

// Paints frame FRAME (1-based) of the movie's Y plane Y (rows PITCH bytes apart): inside kMoviePaint, black (16) with
// the line at that frame's step, sampled bilinearly (tools/title_movie_dsr.py paint() makes the same pixels).
void paint_title_frame(uint32_t frame, uint8_t* y, uint32_t pitch, const std::vector<uint8_t>& line) {
    constexpr uint32_t kSteps = sizeof(kMovieSteps) / sizeof(kMovieSteps[0]);
    const MovieStep& st = kMovieSteps[frame - kMovieFirst < kSteps ? frame - kMovieFirst : kSteps - 1];
    const double inv = 1.0 / st.scale;
    const double alpha = st.alpha;
    for (int row = kMoviePaint[1]; row < kMoviePaint[3]; ++row) {
        uint8_t* out = y + static_cast<size_t>(row) * pitch;
        const double v = (row - static_cast<double>(st.dy)) * inv - kMovieLineY;
        if (v < 0.0 || v > kMovieLineH - 1) {
            std::memset(out + kMoviePaint[0], 16, kMoviePaint[2] - kMoviePaint[0]);
            continue;
        }
        const int v0 = static_cast<int>(v);
        const int v1 = v0 + 1 < kMovieLineH ? v0 + 1 : v0;
        const double fv = v - v0;
        const uint8_t* r0 = line.data() + static_cast<size_t>(v0) * kMovieLineW;
        const uint8_t* r1 = line.data() + static_cast<size_t>(v1) * kMovieLineW;
        for (int col = kMoviePaint[0]; col < kMoviePaint[2]; ++col) {
            const double u = (col - static_cast<double>(st.dx)) * inv - kMovieLineX;
            double val = 0.0;
            if (u >= 0.0 && u <= kMovieLineW - 1) {
                const int u0 = static_cast<int>(u);
                const int u1 = u0 + 1 < kMovieLineW ? u0 + 1 : u0;
                const double fu = u - u0;
                val = (r0[u0] * (1.0 - fu) + r0[u1] * fu) * (1.0 - fv) + (r1[u0] * (1.0 - fu) + r1[u1] * fu) * fv;
            }
            const double px = std::floor(16.0 + alpha * val + 0.5);
            out[col] = static_cast<uint8_t>(px < 16.0 ? 16.0 : px > 235.0 ? 235.0 : px);
        }
    }
}

void movie_refuse(const char* why) {
    if (!g_movie_refused.exchange(true)) {
        coop::startlog::error("[coop] Title movie: %s; it plays as it is (REMASTERED), the logo after it is ours", why);
    }
}

// Why the decoded frame cannot be painted (null when it can); *Y / *PITCH: its Y plane.
const char* movie_check(const BinkHead* head, const BinkFrameBuffers* fb, uint8_t** y, uint32_t* pitch) {
    if (head->width != kMovieWidth || head->height != kMovieHeight || head->frames != kMovieFrameCount) {
        return "frpg_title.bik is not the movie the line was made for (size or frame count)";
    }
    if (!fb) return "its frame buffers were not seen (BinkRegisterFrameBuffers)";
    if (fb->total < 1 || fb->total > 3 || fb->current >= static_cast<uint32_t>(fb->total) ||
        fb->ya_width != kMovieWidth || fb->ya_height != kMovieHeight) {
        return "its frame buffers are not laid out as expected";
    }
    const BinkPlane& plane = fb->sets[fb->current][0];
    if (!plane.buffer || plane.pitch < kMovieWidth) return "its Y plane is not laid out as expected";
    *y = static_cast<uint8_t*>(plane.buffer);
    *pitch = plane.pitch;
    return nullptr;
}

// The decode of BINK's current frame is done (the game's thread, before the planes are uploaded).
void paint_movie(void* bink, const std::vector<uint8_t>& line) {
    if (g_movie_refused.load()) return;
    const char* why = nullptr;
    uint8_t* y = nullptr;
    uint32_t pitch = 0, frame = 0;
    __try {
        const auto* head = static_cast<const BinkHead*>(bink);
        why = movie_check(head, g_title_fb.load(), &y, &pitch);
        frame = head->frame_num;
        if (!why && frame >= kMovieFirst && frame <= kMovieFrameCount) paint_title_frame(frame, y, pitch, line);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        why = "painting it faulted";
    }
    if (why) {
        movie_refuse(why);
    } else if (frame == kMovieFrameCount && g_movie_painted.fetch_add(1) < 4) {
        coop::startlog::info("[coop] Title movie: ended on PREPARE TO CO-OP EDITION (frames %u-%u painted)", kMovieFirst,
                             kMovieFrameCount);
    }
}
#endif

void* __cdecl hk_bink_open(const char* path, uint32_t flags) {
    constexpr uint32_t kFileHandle = 0x00800000;  // BINKFILEHANDLE: `path` is a file handle
    const bool title = path && !(flags & kFileHandle) && is_title_movie(path);
    if (title) InterlockedIncrement(&g_title_entries);  // the title screen begins (session.cpp ends a session there)
    void* bink = g_bink_open(path, flags);
    if (title && bink && !g_off.load()) {
        g_title_fb = nullptr;
        g_title_bink = bink;
    }
    return bink;
}

void __cdecl hk_bink_register(void* bink, BinkFrameBuffers* fb) {
    g_bink_register(bink, fb);
    if (bink && bink == g_title_bink.load()) g_title_fb = fb;
}

int32_t __cdecl hk_bink_wait(void* bink, int32_t us) {
    const int32_t done = g_bink_wait(bink, us);
#ifdef PTC_TITLE_MOVIE
    if (done && bink && bink == g_title_bink.load()) {
        const std::vector<uint8_t>& line = movie_line();
        if (line.empty()) {
            movie_refuse("the line's data does not add up");
        } else {
            paint_movie(bink, line);
        }
    }
#endif
    return done;
}

void __cdecl hk_bink_close(void* bink) {
    if (bink && bink == g_title_bink.load()) {
        g_title_bink = nullptr;
        g_title_fb = nullptr;
    }
    g_bink_close(bink);
}

}  // namespace

void title_install_early() {
    if (void** slot = import_slot("d3d11.dll", "D3D11CreateDevice")) {
        if (rva_of(slot) != kCreateDeviceSlot) {
            coop::startlog::info("[coop] Textures: D3D11CreateDevice's import is at 0x%llX (0x%llX expected)",
                                 static_cast<unsigned long long>(rva_of(slot)),
                                 static_cast<unsigned long long>(kCreateDeviceSlot));
        }
        g_device_hooked = swap_slot(slot, reinterpret_cast<void*>(&hk_create_device),
                                    reinterpret_cast<void**>(&g_create_device));
    }
    if (void** slot = import_slot("binkw64.dll", "BinkOpen")) {
        if (rva_of(slot) != kBinkOpenSlot) {
            coop::startlog::info("[coop] Title: BinkOpen's import is at 0x%llX (0x%llX expected)",
                                 static_cast<unsigned long long>(rva_of(slot)),
                                 static_cast<unsigned long long>(kBinkOpenSlot));
        }
        g_movie_hooked = swap_slot(slot, reinterpret_cast<void*>(&hk_bink_open), reinterpret_cast<void**>(&g_bink_open));
    }
#ifdef PTC_TITLE_MOVIE
    // The movie's painting relies on the player this game version has (0x10578A0): its imports where they are expected,
    // or none of them hooked and the movie left alone.
    void** wait = import_slot("binkw64.dll", "BinkDoFrameAsyncWait");
    void** reg = import_slot("binkw64.dll", "BinkRegisterFrameBuffers");
    void** close = import_slot("binkw64.dll", "BinkClose");
    if (!g_movie_hooked || !wait || !reg || !close || rva_of(wait) != kBinkWaitSlot ||
        rva_of(reg) != kBinkRegisterSlot || rva_of(close) != kBinkCloseSlot) {
        coop::startlog::error("[coop] Title movie: binkw64's imports are not where this game version has them (wait "
                              "0x%llX, register 0x%llX, close 0x%llX); the movie plays as it is",
                              static_cast<unsigned long long>(wait ? rva_of(wait) : 0),
                              static_cast<unsigned long long>(reg ? rva_of(reg) : 0),
                              static_cast<unsigned long long>(close ? rva_of(close) : 0));
        return;
    }
    // the close and the frame buffers' registration first: the wait paints only for a movie both have seen
    g_paint_hooked = swap_slot(close, reinterpret_cast<void*>(&hk_bink_close), reinterpret_cast<void**>(&g_bink_close)) &&
                     swap_slot(reg, reinterpret_cast<void*>(&hk_bink_register),
                               reinterpret_cast<void**>(&g_bink_register)) &&
                     swap_slot(wait, reinterpret_cast<void*>(&hk_bink_wait), reinterpret_cast<void**>(&g_bink_wait));
#endif
}

bool title_install(bool coop) {
    if (!coop) {
        LOG_INFO("Title: the game's own logo (Prepare to Co-op is off)");
        return true;
    }
#ifdef PTC_TITLE_ART
    constexpr const char* kArt = "\"PREPARE TO CO-OP EDITION\" logo, the co-op's icons and YOUR TEAM DIED";
#else
    constexpr const char* kArt = "the co-op's icons and YOUR TEAM DIED (the game's own logo: no title_logo.inc)";
#endif
    if (g_device_hooked) {
        LOG_INFO("Title: %s ready (the game's D3D11CreateDevice import is hooked%s)", kArt,
                 g_texture_hooked ? "; its device already is" : "");
    } else {
        LOG_ERROR("Title: the game's D3D11CreateDevice import could not be hooked; the logo, the co-op's icons and "
                  "the death text keep the game's art");
    }
    if (g_movie_hooked) {
        LOG_INFO("Title: the title movie's opens are watched (BinkOpen); %s",
                 g_paint_hooked ? "it ends on PREPARE TO CO-OP EDITION (painted in as it decodes)"
                                : "it still ends on the game's REMASTERED");
    } else {
        LOG_ERROR("Title: the game's BinkOpen import could not be hooked; a return to the title is not seen");
    }
    return g_device_hooked;
}

unsigned title_entries() { return static_cast<unsigned>(g_title_entries); }
bool title_watched() { return g_movie_hooked; }

void title_set_off() {
    if (g_off.exchange(true)) return;
    LOG_INFO("Title: the game's own logo and title movie from here on (Prepare to Co-op is off for this run)%s",
             g_logo_made.load() || g_movie_painted.load()
                 ? "; the logo or movie it already made keeps PREPARE TO CO-OP EDITION"
                 : "");
}

int title_death_band(bool team) {
    std::lock_guard<std::mutex> lock(g_band_mutex);
    if (g_band_broken) return -1;
    if (!g_band) {
        if (g_texture_hooked.load() || g_device_hooked) return 0;  // the atlas comes with the menus
        if (!g_band_said) {
            g_band_said = true;
            LOG_ERROR("[coop] Death text: the game's textures are not hooked; a team wipe shows YOU DIED");
        }
        return -1;
    }
    if (team == g_band_team) return 1;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    g_band->GetDevice(&dev);
    if (dev) dev->GetImmediateContext(&ctx);
    if (!ctx) {
        if (dev) dev->Release();
        band_failed("the device's context could not be had");
        return -1;
    }
    D3D11_TEXTURE2D_DESC d{};
    g_band->GetDesc(&d);
    for (const BandLevel& b : g_band_levels) {
        // whole blocks, also on the levels smaller than a block (a box clipped to their 2 x 2 or 1 x 1 is not taken)
        D3D11_BOX box{};
        box.left = b.bx * 4;
        box.top = b.by * 4;
        box.right = (b.bx + b.bw) * 4;
        box.bottom = (b.by + b.bh) * 4;
        box.front = 0;
        box.back = 1;
        const std::vector<uint8_t>& src = team ? b.ours : b.game;
        ctx->UpdateSubresource(g_band, D3D11CalcSubresource(b.level, 0, d.MipLevels), &box, src.data(), b.bw * 16,
                               b.bw * b.bh * 16);
    }
    ctx->Release();
    dev->Release();
    g_band_team = team;
    return 1;
}
