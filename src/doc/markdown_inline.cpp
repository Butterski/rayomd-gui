// SPDX-License-Identifier: Apache-2.0
#include "doc/markdown_inline.h"

#include "core/dialect.h"
#include "core/html.h"
#include "core/inline_markdown.h"
#include "core/markdown_parser.h"
#include "doc/references.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace rgui::doc {
namespace markdown {
namespace {

namespace engine = TinyPdf::Internal;

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool IsLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool IsDigit(char c) { return c >= '0' && c <= '9'; }
bool IsWord(char c) { return IsLetter(c) || IsDigit(c); }
bool Blank(char c) { return c == '\0' || IsSpace(c); }   // '\0' for the end of the text

// The characters a backslash makes text of for the engine; a '$' too where formulas are read.
bool TakesBackslash(char c) { return c != '\0' && std::strchr("\\`*{}[]()#+-.!_$", c) != nullptr; }

// Bytes that can be syntax somewhere, or are no text.
constexpr std::array<bool, 256> MakeSyntax() {
    std::array<bool, 256> table{};
    for (const char c : {'\\', '`', '*', '_', '[', ']', '(', ')', '!', '<', '&', '~', '$', ':', '@', '=', '%', '^', '|', '#'}) {
        table[static_cast<unsigned char>(c)] = true;
    }
    return table;
}
constexpr std::array<bool, 256> kSyntax = MakeSyntax();

void AppendReference(std::string& out, char c) {
    if (c == '&') {
        out += "&amp;";
    } else if (c == '<') {
        out += "&lt;";
    } else if (c == '>') {
        out += "&gt;";
    } else {
        out += "&#";
        out += std::to_string(static_cast<int>(static_cast<unsigned char>(c)));
        out += ';';
    }
}

// Whether the ':' at text[colon] is that of a bare "http://" or "https://" address; `start` its first byte.
bool IsBareUrl(std::string_view text, size_t colon, char before, size_t& start) {
    if (colon + 3 >= text.size() || text[colon + 1] != '/' || text[colon + 2] != '/' || !IsWord(text[colon + 3])) return false;
    const auto ends = [&](std::string_view scheme) {
        if (colon < scheme.size()) return false;
        for (size_t i = 0; i < scheme.size(); i++) {
            if ((text[colon - scheme.size() + i] | 0x20) != scheme[i]) return false;
        }
        return true;
    };
    const size_t length = ends("https") ? 5 : ends("http") ? 4 : 0;
    if (length == 0) return false;
    start = colon - length;
    const char left = start > 0 ? text[start - 1] : before;
    return Blank(left) || left == '*' || left == '_' || left == '~' || left == '(';
}

// Whether the '@' at text[at] is that of a bare email address.
bool IsBareEmail(std::string_view text, size_t at) {
    if (at == 0) return false;
    const char left = text[at - 1];
    if (!IsWord(left) && left != '.' && left != '+' && left != '-' && left != '_') return false;
    size_t i = at + 1;
    const auto inDomain = [&](size_t k) { return k < text.size() && (IsWord(text[k]) || text[k] == '-' || text[k] == '_'); };
    while (inDomain(i)) i++;
    return i > at + 1 && i < text.size() && text[i] == '.' && inDomain(i + 1);
}

bool LooksLikeEmail(std::string_view text) {
    const size_t at = text.find('@');
    if (at == std::string_view::npos || at == 0 || text.find('@', at + 1) != std::string_view::npos) return false;
    const size_t dot = text.find('.', at + 1);
    if (dot == std::string_view::npos || dot == at + 1 || dot + 1 >= text.size()) return false;
    return std::all_of(text.begin(), text.end(), [](char c) { return IsWord(c) || std::strchr("@.-_+%", c) != nullptr; });
}

} // namespace

void AppendDestination(std::string& out, std::string_view url, bool cell, bool obsidian) {
    // As it is when nothing in it ends or changes it, else in angle brackets.
    int depth = 0;
    bool plain = !url.empty();
    for (const char c : url) {
        if (c == '(') depth++;
        else if (c == ')') depth--;
        else if (IsSpace(c) || c == '<' || c == '>' || c == '\\') plain = false;
        if (depth < 0) break;
    }
    plain = plain && depth == 0;
    if (!plain) out += '<';
    for (size_t i = 0; i < url.size(); i++) {
        const char c = url[i];
        uint32_t cp = 0;
        const bool twice = obsidian && i > 0 && url[i - 1] == c && (c == '=' || c == '%' || c == '[');
        if (c == '<' || c == '>' || c == '\\' || twice || (c == '&' && engine::MatchCharacterReference(url, i, cp) != 0)) {
            AppendReference(out, c);
        } else if (c == '|' && cell) {
            out += "\\|";
        } else {
            out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
        }
    }
    if (!plain) out += '>';
}

void AppendAlternative(std::string& out, std::string_view text, bool cell) {
    for (size_t i = 0; i < text.size(); i++) {
        const char c = text[i];
        const char next = i + 1 < text.size() ? text[i + 1] : ']';
        uint32_t cp = 0;
        const bool word = c == '_' && i > 0 && IsWord(text[i - 1]) && IsWord(next);
        if (static_cast<unsigned char>(c) < 0x20) {
            out += ' ';
        } else if (c == ']' || c == '~' || (c == '<' && !IsSpace(next)) || (c == '\\' && next == '|' && cell) ||
                   (c == '&' && engine::MatchCharacterReference(text, i, cp) != 0)) {
            AppendReference(out, c);   // a ']' would end it, escaped or not
        } else {
            const bool escaped = c == '\\' ? TakesBackslash(next) : c == '|' ? cell : !word && std::strchr("[`*_$", c) != nullptr;
            if (escaped) out += '\\';
            out += c;
        }
    }
}

// ---- the pieces ---------------------------------------------------------------------------------------

void InlineWriter::AddSegment(uint32_t begin, uint8_t style, uint16_t link, bool raw, bool open) {
    const uint32_t end = static_cast<uint32_t>(text_.size());
    if (begin == end) return;
    Segment segment;
    segment.begin = begin;
    segment.end = end;
    segment.style = style;
    segment.link = link;
    segment.raw = raw;
    segment.open = open;
    segments_.push_back(segment);
}

// Text in one style: its white space at the edges apart, as emphasis can neither start before a space nor end
// after one.
void InlineWriter::AddText(std::string_view text, uint8_t style, uint16_t link) {
    uint32_t begin = static_cast<uint32_t>(text_.size());
    if (options_.place == InlinePlace::Line && begin == 0) {
        // Four columns of white space would start code.
        size_t spaces = 0;
        while (spaces < text.size() && IsSpace(text[spaces])) spaces++;
        text_.append(std::min<size_t>(spaces, 3), ' ');
        text.remove_prefix(spaces);
    }
    text_ += text;
    if (style & (kCode | kScript)) {
        AddSegment(begin, style, link, false, false);
        return;
    }
    uint32_t first = begin, last = static_cast<uint32_t>(text_.size());
    while (first < last && IsSpace(text_[first])) first++;
    const uint8_t plain = style & static_cast<uint8_t>(~kEmphasis);
    if (first == last) {
        AddSegment(begin, plain, link, false, true);
        return;
    }
    if ((style & kEmphasis) == 0) {
        AddSegment(begin, style, link, false, false);
        return;
    }
    while (IsSpace(text_[last - 1])) last--;
    const auto part = [&](uint32_t from, uint32_t to, uint8_t given, bool open) {
        if (from == to) return;
        Segment segment;
        segment.begin = from;
        segment.end = to;
        segment.style = given;
        segment.link = link;
        segment.open = open;
        segments_.push_back(segment);
    };
    part(begin, first, plain, true);
    part(first, last, style, false);
    part(last, static_cast<uint32_t>(text_.size()), plain, true);
}

void InlineWriter::Collect(const Piece* pieces, size_t count) {
    text_.clear();
    links_.clear();
    segments_.clear();
    std::string_view lastLink;
    for (size_t i = 0; i < count; i++) {
        const Piece& piece = pieces[i];
        std::string_view link = piece.link;
        while (!link.empty() && IsSpace(link.front())) link.remove_prefix(1);
        while (!link.empty() && IsSpace(link.back())) link.remove_suffix(1);
        uint16_t number = 0;
        if (!link.empty() && link == lastLink) {
            number = static_cast<uint16_t>(links_.size());
        } else if (!link.empty() && links_.size() < 0xFFFF && engine::Html::SafeUrl(link)) {
            links_.push_back(link);
            lastLink = link;
            number = static_cast<uint16_t>(links_.size());
        }
        uint8_t style = piece.style;
        if (style & kScript) style &= static_cast<uint8_t>(~kCode);
        if (piece.raw) {
            const uint32_t begin = static_cast<uint32_t>(text_.size());
            bool escaped = false;
            for (const char c : piece.text) {
                if (c == '|' && !escaped && options_.place == InlinePlace::Cell) text_ += '\\';
                text_ += c;
                escaped = c == '\\' && !escaped;
            }
            // Emphasis ends before a line's end and begins again behind it: the engine does not read all of it over one.
            AddSegment(begin, style & (kUnderline | kMark), number, true, piece.text.find('\n') == std::string_view::npos);
            continue;
        }
        // Up to each control character: a line break is one, a tab is text, others are nothing.
        for (size_t at = 0; at <= piece.text.size();) {
            size_t end = at;
            while (end < piece.text.size() && (static_cast<unsigned char>(piece.text[end]) >= 0x20 || piece.text[end] == '\t')) end++;
            if (end > at) AddText(piece.text.substr(at, end - at), style, number);
            if (end < piece.text.size() && piece.text[end] == '\n') {
                if ((style & kCode) || options_.place == InlinePlace::Heading) {
                    AddText(" ", style, number);
                } else {
                    const uint32_t begin = static_cast<uint32_t>(text_.size());
                    text_ += "<br>";
                    AddSegment(begin, 0, 0, true, true);
                }
            }
            at = end + 1;
        }
    }
}

// The emphasis of white space and raw pieces, neighbours of one style as one segment, and how far each style
// goes on.
void InlineWriter::Settle() {
    for (size_t i = 0; i < segments_.size();) {
        if (!segments_[i].open) {
            i++;
            continue;
        }
        size_t end = i;
        while (end < segments_.size() && segments_[end].open) end++;
        const uint8_t shared = i > 0 && end < segments_.size() ? segments_[i - 1].style & segments_[end].style & kEmphasis : 0;
        for (; i < end; i++) segments_[i].style |= shared;
    }
    size_t kept = 0;
    for (size_t i = 0; i < segments_.size(); i++) {
        if (kept > 0 && !segments_[i].raw) {
            Segment& last = segments_[kept - 1];
            if (!last.raw && last.style == segments_[i].style && last.link == segments_[i].link) {
                last.end = segments_[i].end;
                continue;
            }
        }
        segments_[kept++] = segments_[i];
    }
    segments_.resize(kept);
    for (size_t i = 0; i < kept; i++) {
        const uint16_t link = segments_[i].link;
        const bool alone = link != 0 && (i == 0 || segments_[i - 1].link != link) && (i + 1 == kept || segments_[i + 1].link != link);
        segments_[i].address = alone && IsAddress(segments_[i]);
    }
    constexpr uint8_t kBits[kSpanning] = {0, kBold, kItalic, kStrike, kUnderline, kMark};
    for (size_t i = kept; i-- > 0;) {
        Segment& segment = segments_[i];
        const Segment* const next = i + 1 < kept ? &segments_[i + 1] : nullptr;
        for (size_t s = 0; s < kSpanning; s++) {
            const bool has = s == Link ? segment.link != 0 && !segment.address : (segment.style & kBits[s]) != 0;
            const bool on = has && next && (s == Link ? next->link == segment.link : (next->style & kBits[s]) != 0);
            segment.until[s] = static_cast<uint32_t>(on ? next->until[s] : has ? i + 1 : i);
        }
    }
}

// Whether a link can be "<address>": its text is its address.
bool InlineWriter::IsAddress(const Segment& segment) const {
    if (segment.raw || (segment.style & (kCode | kScript))) return false;
    const std::string_view text = std::string_view(text_).substr(segment.begin, segment.end - segment.begin);
    const std::string_view link = links_[segment.link - 1];
    const bool web = text == link && text.size() > 8 && (text.substr(0, 7) == "http://" || text.substr(0, 8) == "https://");
    const bool mail = link.substr(0, 7) == "mailto:" && link.substr(7) == text && LooksLikeEmail(text);
    return (web || mail) && std::none_of(text.begin(), text.end(), [&](char c) {
        return IsSpace(c) || c == '<' || c == '>' || (options_.obsidian && (c == '=' || c == '%' || c == '['));
    });
}

// ---- the tokens ---------------------------------------------------------------------------------------

// made_ from `begin` on as a token.
void InlineWriter::AddMade(uint32_t begin, Token::Kind kind) {
    Token token;
    token.kind = kind;
    token.begin = begin;
    token.end = static_cast<uint32_t>(made_.size());
    token.label = std::any_of(open_.begin(), open_.end(), [](const Open& open) { return open.style == Link; });
    tokens_.push_back(token);
}

void InlineWriter::AddMark(std::string_view text, Token::Kind kind) {
    const uint32_t begin = static_cast<uint32_t>(made_.size());
    made_ += text;
    AddMade(begin, kind);
}

void InlineWriter::AddTextToken(const Segment& segment, bool script) {
    Token token;
    token.begin = segment.begin;
    token.end = segment.end;
    token.script = script;
    // A link's text is parsed on its own: only what was opened in it counts there.
    for (size_t i = open_.size(); i-- > 0 && !token.label;) {
        switch (open_[i].style) {
        case Link: token.label = true; break;
        case Bold: token.active |= kBold; break;
        case Italic: token.active |= kItalic; break;
        case Strike: token.active |= kStrike; break;
        default: break;
        }
    }
    tokens_.push_back(token);
}

// Closes the styles from open_[depth] on, the last first.
void InlineWriter::Close(size_t depth) {
    while (open_.size() > depth) {
        const Open last = open_.back();
        open_.pop_back();
        if (last.style != Link) {
            AddMark(last.close);
            continue;
        }
        const uint32_t begin = static_cast<uint32_t>(made_.size());
        made_ += "](";
        AppendDestination(made_, links_[last.link - 1], options_.place == InlinePlace::Cell, options_.obsidian);
        made_ += ')';
        AddMade(begin, Token::Kind::LinkClose);
    }
}

// '_' where it is no part of a word, else '*' where it meets no '*' of strong emphasis, else HTML.
const char* InlineWriter::ItalicMark(size_t index, uint32_t end) const {
    if (strict_) return "<i>";
    const auto plain = [&](size_t s) {
        return !segments_[s].raw && !segments_[s].address && (segments_[s].style & (kCode | kScript)) == 0;
    };
    const bool leftWord = !tokens_.empty() && tokens_.back().kind == Token::Kind::Text && IsWord(text_[tokens_.back().end - 1]) &&
                          plain(index) && IsWord(text_[segments_[index].begin]);
    const bool rightWord = end < segments_.size() && plain(end - 1) && plain(end) && IsWord(text_[segments_[end - 1].end - 1]) &&
                           IsWord(text_[segments_[end].begin]);
    if (!leftWord && !rightWord) return "_";
    const auto bold = [&](size_t s) { return s < segments_.size() && (segments_[s].style & kBold) != 0; };
    const bool meetsBold = (index > 0 ? bold(index - 1) : false) != bold(index) || bold(end - 1) != bold(end);
    return meetsBold ? "<i>" : "*";
}

void InlineWriter::OpenStyles(size_t index) {
    const Segment& segment = segments_[index];
    Spanning wanted[kSpanning];
    size_t count = 0;
    for (uint8_t s = 0; s < kSpanning; s++) {
        if (segment.until[s] == index) continue;
        const bool isOpen = std::any_of(open_.begin(), open_.end(), [s](const Open& open) { return open.style == s; });
        if (!isOpen) wanted[count++] = static_cast<Spanning>(s);
    }
    // What goes on longest outside; a link inside what ends with it.
    const auto outside = [&](Spanning a, Spanning b) {
        return segment.until[a] != segment.until[b] ? segment.until[a] > segment.until[b] : b == Link;
    };
    for (size_t i = 1; i < count; i++) {
        for (size_t k = i; k > 0 && outside(wanted[k], wanted[k - 1]); k--) std::swap(wanted[k], wanted[k - 1]);
    }
    for (size_t i = 0; i < count; i++) {
        const Spanning s = wanted[i];
        const char* mark = "";
        const char* close = "";
        switch (s) {
        case Link:
            AddMark("[", Token::Kind::LinkOpen);
            break;
        case Bold:
            mark = strict_ ? "<b>" : "**";
            close = strict_ ? "</b>" : "**";
            break;
        case Italic: {
            uint32_t end = segment.until[Italic];
            for (const Open& open : open_) end = std::min(end, segment.until[open.style]);
            mark = ItalicMark(index, end);
            close = mark[0] == '<' ? "</i>" : mark;
            break;
        }
        case Strike:
            mark = strict_ ? "<del>" : "~~";
            close = strict_ ? "</del>" : "~~";
            break;
        case Underline:
            mark = "<u>";
            close = "</u>";
            break;
        case Mark:
            mark = "<mark>";
            close = "</mark>";
            break;
        }
        if (s != Link) AddMark(mark);
        open_.push_back({s, segment.link, close});
    }
}

// Code between runs of '`' that it does not hold; as <code> where those would lose its emphasis or not be read.
void InlineWriter::AddCode(const Segment& segment) {
    const std::string_view code = std::string_view(text_).substr(segment.begin, segment.end - segment.begin);
    bool html = strict_;
    bool label = false;
    for (size_t i = open_.size(); i-- > 0 && !label;) {
        label = open_[i].style == Link;
        html = html || open_[i].style == Bold || open_[i].style == Italic || open_[i].style == Strike;
    }
    html = html || (label && code.find(']') != std::string_view::npos);
    html = html || (options_.place == InlinePlace::Cell && code.find("\\|") != std::string_view::npos);
    // Two code spans side by side would be one.
    html = html || (!tokens_.empty() && tokens_.back().kind == Token::Kind::Code);
    uint64_t runs = 0;
    for (size_t i = 0; i < code.size();) {
        if (code[i] != '`') {
            i++;
            continue;
        }
        size_t end = i;
        while (end < code.size() && code[end] == '`') end++;
        runs |= uint64_t(1) << std::min<size_t>(end - i, 63);
        i = end;
    }
    size_t length = 1;
    while (length < 63 && (runs >> length & 1)) length++;
    // A line that starts with three of them would open a fence.
    html = html || length == 63 || (length >= 3 && options_.place == InlinePlace::Line && tokens_.empty());
    if (html) {
        AddMark("<code>");
        AddTextToken(segment, false);
        AddMark("</code>");
        return;
    }
    const bool blank = code.find_first_not_of(' ') == std::string_view::npos;
    const bool pad = code.front() == '`' || code.back() == '`' || (code.front() == ' ' && code.back() == ' ' && !blank);
    const uint32_t begin = static_cast<uint32_t>(made_.size());
    made_.append(length, '`');
    if (pad) made_ += ' ';
    for (const char c : code) {
        if (c == '|' && options_.place == InlinePlace::Cell) made_ += '\\';
        made_ += c;
    }
    if (pad) made_ += ' ';
    made_.append(length, '`');
    AddMade(begin, Token::Kind::Code);
}

void InlineWriter::Tokenize() {
    made_.clear();
    tokens_.clear();
    open_.clear();
    for (size_t i = 0; i < segments_.size(); i++) {
        const Segment& segment = segments_[i];
        // Closes what ended, with all opened after it; before a link also what would end inside it.
        size_t keep = 0;
        bool linked = false;
        for (; keep < open_.size(); keep++) {
            const Open& open = open_[keep];
            if (segment.until[open.style] == i || (open.style == Link && open.link != segment.link)) break;
            linked = linked || open.style == Link;
        }
        if (segment.until[Link] != i && !linked) {
            size_t outside = 0;
            while (outside < keep && segment.until[open_[outside].style] >= segment.until[Link]) outside++;
            keep = outside;
        }
        Close(keep);
        OpenStyles(i);
        const std::string_view text = std::string_view(text_).substr(segment.begin, segment.end - segment.begin);
        if (segment.raw) {
            AddMark(text, Token::Kind::Raw);
        } else if (segment.address) {
            const uint32_t begin = static_cast<uint32_t>(made_.size());
            made_ += '<';
            for (const char c : text) {
                if (c == '|' && options_.place == InlinePlace::Cell) made_ += '\\';
                made_ += c;
            }
            made_ += '>';
            AddMade(begin, Token::Kind::Address);
        } else if (segment.style & kScript) {
            AddMark(segment.style & kSuper ? "<sup>" : "<sub>");
            AddTextToken(segment, true);
            AddMark(segment.style & kSuper ? "</sup>" : "</sub>");
        } else if (segment.style & kCode) {
            AddCode(segment);
        } else {
            AddTextToken(segment, false);
        }
    }
    Close(0);
}

// ---- escapes ------------------------------------------------------------------------------------------

// Whether a '$' of the text could open a formula with another, or with one of a formula or an address.
void InlineWriter::FindDollars() {
    dollars_ = false;
    if (text_.find('$') == std::string::npos) return;
    bool opener = false;     // the '$' before could open one
    bool foreign = false;
    bool any = false;
    size_t doubles = 0;
    for (const Token& token : tokens_) {
        const std::string_view text = TokenText(token);
        if (token.kind == Token::Kind::Mark || token.kind == Token::Kind::LinkOpen || token.kind == Token::Kind::Code) continue;
        if (token.kind != Token::Kind::Text || token.label) {
            foreign = foreign || text.find('$') != std::string_view::npos;
            continue;
        }
        for (size_t i = text.find('$'); i != std::string_view::npos; i = text.find('$', i + 1)) {
            const bool before = i == 0 ? token.begin > 0 : !IsSpace(text[i - 1]);
            const char after = i + 1 < text.size() ? text[i + 1] : &token == &tokens_.back() ? '\0' : '*';
            if (opener && before && !IsDigit(after)) dollars_ = true;
            doubles += after == '$';
            opener = !Blank(after);
            any = any || opener;
        }
    }
    dollars_ = dollars_ || doubles > 1 || (foreign && any);
}

// Whether a token is Markdown that ends a line, with what the next one begins with.
bool InlineWriter::EndsLine(const Token& token) const {
    const std::string_view text = TokenText(token);
    return token.kind == Token::Kind::Raw && text.find('\n') != std::string_view::npos && text.find_first_not_of(" \t\n>") == std::string_view::npos;
}

// What of a line's start, that of token `index`, would make a block of it: [forcedBegin_, forcedEnd_) is escaped.
void InlineWriter::FindLineStart(size_t index) {
    forcedBegin_ = forcedEnd_ = 0;
    const Token& token = tokens_[index];
    if (token.script || (index == 0 ? options_.place != InlinePlace::Line : !EndsLine(tokens_[index - 1]))) return;
    const std::string_view text = TokenText(token);
    const bool whole = index + 1 == tokens_.size() || EndsLine(tokens_[index + 1]);
    size_t at = 0;
    while (at < text.size() && IsSpace(text[at])) at++;
    if (at == text.size()) return;
    const uint32_t end = std::min(token.end, visibleEnd_);
    const std::string_view s = text.substr(at, whole ? end - token.begin - at : std::string_view::npos);
    const char last = !whole ? '*' : end < token.end ? ' ' : '\0';
    const auto after = [&](size_t i) { return i < s.size() ? s[i] : i == s.size() ? last : '\0'; };
    const auto force = [&](size_t from, size_t count) {
        forcedBegin_ = static_cast<uint32_t>(token.begin + at + from);
        forcedEnd_ = static_cast<uint32_t>(forcedBegin_ + count);
    };
    const auto run = [&](char c) {
        size_t count = 0;
        while (count < s.size() && s[count] == c) count++;
        return count;
    };
    // A rule: three or more of one of these and nothing else but white space.
    const auto rule = [&] {
        size_t marks = 0;
        for (const char c : s) {
            if (c == s[0]) marks++;
            else if (!IsSpace(c)) return false;
        }
        return whole && marks >= 3;
    };
    const auto lower = [&](size_t i) { return static_cast<char>(after(i) | 0x20); };
    switch (s[0]) {
    case '#':
        if (run('#') <= 6 && Blank(after(run('#')))) force(0, 1);
        break;
    case '>': force(0, 1); break;
    case '-':
    case '+':
    case '*':
    case '_':
        // A '-' alone is an item below another, and under text a heading's line.
        if ((s[0] != '_' && IsSpace(after(1))) || (s[0] != '+' && rule()) || (whole && (index > 0 ? run('-') : 1) == s.size() && s[0] == '-')) force(0, 1);
        break;
    case '=':
        if (whole && index > 0 && run('=') == s.size()) force(0, 1);
        break;
    case '`':
    case '~':
        if (run(s[0]) >= 3) force(0, run(s[0]));
        break;
    case '<':
        if (IsLetter(after(1)) || after(1) == '/' || after(1) == '!' || after(1) == '?') force(0, 1);
        break;
    case '$':
        if (after(1) == '$') force(0, 2);
        break;
    case '\\':
        if (whole && (s == "\\pagebreak" || s == "\\newpage")) force(0, 1);
        break;
    case '[': {
        const bool task = after(2) == ']' && IsSpace(after(3)) && (after(1) == ' ' || lower(1) == 'x');
        const bool contents = whole && s.size() == 5 && lower(1) == 't' && lower(2) == 'o' && lower(3) == 'c' && s[4] == ']';
        const size_t close = s.find(']');
        const bool definition = close != std::string_view::npos && after(close + 1) == ':';
        if (task || contents || definition || after(1) == '!' || after(1) == '[') force(0, 1);
        break;
    }
    default:
        if (IsDigit(s[0])) {
            size_t digits = 0;
            while (digits < s.size() && IsDigit(s[digits])) digits++;
            if ((after(digits) == '.' || after(digits) == ')') && IsSpace(after(digits + 1))) force(digits, 1);
        }
        break;
    }
}

void InlineWriter::Escape(uint32_t at, bool reference) {
    const char c = text_[at];
    edits_.push_back({at, c, !reference && (TakesBackslash(c) || c == '|') ? '\\' : '&'});
}

// What markup that is not looked into further means for what stands before it.
void InlineWriter::Absorb(std::string_view markup, Later& later, bool code) const {
    for (size_t i = markup.size(); i-- > 0;) {
        const char c = markup[i];
        if (!kSyntax[static_cast<unsigned char>(c)]) continue;
        if (c == ')') {
            later.paren = true;
        } else if (c == ']') {
            later.linkEnd = later.paren && i + 1 < markup.size() && markup[i + 1] == '(';
        } else if (c == '`') {
            size_t begin = i;
            while (begin > 0 && markup[begin - 1] == '`') begin--;
            later.ticks |= uint64_t(1) << std::min<size_t>(i + 1 - begin, 63);
            i = begin;
        } else if (!code) {
            if (c == '*') later.stars = SIZE_MAX;
            if (c == '_') later.underscores = SIZE_MAX;
            if (c == '~') later.tildes = true;
        }
        if (c == '=') later.equals = true;
    }
}

// Which characters of the text need an escape: from its end back, so that what follows is known.
void InlineWriter::FindEdits() {
    edits_.clear();
    outer_.clear();
    visibleEnd_ = static_cast<uint32_t>(text_.size());
    while (visibleEnd_ > 0 && IsSpace(text_[visibleEnd_ - 1])) visibleEnd_--;
    syntax_ = tokens_.size() > 1 || (!tokens_.empty() && tokens_[0].kind != Token::Kind::Text);
    greater_ = made_.find('>') != std::string::npos || text_.find('>') != std::string::npos;
    FindDollars();
    Later later;
    char next = '\0';   // the first character of what follows
    for (size_t t = tokens_.size(); t-- > 0;) {
        const Token& token = tokens_[t];
        const std::string_view text = TokenText(token);
        switch (token.kind) {
        case Token::Kind::Text: ScanText(t, later, next); continue;
        case Token::Kind::Mark:
            if (text[0] == '*') later.stars = std::max(later.stars, text.size());
            else if (text[0] == '_') later.underscores = std::max<size_t>(later.underscores, 1);
            else if (text[0] == '~') later.tildes = true;
            break;
        case Token::Kind::Raw:
        case Token::Kind::Address: Absorb(text, later, false); break;
        case Token::Kind::Code: Absorb(text, later, true); break;
        case Token::Kind::LinkClose:
            Absorb(text, later, false);
            outer_.push_back(later);
            later = Later();
            next = '\0';
            continue;
        case Token::Kind::LinkOpen: {
            const Later label = later;
            later = outer_.back();
            outer_.pop_back();
            later.stars = std::max(later.stars, label.stars);
            later.underscores = std::max(later.underscores, label.underscores);
            later.tildes = later.tildes || label.tildes;
            later.ticks |= label.ticks;
            break;
        }
        }
        next = text[0];
    }
}

void InlineWriter::ScanText(size_t index, Later& later, char& next) {
    FindLineStart(index);
    const Token& token = tokens_[index];
    const uint32_t begin = token.begin, end = token.end;
    const std::string_view text = std::string_view(text_).substr(0, end);
    // What stands before the token: '\0' for nothing.
    char left = '\0';
    if (index > 0 && tokens_[index - 1].kind != Token::Kind::LinkOpen) left = TokenText(tokens_[index - 1]).back();
    const auto after = [&](uint32_t at) {
        if (at + 1 == end) return next;
        return !edits_.empty() && edits_.back().at == at + 1 ? edits_.back().how : text[at + 1];
    };
    const auto before = [&](uint32_t at) { return at > begin ? text[at - 1] : left; };
    size_t addressAt = std::string_view::npos, addressEnd = 0;   // the bare address found last
    for (uint32_t p = end; p-- > begin;) {
        const char c = text[p];
        const bool forced = p < forcedEnd_ && p >= forcedBegin_;
        if (p == begin && ((c >= '0' && c <= '9') || c == '$') && left == '$' && tokens_[index - 1].kind == Token::Kind::Raw) {   // a formula does not end before one
            syntax_ = true;
            Escape(p, true);
            continue;
        }
        if (!kSyntax[static_cast<unsigned char>(c)] && !forced) continue;
        syntax_ = true;
        uint32_t cp = 0;
        if (token.script) {
            // The parser takes references alone there, GitHub's Markdown.
            const bool pair = options_.obsidian && (c == '=' || c == '%');
            if (c == '&' ? engine::MatchCharacterReference(text, p, cp) != 0 : pair || std::strchr("\\`*_[]<~$", c) != nullptr) {
                Escape(p, true);
            } else if (c == '|' && options_.place == InlinePlace::Cell) {
                Escape(p);
            }
            continue;
        }
        // The run of one character that ends here.
        uint32_t from = p;
        if (c == '`' || c == '*' || c == '_' || c == '~' || c == '=') {
            while (from > begin && text[from - 1] == c) from--;
        }
        const size_t length = p + 1 - from;
        const char right = after(p), behind = before(from);
        bool escape = forced || (from < forcedEnd_ && p >= forcedBegin_) || strict_;
        const auto escapeRun = [&](bool reference) {
            for (uint32_t i = p + 1; i-- > from;) Escape(i, reference);
        };
        switch (c) {
        case '\\':
            if (escape || (TakesBackslash(right) && !(token.label && right == '$'))) Escape(p);
            break;
        case '`': {
            const uint64_t bit = uint64_t(1) << std::min<size_t>(length, 63);
            // One that nothing closes would also hide the end of emphasis from its start.
            if (escape || (later.ticks & bit) || (token.active & (kBold | kItalic)) || right == '`' || behind == '`') escapeRun(false);
            else later.ticks |= bit;
            break;
        }
        case '*':
        case '_': {
            const bool opens = !Blank(right), closes = !Blank(behind);
            if (c == '_' && length <= 3 && IsWord(right) && IsWord(behind) && !escape) break;   // in a word
            size_t& ahead = c == '*' ? later.stars : later.underscores;
            const uint8_t ends = length == 1 ? kItalic : length == 2 ? kBold : kBold | kItalic;
            const bool meets = right == c || behind == c || (length > 3 && (opens || closes));
            if (escape || meets || (closes && (token.active & ends)) || (opens && ahead >= std::min<size_t>(length, 3))) {
                escapeRun(false);
            } else if (closes) {
                ahead = std::max(ahead, length);
            }
            break;
        }
        case '~': {
            const bool meets = right == '~' || behind == '~';
            const bool pairs =
                length > 2 || (length == 2 && ((!Blank(right) && later.tildes) || (!Blank(behind) && (token.active & kStrike))));
            if (escape || meets || pairs) escapeRun(true);
            else if (length >= 2) later.tildes = true;
            break;
        }
        case '[':
            if (escape || later.linkEnd || right == '^' || (options_.obsidian && right == '[')) Escape(p);
            break;
        case ']':
            // A link's text ends at the first.
            if (token.label) Escape(p, true);
            else if (escape) Escape(p);
            else later.linkEnd = right == '(' && later.paren;
            break;
        case ')':
            if (forced) Escape(p);
            later.paren = true;
            break;
        case '!':
            if (escape || (right == '[' && (later.linkEnd || (token.label && behind == '\0')))) Escape(p);
            break;
        case '<':
            if (escape || (greater_ && (IsWord(right) || right == '/' || right == '!'))) Escape(p);
            break;
        case '&':
            if (engine::MatchCharacterReference(text, p, cp) != 0) Escape(p);
            break;
        case '$':
            if (escape ? !token.label : dollars_ && !token.label && !Blank(right)) Escape(p);
            break;
        case ':':
        case '@': {
            size_t start = p;
            const std::string_view own = text.substr(begin);
            if (!(c == ':' ? IsBareUrl(own, p - begin, left, start) : IsBareEmail(own, p - begin))) break;
            // In a link's text it makes no other link.
            const bool stays = (options_.addresses || token.label) && !strict_;
            if (c == '@') {
                if (!stays) Escape(p);
                break;
            }
            // Up to white space or '<', past which an address looked at before already went.
            size_t stop = p - begin;
            while (stop < own.size() && stop != addressAt && !IsSpace(own[stop]) && own[stop] != '<') stop++;
            const size_t fresh = stop;
            if (stop == addressAt) stop = addressEnd;
            addressAt = p - begin;
            addressEnd = stop;
            if (!stays || (stop == own.size() && !Blank(next) && next != '<')) {
                Escape(p);
                break;
            }
            // The address as it is: references alone are read in it.
            size_t kept = edits_.size();
            while (kept > 0 && edits_[kept - 1].at < begin + fresh) kept--;
            edits_.erase(std::remove_if(edits_.begin() + static_cast<std::ptrdiff_t>(kept), edits_.end(),
                                        [](const Edit& edit) { return edit.how == '\\' && edit.what != '|'; }),
                         edits_.end());
            Absorb(own.substr(p - begin, fresh - (p - begin)), later, false);
            break;
        }
        case '=':
            if (!options_.obsidian || length < 2) break;
            if (escape || (length == 2 && !Blank(right) && later.equals)) escapeRun(true);
            else later.equals = true;
            break;
        case '%':
            if (options_.obsidian && (escape || right == '%')) Escape(p);
            break;
        case '^': {
            if (!options_.obsidian || !Blank(behind) || index + 1 != tokens_.size()) break;
            uint32_t id = p + 1;
            while (id < end && (IsWord(text[id]) || text[id] == '-')) id++;
            if (id > p + 1 && id >= visibleEnd_) Escape(p);
            break;
        }
        case '|':
            if (options_.place == InlinePlace::Cell) Escape(p);
            break;
        case '#':
            if (options_.place == InlinePlace::Heading && p + 1 == visibleEnd_ && index + 1 == tokens_.size()) {
                // A heading's closing "##", apart from its text by a space.
                while (from > begin && text[from - 1] == '#') from--;
                if (IsSpace(before(from))) Escape(from);
            } else if (forced) {
                Escape(p);
            }
            break;
        default:
            if (forced) Escape(p);
            break;
        }
        p = from;
    }
    next = !edits_.empty() && edits_.back().at == begin ? edits_.back().how : text[begin];
}

// ---- writing ------------------------------------------------------------------------------------------

void InlineWriter::Emit(std::string& out) const {
    size_t edit = edits_.size();
    for (const Token& token : tokens_) {
        if (token.kind != Token::Kind::Text) {
            out.append(made_, token.begin, token.end - token.begin);
            continue;
        }
        uint32_t at = token.begin;
        while (edit > 0 && edits_[edit - 1].at < token.end) {
            const Edit& change = edits_[--edit];
            out.append(text_, at, change.at - at);
            if (change.how == '\\') {
                out += '\\';
                out += change.what;
            } else {
                AppendReference(out, change.what);
            }
            at = change.at + 1;
        }
        out.append(text_, at, token.end - at);
    }
}

// Whether the engine's parser reads the pieces out of `markdown`: their text in their styles. White space may
// have other emphasis; <sup> and <sub> hold nothing but text for it.
bool InlineWriter::ReadsBack(std::string_view markdown) {
    if (options_.place == InlinePlace::Cell && markdown.find('|') != std::string_view::npos) {
        rewritten_.clear();
        for (size_t i = 0; i < markdown.size(); i++) {
            const char c = markdown[i];
            if (c != '\\' || i + 1 == markdown.size()) {
                rewritten_ += c;
                continue;
            }
            if (markdown[++i] != '|') rewritten_ += '\\';
            rewritten_ += markdown[i];
        }
        markdown = rewritten_;
    }
    std::string converted;
    if (options_.obsidian && engine::RewriteObsidian(markdown, converted)) markdown = converted;
    const engine::KeepSymbolsScope symbols(true);
    engine::ScratchRuns scratch;
    engine::InlineRuns& runs = scratch.Runs();
    engine::ParseInlineRuns(markdown, runs);
    size_t run = 0, used = 0;   // `used` bytes of runs.runs[run]
    for (const Segment& segment : segments_) {
        std::string_view text = std::string_view(text_).substr(segment.begin, segment.end - segment.begin);
        size_t left = text.size();
        if (segment.raw) {
            engine::InlineRuns inner;
            std::string plain;
            if (options_.obsidian && engine::RewriteObsidian(text, plain)) text = plain;   // a link to a note
            if (text != "<br>") engine::ParseInlineRuns(text, inner);
            left = text == "<br>" ? 1 : inner.text.size();
        }
        while (left > 0) {
            if (run == runs.runs.size()) return false;
            const engine::InlineRun& r = runs.runs[run];
            const size_t length = std::min(left, r.end - r.begin - used);
            const std::string_view read = runs.Text(r).substr(used, length);
            if (!segment.raw) {
                if (read != text.substr(0, length)) return false;
                text.remove_prefix(length);
                const bool script = (segment.style & kScript) != 0;
                const uint8_t style = script ? segment.style & kScript : segment.style;
                const uint8_t got = (r.bold ? kBold : 0) | (r.italic ? kItalic : 0) | (r.strike ? kStrike : 0) | (r.code ? kCode : 0) |
                                    (r.decor & engine::kDecorUnderline ? kUnderline : 0) | (r.decor & engine::kDecorMark ? kMark : 0) |
                                    (r.math == engine::InlineMath::Sup ? kSuper : r.math == engine::InlineMath::Sub ? kSub : 0);
                const bool blank = std::all_of(read.begin(), read.end(), IsSpace);
                // Linked, a script has lost its look, and what was opened inside the link.
                const uint8_t compared = script && segment.link != 0 ? 0 : blank ? static_cast<uint8_t>(~kEmphasis) : 0xFF;
                if ((style ^ got) & compared) return false;
                const std::string_view link = segment.link != 0 ? links_[segment.link - 1] : std::string_view();
                if (runs.Url(r) != link && !(options_.addresses && link.empty())) return false;
            }
            left -= length;
            used += length;
            if (used == r.end - r.begin) {
                run++;
                used = 0;
            }
        }
    }
    while (run < runs.runs.size() && runs.runs[run].begin == runs.runs[run].end) run++;
    return run == runs.runs.size();
}

void InlineWriter::Write(std::string& out, const Piece* pieces, size_t count, const InlineOptions& options) {
    options_ = options;
    strict_ = false;
    Collect(pieces, count);
    if (segments_.empty()) return;
    Settle();
    const size_t begin = out.size();
    for (;;) {
        Tokenize();
        FindEdits();
        Emit(out);
        if (strict_ || !syntax_ || ReadsBack(std::string_view(out).substr(begin))) return;
        out.resize(begin);
        strict_ = true;
    }
}

} // namespace markdown

// ---- the public ways in ---------------------------------------------------------------------------------

std::string InlineMarkdown(const std::vector<InlineSpan>& spans, InlinePlace place, bool obsidian) {
    std::vector<markdown::Piece> pieces;
    pieces.reserve(spans.size());
    size_t size = 0;
    for (const InlineSpan& span : spans) {
        markdown::Piece piece;
        piece.text = span.text;
        piece.link = span.link;
        piece.raw = span.raw;
        piece.style = static_cast<uint8_t>((span.bold ? markdown::kBold : 0) | (span.italic ? markdown::kItalic : 0) |
                                           (span.strike ? markdown::kStrike : 0) | (span.underline ? markdown::kUnderline : 0) |
                                           (span.mark ? markdown::kMark : 0) | (span.code ? markdown::kCode : 0) |
                                           (span.script > 0 ? markdown::kSuper : span.script < 0 ? markdown::kSub : 0));
        pieces.push_back(piece);
        size += span.text.size() + span.link.size() + 8;
    }
    std::string out;
    out.reserve(size + 16);
    markdown::InlineWriter writer;
    markdown::InlineOptions options;
    options.place = place;
    options.obsidian = obsidian;
    writer.Write(out, pieces.data(), pieces.size(), options);
    return out;
}

std::string InlineText(std::string_view markdown, const ReferenceWriter* references, bool heading) {
    namespace engine = TinyPdf::Internal;
    std::string written;
    if (references && !heading && markdown.find('@') != std::string_view::npos) {
        written = references->Write(markdown, false);
        markdown = written;
    }
    // Pictures, which the parser shows as their alternative texts, and line ends first: a space, or with two
    // spaces before it a line break.
    std::string source;
    source.reserve(markdown.size());
    std::unordered_map<std::string, int> labels;
    std::unordered_set<size_t> unclosed;   // lengths of runs of '`' that nothing after closes
    constexpr size_t kMaxAlternative = 8192;
    static constexpr std::string_view kPictureEnd = "\xEE\x80\x81";   // U+E001 behind what stands for a picture's words
    engine::Html::QuoteCache quotes;
    engine::Html::TagToken tag;
    for (size_t i = 0; i < markdown.size();) {
        const char c = markdown[i];
        if (c == '\\' && i + 1 < markdown.size()) {
            source.append(markdown, i, 2);
            i += 2;
        } else if (c == '`') {
            size_t end = i;
            while (end < markdown.size() && markdown[end] == '`') end++;
            const size_t length = end - i;
            // Its other end: the next run as long.
            size_t close = unclosed.count(length) != 0 ? markdown.size() : end;
            while (close < markdown.size()) {
                close = std::min(markdown.find('`', close), markdown.size());
                size_t stop = close;
                while (stop < markdown.size() && markdown[stop] == '`') stop++;
                if (stop - close == length) {
                    end = stop;
                    break;
                }
                close = stop;
            }
            if (close >= markdown.size()) unclosed.insert(length);
            source.append(markdown, i, end - i);
            i = end;
        } else if (c == '\n') {
            size_t spaces = 0;
            while (!source.empty() && (source.back() == ' ' || source.back() == '\t' || source.back() == '\r')) {
                spaces += source.back() == ' ';
                source.pop_back();
            }
            source += spaces >= 2 ? "<br>" : " ";
            for (i++; i < markdown.size() && (markdown[i] == ' ' || markdown[i] == '\t');) i++;
        } else {
            size_t end = 0;
            if (c == '!' || c == '[') {
                std::string alt;
                engine::ImageSource image;
                const std::string_view rest = markdown.substr(i, kMaxAlternative);
                if ((rest.substr(0, 2) == "![" || rest.substr(0, 3) == "[![") && rest.find("](") != std::string_view::npos) {
                    end = engine::ParseImageAt(markdown, i, alt, image);
                }
                if (end == 0 && markdown.substr(i, 2) == "[^") {
                    const size_t close = markdown.find(']', i);
                    if (close != std::string_view::npos && close - i < 1000) {
                        labels.emplace(engine::NormalizeReferenceLabel(markdown.substr(i + 2, close - i - 2)), 1);
                    }
                }
            } else if (c == '<') {
                const uint32_t length = engine::Html::ScanTag(markdown, i, quotes, tag);
                if (length != 0 && tag.tag == engine::Html::Tag::Img && !tag.closing) end = i + length;
            }
            if (end != 0) {
                // Its brackets stay, and the delimiters in its words: one open before them would be closed by them, as the
                // parser reads it.
                const std::string_view picture = markdown.substr(i, end - i);
                if (c == '<') source += kObject;
                else {
                    source += c == '[' ? "[![" : "![";
                    source += kObject;
                    for (const char mark : picture.substr(0, picture.rfind("]("))) {
                        if (mark == '*' || mark == '_' || mark == '~') source += mark;
                    }
                    source += kPictureEnd;
                    source += c == '[' ? "](x)](x)" : "](x)";
                }
                i = end;
            } else {
                source += c;
                i++;
            }
        }
    }
    const engine::KeepSymbolsScope symbols(true);
    const engine::FootnoteLabels known(labels);
    engine::InlineRuns runs;
    engine::ParseInlineRuns(source, runs);
    std::string text;
    text.reserve(runs.text.size());
    for (const engine::InlineRun& run : runs.runs) {
        if (run.lineBreak) text += '\n';
        else if (run.math == engine::InlineMath::None || engine::IsScript(run.math)) text += runs.Text(run);
        else text += kObject;
    }
    static constexpr std::string_view kImage = "image: ";   // the parser's word before one
    for (size_t end = text.find(kPictureEnd); end != std::string::npos; end = text.find(kPictureEnd, end)) {
        const size_t at = text.rfind(kObject, end);
        const size_t from = at != std::string::npos && at >= kImage.size() && text.compare(at - kImage.size(), kImage.size(), kImage) == 0 ? at - kImage.size() : at;
        if (at == std::string::npos) end += kPictureEnd.size();
        else {
            text.replace(from, end + kPictureEnd.size() - from, kObject);
            end = from;
        }
    }
    if (!references || !heading || text.find('@') == std::string::npos) return text;
    // Of a formula the engine has the dollar signs there, behind which a reference may begin.
    static constexpr std::string_view kFormula = "\x02$";
    const auto replace = [&text](std::string_view from, std::string_view to) {
        for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) text.replace(at, from.size(), to);
    };
    replace(kObject, kFormula);
    text = references->Write(text, true);
    replace(kFormula, kObject);
    return text;
}

} // namespace rgui::doc
