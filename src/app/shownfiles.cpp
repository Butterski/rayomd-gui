// SPDX-License-Identifier: Apache-2.0
#include "app/shownfiles.h"

#include "core/access_policy.h"
#include "core/embeds.h"
#include "core/html.h"
#include "core/image_source.h"
#include "core/pdf_page_row.h"
#include "core/vault.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <memory>
#include <utility>

namespace rgui {
namespace {

namespace Engine = TinyPdf::Internal;
constexpr size_t kNone = std::string_view::npos;

bool IsBlank(char c) { return c == ' ' || c == '\t' || c == '\r'; }

std::string_view Trim(std::string_view text) {
    while (!text.empty() && IsBlank(text.front())) text.remove_prefix(1);
    while (!text.empty() && IsBlank(text.back())) text.remove_suffix(1);
    return text;
}

bool IsRemote(std::string_view source) { return Engine::IsHttpUrl(source) || source.compare(0, 5, "data:") == 0; }

bool Cancelled(const TinyPdf::PdfOptions& options) {
    return options.cancel && options.cancel->load(std::memory_order_relaxed);
}

// The source of the Markdown image that `text` begins with, as the engine reads it; empty for none.
std::string ImageSourceOf(std::string_view text) {
    std::string alt;
    Engine::ImageSource image;
    return Engine::ParseImageAt(text, 0, alt, image) != 0 ? std::move(image.src) : std::string();
}

// The "![[inner]]" at `at`: note(name) for a note alone on its line, as the engine embeds one (StandaloneEmbed and
// ParseTarget), picture(name) for a picture or PDF file anywhere.
template <typename Note, typename Picture>
void ReadEmbed(std::string_view text, size_t at, Note& note, Picture& picture) {
    std::string_view line = text.substr(at, ShownFiles::kMaxPlaceBytes);
    line = line.substr(0, line.find('\n'));
    const size_t close = line.find("]]", 3);
    if (close == kNone || close == 3) return;
    const std::string_view inner = line.substr(3, close - 3);
    if (inner.find('[') != kNone || inner.find("%%") != kNone) return;
    std::string_view target = inner.substr(0, inner.find('|'));
    if (!target.empty() && target.back() == '\\') target.remove_suffix(1);
    target = Trim(target);
    const std::string_view name = Trim(target.substr(0, target.find('#')));
    if (name.empty()) return;
    if (!Engine::IsNoteTarget(name)) picture(target);
    else if ((at == 0 || text[at - 1] == '\n') && Trim(line.substr(close + 2)).empty()) note(name);
}

// The target of the link definition whose "]:" is at `at`, when it names a picture: `[logo]: a.png "title"`.
std::string DefinedPicture(std::string_view text, size_t at) {
    const size_t from = at - std::min(at, ShownFiles::kMaxPlaceBytes);
    const size_t before = text.substr(from, at - from).rfind('\n');
    size_t start = before == kNone ? from : from + before + 1;
    if (before == kNone && from != 0) return {};
    for (int indent = 0; indent < 3 && text[start] == ' '; indent++) start++;
    // Not a footnote's text, nor a link with a bracket before.
    if (text[start] != '[' || text[start + 1] == '^' || text.substr(start, at - start).find(']') != kNone) return {};
    std::string_view target = text.substr(at + 2, ShownFiles::kMaxPlaceBytes);
    target = Trim(target.substr(0, target.find('\n')));
    if (IsRemote(target.substr(target.compare(0, 1, "<") == 0))) return {};   // as most are
    std::string source = ImageSourceOf("![](" + std::string(target) + ")");
    return Engine::IsNoteTarget(std::string_view(source).substr(0, source.find('#'))) ? std::string() : source;
}

// The ways to write a picture, by what they begin with: `![`, `<img`, and the `]:` of a definition.
enum class Way : char { Mark, Tag, Definition };

// Calls place(way, at) for each place in `text` that may show a picture or note, `left` at most, a way after the other,
// each forward.
template <typename Place>
void ForEachPlace(std::string_view text, size_t& left, Place&& place) {
    bool references = false;   // `![alt][label]`, `![label]`: only they need the definitions
    for (size_t at = text.find("!["); at != kNone && left > 0; at = text.find("![", at + 2), left--) {
        const std::string_view rest = text.substr(at, ShownFiles::kMaxPlaceBytes);
        const size_t close = rest.find(']');
        const bool inlined = close != kNone && rest.substr(close + 1, 1) == "(";
        references = references || !inlined;
        if (!inlined || !IsRemote(rest.substr(close + 2))) place(Way::Mark, at);   // badges are neither read nor kept
    }
    for (size_t at = text.find('<'); at != kNone && left > 0; at = text.find('<', at + 1)) {
        if (at + 3 >= text.size() || (text[at + 1] | 0x20) != 'i') continue;
        if (Engine::Html::LookupTag(text.substr(at + 1, 3)) != Engine::Html::Tag::Img) continue;
        left--;
        place(Way::Tag, at);
    }
    if (!references) return;
    for (size_t at = text.find("]:"); at != kNone && left > 0; at = text.find("]:", at + 2), left--) place(Way::Definition, at);
}

// Calls note(name) for each note `text` embeds and picture(source) for each picture it shows.
template <typename Note, typename Picture>
void ForEachShown(std::string_view text, bool obsidian, size_t& left, Note&& note, Picture&& picture) {
    Engine::Html::QuoteCache quotes;
    ForEachPlace(text, left, [&](Way way, size_t at) {
        std::string source;
        if (way == Way::Tag) {
            Engine::Html::TagToken token;
            if (Engine::Html::ScanTag(text, at, quotes, token) != 0 && token.tag == Engine::Html::Tag::Img) source = token.src;
        } else if (way == Way::Definition) {
            source = DefinedPicture(text, at);
        } else if (obsidian && text.compare(at, 3, "![[") == 0) {
            ReadEmbed(text, at, note, picture);
        } else {
            source = ImageSourceOf(text.substr(at, ShownFiles::kMaxPlaceBytes));
        }
        if (!source.empty()) picture(source);
    });
}

bool WatchesNotes(const TinyPdf::PdfOptions& options) {
    return options.dialect == TinyPdf::MarkdownDialect::Obsidian && !options.embedsAsLinks;
}

} // namespace

// Looks up what a text and the notes it embeds show, breadth first, as deep and as many bytes as the engine reads
// (EmbedSet's limits).
class ShownFiles::Finder {
public:
    Finder(ShownFiles& shown, const TinyPdf::PdfOptions& options)
        : shown_(shown), options_(options), before_(std::move(shown.files_)), policy_(options) {
        shown.files_.clear();
        shown.pdfs_.clear();
        if (WatchesNotes(options)) vault_ = std::make_unique<Engine::Vault>(options.vaultRoot, options.sourcePath);
    }

    void Find(std::string_view text) {
        Visit(text, options_.sourcePath, 0);
        while (!notes_.empty() && !Full() && left_ > 0 && !Cancelled(options_)) {
            const Note note = std::move(notes_.front());
            notes_.pop_front();
            policy_.SetChapter(note.path);
            Visit(*note.text, note.path, note.depth);
        }
    }

private:
    struct Note {
        std::string path;
        std::shared_ptr<const std::string> text;   // the engine's note cache shares it
        int depth;
    };

    bool Full() const { return shown_.files_.size() >= kMaxFiles; }

    void Visit(std::string_view text, const std::string& path, int depth) {
        const std::string folder(RayoMd::File::ParentOf(std::string_view(path)));
        const std::string resolved =
            vault_ && vault_->Valid() ? Engine::ResolvedPath(folder.empty() ? std::string_view(".") : std::string_view(folder)) : std::string();
        ForEachShown(text, options_.dialect == TinyPdf::MarkdownDialect::Obsidian, left_,
                     [&](std::string_view name) { if (!resolved.empty()) AddNote(name, resolved, depth); },
                     [&](std::string_view source) { AddPicture(source, folder); });
    }

    // Whether `path`, whose stamp is `now`, is new here. A file watched before keeps the stamp it was last seen with.
    bool Watch(const RayoMd::File::Path& path, const RayoMd::File::Stamp& now, bool note) {
        if (Full()) return false;
        const auto same = [&](const File& file) { return file.path == path; };
        if (std::any_of(shown_.files_.begin(), shown_.files_.end(), same)) return false;
        const auto known = std::find_if(before_.begin(), before_.end(), same);
        shown_.files_.push_back({path, known != before_.end() ? known->stamp : now, note});
        return true;
    }

    void AddNote(std::string_view name, const std::string& folder, int depth) {
        if (depth >= Engine::EmbedSet::kMaxDepth || Full()) return;
        std::string path = vault_->Find(folder, name, true);
        if (path.empty()) return;
        // Stamped before it is read: a change after this shows as one.
        const RayoMd::File::Path file = RayoMd::File::PathFromUtf8(path);
        if (!Watch(file, RayoMd::File::StampOf(file), true) || budget_ == 0) return;
        RayoMd::File::FileIdentity identity;
        std::shared_ptr<const std::string> text = vault_->Read(path, budget_, identity);
        if (!text) return;
        budget_ -= std::min(budget_, text->size());
        notes_.push_back({std::move(path), std::move(text), depth + 1});
    }

    void AddPicture(std::string_view written, const std::string& folder) {
        if (IsRemote(written)) return;
        Engine::PdfPageRange range;
        const bool pages = Engine::ReadPdfPageRange(written, range);
        const std::string source(pages ? written.substr(0, range.pathLength) : written);
        std::string key, path;
        RayoMd::File::Stamp stamp;
        RayoMd::File::Path file;
        if (policy_.Resolve(source, key, path, 0, stamp)) {
            file = RayoMd::File::PathFromUtf8(path);
        } else {
            file = Awaited(source, folder);
            if (file.empty()) return;
            stamp = RayoMd::File::StampOf(file);
        }
        Watch(file, stamp, false);
        if ((pages || IsPdfName(source)) && shown_.pdfs_.size() < kMaxFiles) shown_.pdfs_.push_back({std::string(written), file});
    }

    // Where a picture that is not there would be, inside of the document's folder: a script may still draw it.
    static RayoMd::File::Path Awaited(const std::string& source, const std::string& folder) {
        std::string inside = source;
        RayoMd::File::Normalize(inside);
        if (RayoMd::File::RootLength(inside) != 0 || inside.compare(0, 2, "..") == 0 || Engine::IsNetworkOrDevicePath(inside)) return {};
        std::string path = folder;
        RayoMd::File::AppendPath(path, inside);
        RayoMd::File::Path native = RayoMd::File::PathFromUtf8(path);
#ifdef _WIN32
        // Nothing is asked of a share that a link leads to.
        if (Engine::DirectPathHasLink(RayoMd::File::PathFromUtf8(folder), native)) return {};
#endif
        return native;
    }

    ShownFiles& shown_;
    const TinyPdf::PdfOptions& options_;
    const std::vector<File> before_;
    Engine::LocalImagePolicy policy_;
    std::unique_ptr<Engine::Vault> vault_;
    std::deque<Note> notes_;
    size_t budget_ = Engine::EmbedSet::kMaxBytes;
    size_t left_ = kMaxPlaces;   // places, of all the texts
};

void ShownFiles::Clear() {
    key_.clear();
    files_.clear();
    pdfs_.clear();
    faultKnown_ = false;
}

bool ShownFiles::Changed() {
    bool changed = false;
    for (File& file : files_) {
        const RayoMd::File::Stamp now = RayoMd::File::StampOf(file.path);
        if (now == file.stamp) continue;
        file.stamp = now;
        changed = true;
        // What it embeds and shows may be other files now.
        if (file.note) key_.clear();
    }
    if (changed) faultKnown_ = false;
    return changed;
}

void ShownFiles::Update(std::string_view text, const TinyPdf::PdfOptions& options) {
    if (options.sourcePath.empty()) {   // it shows no local file
        Clear();
        return;
    }
    std::string named;
    const auto add = [&named](std::string_view name) { named.append(name) += '\0'; };
    const auto addNote = [&](std::string_view name) {
        named += '[';   // a note is found another way than a picture
        add(name);
    };
    size_t left = kMaxPlaces;
    ForEachShown(text, options.dialect == TinyPdf::MarkdownDialect::Obsidian, left, addNote, add);
    if (named.empty()) {
        Clear();
        return;
    }
    named += options.vaultRoot;
    named += '\0';
    named += options.sourcePath;
    named += options.dialect == TinyPdf::MarkdownDialect::Obsidian ? (options.embedsAsLinks ? 'l' : 'o') : 'g';
    if (named == key_) return;
    key_ = std::move(named);
    faultKnown_ = false;
    Finder(*this, options).Find(text);
    if (Cancelled(options)) key_.clear();
}

const std::string& ShownFiles::PdfFault(const TinyPdf::PdfOptions& options, bool slides) {
    const TinyPdf::Internal::PdfPageRule rule = PdfPictureRule(options);
    if (!faultKnown_ || rule != faultRule_ || slides != faultSlides_) {
        fault_ = PdfPictureFault(pdfs_, rule, slides, options.cancel);
        faultRule_ = rule;
        faultSlides_ = slides;
        faultKnown_ = !Cancelled(options);
    }
    return fault_;
}

} // namespace rgui
