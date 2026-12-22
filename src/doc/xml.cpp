// SPDX-License-Identifier: Apache-2.0
#include "doc/xml.h"

#include "common/text_utils.h"

#include <cstring>

#include <emmintrin.h>

namespace rgui::doc {
namespace {

bool IsSpace(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }

// The character reference at text[at] ('&'): the bytes it takes and its code point, or 0.
size_t Reference(std::string_view text, size_t at, uint32_t& cp) {
    const size_t limit = text.size() - at < 12 ? text.size() : at + 12;
    size_t end = at + 1;
    while (end < limit && text[end] != ';') end++;
    if (end >= limit) return 0;
    const std::string_view name = text.substr(at + 1, end - at - 1);
    if (name == "amp") cp = '&';
    else if (name == "lt") cp = '<';
    else if (name == "gt") cp = '>';
    else if (name == "quot") cp = '"';
    else if (name == "apos") cp = '\'';
    else if (name == "nbsp") cp = 0xA0;
    else if (name.size() >= 2 && name[0] == '#') {
        const bool hex = name[1] == 'x' || name[1] == 'X';
        const size_t first = hex ? 2 : 1;
        if (first == name.size()) return 0;
        uint32_t value = 0;
        for (size_t i = first; i < name.size(); i++) {
            const char c = name[i];
            uint32_t digit;
            if (c >= '0' && c <= '9') digit = static_cast<uint32_t>(c - '0');
            else if (hex && c >= 'a' && c <= 'f') digit = static_cast<uint32_t>(c - 'a' + 10);
            else if (hex && c >= 'A' && c <= 'F') digit = static_cast<uint32_t>(c - 'A' + 10);
            else return 0;
            value = value * (hex ? 16 : 10) + digit;
            if (value > 0x10FFFF) return 0;
        }
        if (value == 0 || (value >= 0xD800 && value < 0xE000)) return 0;
        cp = value;
    } else {
        return 0;
    }
    return end + 1 - at;
}

} // namespace

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

std::string_view XmlReader::LocalName() const {
    const size_t colon = name_.find(':');
    return colon == std::string_view::npos ? name_ : name_.substr(colon + 1);
}

std::string_view XmlReader::Attribute(std::string_view name) const {
    for (const Pair& pair : attributes_) {
        if (pair.name == name) return pair.value;
    }
    return {};
}

XmlReader::Token XmlReader::Fail() {
    failed_ = true;
    return Token::Error;
}

// Passes over the comment, processing instruction or DOCTYPE at at_ ("<!" or "<?"). False when it is
// not closed, or declares something.
bool XmlReader::SkipMarkup() {
    const std::string_view rest = xml_.substr(at_);
    size_t end;
    if (rest.substr(0, 4) == "<!--") {
        end = rest.find("-->", 4);
        if (end == std::string_view::npos) return false;
        at_ += end + 3;
        return true;
    }
    if (rest[1] == '?') {
        end = rest.find("?>", 2);
        if (end == std::string_view::npos) return false;
        at_ += end + 2;
        return true;
    }
    if (rest.size() < 9 || (rest.substr(0, 9) != "<!DOCTYPE" && rest.substr(0, 9) != "<!doctype")) return false;
    char quote = 0;
    for (size_t i = 9; i < rest.size(); i++) {
        const char c = rest[i];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '[') {
            return false;   // declarations, which could make entities
        } else if (c == '>') {
            at_ += i + 1;
            return true;
        }
    }
    return false;
}

XmlReader::Token XmlReader::ReadTag() {
    const char* const p = xml_.data();
    const size_t size = xml_.size();
    size_t i = at_ + 1;
    if (i < size && p[i] == '/') {
        const size_t begin = ++i;
        const void* close = std::memchr(p + i, '>', size - i);
        if (!close) return Fail();
        size_t end = static_cast<size_t>(static_cast<const char*>(close) - p);
        at_ = end + 1;
        while (end > begin && IsSpace(p[end - 1])) end--;
        name_ = xml_.substr(begin, end - begin);
        if (open_.empty() || open_.back() != name_) return Fail();
        open_.pop_back();
        attributes_.clear();
        return Token::End;
    }
    const size_t begin = i;
    while (i < size && !IsSpace(p[i]) && p[i] != '>' && p[i] != '/') i++;
    if (i == begin || i >= size) return Fail();
    name_ = xml_.substr(begin, i - begin);
    attributes_.clear();
    for (;;) {
        while (i < size && IsSpace(p[i])) i++;
        if (i >= size) return Fail();
        if (p[i] == '>') {
            i++;
            break;
        }
        if (p[i] == '/') {
            if (i + 1 >= size || p[i + 1] != '>') return Fail();
            i += 2;
            pendingEnd_ = true;
            break;
        }
        const size_t nameBegin = i;
        while (i < size && p[i] != '=' && !IsSpace(p[i]) && p[i] != '>' && p[i] != '<') i++;
        const size_t nameEnd = i;
        while (i < size && IsSpace(p[i])) i++;
        if (nameEnd == nameBegin || i >= size || p[i] != '=') return Fail();
        i++;
        while (i < size && IsSpace(p[i])) i++;
        if (i >= size || (p[i] != '"' && p[i] != '\'')) return Fail();
        const char quote = p[i++];
        const void* close = std::memchr(p + i, quote, size - i);
        if (!close || attributes_.size() >= kMaxAttributes) return Fail();
        const size_t end = static_cast<size_t>(static_cast<const char*>(close) - p);
        attributes_.push_back({xml_.substr(nameBegin, nameEnd - nameBegin), xml_.substr(i, end - i)});
        i = end + 1;
    }
    if (open_.size() >= kMaxDepth) return Fail();
    open_.push_back(name_);
    at_ = i;
    return Token::Start;
}

XmlReader::Token XmlReader::Next() {
    if (failed_) return Token::Error;
    if (pendingEnd_) {
        pendingEnd_ = false;
        tokenAt_ = at_;
        name_ = open_.back();
        open_.pop_back();
        attributes_.clear();
        return Token::End;
    }
    cdata_ = false;
    for (;;) {
        tokenAt_ = at_;
        if (at_ >= xml_.size()) return open_.empty() ? Token::Done : Fail();
        if (xml_[at_] != '<') {
            const void* next = std::memchr(xml_.data() + at_, '<', xml_.size() - at_);
            const size_t end = next ? static_cast<size_t>(static_cast<const char*>(next) - xml_.data()) : xml_.size();
            text_ = xml_.substr(at_, end - at_);
            at_ = end;
            return Token::Text;
        }
        if (at_ + 1 >= xml_.size()) return Fail();
        const char next = xml_[at_ + 1];
        if (next != '!' && next != '?') return ReadTag();
        if (xml_.substr(at_, 9) == "<![CDATA[") {
            const size_t end = xml_.find("]]>", at_ + 9);
            if (end == std::string_view::npos) return Fail();
            text_ = xml_.substr(at_ + 9, end - at_ - 9);
            at_ = end + 3;
            cdata_ = true;
            return Token::Text;
        }
        if (!SkipMarkup()) return Fail();
    }
}

bool XmlReader::ToStart() {
    Token token = Next();
    while (token == Token::Text) token = Next();
    return token == Token::Start;
}

bool XmlReader::Skip() {
    if (failed_ || open_.empty()) return false;
    const size_t depth = open_.size();
    for (;;) {
        const Token token = Next();
        if (token == Token::Error || token == Token::Done) return false;
        if (token == Token::End && open_.size() < depth) return true;
    }
}

void AppendDecoded(std::string& out, std::string_view text) {
    const char* const p = text.data();
    const size_t size = text.size();
    size_t copied = 0, i = 0;
    const __m128i amp = _mm_set1_epi8('&');
    while (i < size) {
        // ASCII without '&', sixteen bytes a step.
        while (i + 16 <= size) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i));
            if (_mm_movemask_epi8(_mm_or_si128(v, _mm_cmpeq_epi8(v, amp))) != 0) break;
            i += 16;
        }
        while (i < size && static_cast<unsigned char>(p[i]) < 0x80 && p[i] != '&') i++;
        if (i >= size) break;
        uint32_t cp = 0;
        if (p[i] == '&') {
            const size_t length = Reference(text, i, cp);
            if (length == 0) {
                i++;
                continue;
            }
            out.append(p + copied, i - copied);
            AppendUtf8(out, cp);
            i += length;
            copied = i;
            continue;
        }
        size_t length = 0;
        if (RayoMd::Text::DecodeUtf8(text, i, cp, length)) {
            i += length;
            continue;
        }
        out.append(p + copied, i - copied);
        out += "\xEF\xBF\xBD";
        i++;
        copied = i;
    }
    out.append(p + copied, size - copied);
}

std::string Decoded(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    AppendDecoded(out, text);
    return out;
}

int ToInt(std::string_view text, int fallback) {
    size_t i = 0;
    while (i < text.size() && IsSpace(text[i])) i++;
    const bool negative = i < text.size() && text[i] == '-';
    if (i < text.size() && (text[i] == '-' || text[i] == '+')) i++;
    const size_t begin = i;
    long long value = 0;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
        value = value * 10 + (text[i] - '0');
        if (value > 0x7FFFFFFF) return fallback;
        i++;
    }
    if (i == begin) return fallback;
    return static_cast<int>(negative ? -value : value);
}

double ToDouble(std::string_view text, size_t* length) {
    size_t i = 0;
    const bool negative = !text.empty() && text[0] == '-';
    if (!text.empty() && (text[0] == '-' || text[0] == '+')) i++;
    double value = 0;
    size_t digits = 0;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
        value = value * 10 + (text[i] - '0');
        i++;
        digits++;
    }
    if (i < text.size() && text[i] == '.') {
        double unit = 0.1;
        size_t k = i + 1;
        for (; k < text.size() && text[k] >= '0' && text[k] <= '9'; k++) {
            value += unit * (text[k] - '0');
            unit *= 0.1;
            digits++;
        }
        if (digits > 0) i = k;
    }
    if (digits == 0) {
        if (length) *length = 0;
        return 0;
    }
    // An exponent, not the "e" of "em".
    if (i + 1 < text.size() && (text[i] == 'e' || text[i] == 'E')) {
        size_t k = i + 1;
        const bool down = text[k] == '-';
        if (text[k] == '-' || text[k] == '+') k++;
        const size_t first = k;
        int exponent = 0;
        while (k < text.size() && text[k] >= '0' && text[k] <= '9' && exponent < 1000) exponent = exponent * 10 + (text[k++] - '0');
        if (k > first) {
            for (int e = 0; e < exponent && e < 60; e++) value = down ? value * 0.1 : value * 10;
            i = k;
        }
    }
    if (length) *length = i;
    return negative ? -value : value;
}

} // namespace rgui::doc
