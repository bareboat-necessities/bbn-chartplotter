#pragma once
namespace bbn::chart::detail {
// The piano can also unhide without selecting. That gesture is resolved by the UI.
template <class Quilt, class Stack, class Entry>
void selectChart(Quilt& next, const Stack& entries, const Entry& entry, bool single, bool hide) {
    if (hide) {
        next.hidden.insert(entry.id);
        if (next.reference == entry.id) {
            next.reference.clear();
            next.single = false;
        }
        return;
    }
    next.hidden.erase(entry.id);
    next.reference = entry.id;
    next.single = single;
    if (entry.replaced) {
        for (auto& other : entries)
            if (other.sharedCell == entry.sharedCell)
                next.editions.erase(other.id);
        next.editions.insert(entry.id);
    }
}
} // namespace bbn::chart::detail
