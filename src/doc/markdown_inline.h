// SPDX-License-Identifier: Apache-2.0
// Inline Markdown from styled text, for InlineMarkdown and the document writer (markdown.h): in views, its
// buffers kept from paragraph to paragraph.
#pragma once

#include "doc/markdown.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {
struct InlineRuns;
}

namespace rgui::doc::markdown {

enum Style : uint8_t {
    kBold = 1, kItalic = 2, kStrike = 4, kUnderline = 8, kMark = 16, kSuper = 32, kSub = 64, kCode = 128,
    kEmphasis = kBold | kItalic | kStrike,
    kScript = kSuper | kSub,
};

struct Piece {
    std::string_view text;
    std::string_view link;
    uint8_t style = 0;
    bool raw = false;          // Markdown, written as it is
};

struct InlineOptions {
    InlinePlace place = InlinePlace::Within;
    bool obsidian = false;
    // Bare addresses stay as they are, for the reader to make links of them, instead of being kept from it.
    bool addresses = false;
};

class InlineWriter {
public:
    // Appends the inline Markdown of `count` pieces to `out`.
    void Write(std::string& out, const Piece* pieces, size_t count, const InlineOptions& options);

private:
    static constexpr size_t kSpanning = 6;   // styles that go on from one piece to the next
    enum Spanning : uint8_t { Link, Bold, Italic, Strike, Underline, Mark };

    // A stretch of text_ in one style, or a raw piece.
    struct Segment {
        uint32_t begin = 0;
        uint32_t end = 0;
        uint8_t style = 0;
        uint16_t link = 0;                   // links_, from 1
        bool raw = false;
        bool open = false;                   // its emphasis is that of both its neighbours: white space, raw Markdown
        bool address = false;                // a link whose text is its address: "<address>"
        std::array<uint32_t, kSpanning> until{};   // the segment each of its styles ends before
    };
    struct Token {
        enum class Kind : uint8_t { Text, Mark, Raw, Code, Address, LinkOpen, LinkClose };
        Kind kind = Kind::Text;
        uint8_t active = 0;                  // emphasis open around it, as its parse sees it
        bool label = false;                  // in a link's text
        bool script = false;                 // in <sup> or <sub>, whose text the parser reads as it is
        uint32_t begin = 0;                  // text_ for Text, else made_
        uint32_t end = 0;
    };
    struct Open {
        Spanning style;
        uint16_t link;
        const char* close;
    };
    // What a character can be taken for together with what follows it.
    struct Later {
        size_t stars = 0;                    // the longest run of '*' that could close emphasis
        size_t underscores = 0;
        bool tildes = false;
        uint64_t ticks = 0;                  // lengths of the runs of '`'
        bool linkEnd = false;                // the next ']' is before a '(' that is closed
        bool paren = false;                  // a ')' follows
        bool equals = false;
    };
    struct Edit {
        uint32_t at;
        char what;                           // the character to be escaped
        char how;                            // '\\', '&' for a reference
    };

    void Collect(const Piece* pieces, size_t count);
    void AddText(std::string_view text, uint8_t style, uint16_t link);
    void AddSegment(uint32_t begin, uint8_t style, uint16_t link, bool raw, bool open);
    void Settle();
    void Tokenize();
    void Close(size_t depth);
    void OpenStyles(size_t segment);
    const char* ItalicMark(size_t segment, uint32_t end) const;
    bool IsAddress(const Segment& segment) const;
    void AddCode(const Segment& segment);
    void AddMark(std::string_view text, Token::Kind kind = Token::Kind::Mark);
    void AddMade(uint32_t begin, Token::Kind kind);
    void AddTextToken(const Segment& segment, bool script);
    void FindDollars();
    bool EndsLine(const Token& token) const;
    void FindLineStart(size_t index);
    void FindEdits();
    void ScanText(size_t token, Later& later, char& next);
    void Absorb(std::string_view markup, Later& later, bool code) const;
    void Escape(uint32_t at, bool reference = false);
    void Emit(std::string& out) const;
    bool ReadsBack(std::string_view markdown);
    std::string_view TokenText(const Token& token) const {
        return std::string_view(token.kind == Token::Kind::Text ? text_ : made_).substr(token.begin, token.end - token.begin);
    }

    InlineOptions options_;
    bool strict_ = false;                    // everything escaped, styles as HTML: when the short way misreads
    std::string text_;
    std::string made_;                       // markup
    std::vector<std::string_view> links_;
    std::vector<Segment> segments_;
    std::vector<Token> tokens_;
    std::vector<Open> open_;
    std::vector<Edit> edits_;                // from the last to the first
    std::vector<Later> outer_;
    bool greater_ = false;                   // a '>' may follow a '<'
    bool dollars_ = false;                   // a '$' could open a formula
    bool syntax_ = false;                    // something the parser might take for syntax
    uint32_t forcedBegin_ = 0;               // of a line's start, to be escaped whatever follows
    uint32_t forcedEnd_ = 0;
    uint32_t visibleEnd_ = 0;                // of text_, without the white space at its end
    std::string rewritten_;
};

// `text` as an image's alternative text between "![" and "](".
void AppendAlternative(std::string& out, std::string_view text, bool cell);
// `url` as a link's or image's destination between "(" and ")".
void AppendDestination(std::string& out, std::string_view url, bool cell, bool obsidian);

} // namespace rgui::doc::markdown
