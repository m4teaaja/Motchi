// Provenance: reference A native/src/gfx/text_system.cpp (SHA-256 f115cd09e6b697d2f9572db0931e2b90ed5a7a210ee3c5e5a58248abd418cc28),
// adapted (S02): include paths, optional instance-owned diagnostics and the resolved-family record. Face
// selection, metrics cache, shaping, kerning, rasterization, shelf allocation, bounded cache reset and
// generations are unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/gfx/text_system.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>

#include "motchi/core/log.h"
#include "motchi/core/utf8.h"

namespace motchi::gfx {
namespace {

constexpr size_t kTableCapacity = 4096;       // power of two
constexpr size_t kTableMaxLoad = 3072;        // reset beyond this (bounded cache)
constexpr size_t kOtherMetricsMax = 2048;     // non-Latin-1 code points per face
constexpr uint16_t kPad = 1;
constexpr uint32_t kEllipsis = 0x2026;

struct LoadedFace {
    ComPtr<IDWriteFontFace1> face;
    const wchar_t* family = nullptr;
};

LoadedFace loadFace(IDWriteFontCollection* coll, std::initializer_list<const wchar_t*> families,
                    DWRITE_FONT_WEIGHT weight) {
    for (const wchar_t* name : families) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (FAILED(coll->FindFamilyName(name, &index, &exists)) || !exists) continue;
        ComPtr<IDWriteFontFamily> family;
        ComPtr<IDWriteFont> font;
        ComPtr<IDWriteFontFace> face;
        ComPtr<IDWriteFontFace1> face1;
        if (SUCCEEDED(coll->GetFontFamily(index, &family)) &&
            SUCCEEDED(family->GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                                   &font)) &&
            SUCCEEDED(font->CreateFontFace(&face)) && SUCCEEDED(face.As(&face1)))
            return LoadedFace{face1, name};
    }
    return {};
}

uint64_t glyphKey(Font font, float px, uint16_t index) {
    const auto size = static_cast<uint64_t>(std::clamp(std::lround(px * 4.0f), 1L, 16383L));
    return ((static_cast<uint64_t>(font) + 1) << 40) | (size << 16) | index;
}

uint64_t hashKey(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return k;
}

}  // namespace

bool TextSystem::create(log::Log* log) {
    log_ = log;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2),
                                   reinterpret_cast<IUnknown**>(factory_.GetAddressOf())))) {
        if (log_) log_->error(MOTCHI_RT_STAGE_INITIALIZE, MOTCHI_RT_E_DEVICE_UNAVAILABLE, "DirectWrite unavailable");
        return false;
    }
    ComPtr<IDWriteFontCollection> coll;
    if (FAILED(factory_->GetSystemFontCollection(&coll))) return false;

    const LoadedFace regular = loadFace(coll.Get(), {L"Segoe UI", L"Arial"}, DWRITE_FONT_WEIGHT_NORMAL);
    const LoadedFace semiBold = loadFace(coll.Get(), {L"Segoe UI", L"Arial"}, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    const LoadedFace icons =
        loadFace(coll.Get(), {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}, DWRITE_FONT_WEIGHT_NORMAL);
    const LoadedFace mono = loadFace(coll.Get(), {L"Consolas", L"Cascadia Mono", L"Courier New"}, DWRITE_FONT_WEIGHT_NORMAL);
    const LoadedFace* loaded[] = {&regular, &semiBold, &icons, &mono};
    for (size_t i = 0; i < faces_.size(); ++i) {
        faces_[i].face = loaded[i]->face;
        family_[i] = loaded[i]->family ? std::wstring_view(loaded[i]->family) : std::wstring_view();
    }
    if (!faces_[size_t(Font::Regular)].face || !faces_[size_t(Font::SemiBold)].face) {
        if (log_) log_->error(MOTCHI_RT_STAGE_INITIALIZE, MOTCHI_RT_E_DEVICE_UNAVAILABLE, "no usable UI font");
        return false;
    }
    for (FaceData& f : faces_) {
        if (!f.face) continue;
        f.face->GetMetrics(&f.metrics);
        f.kerning = f.face->HasKerningPairs() != FALSE;
    }
    monoFallback_ = !faces_[size_t(Font::Mono)].face;
    if (monoFallback_) {
        faces_[size_t(Font::Mono)] = faces_[size_t(Font::Regular)];
        family_[size_t(Font::Mono)] = family_[size_t(Font::Regular)];
    }

    atlas_.assign(static_cast<size_t>(kAtlasSize) * kAtlasSize, 0);
    table_.assign(kTableCapacity, CachedGlyph{});
    shelves_.reserve(256);
    scratch_.reserve(256 * 256 * 3);
    resetAtlas();
    return true;
}

const TextSystem::GlyphMetric& TextSystem::metric(FaceData& f, uint32_t cp) {
    GlyphMetric* slot;
    if (cp < 256) {
        slot = &f.latin[cp];
    } else {
        if (f.other.size() >= kOtherMetricsMax) f.other.clear();
        slot = &f.other[cp];
    }
    if (!slot->valid) {
        UINT16 idx = 0;
        f.face->GetGlyphIndices(&cp, 1, &idx);
        DWRITE_GLYPH_METRICS gm{};
        f.face->GetDesignGlyphMetrics(&idx, 1, &gm, FALSE);
        slot->index = idx;
        slot->advance = static_cast<int32_t>(gm.advanceWidth);
        slot->valid = true;
    }
    return *slot;
}

void TextSystem::shape(Font font, float px, std::string_view text, ShapedRun& run) {
    FaceData& f = faces_[size_t(font)];
    run.count = 0;
    run.width = 0;
    if (!f.face) return;
    const float scale = px / static_cast<float>(f.metrics.designUnitsPerEm);
    for (size_t i = 0; i < text.size() && run.count < ShapedRun::kMax;) {
        const uint32_t cp = utf::next(text, i);
        const GlyphMetric& m = metric(f, cp);
        run.indices[run.count] = m.index;
        run.advances[run.count] = static_cast<float>(m.advance) * scale;
        run.byteEnd[run.count] = static_cast<uint32_t>(i);
        ++run.count;
    }
    if (f.kerning && run.count > 1) {
        INT32 adjust[ShapedRun::kMax];
        if (SUCCEEDED(f.face->GetKerningPairAdjustments(static_cast<UINT32>(run.count), run.indices, adjust)))
            for (size_t k = 0; k < run.count; ++k) run.advances[k] += static_cast<float>(adjust[k]) * scale;
    }
    for (size_t k = 0; k < run.count; ++k) run.width += run.advances[k];
}

float TextSystem::measure(Font font, float px, std::string_view text) {
    ShapedRun run;
    shape(font, px, text, run);
    return run.width;
}

float TextSystem::capHeight(Font font, float px) const {
    const auto& m = faces_[size_t(font)].metrics;
    if (!m.designUnitsPerEm) return px * 0.7f;
    const float cap = m.capHeight ? static_cast<float>(m.capHeight) : static_cast<float>(m.ascent) * 0.7f;
    return cap * px / static_cast<float>(m.designUnitsPerEm);
}

float TextSystem::ascent(Font font, float px) const {
    const auto& m = faces_[size_t(font)].metrics;
    return m.designUnitsPerEm ? static_cast<float>(m.ascent) * px / static_cast<float>(m.designUnitsPerEm) : px;
}

float TextSystem::descent(Font font, float px) const {
    const auto& m = faces_[size_t(font)].metrics;
    return m.designUnitsPerEm ? static_cast<float>(m.descent) * px / static_cast<float>(m.designUnitsPerEm)
                              : px * 0.25f;
}

float TextSystem::centeredBaseline(Font font, float px, float top, float height) const {
    if (font == Font::Icons) return std::round(top + (height + px) * 0.5f);
    return std::round(top + (height + capHeight(font, px)) * 0.5f);
}

void TextSystem::resetAtlas() {
    std::fill(atlas_.begin(), atlas_.end(), uint8_t{0});
    std::fill(table_.begin(), table_.end(), CachedGlyph{});
    glyphCount_ = 0;
    shelves_.clear();
    nextShelfY_ = 0;
    dirtyTop_ = 0;
    dirtyBottom_ = kAtlasSize;
    ++generation_;
}

bool TextSystem::allocate(uint16_t w, uint16_t h, uint16_t& x, uint16_t& y) {
    const uint16_t pw = static_cast<uint16_t>(w + kPad), ph = static_cast<uint16_t>(h + kPad);
    for (Shelf& s : shelves_) {
        if (ph <= s.height && s.height <= ph + 4 && s.cursor + pw <= kAtlasSize) {
            x = s.cursor;
            y = s.y;
            s.cursor = static_cast<uint16_t>(s.cursor + pw);
            return true;
        }
    }
    const uint16_t shelfH = static_cast<uint16_t>((ph + 3) & ~3);
    if (nextShelfY_ + shelfH > kAtlasSize || shelves_.size() >= 256) return false;
    shelves_.push_back(Shelf{nextShelfY_, shelfH, pw});
    x = 0;
    y = nextShelfY_;
    nextShelfY_ = static_cast<uint16_t>(nextShelfY_ + shelfH);
    return true;
}

TextSystem::RasterResult TextSystem::rasterize(FaceData& f, float px, uint16_t index, CachedGlyph& out) {
    const float advance = 0;
    const DWRITE_GLYPH_OFFSET offset{};
    DWRITE_GLYPH_RUN run{};
    run.fontFace = f.face.Get();
    run.fontEmSize = px;
    run.glyphCount = 1;
    run.glyphIndices = &index;
    run.glyphAdvances = &advance;
    run.glyphOffsets = &offset;

    ComPtr<IDWriteGlyphRunAnalysis> analysis;
    if (FAILED(factory_->CreateGlyphRunAnalysis(&run, nullptr, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
                                                DWRITE_MEASURING_MODE_NATURAL, DWRITE_GRID_FIT_MODE_ENABLED,
                                                DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, 0.0f, 0.0f, &analysis)))
        return RasterResult::Failed;

    DWRITE_TEXTURE_TYPE type = DWRITE_TEXTURE_ALIASED_1x1;
    RECT b{};
    if (FAILED(analysis->GetAlphaTextureBounds(type, &b)) || b.right <= b.left) {
        type = DWRITE_TEXTURE_CLEARTYPE_3x1;
        if (FAILED(analysis->GetAlphaTextureBounds(type, &b))) return RasterResult::Failed;
    }
    out.left = static_cast<int16_t>(b.left);
    out.top = static_cast<int16_t>(b.top);
    const LONG w = b.right - b.left, h = b.bottom - b.top;
    if (w <= 0 || h <= 0) {  // whitespace
        out.w = out.h = 0;
        return RasterResult::Ok;
    }
    if (w > 256 || h > 256) return RasterResult::Failed;

    const size_t bpp = type == DWRITE_TEXTURE_CLEARTYPE_3x1 ? 3 : 1;
    scratch_.resize(static_cast<size_t>(w) * h * bpp);
    if (FAILED(analysis->CreateAlphaTexture(type, &b, scratch_.data(), static_cast<UINT32>(scratch_.size()))))
        return RasterResult::Failed;

    uint16_t ax = 0, ay = 0;
    if (!allocate(static_cast<uint16_t>(w), static_cast<uint16_t>(h), ax, ay)) return RasterResult::Full;
    for (LONG row = 0; row < h; ++row) {
        uint8_t* dst = atlas_.data() + static_cast<size_t>(ay + row) * kAtlasSize + ax;
        const uint8_t* src = scratch_.data() + static_cast<size_t>(row) * w * bpp;
        if (bpp == 1) {
            std::memcpy(dst, src, static_cast<size_t>(w));
        } else {
            for (LONG col = 0; col < w; ++col)
                dst[col] = static_cast<uint8_t>((src[col * 3] + src[col * 3 + 1] + src[col * 3 + 2]) / 3);
        }
    }
    out.x = ax;
    out.y = ay;
    out.w = static_cast<uint16_t>(w);
    out.h = static_cast<uint16_t>(h);
    dirtyTop_ = std::min<uint32_t>(dirtyTop_, ay);
    dirtyBottom_ = std::max<uint32_t>(dirtyBottom_, static_cast<uint32_t>(ay + h));
    return RasterResult::Ok;
}

const TextSystem::CachedGlyph* TextSystem::glyph(Font font, float px, uint16_t index) {
    FaceData& f = faces_[size_t(font)];
    if (!f.face) return nullptr;
    const uint64_t key = glyphKey(font, px, index);
    size_t slot = hashKey(key) & (kTableCapacity - 1);
    while (table_[slot].key != 0) {
        if (table_[slot].key == key) return &table_[slot];
        slot = (slot + 1) & (kTableCapacity - 1);
    }
    CachedGlyph g;
    const float quantized = static_cast<float>((key >> 16) & 0x3FFF) / 4.0f;
    const RasterResult result = glyphCount_ >= kTableMaxLoad ? RasterResult::Full : rasterize(f, quantized, index, g);
    if (result == RasterResult::Full) {
        // Atlas or table full: start over. Callers notice via generation() and rebuild geometry.
        if (log_) {
            log::Context c;
            c.text("glyph atlas reset (").number(glyphCount_).text(" glyphs)");
            log_->debug(MOTCHI_RT_STAGE_FRAME, c.view());
        }
        resetAtlas();
        return nullptr;
    }
    if (result == RasterResult::Failed) g = CachedGlyph{};  // remember as empty so it is not retried
    g.key = key;
    table_[slot] = g;
    ++glyphCount_;
    return &table_[slot];
}

float TextSystem::draw(DrawList& dl, Font font, float px, float x, float baseline, std::string_view text,
                       Color color, float maxWidth) {
    if (text.empty() || color.a == 0) return 0;
    ShapedRun run;
    shape(font, px, text, run);
    size_t count = run.count;
    bool ellipsis = false;
    float ellipsisAdvance = 0;
    uint16_t ellipsisIndex = 0;
    if (run.width > maxWidth) {
        FaceData& f = faces_[size_t(font)];
        const GlyphMetric& m = metric(f, kEllipsis);
        ellipsisIndex = m.index;
        ellipsisAdvance = static_cast<float>(m.advance) * px / static_cast<float>(f.metrics.designUnitsPerEm);
        float w = 0;
        count = 0;
        while (count < run.count && w + run.advances[count] + ellipsisAdvance <= maxWidth) w += run.advances[count++];
        ellipsis = true;
    }

    const float inv = 1.0f / static_cast<float>(kAtlasSize);
    const float by = std::round(baseline);
    float pen = x;
    auto emit = [&](uint16_t index, float adv) {
        const CachedGlyph* g = glyph(font, px, index);
        if (g && g->w > 0) {
            const float gx = std::round(pen) + g->left, gy = by + g->top;
            dl.glyph(RectF{gx, gy, float(g->w), float(g->h)}, g->x * inv, g->y * inv, (g->x + g->w) * inv,
                     (g->y + g->h) * inv, color);
        }
        pen += adv;
    };
    for (size_t k = 0; k < count; ++k) emit(run.indices[k], run.advances[k]);
    if (ellipsis) emit(ellipsisIndex, ellipsisAdvance);
    // A reset mid-draw is detected by the caller through generation().
    return pen - x;
}

size_t TextSystem::hitTest(Font font, float px, std::string_view text, float x) {
    ShapedRun run;
    shape(font, px, text, run);
    float pen = 0;
    size_t prevByte = 0;
    for (size_t k = 0; k < run.count; ++k) {
        if (x < pen + run.advances[k] * 0.5f) return prevByte;
        pen += run.advances[k];
        prevByte = run.byteEnd[k];
    }
    return run.count ? run.byteEnd[run.count - 1] : 0;
}

AtlasSource TextSystem::atlas() const {
    return AtlasSource{atlas_.data(), kAtlasSize, dirtyTop_, dirtyBottom_};
}

void TextSystem::markAtlasUploaded() {
    dirtyTop_ = kAtlasSize;
    dirtyBottom_ = 0;
}

}  // namespace motchi::gfx
