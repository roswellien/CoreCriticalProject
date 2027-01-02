#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace cc_mw3_re {

// Remembers which addresses it has seen since the last clear(). It is for work done
// many times a frame: std::unordered_set asks Windows for memory for every new entry
// and gives it all back at the end, while this keeps one table and uses it again.
class PointerSet {
  public:
    // Forgets every address. The table stays; entries of older rounds count as empty.
    void clear() {
        count_ = 0;
        ++round_;
        if (round_ == 0) { // Wrapped around: old entries could look current again.
            std::fill(entries_.begin(), entries_.end(), Entry{});
            round_ = 1;
        }
    }

    // True the first time an address is given since the last clear().
    bool insert(const void *address) {
        // At most half full, so a search always meets an empty entry soon.
        if ((count_ + 1) * 2 > entries_.size())
            grow();
        Entry &entry = find(address);
        if (entry.round == round_)
            return false;
        entry = {address, round_};
        ++count_;
        return true;
    }

  private:
    struct Entry {
        const void *address{};
        std::uint32_t round{}; // Current only when equal to round_.
    };

    // The entry holding the address, or the empty entry where it belongs.
    Entry &find(const void *address) {
        // Addresses of blocks share their low bits; the multiplication spreads the
        // others over the upper half, which chooses the starting entry.
        const auto mixed = std::uint64_t(reinterpret_cast<std::uintptr_t>(address)) *
                           0x9e3779b97f4a7c15ULL;
        const std::size_t last = entries_.size() - 1;
        std::size_t at = std::size_t(mixed >> 32) & last;
        while (entries_[at].round == round_ && entries_[at].address != address)
            at = (at + 1) & last;
        return entries_[at];
    }

    void grow() {
        constexpr std::size_t smallest_table = 64; // Sizes stay powers of two for find().
        std::vector<Entry> old(std::max(smallest_table, entries_.size() * 2));
        old.swap(entries_);
        for (const Entry &entry : old)
            if (entry.round == round_)
                find(entry.address) = entry;
    }

    std::vector<Entry> entries_;
    std::size_t count_{};
    std::uint32_t round_{1};
};

} // namespace cc_mw3_re
