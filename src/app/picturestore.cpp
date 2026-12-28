// SPDX-License-Identifier: Apache-2.0
#include "app/picturestore.h"

#include "app/platform.h"
#include "core/form_raster.h"
#include "core/svg.h"
#include "doc/pictures.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace rgui {
namespace {

constexpr int kThreads = 2;

// The SVG drawn at the size asked for; false when the engine does not draw it.
bool DrawSvg(const std::string& svg, int width, int height, gfx::Image& image) {
    const TinyPdf::PdfOptions options;
    TinyPdf::Internal::FormRasterizer rasterizer(options);
    TinyPdf::Internal::SvgForm form;
    RayoMd::Raster::Image drawn;
    if (!TinyPdf::Internal::ConvertSvg(svg, rasterizer.Host(), form) || !rasterizer.DrawPixels(form, width, height, drawn)) return false;
    image.width = drawn.width;
    image.height = drawn.height;
    image.opaque = drawn.opaque;
    image.pixels = std::move(drawn.pixels);
    return true;
}

std::atomic<uint64_t> g_nextImage{uint64_t(1) << 40};   // ids of its images, apart from every other source's

} // namespace

PictureStore::PictureStore(Platform& platform, std::function<void()> onReady)
    : platform_(platform), onReady_(std::move(onReady)), link_(std::make_shared<Link>()) {
    link_->owner = this;
}

PictureStore::~PictureStore() {
    link_->alive = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
        queue_.clear();
    }
    wake_.notify_all();
    for (std::thread& thread : threads_) thread.join();
}

void PictureStore::BeginFrame() {
    for (auto it = recent_.end(); bytes_ > kBudget && it != recent_.begin();) {
        --it;
        const auto found = entries_.find(*it);
        Entry& entry = found->second;
        if (entry.frame == frame_ || entry.pending || !entry.image) continue;
        bytes_ -= gfx::HeldBytes(entry.image->pixels);
        entries_.erase(found);
        it = recent_.erase(it);
    }
    frame_++;
    missing_ = 0;
}

const gfx::Image* PictureStore::Picture(const doc::Media& media, int width, int height, bool& failed) {
    failed = false;
    if (width < 1 || height < 1 || media.key == 0 || (!media.bytes && !media.svg)) {
        failed = media.key == 0;
        return nullptr;
    }
    const auto added = entries_.emplace(media.key, Entry());
    Entry& entry = added.first->second;
    if (added.second) {
        recent_.push_front(media.key);
        entry.place = recent_.begin();
    } else {
        recent_.splice(recent_.begin(), recent_, entry.place);
    }
    entry.frame = frame_;
    if (entry.failed) {
        failed = true;
        return nullptr;
    }
    // A vector picture is drawn at the very size; a raster one serves until it is stretched, or more than
    // twice too fine for a smooth reduction.
    const bool vector = media.svg != nullptr || doc::TypeOf(*media.bytes) == doc::PictureType::Svg;
    const bool fits = entry.image && (vector ? entry.width == width && entry.height == height
                                             : (width <= entry.width || entry.image->width < entry.width) && width * 2 > entry.width);
    if (!fits) {
        missing_++;
        if (!entry.pending) {
            entry.pending = true;
            Job job;
            job.key = media.key;
            job.svg = media.svg;
            job.bytes = media.bytes;
            job.width = width;
            job.height = height;
            job.turn = media.turn;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                queue_.push_back(std::move(job));
            }
            if (threads_.empty()) {
                for (int i = 0; i < kThreads; i++) threads_.emplace_back([this] { Run(); });
            }
            wake_.notify_one();
        }
    }
    return entry.image.get();
}

void PictureStore::Run() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stop_ || !queue_.empty(); });
            if (stop_) return;
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        gfx::Image image;
        const std::shared_ptr<const std::string>& vector =
            job.svg ? job.svg : doc::TypeOf(*job.bytes) == doc::PictureType::Svg ? job.bytes : job.svg;
        const bool drawn = vector ? DrawSvg(*vector, job.width, job.height, image) || (job.svg && job.bytes && doc::DecodePicture(*job.bytes, job.width, job.height, image))
                                  : doc::DecodePicture(*job.bytes, job.width, job.height, image, job.turn);
        std::shared_ptr<const gfx::Image> made;
        if (drawn) {
            image.id = g_nextImage.fetch_add(1, std::memory_order_relaxed);
            made = std::make_shared<const gfx::Image>(std::move(image));
        }
        platform_.PostToUi([link = link_, job = std::move(job), made = std::move(made)]() mutable {
            if (link->alive) link->owner->Delivered(job, std::move(made));
        });
    }
}

void PictureStore::Delivered(const Job& job, std::shared_ptr<const gfx::Image> image) {
    const auto found = entries_.find(job.key);
    if (found == entries_.end()) return;
    Entry& entry = found->second;
    entry.pending = false;
    if (entry.image) bytes_ -= gfx::HeldBytes(entry.image->pixels);
    entry.failed = !image;
    entry.image = std::move(image);
    entry.width = job.width;
    entry.height = job.height;
    if (entry.image) bytes_ += gfx::HeldBytes(entry.image->pixels);
    if (onReady_) onReady_();
}

} // namespace rgui
