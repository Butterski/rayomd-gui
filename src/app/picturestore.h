// SPDX-License-Identifier: Apache-2.0
// The pictures of the EPUB and DOCX views: decoded, or drawn from their SVG, on threads of their own at
// about the size they are shown, and kept in a budget. The threads start with the first picture.
#pragma once

#include "app/flowpaint.h"
#include "doc/flow.h"
#include "gfx/surface.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace rgui {

class Platform;

class PictureStore final : public app::PictureSource {
public:
    static constexpr size_t kBudget = size_t(128) << 20;

    // `onReady` runs on the UI thread when a picture asked for has come.
    PictureStore(Platform& platform, std::function<void()> onReady);
    ~PictureStore();
    PictureStore(const PictureStore&) = delete;
    PictureStore& operator=(const PictureStore&) = delete;

    // UI thread. A new frame: pictures beyond the budget that the last one did not ask for may go.
    void BeginFrame();
    // The best image there is, which a finer or coarser one may replace when it is ready.
    const gfx::Image* Picture(const doc::Media& media, int width, int height, bool& failed) override;
    // Whether every picture the frame asked for is there as it is wanted.
    bool Settled() const { return missing_ == 0; }

private:
    struct Entry {
        std::list<uint64_t>::iterator place;   // in recent_
        std::shared_ptr<const gfx::Image> image;
        int width = 0;                         // what it was made for
        int height = 0;
        bool failed = false;
        bool pending = false;
        uint64_t frame = 0;
    };
    struct Job {
        uint64_t key = 0;
        std::shared_ptr<const std::string> bytes;
        std::shared_ptr<const std::string> svg;
        int width = 0;
        int height = 0;
        uint8_t turn = 1;   // Media::turn
    };
    // Shared with tasks posted to the UI thread, which may run after this is gone.
    struct Link {
        bool alive = true;
        PictureStore* owner = nullptr;
    };

    void Run();
    void Delivered(const Job& job, std::shared_ptr<const gfx::Image> image);

    Platform& platform_;
    std::function<void()> onReady_;
    std::shared_ptr<Link> link_;
    std::unordered_map<uint64_t, Entry> entries_;   // by Media::key
    std::list<uint64_t> recent_;                    // the most recently asked for first
    size_t bytes_ = 0;
    size_t missing_ = 0;
    uint64_t frame_ = 0;

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> queue_;                         // guarded by mutex_
    bool stop_ = false;                             // guarded by mutex_
    std::vector<std::thread> threads_;
};

} // namespace rgui
