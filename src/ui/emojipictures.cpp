// SPDX-License-Identifier: Apache-2.0
#include "ui/emojipictures.h"

#include "common/exact_math.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace rgui::ui {
namespace {

// An entry's own memory, about.
constexpr size_t kEntryBytes = 256;

std::atomic<uint64_t> g_nextImage{uint64_t(1) << 41};   // ids of its images, apart from every other source's

int Round(double value) { return static_cast<int>(RayoMd::ExactMath::Floor(value + 0.5)); }

uint32_t In64ths(float pixels) {
    return pixels > 0 ? static_cast<uint32_t>(Round(static_cast<double>(std::min(pixels, 65536.0f)) * 64)) : 0;
}

} // namespace

size_t EmojiPictures::KeyHash::operator()(const Key& key) const {
    const uint64_t sizes = static_cast<uint64_t>(key.em64) << 32 | key.room64;
    const uint64_t hash = Fnv1a64(key.emoji, sizes * 0x9E3779B97F4A7C15ull);
    return hash ^ hash >> 32;
}

size_t EmojiPictures::Cost(const Entry& entry) { return kEntryBytes + gfx::HeldBytes(entry.picture.image.pixels); }

EmojiPictures::EmojiPictures(Post post, std::function<void()> onReady, std::function<void()> onMissing)
    : post_(std::move(post)), link_(std::make_shared<Link>()) {
    link_->onReady = std::move(onReady);
    link_->onMissing = std::move(onMissing);
}

EmojiPictures::~EmojiPictures() {
    link_->alive = false;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
}

void EmojiPictures::BeginFrame() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        came_.swap(drawn_);
    }
    for (Drawn& drawn : came_) {
        const auto found = entries_.find({drawn.wanted.emoji, drawn.wanted.em64, drawn.wanted.room64});
        // Gone meanwhile, or there: one that was done while a frame asked for it is drawn twice.
        if (found == entries_.end() || found->second->state != Entry::State::Asked) continue;
        Entry& entry = *found->second;
        const size_t before = Cost(entry);
        entry.picture = std::move(drawn.picture);
        entry.state = Entry::State::Here;
        if (!drawn.drawn || bytes_ - before + Cost(entry) > 2 * kBudget) {
            entry.picture = {};
            entry.state = Entry::State::None;
        }
        bytes_ += Cost(entry) - before;
    }
    came_.clear();
    for (auto it = entries_.begin(); bytes_ > kBudget && it != entries_.end();) {
        if (it->second->frame == frame_) {
            ++it;
            continue;
        }
        bytes_ -= Cost(*it->second);
        it = entries_.erase(it);
    }
    frame_++;
}

void EmojiPictures::EndFrame() {
    settled_ = wanted_.empty();
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        // Only what this frame shows is still to be drawn, from its top on.
        queue_.clear();
        for (size_t i = wanted_.size(); i-- > 0;) {
            if (!(wanted_[i] == drawing_)) queue_.push_back(std::move(wanted_[i]));
        }
    }
    wanted_.clear();
    if (settled_) return;
    if (!thread_.joinable()) thread_ = std::thread([this] { Run(); });
    wake_.notify_one();
}

bool EmojiPictures::Draw(DisplayList& list, std::string_view emoji, float x, float baseline, float em, float room, uint32_t color) {
    const Key key{emoji, In64ths(em), In64ths(room)};
    auto found = entries_.find(key);
    if (found == entries_.end()) {
        auto made = std::make_unique<Entry>();
        made->emoji = emoji;
        bytes_ += Cost(*made);
        const Key kept{made->emoji, key.em64, key.room64};
        found = entries_.emplace(kept, std::move(made)).first;
    }
    Entry& entry = *found->second;
    if (entry.state == Entry::State::Asked && entry.frame != frame_) wanted_.push_back({entry.emoji, key.em64, key.room64});
    entry.frame = frame_;
    if (entry.state != Entry::State::Here) return entry.state == Entry::State::Asked;
    const text::EmojiFace::Picture& picture = entry.picture;
    list.DrawImage(picture.image, {static_cast<float>(Round(x) + picture.left), static_cast<float>(Round(baseline) + picture.top),
                                   static_cast<float>(picture.width), static_cast<float>(picture.height)}, static_cast<uint8_t>(color >> 24));
    return true;
}

void EmojiPictures::Tell(std::function<void()> Link::* what) {
    post_([link = link_, what] {
        if (link->alive) (*link.*what)();
    });
}

void EmojiPictures::Run() {
    const std::unique_ptr<text::EmojiFace> face = text::EmojiFace::Open();
    if (face == nullptr) {
        Tell(&Link::onMissing);
        return;
    }
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this] { return stop_ || !queue_.empty(); });
        if (stop_) return;
        drawing_ = std::move(queue_.back());
        queue_.pop_back();
        Drawn drawn;
        drawn.wanted = drawing_;
        lock.unlock();
        drawn.drawn = face->Draw(drawn.wanted.emoji, static_cast<float>(drawn.wanted.em64) / 64, static_cast<float>(drawn.wanted.room64) / 64, drawn.picture, &stop_);
        drawn.picture.image.id = g_nextImage.fetch_add(1, std::memory_order_relaxed);
        lock.lock();
        drawing_ = {};
        drawn_.push_back(std::move(drawn));
        // Those that come before the next frame begins come with it.
        if (drawn_.size() > 1) continue;
        lock.unlock();
        Tell(&Link::onReady);
        lock.lock();
    }
}

} // namespace rgui::ui
