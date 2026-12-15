// Copyright (c) 2026 Mikhail Grushinskiy
#include "enc/storage_symbols.hpp"
#include "enc/feature_model.hpp"

#include <array>
#include <stdexcept>

namespace chart::storage {
namespace {
struct Entry {
    Symbol id;
    std::string_view name;
};
constexpr Entry symbols[]{
#include "enc/storage_symbols.inc"
};

constexpr unsigned hash(std::string_view name) {
    unsigned result = 2166136261u;
    for (unsigned char ch : name) result = (result ^ ch) * 16777619u;
    return result;
}

// Both lookup tables live in read-only storage. Numeric IDs do not depend
// on insertion order or the implementation of a library hash function.
struct Index {
    std::array<std::string_view, firstExtension> byId{};
    std::array<Symbol, 2048> slots{};

    consteval Index() {
        for (auto [id, name] : symbols) {
            if (!id || id >= byId.size() || byId[id].data()) throw "Invalid storage ID";
            byId[id] = name;
            auto slot = hash(name) % slots.size();
            while (slots[slot]) {
                if (byId[slots[slot]] == name) throw "Duplicate storage symbol";
                slot = (slot + 1) % slots.size();
            }
            slots[slot] = id;
        }
    }
};
constexpr Index index;

void checkId(Symbol id) {
    // A zero-length spelling is valid, an unassigned slot has no data.
    if (id >= index.byId.size() || !index.byId[id].data()) throw std::runtime_error("Invalid chart vocabulary ID");
}
} // namespace

Symbol symbol(std::string_view name) {
    auto slot = hash(name) % index.slots.size();
    while (const auto id = index.slots[slot]) {
        if (index.byId[id] == name) return id;
        slot = (slot + 1) % index.slots.size();
    }
    return 0;
}

std::string_view spelling(Symbol id) {
    checkId(id);
    return index.byId[id];
}

SharedName sharedName(Symbol id) {
    checkId(id);
    // Resolve the fixed vocabulary once. Reuse the crosswalk's entries and
    // never retain arbitrary names from a dataset in this process-wide table.
    static const auto fixed = [] {
        FeatureVocabulary vocabulary;
        std::array<SharedName, firstExtension> table;
        for (const auto& entry : symbols) table[entry.id] = entry.name;
        return table;
    }();
    return fixed[id];
}
} // namespace chart::storage
