// SPDX-License-Identifier: Apache-2.0
#include "pdf/font_type1.h"

#include "pdf/eexec.h"
#include "pdf/numeric.h"
#include "pdf/syntax.h"

#include <algorithm>
#include <iterator>

namespace rgui::pdf {
namespace {

constexpr int kMaxStack = 48;
constexpr int kMaxSubrDepth = 10;
constexpr size_t kMaxGlyphs = 65535;

// Hands the parts of a PFB file, up to its end mark, or the whole of another one to `use`.
template <class Use>
void ForEachSegment(std::string_view data, const Use& use) {
    if (data.empty() || data[0] != '\x80') return use(data);
    const auto byte = [&](size_t at) { return static_cast<uint32_t>(static_cast<uint8_t>(data[at])); };
    // Each: 0x80, a type (3: the end), the length from its low byte on.
    while (data.size() >= 6 && data[0] == '\x80' && data[1] != 3) {
        const uint32_t length = byte(2) | byte(3) << 8 | byte(4) << 16 | byte(5) << 24;
        data.remove_prefix(6);
        use(data.substr(0, length));
        data.remove_prefix(std::min<size_t>(length, data.size()));
    }
}

bool IsSpace(char c) {
    return syntax::IsWhite(static_cast<unsigned char>(c));
}

// What may stand between "eexec" and the encrypted bytes, the first of which is none of these (section 7.2).
bool IsBlank(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

int HexDigit(char c) {
    return syntax::HexDigit(static_cast<unsigned char>(c));
}

// Reads what precedes a charstring, "index length RD " or "length RD ": `count` numbers from `at`, a word
// and one space. The charstring is `length` bytes from there on, of which `at` is left behind.
bool ReadCharstring(std::string_view text, size_t& at, int count, uint32_t& index, std::string_view& code) {
    uint32_t length = 0;
    for (int i = 0; i < count; i++) {
        index = length;
        while (at < text.size() && IsSpace(text[at])) at++;
        const size_t start = at;
        length = 0;
        while (at < text.size() && at - start < 9 && text[at] >= '0' && text[at] <= '9') {
            length = length * 10 + static_cast<uint32_t>(text[at++] - '0');
        }
        if (at == start) return false;
    }
    while (at < text.size() && IsSpace(text[at])) at++;
    while (at < text.size() && !IsSpace(text[at])) at++;
    if (at >= text.size() || length > text.size() - at - 1) return false;
    code = text.substr(at + 1, length);
    at += 1 + length;
    return true;
}

} // namespace

// Runs charstrings: a glyph's, and those of the two that an accented letter is made of.
class Type1Interpreter {
public:
    // Without `out` only the advance.
    Type1Interpreter(const Type1Outlines& font, gfx::Path* out, gfx::WorkBudget* budget)
        : font_(font), out_(out), budget_(budget) {}

    // False for a malformed glyph.
    bool Run(uint16_t glyph) {
        return glyph != 0 && glyph < font_.glyphs_.size() && Execute(font_.glyphs_[glyph].code, 0) && ended_;
    }
    double Width() const { return width_; }

private:
    bool Execute(std::string_view code, int depth);
    bool Escape(uint8_t op);
    bool CallOther();
    bool Accented();

    // The last `n` operands, which the operator takes away with all below them.
    const double* Take(int n) {
        if (count_ < n) return nullptr;
        const double* const operands = stack_ + count_ - n;
        count_ = 0;
        return operands;
    }
    bool Push(double v) {
        if (count_ == kMaxStack) return false;
        stack_[count_++] = v;
        return true;
    }
    void Bearing(double x, double y, double width) {
        x_ = originX_ + x;
        y_ = originY_ + y;
        if (!part_) {
            bearing_ = x;
            width_ = width;
            ended_ = out_ == nullptr;  // that was all there is to find
        }
    }
    void Move(double dx, double dy) {
        x_ += dx;
        y_ += dy;
        if (flex_) {
            if (flexCount_ < 7) flexPoints_[flexCount_++] = {x_, y_};
        } else {
            open_ = false;
        }
    }
    void Begin() {
        if (!open_ && out_) out_->MoveTo(ToFloat(x_), ToFloat(y_));
        open_ = true;
    }
    void Line(double dx, double dy) {
        Begin();
        x_ += dx;
        y_ += dy;
        if (out_) out_->LineTo(ToFloat(x_), ToFloat(y_));
    }
    void Curve(double dx1, double dy1, double dx2, double dy2, double dx3, double dy3) {
        Begin();
        const double x1 = x_ + dx1, y1 = y_ + dy1, x2 = x1 + dx2, y2 = y1 + dy2;
        x_ = x2 + dx3;
        y_ = y2 + dy3;
        if (out_) out_->CubicTo(ToFloat(x1), ToFloat(y1), ToFloat(x2), ToFloat(y2), ToFloat(x_), ToFloat(y_));
    }
    void Close() {
        if (open_ && out_) out_->Close();
        open_ = false;
    }

    struct Point {
        double x = 0, y = 0;
    };

    const Type1Outlines& font_;
    gfx::Path* out_;
    gfx::WorkBudget* budget_;
    size_t left_ = text::kMaxGlyphBytes;
    double stack_[kMaxStack];
    int count_ = 0;
    double results_[kMaxStack];  // of an OtherSubr, for pop, the last on top
    int resultCount_ = 0;
    double x_ = 0, y_ = 0;
    double originX_ = 0, originY_ = 0;  // of the part drawn
    double bearing_ = 0, width_ = 0;    // of the glyph itself
    Point flexPoints_[7];
    int flexCount_ = 0;
    bool flex_ = false;
    bool open_ = false;
    bool part_ = false;
    bool ended_ = false;
};

// A charstring or a subroutine of it, up to its return or the glyph's end.
bool Type1Interpreter::Execute(std::string_view code, int depth) {
    if (depth > kMaxSubrDepth || code.size() > left_ || !text::PayGlyphBytes(budget_, code.size())) return false;
    left_ -= code.size();
    size_t at = 0;
    Type1Cipher cipher(Type1Cipher::kCharstring);
    const auto next = [&] {
        const uint8_t c = static_cast<uint8_t>(code[at++]);
        return font_.skip_ < 0 ? c : cipher.Decrypt(c);
    };
    for (int i = 0; i < font_.skip_ && at < code.size(); i++) next();
    while (at < code.size()) {
        const uint8_t b0 = next();
        if (b0 >= 32) {
            const size_t more = b0 < 247 ? 0 : b0 < 255 ? 1 : 4;
            if (more > code.size() - at) return false;
            double value = 0;
            if (more == 0) {
                value = b0 - 139;
            } else if (more == 1) {
                const int low = next();
                value = b0 < 251 ? (b0 - 247) * 256 + low + 108 : -(b0 - 251) * 256 - low - 108;
            } else {
                uint32_t bits = 0;
                for (int i = 0; i < 4; i++) bits = bits << 8 | next();
                value = static_cast<int32_t>(bits);
            }
            if (!Push(value)) return false;
            continue;
        }
        const double* v = nullptr;
        switch (b0) {
        case 1:   // hstem
        case 3:   // vstem
            count_ = 0;
            break;
        case 4:   // vmoveto
            if (!(v = Take(1))) return false;
            Move(0, v[0]);
            break;
        case 5:   // rlineto
            if (!(v = Take(2))) return false;
            Line(v[0], v[1]);
            break;
        case 6:   // hlineto
            if (!(v = Take(1))) return false;
            Line(v[0], 0);
            break;
        case 7:   // vlineto
            if (!(v = Take(1))) return false;
            Line(0, v[0]);
            break;
        case 8:   // rrcurveto
            if (!(v = Take(6))) return false;
            Curve(v[0], v[1], v[2], v[3], v[4], v[5]);
            break;
        case 9:   // closepath
            Close();
            count_ = 0;
            break;
        case 10: {  // callsubr
            if (count_ < 1) return false;
            const double number = stack_[--count_];
            if (!(number >= 0 && number < static_cast<double>(font_.subrs_.size()))) return false;
            if (!Execute(font_.subrs_[static_cast<size_t>(number)], depth + 1)) return false;
            if (ended_) return true;
            break;
        }
        case 11:  // return
            return depth > 0;
        case 12:
            if (at == code.size() || !Escape(next())) return false;
            if (ended_) return true;
            break;
        case 13:  // hsbw
            if (!(v = Take(2))) return false;
            Bearing(v[0], 0, v[1]);
            if (ended_) return true;
            break;
        case 14:  // endchar
            Close();
            ended_ = true;
            return true;
        case 21:  // rmoveto
            if (!(v = Take(2))) return false;
            Move(v[0], v[1]);
            break;
        case 22:  // hmoveto
            if (!(v = Take(1))) return false;
            Move(v[0], 0);
            break;
        case 30:  // vhcurveto
            if (!(v = Take(4))) return false;
            Curve(0, v[0], v[1], v[2], v[3], 0);
            break;
        case 31:  // hvcurveto
            if (!(v = Take(4))) return false;
            Curve(v[0], 0, v[1], v[2], 0, v[3]);
            break;
        default:  // reserved
            return false;
        }
    }
    return depth > 0;  // a subroutine may end without a return
}

// The operators of two bytes.
bool Type1Interpreter::Escape(uint8_t op) {
    const double* v = nullptr;
    switch (op) {
    case 0:   // dotsection
    case 1:   // vstem3
    case 2:   // hstem3
        count_ = 0;
        return true;
    case 6:   // seac
        return Accented();
    case 7:   // sbw
        if (!(v = Take(4))) return false;
        Bearing(v[0], v[1], v[2]);
        return true;
    case 12:  // div
        if (count_ < 2 || stack_[count_ - 1] == 0) return false;
        count_--;
        stack_[count_ - 1] /= stack_[count_];
        return true;
    case 16:  // callothersubr
        return CallOther();
    case 17:  // pop
        return resultCount_ == 0 || Push(results_[--resultCount_]);
    case 33:  // setcurrentpoint: where flex has left it
        count_ = 0;
        return true;
    default:
        return false;
    }
}

// arg1 ... argn n number callothersubr. 0 to 2 are flex, a curve drawn as two; 3, new hints, gives the
// subroutine back that sets them; those of multiple master fonts (14 to 18) blend k values: the
// first master's, then for each what every other master adds to it, which counts as much as /WeightVector says.
// Without weights the first master is shown.
bool Type1Interpreter::CallOther() {
    if (count_ < 2) return false;
    const double number = stack_[count_ - 1], n = stack_[count_ - 2];
    count_ -= 2;
    if (!(n >= 0 && n <= count_)) return false;
    int results = static_cast<int>(n);
    count_ -= results;
    double* const arguments = stack_ + count_;
    if (number == 1) {
        Begin();
        flex_ = true;
        flexCount_ = 0;
    } else if (number == 0 && flex_) {
        flex_ = false;
        if (flexCount_ < 7) return false;
        // The first point is the one the others are measured from.
        const Point* const p = flexPoints_;
        for (int i = 1; i < 7; i += 3) {
            if (!out_) break;
            out_->CubicTo(ToFloat(p[i].x), ToFloat(p[i].y), ToFloat(p[i + 1].x), ToFloat(p[i + 1].y), ToFloat(p[i + 2].x),
                          ToFloat(p[i + 2].y));
        }
    } else if (number >= 14 && number <= 18) {
        constexpr int kBlended[] = {1, 2, 3, 4, 6};
        const int blended = kBlended[static_cast<int>(number) - 14], others = font_.otherMasters_;
        if (others > 0 && results != blended * (others + 1)) return false;
        results = std::min(results, blended);
        for (int i = 0; i < results; i++) {
            const double* const deltas = arguments + blended + i * others;
            for (int m = 0; m < others; m++) arguments[i] += font_.weights_[m] * deltas[m];
        }
    }
    resultCount_ = results;
    // Both ways between the stacks turn the order round, so pop gives the first result first.
    std::reverse_copy(arguments, arguments + results, results_);
    return true;
}

// asb adx ady bchar achar seac: two glyphs of the Standard encoding, the accent moved.
bool Type1Interpreter::Accented() {
    const double* const v = Take(5);
    if (!v || part_ || !(v[3] >= 0 && v[3] <= 255 && v[4] >= 0 && v[4] <= 255)) return false;
    const double x = bearing_ + v[1] - v[0], y = v[2];
    const uint16_t parts[] = {font_.standard_[static_cast<size_t>(v[3])], font_.standard_[static_cast<size_t>(v[4])]};
    part_ = true;
    for (const uint16_t glyph : parts) {
        ended_ = flex_ = false;
        if (!Run(glyph)) return false;
        count_ = 0;
        originX_ = x;
        originY_ = y;
    }
    return true;
}

bool Type1Outlines::Open(std::string_view data, PageWork& work) {
    // Deciphering a byte and finding the charstrings in what comes out.
    constexpr uint64_t kByteUnits = 32;
    if (!work.Pay(data.size() * kByteUnits)) return false;
    // The clear text ends with "eexec"; the encrypted bytes follow, in hexadecimal or as they are.
    std::string_view clear;
    bool encrypted = false, begun = false, hex = false;
    int high = -1;
    private_.reserve(data.size());
    ForEachSegment(data, [&](std::string_view part) {
        if (!encrypted) {
            const size_t end = part.find("eexec");
            if (clear.empty()) clear = part.substr(0, end);
            if (end == std::string_view::npos) return;
            encrypted = true;
            part.remove_prefix(end + 5);
        }
        if (!begun) {
            while (!part.empty() && IsBlank(part[0])) part.remove_prefix(1);
            if (part.empty()) return;
            begun = true;
            hex = part.size() >= 4 && std::all_of(part.begin(), part.begin() + 4, [](char c) { return HexDigit(c) >= 0; });
        }
        if (!hex) {
            private_.append(part);
            return;
        }
        size_t at = private_.size();
        private_.resize(at + part.size() / 2 + 1);
        for (const char c : part) {
            const int digit = HexDigit(c);
            if (digit < 0) continue;
            if (high >= 0) private_[at++] = static_cast<char>(high << 4 | digit);
            high = high < 0 ? digit : -1;
        }
        private_.resize(at);
    });
    private_.shrink_to_fit();
    UndoCipher(reinterpret_cast<uint8_t*>(private_.data()), private_.size(), Type1Cipher::kEexec);
    ReadClearText(clear);
    ReadPrivate();
    if (glyphs_.size() < 2) return false;
    CodeNames names;
    for (size_t code = 0; code < 256; code++) names[code] = NameIn(BaseEncoding::Standard, static_cast<uint8_t>(code));
    NameMatcher wanted(names, standard_, work);
    for (size_t glyph = 1; glyph < glyphs_.size() && wanted.Wanting(); glyph++) {
        wanted.Offer(glyphs_[glyph].name, static_cast<uint16_t>(glyph));
    }
    id_ = text::NewGlyphSourceId();
    return !work.Stopped();
}

// /FontMatrix [a b c d e f], /WeightVector [w1 w2 ...] of a multiple master font, and /Encoding: StandardEncoding
// or "dup code /name put" for each code.
void Type1Outlines::ReadClearText(std::string_view text) {
    PdfArena arena;
    syntax::Builder builder(arena);
    syntax::Cursor cursor;
    PdfValue value;
    // The array after a key, of which there are few numbers: a list of millions is not read.
    const auto readArray = [&](std::string_view key) {
        constexpr size_t kArrayBytes = 512;
        // Procedures before it may name the key as well.
        constexpr int kMentions = 8;
        size_t at = text.find(key);
        for (int i = 0; i < kMentions && at != std::string_view::npos; i++, at = text.find(key, at + 1)) {
            cursor.pos = at + key.size();
            cursor.data = text.substr(0, cursor.pos + kArrayBytes);
            syntax::SkipSpace(cursor);
            const bool read = syntax::ParseValue(cursor, syntax::Mode::Content, 0, builder, value);
            if (read && value.IsArray()) return value.Array();
        }
        return PdfSpan<PdfValue>();
    };
    if (const auto numbers = readArray("/FontMatrix"); numbers.size() == 6) {
        const auto v = [&](size_t i) { return Within(numbers[i].Number(), -1e6, 1e6); };
        const gfx::Matrix m{v(0), v(1), v(2), v(3), v(4), v(5)};
        gfx::Matrix inverse;
        if (m.Invert(inverse)) matrix_ = m;
    }
    if (const auto numbers = readArray("/WeightVector"); numbers.size() > 1 && numbers.size() <= std::size(weights_) + 1) {
        otherMasters_ = static_cast<int>(numbers.size()) - 1;
        for (size_t i = 1; i < numbers.size(); i++) weights_[i - 1] = Within(numbers[i].Number(), -10, 10);
    }
    constexpr std::string_view kEncoding = "/Encoding";
    const size_t at = text.find(kEncoding);
    if (at == std::string_view::npos) return;
    cursor.data = text;
    cursor.pos = at + kEncoding.size();
    syntax::SkipSpace(cursor);
    if (syntax::ReadToken(cursor) == "StandardEncoding") {
        for (size_t code = 0; code < 256; code++) {
            encoding_[code] = NameIn(BaseEncoding::Standard, static_cast<uint8_t>(code)).text;
        }
        return;
    }
    // The last number and the name after it, until "put" takes them; "def" ends the array.
    int64_t code = -1;
    std::string_view name;
    while (syntax::SkipSpace(cursor), !cursor.AtEnd()) {
        const bool isName = cursor.Peek() == '/';
        if (isName) cursor.pos++;
        const std::string_view token = syntax::ReadToken(cursor);
        if (isName) {
            name = token;
        } else if (token.empty()) {
            cursor.pos++;
        } else if (token == "def") {
            break;
        } else if (token == "put") {
            if (code >= 0 && code < 256) encoding_[code] = name;
            code = -1;
        } else if (syntax::ParseNumber(token, value)) {
            code = value.Int(-1);
        }
    }
}

// The charstrings: "/Subrs n array dup index length RD ..." and "/CharStrings n dict dup begin /name length RD ...".
void Type1Outlines::ReadPrivate() {
    // The first bytes are random.
    const std::string_view text = std::string_view(private_).substr(std::min<size_t>(private_.size(), 4));
    glyphs_.push_back({});
    if (const size_t at = text.find("/lenIV"); at != std::string_view::npos) {
        syntax::Cursor cursor;
        cursor.data = text;
        cursor.pos = at + 6;
        syntax::SkipSpace(cursor);
        PdfValue value;
        if (syntax::ParseNumber(syntax::ReadToken(cursor), value)) {
            skip_ = static_cast<int>(std::clamp<int64_t>(value.Int(4), -1, 64));
        }
    }
    const size_t chars = text.find("/CharStrings");
    if (chars == std::string_view::npos) return;
    uint32_t index = 0;
    std::string_view code;
    if (size_t at = text.find("/Subrs"); at < chars) {
        while ((at = text.find("dup", at)) < chars) {
            at += 3;
            if (!ReadCharstring(text, at, 2, index, code) || index >= kMaxGlyphs) break;
            if (index >= subrs_.size()) subrs_.resize(index + 1u);
            subrs_[index] = code;
        }
    }
    size_t at = text.find("begin", chars);
    while (at < text.size() && glyphs_.size() < kMaxGlyphs) {
        // "end" ends the glyphs, a slash begins the next.
        while (at < text.size() && text[at] != '/' && text.compare(at, 3, "end") != 0) at++;
        if (at >= text.size() || text[at] != '/') break;
        const size_t start = ++at;
        while (at < text.size() && !IsSpace(text[at])) at++;
        const std::string_view name = text.substr(start, at - start);
        if (!ReadCharstring(text, at, 1, index, code)) break;
        glyphs_.push_back({name, code});
    }
}

bool Type1Outlines::GlyphPath(uint16_t glyph, gfx::Path& out, gfx::WorkBudget* budget) const {
    out.Clear();
    if (Type1Interpreter(*this, &out, budget).Run(glyph)) return true;
    out.Clear();
    return false;
}

bool Type1Outlines::Advance(uint16_t glyph, double& width, gfx::WorkBudget* budget) const {
    Type1Interpreter interpreter(*this, nullptr, budget);
    if (!interpreter.Run(glyph)) return false;
    width = interpreter.Width();
    return true;
}

} // namespace rgui::pdf
