// SPDX-License-Identifier: Apache-2.0
// The pictures of the emoji a window shows: drawn on a thread of their own, which the first emoji starts, at the size they
// are shown in, and kept within a budget. An emoji whose picture has not come yet is left out of the frame, and a frame is
// asked for when it has. The UI thread neither opens the font nor draws.
#pragma once

#include "text/emoji.h"
#include "ui/displaylist.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace rgui::ui {

class EmojiPictures {
public:
    // Of pictures the last frame did not show, and twice that of all: what is beyond is text.
    static constexpr size_t kBudget = size_t(32) << 20;

    // `post` runs a task on the UI thread, where `onReady` then tells that pictures came and `onMissing` that the system has no
    // font for them (once; the thread has ended).
    using Post = std::function<void(std::function<void()>)>;
    EmojiPictures(Post post, std::function<void()> onReady, std::function<void()> onMissing);
    ~EmojiPictures();
    EmojiPictures(const EmojiPictures&) = delete;
    EmojiPictures& operator=(const EmojiPictures&) = delete;

    // UI thread. Around whatever draws emoji for a frame. The pictures in its display list stay until the next one begins.
    void BeginFrame();
    void EndFrame();
    // Draws `emoji` (all of text::EmojiLength), its pen at (x, baseline) device pixels, `em` of them to the em, as opaque as
    // `color`, that of the text around it. With a `room` in the middle of so many pixels, and no wider. False for one the font
    // does not have: its first character is to be drawn as text.
    bool Draw(DisplayList& list, std::string_view emoji, float x, float baseline, float em, float room, uint32_t color);
    // Whether every picture the last frame asked for is there.
    bool Settled() const { return settled_; }
    size_t Bytes() const { return bytes_; }

private:
    struct Wanted {
        std::string emoji;
        uint32_t em64 = 0;      // 1/64 px
        uint32_t room64 = 0;
        uint32_t ink = 0;       // the key's
        uint32_t color = 0;     // of the text, opaque
        bool operator==(const Wanted& o) const { return em64 == o.em64 && room64 == o.room64 && ink == o.ink && emoji == o.emoji; }
    };
    // The same, looked up without a copy.
    struct Key {
        std::string_view emoji;
        uint32_t em64;
        uint32_t room64;
        uint32_t ink;           // the text's colour, opaque, for a picture that has it; 0 for any other, and until that is known
        bool operator==(const Key& o) const { return em64 == o.em64 && room64 == o.room64 && ink == o.ink && emoji == o.emoji; }
    };
    struct KeyHash {
        size_t operator()(const Key& key) const;
    };
    struct Entry {
        std::string emoji;      // the key's
        text::EmojiFace::Picture picture;
        uint64_t frame = 0;     // the last that asked for it
        // Inked: there is a picture for each colour of text, under keys of their own.
        enum class State : uint8_t { Asked, Here, None, Inked } state = State::Asked;
    };
    struct Drawn {
        Wanted wanted;
        text::EmojiFace::Picture picture;
        bool drawn = false;
    };
    // Shared with tasks posted to the UI thread, which may run after this is gone.
    struct Link {
        bool alive = true;
        std::function<void()> onReady, onMissing;
    };

    static size_t Cost(const Entry& entry);
    // The entry of `key`, made if there is none.
    Entry& At(const Key& key);
    void Run();
    void Tell(std::function<void()> Link::* what);

    const Post post_;
    const std::shared_ptr<Link> link_;

    // UI thread.
    std::unordered_map<Key, std::unique_ptr<Entry>, KeyHash> entries_;
    std::vector<Wanted> wanted_;            // by this frame, and not there
    bool settled_ = true;
    std::vector<Drawn> came_;
    size_t bytes_ = 0;                      // of the entries
    uint64_t frame_ = 0;

    std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<Wanted> queue_;             // the three guarded by mutex_; the queue's end comes first
    Wanted drawing_;                        // what the thread is at
    std::vector<Drawn> drawn_;
    std::atomic<bool> stop_{false};         // set under mutex_; the thread looks between two glyphs too
    std::thread thread_;
};

} // namespace rgui::ui
