// SPDX-License-Identifier: Apache-2.0
#include "doc/compose.h"

#include "doc/pictures.h"
#include "doc/xml.h"
#include "text/emoji.h"

#include <algorithm>
#include <charconv>

namespace rgui::doc {
namespace {

// A line may be this much longer than its room: rounding of sums, not text.
constexpr float kSlack = 0.02f;
// The width content is measured in for its own.
constexpr float kUnbounded = 1e6f;
// The least width of a cell whose words may be cut anywhere: about a letter's.
constexpr float kLetter = 8;

// Word and LibreOffice lay lines out in twentieths of a point; so do pages here, or a page would hold a line
// less than theirs.
float Twips(float points) { return static_cast<float>(static_cast<int>(points * 20.0f + 0.5f)) / 20.0f; }
float WholeTwips(float points) { return static_cast<float>(static_cast<int>(points * 20.0f + 0.01f)) / 20.0f; }

// Text that breaks between any two characters: CJK ideographs, kana, hangul and full-width forms.
bool Ideographic(uint32_t cp) {
    return (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) ||
           (cp >= 0xFF00 && cp <= 0xFFEF) || (cp >= 0x20000 && cp <= 0x3FFFF);
}

// Marks that do not start a line, and brackets that do not end one.
bool NeverFirst(uint32_t cp) {
    switch (cp) {
    case '!': case ')': case ',': case '.': case ':': case ';': case '?': case ']': case '}': case 0x2019: case 0x201D: case 0x2026:
    case 0x3001: case 0x3002: case 0x3005: case 0x3009: case 0x300B: case 0x300D: case 0x300F: case 0x3011: case 0x3015: case 0x3017:
    case 0x3041: case 0x3043: case 0x3045: case 0x3047: case 0x3049: case 0x3063: case 0x3083: case 0x3085: case 0x3087: case 0x309B:
    case 0x309C: case 0x309D: case 0x309E: case 0x30A1: case 0x30A3: case 0x30A5: case 0x30A7: case 0x30A9: case 0x30C3: case 0x30E3:
    case 0x30E5: case 0x30E7: case 0x30FB: case 0x30FC: case 0x30FD: case 0x30FE: case 0xFF01: case 0xFF09: case 0xFF0C: case 0xFF0E:
    case 0xFF1A: case 0xFF1B: case 0xFF1F: case 0xFF3D: case 0xFF5D: return true;
    default: return false;
    }
}
bool NeverLast(uint32_t cp) {
    switch (cp) {
    case '(': case '[': case '{': case 0x2018: case 0x201C: case 0x3008: case 0x300A: case 0x300C: case 0x300E: case 0x3010: case 0x3014:
    case 0x3016: case 0xFF08: case 0xFF3B: case 0xFF5B: return true;
    default: return false;
    }
}

bool Letter(uint32_t cp) { return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || cp >= 0xC0; }

// A picture's size in points without one given: a raster's pixels at 96 to the inch, an SVG's width and
// height or its viewBox.
void NaturalSize(const Media& media, float& width, float& height) {
    int pixelWidth = 0, pixelHeight = 0;
    if (media.bytes && PictureSize(*media.bytes, pixelWidth, pixelHeight, media.turn)) {
        width = static_cast<float>(pixelWidth) * 0.75f;
        height = static_cast<float>(pixelHeight) * 0.75f;
        return;
    }
    const std::shared_ptr<const std::string>& svg = media.svg ? media.svg : media.bytes;
    if (!svg || TypeOf(*svg) != PictureType::Svg) return;
    XmlReader xml(*svg);
    if (!xml.ToStart()) return;
    const auto length = [](std::string_view value) {
        size_t taken = 0;
        const float number = static_cast<float>(ToDouble(value, &taken));
        const std::string_view unit = value.substr(taken);
        const float points = unit == "pt" ? 1.0f : unit == "in" ? 72.0f : unit == "cm" ? 72.0f / 2.54f : unit == "mm" ? 72.0f / 25.4f
                             : unit == "pc" ? 12.0f : unit == "em" ? 12.0f : unit.empty() || unit == "px" ? 0.75f : 0.0f;
        return number * points;
    };
    width = length(xml.Attribute("width"));
    height = length(xml.Attribute("height"));
    if (width > 0 && height > 0) return;
    float box[4] = {};
    std::string_view rest = xml.Attribute("viewBox");
    for (float& value : box) {
        while (!rest.empty() && (rest[0] == ' ' || rest[0] == ',' || rest[0] == '\n' || rest[0] == '\t')) rest.remove_prefix(1);
        size_t taken = 0;
        value = static_cast<float>(ToDouble(rest, &taken));
        rest.remove_prefix(taken);
    }
    if (box[2] <= 0 || box[3] <= 0) {
        box[2] = 300;
        box[3] = 150;
    }
    if (width > 0) height = width * box[3] / box[2];
    else if (height > 0) width = height * box[2] / box[3];
    else {
        width = box[2] * 0.75f;
        height = box[3] * 0.75f;
    }
}

// Whether a line may end between two characters without a space there.
bool BreaksBetween(uint32_t before, uint32_t after) {
    if (after == ' ') return false;   // the space goes with the word
    if (before == 0x200B || before == 0xAD) return true;
    if (before == '-' || before == 0x2010 || before == 0x2013) return Letter(after) || (after >= '0' && after <= '9');
    if (before == 0x2014) return after != 0x2014 && !NeverFirst(after);
    if (Ideographic(before) || Ideographic(after)) return !NeverFirst(after) && !NeverLast(before);
    return false;
}

} // namespace

// ---- styles -----------------------------------------------------------------------------------------

void ComposeStyles::Take(const Flow& flow) {
    const Styles& styles = *flow.styles;
    for (size_t i = fonts_.size(); i < styles.chars.size(); i++) {
        const CharStyle& style = styles.chars[i];
        const std::string_view family = style.family < styles.families.size() ? std::string_view(styles.families[style.family]) : "serif";
        const Typeface& face = library_.Get(family, style.bold, style.italic, &flow.fonts);
        Font font;
        font.face = &face;
        const auto known = faceIndex_.emplace(&face, static_cast<uint16_t>(faces_.size()));
        if (known.second) faces_.push_back(&face);
        font.index = known.first->second;
        font.size = style.size;
        if (style.script != 0) {
            font.size *= flow.paged ? 0.65f : 0.75f;
            font.rise = style.size * (style.script > 0 ? 0.35f : -0.14f);
        }
        const Face& first = face.First();
        font.ascent = flow.paged ? Twips(first.WordAscent() * font.size) + WholeTwips(first.WordGap() * font.size) : first.Ascent() * font.size;
        font.descent = flow.paged ? Twips(first.WordDescent() * font.size) : first.Descent() * font.size;
        fonts_.push_back(font);
    }
}

// ---- stacking ---------------------------------------------------------------------------------------

void Stacker::Enter(const Box& box, Open open, float before) {
    if (paged_) {
        Start(Gap(Before(before)));
        taken_ = true;
        open.top = y;
        boxes.push_back(open);
        opened_ = boxes.size();
        y += box.borders.top.width + box.padding.top;
        return;
    }
    gap_ = Collapsed(gap_, box.margin.top);
    boxes.push_back(open);
    if (box.borders.top.width > 0 || box.padding.top > 0) {
        Start(gap_);
        y += box.borders.top.width + box.padding.top;
    }
}

void Stacker::Leave(const Box& box) {
    if (paged_) {
        y += box.borders.bottom.width + box.padding.bottom;
    } else if (box.borders.bottom.width > 0 || box.padding.bottom > 0 || !Settled()) {
        // Nothing in it: it lies where its first block would.
        Start(gap_);
        y += box.borders.bottom.width + box.padding.bottom;
        gap_ = box.margin.bottom;
    } else {
        gap_ = Collapsed(gap_, box.margin.bottom);
    }
}

void AddBox(std::vector<Rect>& rects, size_t at, const Box& box, const PlacedBox& placed, float top, float bottom) {
    if (bottom <= top) return;
    Rect made[5];
    size_t count = 0;
    if (box.fill) made[count++] = {placed.x, top, placed.width, bottom - top, box.fill};
    const Borders& b = box.borders;
    if (b.left.width > 0) made[count++] = {placed.x, top, b.left.width, bottom - top, b.left.color};
    if (b.right.width > 0) made[count++] = {placed.x + placed.width - b.right.width, top, b.right.width, bottom - top, b.right.color};
    if (b.top.width > 0) made[count++] = {placed.x, top, placed.width, b.top.width, b.top.color};
    if (b.bottom.width > 0) made[count++] = {placed.x, bottom - b.bottom.width, placed.width, b.bottom.width, b.bottom.color};
    rects.insert(rects.begin() + static_cast<std::ptrdiff_t>(at), made, made + count);
}

// ---- measuring ----------------------------------------------------------------------------------------

// Of the character, or the emoji, at `at` as it is shown.
float Composer::AdvanceAt(const ComposeStyles::Font& font, uint32_t at, size_t& length) const {
    if (const PlacedEmoji* const emoji = out_->EmojiAt(at)) {
        length = emoji->end - at;
        return emoji->advance;
    }
    uint32_t cp = CharacterAt(c_->text, at, length);
    if (mixed_) cp = direction_.Shown(cp, at);
    return font.face->Find(cp).advance;
}

const PlacedEmoji* Composer::TakeEmoji(uint32_t at, uint32_t end) {
    const std::string_view text = c_->Text(0, end);
    const size_t length = text::EmojiLength(text, at);
    if (length == 0) return nullptr;
    const float advance = emoji_->EmojiAdvance(text.substr(at, length));
    if (advance <= 0) return nullptr;
    out_->emoji.push_back({at, at + static_cast<uint32_t>(length), advance});
    return &out_->emoji.back();
}

// The words of a run of text; `end` is where the paragraph's text ends.
void Composer::MeasureText(uint32_t run, const ComposeStyles::Font& font, uint32_t end) {
    const Run& r = c_->runs[run];
    const std::string_view text = c_->text;
    const Typeface& face = *font.face;
    const Glyph* const latin = face.Latin();
    const float space = latin[' '].advance * font.size;
    const bool pictures = emoji_ && text::MayHaveEmoji(text.substr(r.begin, r.end - r.begin));
    const size_t firstSegment = segments_.size();
    uint32_t i = r.begin;
    while (i < r.end) {
        Segment segment;
        segment.begin = i;
        segment.run = run;
        float width = 0;
        uint32_t last = 0;
        while (i < r.end) {
            const unsigned char byte = static_cast<unsigned char>(text[i]);
            if (byte == ' ') break;
            size_t length = 1;
            uint32_t cp = byte;
            if (const PlacedEmoji* const emoji = pictures ? TakeEmoji(i, r.end) : nullptr) {
                cp = kPicture;
                length = emoji->end - i;
                width += emoji->advance;
            } else if (byte < 0x80) {
                width += latin[byte].advance;
            } else {
                cp = CharacterAt(text, i, length);
                width += face.Find(mixed_ ? direction_.Shown(cp, i) : cp).advance;
            }
            i += static_cast<uint32_t>(length);
            last = cp;
            if (byte >= 0x80 || byte == '-') {
                if (i < end) {
                    const uint32_t next = CharacterAt(text, i, length);
                    if (BreaksBetween(cp, next) && !(byte == '-' && i - 1 == segment.begin)) {
                        segment.breakAfter = true;
                        break;
                    }
                }
            } else if (i < r.end && static_cast<unsigned char>(text[i]) >= 0xE0 && BreaksBetween(cp, CharacterAt(text, i, length))) {
                segment.breakAfter = true;
                break;
            }
        }
        segment.end = i;
        segment.width = width * font.size;
        while (i < r.end && text[i] == ' ') {
            i++;
            segment.spaceCount++;
        }
        segment.spaces = static_cast<float>(segment.spaceCount) * space;
        if (segment.spaceCount > 0) segment.breakAfter = true;
        segment.next = i;
        // The next run may begin with a character a line may start with.
        if (i == r.end && i < end && segment.spaceCount == 0 && last != 0 && !segment.breakAfter) {
            size_t length = 1;
            segment.breakAfter = BreaksBetween(last, CharacterAt(text, i, length));
        }
        segments_.push_back(segment);
    }
    if (!flow_->styles->chars[r.style].keep) return;
    for (size_t s = firstSegment; s + 1 < segments_.size(); s++) {
        segments_[s].kept = segments_[s].breakAfter;
        segments_[s].breakAfter = false;
    }
}

void Composer::MeasureObject(uint32_t run, const ComposeStyles::Font& font, float width) {
    const Run& r = c_->runs[run];
    const Object& object = c_->objects[r.object];
    Segment segment;
    segment.begin = r.begin;
    segment.end = segment.next = r.end;
    segment.run = run;
    segment.kind = Segment::Kind::Object;
    const auto text = [&](std::string shown) {
        segment.width = font.face->Width(shown) * font.size;
        segment.ascent = font.ascent;
        segment.descent = font.descent;
        out_->texts.push_back({r.object, std::move(shown)});
    };
    const auto number = [](uint32_t value) {
        char buffer[12];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
        return std::string(buffer, result.ptr);
    };
    switch (object.kind) {
    case ObjectKind::Picture: {
        float w = object.width, h = object.height;
        if (object.percent > 0 && width < kUnbounded) {
            const float share = width * object.percent / 100;
            h = w > 0 ? h * share / w : 0;
            w = share;
        }
        if (w <= 0 || h <= 0) {
            float ownWidth = 0, ownHeight = 0;
            if (object.media < flow_->media.size()) NaturalSize(flow_->media[object.media], ownWidth, ownHeight);
            if (ownWidth <= 0 || ownHeight <= 0) ownWidth = ownHeight = 24;
            if (w <= 0 && h <= 0) {
                w = ownWidth;
                h = ownHeight;
            } else if (w <= 0) {
                w = h * ownWidth / ownHeight;
            } else {
                h = w * ownHeight / ownWidth;
            }
        }
        const float scale = std::min({1.0f, width / w, maxHeight_ / h});
        segment.width = std::max(0.0f, w * scale + object.left + object.right);
        segment.ascent = h * scale - object.drop;
        segment.descent = object.drop;
        segment.breakAfter = true;
        break;
    }
    case ObjectKind::Formula: {
        const CharStyle& style = flow_->styles->chars[r.style];
        const std::string_view tex = c_->Text(object.textBegin, object.textEnd);
        std::shared_ptr<const Formula> formula = formulas_.Get(tex, style.size, object.display, style.bold);
        if (!formula) {
            text(std::string(tex.substr(0, 4096)));
            break;
        }
        segment.width = formula->width;
        segment.ascent = formula->ascent;
        segment.descent = formula->descent;
        if (object.display) segment.kind = Segment::Kind::Display;
        out_->formulas.push_back({r.object, std::move(formula)});
        break;
    }
    case ObjectKind::NoteMark: {
        uint32_t shown = 0;
        if (numbers_->notes) {
            const auto found = numbers_->notes->find(object.id);
            if (found != numbers_->notes->end()) shown = found->second;
        }
        text(number(shown));
        break;
    }
    case ObjectKind::NoteNumber: text(number(numbers_->note)); break;
    case ObjectKind::Page: text(number(static_cast<uint32_t>(std::max(0, numbers_->page)))); break;
    case ObjectKind::Pages: text(number(static_cast<uint32_t>(std::max(0, numbers_->pages)))); break;
    case ObjectKind::Label:
        text(std::string(c_->Text(object.textBegin, object.textEnd)));
        if (object.width > 0) segment.width = std::max(0.0f, object.width + object.left + object.right);
        break;
    }
    segments_.push_back(segment);
}

void Composer::Measure(const Paragraph& p, float width) {
    segments_.clear();
    const bool fromRight = flow_->styles->paragraphs[p.style].fromRight;
    mixed_ = fromRight || (anyFromRight_ && Direction::Runs(c_->Text(p)));
    if (mixed_) direction_.Read(c_->Text(p), p.textBegin, fromRight);
    for (uint32_t run = p.runBegin; run < p.runEnd; run++) {
        const Run& r = c_->runs[run];
        const ComposeStyles::Font& font = styles_.Of(r.style);
        if (r.kind == Run::Kind::Text) {
            if (mixed_) direction_.Show(r.begin, r.end, *font.face);
            MeasureText(run, font, p.textEnd);
        } else if (r.kind == Run::Kind::Object) {
            MeasureObject(run, font, width);
        } else {
            Segment segment;
            segment.begin = r.begin;
            segment.end = segment.next = r.end;
            segment.run = run;
            segment.kind = r.kind == Run::Kind::Tab ? Segment::Kind::Tab : Segment::Kind::Break;
            segment.breakAfter = true;
            segments_.push_back(segment);
        }
    }
}

// ---- lines --------------------------------------------------------------------------------------------

// Puts the line's pieces in the order they are seen in, from `start` on: stretches of one level each, words and the
// spaces between them apart. The spaces at a wrapped line's end go.
void Composer::Order(float start, bool last) {
    ordered_.clear();
    for (const Piece& piece : pieces_) {
        if (piece.kind == Segment::Kind::Break) continue;
        if (piece.kind != Segment::Kind::Text) {
            ordered_.push_back(piece);
            ordered_.back().level = direction_.LevelAt(piece.begin);
            continue;
        }
        const ComposeStyles::Font& font = styles_.Of(c_->runs[piece.run].style);
        for (uint32_t at = piece.begin; at < piece.end;) {
            Piece part = piece;
            part.begin = at;
            part.level = direction_.LevelAt(at);
            part.spaceCount = 0;
            const bool space = c_->text[at] == ' ';
            float width = 0;
            while (at < piece.end && direction_.LevelAt(at) == part.level && (c_->text[at] == ' ') == space) {
                size_t length = 1;
                width += AdvanceAt(font, at, length);
                at += static_cast<uint32_t>(length);
                part.spaceCount += space;
            }
            part.end = at;
            part.width = width * font.size;
            ordered_.push_back(part);
        }
    }
    for (size_t i = ordered_.size(); i-- > 0 && ordered_[i].spaceCount > 0;) {
        if (last) ordered_[i].level = direction_.Base();
        else ordered_.pop_back();
    }
    levels_.clear();
    for (const Piece& piece : ordered_) levels_.push_back(piece.level);
    TinyPdf::Internal::Bidi::Order(levels_.data(), levels_.size(), order_);
    pieces_.clear();
    for (const uint32_t index : order_) {
        pieces_.push_back(ordered_[index]);
        pieces_.back().x = start;
        start += pieces_.back().width;
    }
}

// Whether a piece of the run of `span` goes on with it, in a line with text from the right.
bool Composer::Follows(const Span& span, const Piece& piece) {
    const bool fromRight = (piece.level & 1) != 0;
    return span.fromRight == fromRight && (fromRight ? piece.end == span.begin : piece.begin == span.end);
}

// Ends the line made of pieces_: places it for the paragraph's alignment, measures its height and makes its spans.
void Composer::EndLine(const Paragraph& p, const ParagraphStyle& style, float left, float right, float start, bool last, float& y) {
    Line line;
    line.paragraph = static_cast<uint32_t>(&p - c_->paragraphs.data());
    line.spanBegin = static_cast<uint32_t>(out_->spans.size());
    line.begin = lineStart_;
    line.end = pieces_.empty() ? lineStart_ : pieces_.back().end;
    line.x = left;
    line.width = right - left;
    line.y = y;

    // Its content without the spaces at its end, which hang into the margin.
    float content = start;
    uint32_t inner = 0, spaces = 0;
    for (const Piece& piece : pieces_) {
        if (piece.kind == Segment::Kind::Break) break;
        content = piece.x + piece.width;
        spaces += piece.spaceCount;
    }
    uint32_t trailing = 0;
    for (size_t i = pieces_.size(); i-- > 0;) {
        const Piece& piece = pieces_[i];
        if (piece.kind == Segment::Kind::Break) continue;
        if (piece.kind != Segment::Kind::Text) break;
        const float space = styles_.Of(c_->runs[piece.run].style).face->Latin()[' '].advance * styles_.Of(c_->runs[piece.run].style).size;
        trailing += piece.spaceCount;
        content -= space * static_cast<float>(piece.spaceCount);
        if (piece.end - piece.begin > piece.spaceCount) break;
    }
    inner = spaces - trailing;
    const float free = std::max(0.0f, right - content);
    float shift = 0, stretch = 0;
    const bool display = pieces_.size() == 1 && pieces_[0].kind == Segment::Kind::Display;
    if (display) shift = left + (right - left - (content - start)) / 2 - start;
    else if (style.align == Align::Center) shift = free / 2;
    else if (style.align == Align::Right) shift = free;
    else if (style.align == Align::Justify && !last && inner > 0) stretch = free / static_cast<float>(inner);

    // The line's height: its fonts', then its objects'.
    float ascent = 0, descent = 0, tallest = 0, objectAscent = 0, objectDescent = 0;
    const auto take = [&](const ComposeStyles::Font& font) {
        tallest = std::max(tallest, font.ascent + font.descent);
        if (style.rule == LineRule::Css) {
            const float room = (style.line * font.size - font.ascent - font.descent) / 2;
            ascent = std::max(ascent, font.ascent + room + font.rise);
            descent = std::max(descent, font.descent + room - font.rise);
        } else {
            ascent = std::max(ascent, font.ascent + font.rise);
            descent = std::max(descent, font.descent - font.rise);
        }
    };
    bool any = false;
    uint32_t lastRun = kNone;
    for (const Piece& piece : pieces_) {
        if (piece.kind == Segment::Kind::Object || piece.kind == Segment::Kind::Display) {
            objectAscent = std::max(objectAscent, piece.ascent);
            objectDescent = std::max(objectDescent, piece.descent);
            const ObjectKind kind = c_->objects[c_->runs[piece.run].object].kind;
            if (kind == ObjectKind::Picture || (kind == ObjectKind::Formula && piece.kind == Segment::Kind::Display)) continue;
        }
        if (piece.run != lastRun) take(styles_.Of(c_->runs[piece.run].style));
        lastRun = piece.run;
        any = true;
    }
    if (!any || style.rule == LineRule::Css) take(styles_.Of(style.mark));   // CSS's strut; else an empty line's font
    float height = 0;
    switch (style.rule) {
    case LineRule::Multiple: {
        // What a line has beyond its fonts lies below its text; what it lacks is taken from above.
        const float more = any || pieces_.empty() ? tallest * (style.line - 1) : 0;   // none for pictures
        if (more < 0) ascent -= WholeTwips(-more);
        else line.spare = WholeTwips(more);
        ascent = std::max(ascent, objectAscent);
        descent = std::max(descent, objectDescent);
        height = ascent + descent + line.spare;
        break;
    }
    case LineRule::Css:
        ascent = std::max(ascent, objectAscent);
        descent = std::max(descent, objectDescent);
        height = ascent + descent;
        break;
    case LineRule::Exact:
        height = style.line;
        ascent = height - (ascent + descent > 0 ? descent * height / (ascent + descent) : 0);
        break;
    case LineRule::AtLeast:
        ascent = std::max(ascent, objectAscent);
        descent = std::max(descent, objectDescent);
        height = std::max(style.line, ascent + descent);
        ascent = height - descent;
        break;
    }
    line.height = height;
    line.baseline = ascent;

    if (mixed_) {
        Order(start, last);
        line.mixed = true;
        trailing = 0;
    }

    // Consecutive pieces of one run are one span.
    float moved = shift;
    for (size_t i = 0; i < pieces_.size(); i++) {
        const Piece& piece = pieces_[i];
        const float widened = stretch * static_cast<float>(piece.spaceCount);
        const Piece* const before = i > 0 ? &pieces_[i - 1] : nullptr;
        if (before && piece.kind == Segment::Kind::Text && before->kind == piece.kind && before->run == piece.run && (!mixed_ || Follows(out_->spans.back(), piece))) {
            Span& span = out_->spans.back();
            (span.fromRight ? span.begin : span.end) = span.fromRight ? piece.begin : piece.end;
            span.width += piece.width + widened;
        } else if (piece.kind != Segment::Kind::Break) {
            const Run& r = c_->runs[piece.run];
            const ComposeStyles::Font& font = styles_.Of(r.style);
            Span span;
            span.begin = piece.begin;
            span.end = piece.end;
            span.x = piece.x + moved;
            span.width = piece.width + widened;
            span.space = stretch;
            span.size = font.size;
            span.rise = font.rise;
            span.style = r.style;
            span.face = font.index;
            span.object = r.object;
            span.link = r.link;
            span.fromRight = (piece.level & 1) != 0 && piece.kind == Segment::Kind::Text;
            if (piece.kind == Segment::Kind::Object || piece.kind == Segment::Kind::Display) {
                const Object& object = c_->objects[r.object];
                if (object.kind == ObjectKind::Picture || object.kind == ObjectKind::Formula) {
                    span.size = piece.ascent + piece.descent;
                    span.rise = object.kind == ObjectKind::Picture ? -piece.descent : 0;
                }
                if (object.kind == ObjectKind::NoteMark) out_->marks.push_back({static_cast<uint32_t>(out_->lines.size()), object.id});
            }
            out_->spans.push_back(span);
        }
        moved += widened;
    }
    // What those from the right show, in the text's order.
    for (size_t i = line.spanBegin; mixed_ && i < out_->spans.size(); i++) {
        Span& span = out_->spans[i];
        if (!span.fromRight) continue;
        span.shown = static_cast<uint32_t>(out_->shown.size());
        for (uint32_t at = span.begin; at < span.end;) {
            size_t length = 1;
            const uint32_t cp = CharacterAt(c_->text, at, length);
            AppendUtf8(out_->shown, direction_.Shown(cp, at));
            at += static_cast<uint32_t>(length);
        }
    }
    // Spaces at the end of a wrapped line are not drawn: no underline runs into the margin.
    if (!last && trailing > 0 && out_->spans.size() > line.spanBegin) {
        Span& tail = out_->spans.back();
        if (tail.object == kNone) {
            const uint32_t cut = std::min(trailing, tail.end - tail.begin);
            tail.end -= cut;
            tail.width -= static_cast<float>(cut) * (styles_.Of(tail.style).face->Latin()[' '].advance * tail.size + stretch);
        }
    }
    line.spanEnd = static_cast<uint32_t>(out_->spans.size());
    out_->lines.push_back(line);
    y += height;
    lineStart_ = line.end;
    pieces_.clear();
}

void Composer::ComposeParagraph(uint32_t index, float x, float width, Item& item) {
    const Paragraph& p = c_->paragraphs[index];
    const ParagraphStyle& style = flow_->styles->paragraphs[p.style];
    float left = x + style.left, right = x + width - style.right;
    if (right - left < 1) {
        left = x;
        right = x + std::max(width, 1.0f);
    }
    item.index = index;
    item.breakBefore = style.breakBefore;
    item.keepNext = style.keepNext;
    item.keepLines = style.keepLines;
    item.widowControl = style.widowControl;
    item.contextual = style.contextual;
    item.name = style.name;
    item.before = style.before;
    item.after = style.after;
    item.lineBegin = static_cast<uint32_t>(out_->lines.size());
    item.markBegin = static_cast<uint32_t>(out_->marks.size());

    float start = left + style.first;
    if (p.item) {
        const size_t ordinal = out_->listItems.size();
        out_->listItems.push_back(index);
        start = std::max(start, left);   // the marker stands in the hanging indent
        if (ordinal < numbers_->pushes.size()) start += numbers_->pushes[ordinal];
    }
    // From the right the first line's indent is there.
    const float edge = right;
    if (style.fromRight) {
        right -= start - left;
        start = left;
    }

    Measure(p, right - left);
    const std::vector<TabStop>& tabs = flow_->styles->tabs[style.tabs];
    lineStart_ = p.textBegin;
    pieces_.clear();
    float y = 0;
    size_t at = 0;
    bool first = true;
    do {
        const float begin = first ? start : left;
        first = false;
        float pen = begin;
        // A tab that ends at a right or centre stop: what follows it, up to the next one, moves there.
        size_t tabPiece = kNone;
        TabStop tabStop;
        const auto settleTab = [&] {
            if (tabPiece == kNone) return;
            float after = pen;
            for (size_t i = pieces_.size(); i-- > tabPiece + 1 && pieces_[i].kind == Segment::Kind::Text;) {
                const ComposeStyles::Font& font = styles_.Of(c_->runs[pieces_[i].run].style);
                after -= font.face->Latin()[' '].advance * font.size * static_cast<float>(pieces_[i].spaceCount);
                if (pieces_[i].end - pieces_[i].begin > pieces_[i].spaceCount) break;
            }
            const float tail = after - (pieces_[tabPiece].x + pieces_[tabPiece].width);
            const float room = left - style.left + tabStop.at - (pieces_[tabPiece].x + pieces_[tabPiece].width);
            const float move = std::max(0.0f, tabStop.kind == TabKind::Right ? room - tail : room - tail / 2);
            pieces_[tabPiece].width += move;
            for (size_t i = tabPiece + 1; i < pieces_.size(); i++) pieces_[i].x += move;
            pen += move;
            tabPiece = kNone;
        };
        bool hard = false;
        while (at < segments_.size()) {
            Segment& segment = segments_[at];
            if (segment.kind == Segment::Kind::Display) {
                if (!pieces_.empty()) {
                    hard = true;
                    break;
                }
                pieces_.push_back({segment.begin, segment.next, segment.run, begin, segment.width, 0, segment.kind, segment.ascent, segment.descent});
                pen += segment.width;
                at++;
                hard = true;
                break;
            }
            if (segment.kind == Segment::Kind::Break) {
                pieces_.push_back({segment.begin, segment.next, segment.run, pen, 0, 0, segment.kind, 0, 0});
                at++;
                hard = true;
                break;
            }
            if (segment.kind == Segment::Kind::Tab) {
                settleTab();
                // The next stop: the paragraph's own, its hanging indent, else one every defaultTab points.
                const float origin = left - style.left;
                TabStop stop;
                bool found = false;
                for (const TabStop& own : tabs) {
                    if (origin + own.at <= pen + kSlack) continue;
                    stop = own;
                    found = true;
                    break;
                }
                if (style.first < 0 && pen + kSlack < left && (!found || origin + stop.at > left)) {
                    stop = {left - origin, TabKind::Left};
                    found = true;
                }
                if (!found) {
                    const float every = std::max(1.0f, flow_->styles->defaultTab);
                    const int count = static_cast<int>((pen - origin + kSlack) / every) + 1;
                    stop = {every * static_cast<float>(count), TabKind::Left};
                }
                if (origin + stop.at > right + kSlack && !pieces_.empty() && pen > begin) {
                    if (found && stop.kind != TabKind::Left) stop.at = right - origin;
                    else break;
                }
                const float to = stop.kind == TabKind::Left ? std::max(pen, origin + stop.at) : pen;
                pieces_.push_back({segment.begin, segment.next, segment.run, pen, to - pen, 0, segment.kind, 0, 0});
                if (stop.kind != TabKind::Left) {
                    tabPiece = pieces_.size() - 1;
                    tabStop = stop;
                }
                pen = to;
                at++;
                continue;
            }
            // The segments up to the next place a line may end.
            size_t end = at;
            float needed = 0, whole = 0;
            do {
                needed = whole + segments_[end].width;
                whole += segments_[end].width + segments_[end].spaces;
                end++;
            } while (end < segments_.size() && !segments_[end - 1].breakAfter &&
                     (segments_[end].kind == Segment::Kind::Text || segments_[end].kind == Segment::Kind::Object));
            const bool fits = pen + needed <= right + kSlack || (tabPiece != kNone && pen + needed - right < 0.5f);
            if (!fits && !pieces_.empty() && pen > begin) break;
            if (!fits) {
                // Wider than a whole line: lines end in it after all.
                bool any = false;
                for (size_t i = at; i < end; i++) {
                    any = any || segments_[i].kept;
                    segments_[i].breakAfter = segments_[i].breakAfter || segments_[i].kept;
                    segments_[i].kept = false;
                }
                if (any) continue;
            }
            if (fits) {
                for (; at < end; at++) {
                    const Segment& s = segments_[at];
                    pieces_.push_back({s.begin, s.next, s.run, pen, s.width + s.spaces, s.spaceCount, s.kind, s.ascent, s.descent});
                    pen += s.width + s.spaces;
                }
                continue;
            }
            // A word wider than the line: as much of it as fits, a character at least.
            for (; at < end; at++) {
                Segment& s = segments_[at];
                if (s.kind == Segment::Kind::Object || pen + s.width <= right + kSlack) {
                    if (pen + s.width > right + kSlack && pen > begin) break;
                    pieces_.push_back({s.begin, s.next, s.run, pen, s.width + s.spaces, s.spaceCount, s.kind, s.ascent, s.descent});
                    pen += s.width + s.spaces;
                    continue;
                }
                const ComposeStyles::Font& font = styles_.Of(c_->runs[s.run].style);
                uint32_t cut = s.begin;
                float taken = 0;
                while (cut < s.end) {
                    size_t length = 1;
                    const float advance = AdvanceAt(font, cut, length) * font.size;
                    if (pen + taken + advance > right + kSlack && (pen > begin || cut > s.begin)) break;
                    taken += advance;
                    cut += static_cast<uint32_t>(length);
                }
                if (cut > s.begin) {
                    pieces_.push_back({s.begin, cut, s.run, pen, taken, 0, s.kind, 0, 0});
                    pen += taken;
                    s.begin = cut;
                    s.width -= taken;
                }
                if (s.begin < s.end) break;
                // All its characters are in, its spaces are left.
                s.width = 0;
            }
            break;
        }
        settleTab();
        EndLine(p, style, left, right, begin, hard || at >= segments_.size(), y);
        right = edge;
        // A break at the very end begins a line of its own.
        if (at >= segments_.size() && !segments_.empty() && segments_.back().kind == Segment::Kind::Break && flow_->paged) {
            segments_.clear();
            at = 0;
            EndLine(p, style, left, right, left, true, y);
            break;
        }
    } while (at < segments_.size());
    item.lineEnd = static_cast<uint32_t>(out_->lines.size());
    item.markEnd = static_cast<uint32_t>(out_->marks.size());
    item.height = y;
}

// ---- blocks -------------------------------------------------------------------------------------------

void Composer::ComposeBlocks(uint32_t begin, uint32_t end, float x, float width, std::vector<Item>& items) {
    for (uint32_t i = begin; i < end; i = c_->nodes[i].end) {
        const Node& node = c_->nodes[i];
        Item item;
        switch (node.kind) {
        case Node::Kind::Paragraph:
            ComposeParagraph(node.index, x, width, item);
            items.push_back(item);
            break;
        case Node::Kind::Box: {
            const Box& box = c_->boxes[node.index];
            PlacedBox placed;
            placed.box = node.index;
            placed.x = x + box.margin.left;
            placed.width = std::max(1.0f, width - box.margin.left - box.margin.right);
            const float edge = box.borders.left.width + box.padding.left;
            const float inner = std::max(1.0f, placed.width - edge - box.borders.right.width - box.padding.right);
            out_->boxes.push_back(placed);
            const uint32_t slot = static_cast<uint32_t>(out_->boxes.size() - 1);
            item.kind = Item::Kind::BoxOpen;
            item.index = slot;
            item.lineBegin = item.lineEnd = static_cast<uint32_t>(out_->lines.size());
            item.keepNext = box.keepNext;
            items.push_back(item);
            ComposeBlocks(i + 1, node.end, placed.x + edge, inner, items);
            item.kind = Item::Kind::BoxClose;
            item.lineBegin = item.lineEnd = static_cast<uint32_t>(out_->lines.size());
            items.push_back(item);
            break;
        }
        case Node::Kind::Table: ComposeRows(i, x, width, items); break;
        case Node::Kind::PageBreak:
            item.kind = Item::Kind::Break;
            item.lineBegin = item.lineEnd = static_cast<uint32_t>(out_->lines.size());
            items.push_back(item);
            break;
        case Node::Kind::Row:
        case Node::Kind::Cell: break;   // only inside their table
        }
    }
}

// A cell's blocks from the top of its text down; the height they take. Its lines and rects are out_'s from
// `lineBegin` and `rectBegin` on.
float Composer::ComposeCell(uint32_t node, float x, float width, uint32_t& lineBegin, uint32_t& rectBegin) {
    lineBegin = static_cast<uint32_t>(out_->lines.size());
    rectBegin = static_cast<uint32_t>(out_->rects.size());
    std::vector<Item> items;
    ComposeBlocks(node + 1, c_->nodes[node].end, x, width, items);
    Stacker stacker(*flow_);
    // The rects of nested tables are in place already but for their row's top; boxes' go under them.
    std::vector<Rect> boxes;
    const Item* previous = nullptr;
    for (size_t i = 0; i < items.size(); i++) {
        const Item& item = items[i];
        if (item.kind == Item::Kind::BoxOpen) {
            const float before = i + 1 < items.size() && items[i + 1].kind == Item::Kind::Paragraph ? items[i + 1].before : 0;
            stacker.Enter(c_->boxes[out_->boxes[item.index].box], {0, item.index, 0, boxes.size()}, before);
        } else if (item.kind == Item::Kind::BoxClose) {
            const PlacedBox& placed = out_->boxes[item.index];
            stacker.Leave(c_->boxes[placed.box]);
            const Stacker::Open& open = stacker.boxes.back();
            AddBox(boxes, open.rects, c_->boxes[placed.box], placed, open.top, stacker.y);
            stacker.Pop();
        } else if (item.kind != Item::Kind::Break) {
            const bool alike = previous && previous->name == item.name && previous->kind == Item::Kind::Paragraph && item.kind == Item::Kind::Paragraph;
            if (alike && previous->contextual) stacker.Owe(0);
            stacker.Start(stacker.Gap(stacker.Before(alike && item.contextual ? 0 : item.before)));
            for (uint32_t line = item.lineBegin; line < item.lineEnd; line++) out_->lines[line].y += stacker.y;
            for (uint32_t rect = item.rectBegin; rect < item.closeEnd; rect++) out_->rects[rect].y += stacker.y;
            stacker.End(item.height, item.after);
            previous = &item;
        }
    }
    const float height = stacker.y + (flow_->paged ? stacker.Gap(0) : std::max(0.0f, stacker.Gap(0)));
    out_->rects.insert(out_->rects.begin() + rectBegin, boxes.begin(), boxes.end());
    return height;
}

// The narrowest a stretch of blocks can be without cutting words, and its width on one line.
void Composer::ContentWidths(uint32_t begin, uint32_t end, float& least, float& most) {
    for (uint32_t i = begin; i < end; i = c_->nodes[i].end) {
        const Node& node = c_->nodes[i];
        if (node.kind == Node::Kind::Paragraph) {
            const Paragraph& p = c_->paragraphs[node.index];
            const ParagraphStyle& style = flow_->styles->paragraphs[p.style];
            const float sides = style.left + style.right + std::max(0.0f, style.first);
            const size_t formulas = out_->formulas.size(), texts = out_->texts.size(), emoji = out_->emoji.size();
            Measure(p, kUnbounded);
            out_->formulas.resize(formulas);
            out_->texts.resize(texts);
            out_->emoji.resize(emoji);
            float line = 0, word = 0, spaces = 0;
            for (const Segment& segment : segments_) {
                if (segment.kind == Segment::Kind::Break) {
                    line = word = spaces = 0;
                    continue;
                }
                line += spaces + segment.width;
                word += segment.width;
                spaces = segment.spaces;
                most = std::max(most, line + sides);
                least = std::max(least, word + sides);
                if (segment.breakAfter) word = 0;
            }
        } else if (node.kind == Node::Kind::Box) {
            const Box& box = c_->boxes[node.index];
            const float sides = box.margin.left + box.margin.right + box.padding.left + box.padding.right + box.borders.left.width + box.borders.right.width;
            float innerLeast = 0, innerMost = 0;
            ContentWidths(i + 1, node.end, innerLeast, innerMost);
            least = std::max(least, innerLeast + sides);
            most = std::max(most, innerMost + sides);
        } else if (node.kind == Node::Kind::Table) {
            std::vector<float> columns;
            ColumnWidths(i, kUnbounded, columns);
            float sum = 0;
            for (const float column : columns) sum += column;
            least = std::max(least, std::min(sum, 72.0f));
            most = std::max(most, sum);
        }
    }
}

// Widths from the content, as CSS's automatic tables: what fits on one line where there is room for all,
// else shared out between the least and the most each column can use.
void Composer::ColumnWidths(uint32_t node, float width, std::vector<float>& columns) {
    const Table& table = c_->tables[c_->nodes[node].index];
    const size_t count = std::max<size_t>(1, table.columns.size());
    std::vector<float> least(count, 0), most(count, 0);
    struct Spanned {
        uint32_t column, span;
        float least, most;
    };
    std::vector<Spanned> spanned;
    for (uint32_t row = node + 1; row < c_->nodes[node].end; row = c_->nodes[row].end) {
        for (uint32_t i = row + 1; i < c_->nodes[row].end; i = c_->nodes[i].end) {
            const Cell& cell = c_->cells[c_->nodes[i].index];
            if (cell.merged || cell.column >= count) continue;
            float cellLeast = 0, cellMost = 0;
            ContentWidths(i + 1, c_->nodes[i].end, cellLeast, cellMost);
            if (cell.cuts) cellLeast = std::min(cellLeast, kLetter);
            if (cell.most > 0) cellMost = std::min(cellMost, cell.most);
            cellLeast = std::max(cellLeast, cell.least);
            cellMost = std::max(cellMost, cellLeast);
            const float sides = cell.padding.left + cell.padding.right + 0.1f;
            if (cell.span > 1) {
                spanned.push_back({cell.column, cell.span, cellLeast + sides, cellMost + sides});
                continue;
            }
            least[cell.column] = std::max(least[cell.column], cellLeast + sides);
            most[cell.column] = std::max(most[cell.column], cellMost + sides);
        }
    }
    for (const Spanned& cell : spanned) {
        const size_t end = std::min<size_t>(count, cell.column + cell.span);
        float sumLeast = 0, sumMost = 0;
        for (size_t k = cell.column; k < end; k++) {
            sumLeast += least[k];
            sumMost += most[k];
        }
        const float share = 1.0f / static_cast<float>(end - cell.column);
        for (size_t k = cell.column; k < end; k++) {
            if (cell.least > sumLeast) least[k] += (cell.least - sumLeast) * share;
            if (cell.most > sumMost) most[k] += (cell.most - sumMost) * share;
            most[k] = std::max(most[k], least[k]);
        }
    }
    float sumLeast = 0, sumMost = 0;
    for (size_t k = 0; k < count; k++) {
        sumLeast += least[k];
        sumMost += most[k];
    }
    columns.assign(count, 0);
    for (size_t k = 0; k < count; k++) {
        if (sumMost <= width) columns[k] = most[k];
        else if (sumLeast >= width) columns[k] = least[k] * width / sumLeast;
        else columns[k] = least[k] + (width - sumLeast) * (most[k] - least[k]) / std::max(0.001f, sumMost - sumLeast);
    }
}

void Composer::ComposeRows(uint32_t node, float x, float width, std::vector<Item>& items) {
    const Table& table = c_->tables[c_->nodes[node].index];
    std::vector<float> columns = table.columns;
    if (table.automatic) ColumnWidths(node, std::max(1.0f, width - table.indent), columns);
    std::vector<float> edges(columns.size() + 1);
    float sum = 0;
    for (size_t k = 0; k < columns.size(); k++) {
        edges[k] = sum;
        sum += columns[k];
    }
    edges[columns.size()] = sum;
    float left = table.fromRight ? x + std::max(0.0f, width - table.indent - sum) : x + table.indent;
    if (table.align == Align::Center) left = x + std::max(0.0f, (width - sum) / 2);
    else if (table.align == Align::Right && !table.fromRight) left = x + std::max(0.0f, width - sum);

    // Where a cell is.
    struct Place {
        float x, width;
    };
    const auto placeOf = [&](const Cell& cell) {
        const size_t from = std::min<size_t>(cell.column, columns.size()), to = std::min<size_t>(cell.column + cell.span, columns.size());
        return Place{left + (table.fromRight ? sum - edges[to] : edges[from]), edges[to] - edges[from]};
    };

    struct Laid {
        uint32_t cell;
        uint32_t lineBegin, lineEnd, rectBegin, rectEnd;
        uint32_t fill;          // its fill's rect, kNone for none
        float height;
        size_t item;
    };
    std::vector<Laid> cells;
    std::vector<Laid> open;     // cells that go on over the rows to come
    const size_t firstItem = items.size();
    for (uint32_t row = node + 1; row < c_->nodes[node].end; row = c_->nodes[row].end) {
        const Row& shape = c_->rows[c_->nodes[row].index];
        Item item;
        item.kind = Item::Kind::Row;
        item.index = c_->nodes[row].index;
        item.table = c_->nodes[node].index;
        item.header = shape.header;
        item.whole = shape.whole;
        item.lineBegin = static_cast<uint32_t>(out_->lines.size());
        item.rectBegin = static_cast<uint32_t>(out_->rects.size());
        item.markBegin = static_cast<uint32_t>(out_->marks.size());
        // Its cells' fills first, under everything, their heights once they are known.
        cells.clear();
        for (uint32_t i = row + 1; i < c_->nodes[row].end; i = c_->nodes[i].end) {
            const Cell& cell = c_->cells[c_->nodes[i].index];
            Laid laid{};
            laid.cell = i;
            laid.fill = kNone;
            if (cell.fill) {
                const Place place = placeOf(cell);
                laid.fill = static_cast<uint32_t>(out_->rects.size());
                out_->rects.push_back({place.x, 0, place.width, 0, cell.fill});
            }
            cells.push_back(laid);
        }
        float height = shape.height, topEdge = 0;
        for (const Laid& laid : cells) topEdge = std::max(topEdge, c_->cells[c_->nodes[laid.cell].index].borders.top.width);
        for (Laid& laid : cells) {
            const Cell& cell = c_->cells[c_->nodes[laid.cell].index];
            const Place place = placeOf(cell);
            const float inner = std::max(1.0f, place.width - cell.padding.left - cell.padding.right);
            laid.height = ComposeCell(laid.cell, place.x + cell.padding.left, inner, laid.lineBegin, laid.rectBegin);
            laid.lineEnd = static_cast<uint32_t>(out_->lines.size());
            laid.rectEnd = static_cast<uint32_t>(out_->rects.size());
            const float down = topEdge + cell.padding.top;
            item.padTop = std::max(item.padTop, down);
            item.padBottom = std::max(item.padBottom, cell.padding.bottom);
            for (uint32_t line = laid.lineBegin; line < laid.lineEnd; line++) out_->lines[line].y += down;
            for (uint32_t rect = laid.rectBegin; rect < laid.rectEnd; rect++) out_->rects[rect].y += down;
            laid.height += down + cell.padding.bottom;
            laid.item = items.size();
            if (cell.rows <= 1) height = std::max(height, laid.height);
        }
        // Cells that end with this row need room for what the rows before did not give them.
        for (size_t k = 0; k < open.size();) {
            const Cell& cell = c_->cells[c_->nodes[open[k].cell].index];
            if (open[k].item + cell.rows - 1 > items.size()) {
                k++;
                continue;
            }
            float before = 0;
            for (size_t above = open[k].item; above < items.size(); above++) before += items[above].height;
            height = std::max(height, open[k].height - before);
            const float free = before + height - open[k].height;
            if (cell.valign != 0 && free > 0) {
                const float down = cell.valign == 1 ? free / 2 : free;
                for (uint32_t line = open[k].lineBegin; line < open[k].lineEnd; line++) out_->lines[line].y += down;
                for (uint32_t rect = open[k].rectBegin; rect < open[k].rectEnd; rect++) out_->rects[rect].y += down;
            }
            // Its text lies over the rows below its first: they stay with it while it needs them.
            if (before < 400) {
                for (size_t above = open[k].item; above < items.size(); above++) items[above].keepNext = true;
            }
            open.erase(open.begin() + static_cast<std::ptrdiff_t>(k));
        }
        for (const Laid& laid : cells) {
            const Cell& cell = c_->cells[c_->nodes[laid.cell].index];
            if (laid.fill != kNone) out_->rects[laid.fill].h = height;
            if (cell.rows > 1) {
                open.push_back(laid);
                continue;
            }
            const float free = height - laid.height;
            if (cell.valign == 0 || free <= 0) continue;
            const float down = cell.valign == 1 ? free / 2 : free;
            for (uint32_t line = laid.lineBegin; line < laid.lineEnd; line++) out_->lines[line].y += down;
            for (uint32_t rect = laid.rectBegin; rect < laid.rectEnd; rect++) out_->rects[rect].y += down;
        }
        // The edges between cells, their middle on the grid; the one below is the next row's top, or drawn
        // where the table or its page ends.
        for (size_t k = 0; k < cells.size(); k++) {
            const Cell& cell = c_->cells[c_->nodes[cells[k].cell].index];
            const Place place = placeOf(cell);
            const float x0 = place.x, x1 = x0 + place.width;
            // Those of columns from the right were shared out as if they came from the left.
            Borders b = cell.borders;
            if (table.fromRight) std::swap(b.left, b.right);
            const float half = std::max(b.left.width, b.right.width) / 2;
            if (b.top.width > 0) out_->rects.push_back({x0 - half, 0, x1 - x0 + 2 * half, b.top.width, b.top.color});
            if (b.left.width > 0) out_->rects.push_back({x0 - b.left.width / 2, 0, b.left.width, height, b.left.color});
            // The cell at its right draws the edge between them when it has the same: the next in the text, or the one before
            // (of the first there is none: k - 1 is past the end).
            const size_t next = table.fromRight ? k - 1 : k + 1;
            const Borders* const neighbour = next < cells.size() ? &c_->cells[c_->nodes[cells[next].cell].index].borders : nullptr;
            const bool beside = neighbour && (table.fromRight ? neighbour->right : neighbour->left) == b.right;
            if (b.right.width > 0 && !beside) out_->rects.push_back({x1 - b.right.width / 2, 0, b.right.width, height, b.right.color});
        }
        item.rectEnd = static_cast<uint32_t>(out_->rects.size());
        for (const Laid& laid : cells) {
            const Cell& cell = c_->cells[c_->nodes[laid.cell].index];
            const Edge& edge = cell.borders.bottom;
            const Place place = placeOf(cell);
            if (edge.width > 0) out_->rects.push_back({place.x, height - edge.width, place.width, edge.width, edge.color});
        }
        item.closeEnd = static_cast<uint32_t>(out_->rects.size());
        item.lineEnd = static_cast<uint32_t>(out_->lines.size());
        item.markEnd = static_cast<uint32_t>(out_->marks.size());
        item.height = height;
        items.push_back(item);
    }
    if (items.size() > firstItem) {
        items[firstItem].before = table.before;
        items.back().after = table.after;
    }
}

std::shared_ptr<ChunkLayout> Composer::Compose(const Flow& flow, const std::shared_ptr<const Chunk>& chunk, float width, float maxHeight,
                                               const ChunkNumbers& numbers) {
    std::shared_ptr<ChunkLayout> out = std::make_shared<ChunkLayout>();
    flow_ = &flow;
    c_ = chunk.get();
    numbers_ = &numbers;
    out_ = out.get();
    maxHeight_ = std::max(12.0f, maxHeight);
    anyFromRight_ = Direction::Runs(chunk->text);
    out->chunk = chunk;
    out->width = width;
    out->spans.reserve(chunk->runs.size() + chunk->text.size() / 64);
    out->lines.reserve(chunk->paragraphs.size() + chunk->text.size() / 64);
    out->items.reserve(chunk->nodes.size());
    ComposeBlocks(0, static_cast<uint32_t>(chunk->nodes.size()), 0, width, out->items);
    const auto byObject = [](const auto& a, const auto& b) { return a.object < b.object; };
    std::sort(out->formulas.begin(), out->formulas.end(), byObject);
    std::sort(out->texts.begin(), out->texts.end(), byObject);
    return out;
}

} // namespace rgui::doc
