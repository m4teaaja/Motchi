// Provenance: reference A native/src/gfx/text_system.h (SHA-256 3ca13c98643c20624026e25757ab38cb31ad2bc9b4690f39c250f52941753a6c),
// adapted (S02): include paths; optional instance-owned diagnostics on create(); resolved font family
// metadata (explicit fallback record for visual baselines). Public API otherwise unchanged (S01 ports A's
// widgets onto it).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
// DirectWrite-backed text: system fonts, cached glyph metrics, a bounded glyph atlas.
#include <dwrite_2.h>

#include <array>
#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "motchi/core/color.h"
#include "motchi/gfx/draw_list.h"
#include "motchi/gfx/renderer.h"
#include "motchi/platform/com_ptr.h"

namespace motchi::gfx {

enum class Font : uint8_t { Regular, SemiBold, Icons, Mono, Count };

class TextSystem {
public:
    static constexpr uint32_t kAtlasSize = 1024;

    TextSystem() = default;
    TextSystem(const TextSystem&) = delete;
    TextSystem& operator=(const TextSystem&) = delete;

    // `log` is optional and not owned.
    bool create(log::Log* log = nullptr);

    [[nodiscard]] float measure(Font font, float px, std::string_view text);
    [[nodiscard]] float capHeight(Font font, float px) const;
    [[nodiscard]] float ascent(Font font, float px) const;
    [[nodiscard]] float descent(Font font, float px) const;
    // Baseline that visually centres the font's cap height inside [top, top + height).
    [[nodiscard]] float centeredBaseline(Font font, float px, float top, float height) const;

    // Draws `text` starting at pen position `x`; truncates with an ellipsis beyond `maxWidth`.
    // Returns the advance width actually drawn.
    float draw(DrawList& dl, Font font, float px, float x, float baseline, std::string_view text, Color color,
               float maxWidth = 1e9f);
    // Byte offset in `text` whose caret position is closest to `x` (relative to the text start).
    [[nodiscard]] size_t hitTest(Font font, float px, std::string_view text, float x);

    [[nodiscard]] AtlasSource atlas() const;
    void markAtlasUploaded();
    // Incremented whenever the atlas is reset; cached geometry from older generations is stale.
    [[nodiscard]] uint32_t generation() const { return generation_; }
    [[nodiscard]] bool hasIcons() const { return faces_[static_cast<size_t>(Font::Icons)].face != nullptr; }
    [[nodiscard]] size_t cachedGlyphs() const { return glyphCount_; }

    // Font fallback record (visual baseline metadata): the family each face resolved to, or empty when the
    // face is unavailable. Mono falls back to the Regular face when no monospace family exists.
    [[nodiscard]] std::wstring_view family(Font font) const { return family_[static_cast<size_t>(font)]; }
    [[nodiscard]] bool monoFallsBackToRegular() const { return monoFallback_; }

private:
    struct GlyphMetric {
        uint16_t index = 0;
        int32_t advance = 0;  // design units
        bool valid = false;
    };
    struct FaceData {
        ComPtr<IDWriteFontFace1> face;
        DWRITE_FONT_METRICS metrics{};
        bool kerning = false;
        std::array<GlyphMetric, 256> latin{};
        std::unordered_map<uint32_t, GlyphMetric> other;  // bounded, see metric()
    };
    struct CachedGlyph {
        uint64_t key = 0;  // 0 = empty slot
        int16_t left = 0, top = 0;
        uint16_t x = 0, y = 0, w = 0, h = 0;
    };
    struct Shelf {
        uint16_t y = 0, height = 0, cursor = 0;
    };
    struct ShapedRun {
        static constexpr size_t kMax = 256;
        uint16_t indices[kMax];
        float advances[kMax];
        uint32_t byteEnd[kMax];  // byte offset after each glyph's code point
        size_t count = 0;
        float width = 0;
    };

    enum class RasterResult { Ok, Full, Failed };

    const GlyphMetric& metric(FaceData& f, uint32_t cp);
    void shape(Font font, float px, std::string_view text, ShapedRun& run);
    const CachedGlyph* glyph(Font font, float px, uint16_t index);
    RasterResult rasterize(FaceData& f, float px, uint16_t index, CachedGlyph& out);
    bool allocate(uint16_t w, uint16_t h, uint16_t& x, uint16_t& y);
    void resetAtlas();

    ComPtr<IDWriteFactory2> factory_;
    std::array<FaceData, static_cast<size_t>(Font::Count)> faces_;
    std::array<std::wstring_view, static_cast<size_t>(Font::Count)> family_{};
    bool monoFallback_ = false;
    log::Log* log_ = nullptr;

    std::vector<uint8_t> atlas_;
    std::vector<CachedGlyph> table_;  // open addressing, fixed capacity
    size_t glyphCount_ = 0;
    std::vector<Shelf> shelves_;
    uint16_t nextShelfY_ = 0;
    uint32_t dirtyTop_ = 0, dirtyBottom_ = 0;
    uint32_t generation_ = 1;
    std::vector<uint8_t> scratch_;
};

}  // namespace motchi::gfx
