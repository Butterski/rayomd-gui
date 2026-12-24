// SPDX-License-Identifier: Apache-2.0
// Shared immutable values by key, the least recently used dropped beyond a byte budget: what the
// caches of fonts, images and streams keep them in. Safe to use from any number of threads at
// once; a value handed out stays valid as long as its holders keep it, dropped or not.
#pragma once

#include <cstddef>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace rgui::pdf {

template <class Key, class Value, class Hasher>
class LruCache {
public:
    using Shared = std::shared_ptr<const Value>;

    explicit LruCache(size_t budgetBytes) : budget_(budgetBytes) {}
    LruCache(const LruCache&) = delete;
    LruCache& operator=(const LruCache&) = delete;

    // The value of `key`, or nullptr.
    Shared Find(const Key& key) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = map_.find(key);
        if (found == map_.end()) return nullptr;
        lru_.splice(lru_.begin(), lru_, found->second);
        return found->second->value;
    }

    // Keeps `value`, which holds `bytes`, and returns it; or the value another thread kept under
    // `key` first. One bigger than the budget is returned and not kept (`kept`, when given).
    Shared Insert(const Key& key, Shared value, size_t bytes, bool* kept = nullptr) {
        bytes += kOverhead;
        if (kept) *kept = bytes <= budget_;
        if (bytes > budget_) return value;
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = map_.find(key);
        if (found != map_.end()) return found->second->value;
        lru_.push_front(Entry{key, value, bytes});
        map_.emplace(key, lru_.begin());
        bytes_ += bytes;
        while (bytes_ > budget_) {
            bytes_ -= lru_.back().bytes;
            map_.erase(lru_.back().key);
            lru_.pop_back();
        }
        return value;
    }

    size_t Bytes() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return bytes_;
    }
    size_t Count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return map_.size();
    }
    void Clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        map_.clear();
        lru_.clear();
        bytes_ = 0;
    }

private:
    struct Entry {
        Key key;
        Shared value;
        size_t bytes;
    };
    // About what an entry takes besides its value.
    static constexpr size_t kOverhead = 64;

    mutable std::mutex mutex_;
    const size_t budget_;
    size_t bytes_ = 0;
    std::list<Entry> lru_;  // most recent first
    std::unordered_map<Key, typename std::list<Entry>::iterator, Hasher> map_;
};

} // namespace rgui::pdf
