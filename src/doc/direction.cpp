// SPDX-License-Identifier: Apache-2.0
#include "doc/direction.h"

#include "core/text_way.h"
#include "core/unicode_props.h"

#include <algorithm>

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
        size_t length = 1;
        characters_.push_back(CharacterAt(text, at, length));
        places_.push_back(static_cast<uint32_t>(at));
        at += length;
    }
    bidi_.Resolve(characters_.data(), characters_.size(), base_);
    levels_.assign(text.size(), base_);
    forms_.assign(text.size(), 0);
    ligatures_.assign(text.size(), 0);
    std::vector<uint8_t>& levels = lineLevels_;
    levels.resize(characters_.size());
    bidi_.LineLevels(0, levels.size(), levels.data());
    // Whether the last letter that is no mark joins the one after it, and where it is; its form is looked up once the
    // next letter tells it.
    bool joins = false;
    size_t before = 0;
    bool letter = false, behindIt = false;
    const auto settle = [&](bool joined) {
        if (!letter) return;
        const uint32_t shown = PresentationForm(characters_[before], (joined ? 2u : 0u) + (behindIt ? 1u : 0u));
        if (shown != 0) forms_[places_[before]] = shown;
        letter = false;
    };
    for (size_t i = 0; i < characters_.size(); i++) {
        const uint32_t cp = characters_[i], place = places_[i];
        const uint8_t level = levels[i];
        levels_[place] = level;
        if ((level & 1) == 0) {
            settle(false);
            joins = false;
            continue;
        }
        const JoiningType type = JoiningTypeOf(cp);
        if (type == JoiningType::Transparent) continue;
        const bool behind = joins && (type == JoiningType::Dual || type == JoiningType::Right || type == JoiningType::Causing);
        const bool besideLam = behind && before + 1 == i && characters_[before] == 0x644;
        settle(behind);
        if (type == JoiningType::Dual || type == JoiningType::Right) {
            letter = true;
            behindIt = behind;
        } else if (type == JoiningType::None) {
            const uint32_t mirrored = BidiMirror(cp);
            if (mirrored != cp) forms_[place] = mirrored;
        }
        if (besideLam) {
            const uint32_t place0 = places_[before];
            if (const uint32_t ligature = PresentationLigature(forms_[place0], PresentationForm(cp, 1))) {
                ligatures_[place0] = ligature;
                ligatures_[place] = ligature;
            }
        }
        joins = type == JoiningType::Dual || type == JoiningType::Left || type == JoiningType::Causing;
        before = i;
    }
    settle(false);
}

void Direction::Show(uint32_t begin, uint32_t end, const Typeface& face) {
    const size_t first = begin - begin_, last = end - begin_;
    const size_t from = static_cast<size_t>(std::lower_bound(places_.begin(), places_.end(), first) - places_.begin());
    for (size_t i = from; i < places_.size() && places_[i] < last; i++) {
        const uint32_t place = places_[i], cp = characters_[i];
        if (forms_[place] == 0) continue;
        const Glyph& nominal = face.Find(cp);
        const auto has = [&](uint32_t shown) {
            const Glyph& glyph = face.Find(shown);
            return glyph.id != 0 && glyph.face == nominal.face;
        };
        // Both letters of a ligature have to be of the run: the lam shows it, the alef nothing.
        const bool lam = JoiningTypeOf(cp) == JoiningType::Dual;
        const bool whole = ligatures_[place] != 0 && (lam ? i + 1 < places_.size() && places_[i + 1] < last : i > from);
        if (whole && has(ligatures_[place])) forms_[place] = lam ? ligatures_[place] : kNothing;
        else if (!has(forms_[place])) forms_[place] = 0;
    }
}

} // namespace rgui::doc
