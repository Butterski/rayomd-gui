// SPDX-License-Identifier: Apache-2.0
#include "doc/direction.h"

#include "common/text_utils.h"
#include "core/text_way.h"
#include "core/unicode_props.h"

namespace rgui::doc {

using namespace TinyPdf::Internal;

namespace {

constexpr uint32_t kNothing = 0x200B;

} // namespace

bool Direction::Runs(std::string_view text) { return MayRunFromRight(text) && HasLetterFromRight(text); }

void Direction::Read(std::string_view text, uint32_t begin, bool fromRight) {
    begin_ = begin;
    base_ = fromRight ? 1 : 0;
    characters_.clear();
    places_.clear();
    for (size_t at = 0; at < text.size();) {
        uint32_t cp = static_cast<unsigned char>(text[at]);
        size_t length = 1;
        if (cp >= 0x80 && !RayoMd::Text::DecodeUtf8(text, at, cp, length)) {
            cp = 0xFFFD;
            length = 1;
        }
        characters_.push_back(cp);
        places_.push_back(static_cast<uint32_t>(at));
        at += length;
    }
    bidi_.Resolve(characters_.data(), characters_.size(), base_);
    levels_.assign(text.size(), base_);
    forms_.assign(text.size(), 0);
    ligatures_.assign(text.size(), 0);
    const std::vector<uint8_t>& levels = bidi_.Levels();
    // Whether the last letter that is no mark joins the one after it, and where it is.
    bool joins = false;
    size_t before = 0;
    unsigned form = 0;
    for (size_t i = 0; i < characters_.size(); i++) {
        const uint32_t cp = characters_[i], place = places_[i];
        const uint8_t level = levels[i];
        levels_[place] = level;
        if ((level & 1) == 0) {
            joins = false;
            continue;
        }
        const JoiningType type = JoiningTypeOf(cp);
        if (type == JoiningType::Transparent) continue;
        const uint32_t mirrored = BidiMirror(cp);
        if (mirrored != cp) forms_[place] = mirrored;
        const bool behind = joins && (type == JoiningType::Dual || type == JoiningType::Right || type == JoiningType::Causing);
        if (behind) {
            // The one before joins this one: from alone to a beginning, from an end to a middle.
            const uint32_t place0 = places_[before], letter = characters_[before];
            if (const uint32_t other = PresentationForm(letter, form == 1 ? 3 : 2)) forms_[place0] = other;
        }
        const unsigned own = behind ? 1 : 0;
        if (type == JoiningType::Dual || type == JoiningType::Right) {
            if (const uint32_t shown = PresentationForm(cp, own)) forms_[place] = shown;
        }
        if (behind && before + 1 == i) {
            const uint32_t place0 = places_[before];
            if (const uint32_t ligature = PresentationLigature(forms_[place0], forms_[place])) {
                ligatures_[place0] = ligature;
                ligatures_[place] = ligature;
            }
        }
        joins = type == JoiningType::Dual || type == JoiningType::Left || type == JoiningType::Causing;
        before = i;
        form = own;
    }
}

uint32_t Direction::Shown(uint32_t cp, uint32_t at, const Typeface& face) const {
    const uint32_t form = forms_[at - begin_];
    if (form == 0) return cp;
    const Glyph& nominal = face.Find(cp);
    const auto has = [&](uint32_t shown) {
        const Glyph& glyph = face.Find(shown);
        return glyph.id != 0 && glyph.face == nominal.face;
    };
    if (const uint32_t ligature = ligatures_[at - begin_]; ligature != 0 && has(ligature)) {
        // The first of the two shows it.
        return JoiningTypeOf(cp) == JoiningType::Dual ? ligature : kNothing;
    }
    return has(form) ? form : cp;
}

} // namespace rgui::doc
