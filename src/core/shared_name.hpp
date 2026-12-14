#pragma once

#include <atomic>
#include <concepts>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace chart {

// An immutable pointer-sized vocabulary ID. Records and individual fields
// can outlive their replay, including when passed to another thread.
class SharedName {
    struct Entry {
        std::atomic<std::size_t> owners{1};
        const std::string text;
        explicit Entry(std::string_view name) : text(name) {}
    };
    Entry* entry_{};
    explicit SharedName(Entry* entry) : entry_(entry) {}
    friend class NameScope;

public:
    SharedName() = default;
    SharedName(std::string_view name);
    SharedName(const char* name) : SharedName(std::string_view(name)) {}
    SharedName(const std::string& name) : SharedName(std::string_view(name)) {}
    SharedName(const SharedName& name) : entry_(name.entry_) {
        if (entry_) entry_->owners.fetch_add(1, std::memory_order_relaxed);
    }
    SharedName(SharedName&& name) noexcept : entry_(std::exchange(name.entry_, nullptr)) {}
    SharedName& operator=(SharedName name) noexcept {
        std::swap(entry_, name.entry_);
        return *this;
    }
    ~SharedName() {
        if (entry_ && entry_->owners.fetch_sub(1, std::memory_order_acq_rel) == 1) delete entry_;
    }

    const std::string& text() const {
        static const std::string empty;
        return entry_ ? entry_->text : empty;
    }
    operator const std::string&() const { return text(); }
    operator std::string_view() const { return text(); }
    const char* c_str() const { return text().c_str(); }
    bool empty() const { return !entry_; }
    void clear() { *this = SharedName{}; }
    std::size_t size() const { return text().size(); }
    bool ends_with(std::string_view suffix) const { return text().ends_with(suffix); }
    std::size_t storageBytes() const {
        return entry_ ? sizeof(Entry) + (text().size() > 15 ? text().capacity() + 1 : 0) : 0;
    }
    bool starts_with(std::string_view prefix) const { return text().starts_with(prefix); }
    std::size_t find(std::string_view part) const { return text().find(part); }
    std::string substr(std::size_t start) const { return text().substr(start); }
    bool operator==(const SharedName& other) const {
        return entry_ == other.entry_ || text() == other.text();
    }
    template<class T> requires std::convertible_to<const T&, std::string_view>
    bool operator==(const T& other) const { return text() == std::string_view(other); }
    friend std::ostream& operator<<(std::ostream& out, const SharedName& name) { return out << name.text(); }
};

// Only construction consults this index. Nested reads restore their caller's
// dictionary. No pointer into the dictionary itself escapes the read scope.
using NameDictionary = std::unordered_map<std::string_view, SharedName>;

class NameScope {
    inline static thread_local NameScope* current_{};
    NameScope* previous_ = current_;
    NameDictionary local_;
    NameDictionary& names_;
    const NameDictionary* catalogue_{};
    friend class SharedName;

public:
    explicit NameScope(const NameDictionary* catalogue = nullptr)
        : names_(local_), catalogue_(catalogue) { current_ = this; }
    explicit NameScope(NameDictionary& names) : names_(names) { current_ = this; }
    NameScope(const NameScope&) = delete;
    NameScope& operator=(const NameScope&) = delete;
    ~NameScope() { current_ = previous_; }
};

inline SharedName::SharedName(std::string_view name) {
    if (name.empty()) return;
    if (auto* scope = NameScope::current_) {
        auto& names = scope->names_;
        if (const auto it = names.find(name); it != names.end()) {
            *this = it->second;
            return;
        }
        if (scope->catalogue_) {
            const auto fixed = scope->catalogue_->find(name);
            if (fixed != scope->catalogue_->end()) {
                *this = fixed->second;
                return;
            }
        }
        // Bound reader overhead for datasets with mostly unique extension names.
        if (names.size() < 4096 && name.size() <= 256) {
            SharedName value(new Entry(name));
            const std::string_view key = value.text();
            *this = names.emplace(key, std::move(value)).first->second;
            return;
        }
    }
    entry_ = new Entry(name);
}

} // namespace chart
