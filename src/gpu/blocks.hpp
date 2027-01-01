#pragma once

// A bake's memory, in blocks: one that needs more than there is has blocks added, and none is freed for it. (Freeing takes some
// drivers a quarter of a millisecond a megabyte, and may hold up everything else that calls them.)

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace patina::gpu {

struct Place {
    uint32_t block = 0;
    uint64_t offset = 0;
};

// Where each piece of memory goes: in the first block with room for it behind what is there. What was taken since a mark can be
// given back, all at once.
class Blocks {
public:
    // What was asked for, to be asked again of other blocks (Missing).
    struct Asked {
        enum What { Take, Mark, FreeSince } what;
        uint64_t bytes = 0, align = 0;   // (FreeSince: `bytes` is the mark)
    };

    // `sizes`: the blocks there are. `least`: how big one added is at least (0: none can be).
    Blocks(std::vector<uint64_t> sizes, uint64_t least) : m_sizes(std::move(sizes)), m_tops(m_sizes.size()), m_least(least) { }

    Place take(uint64_t bytes, uint64_t align) {
        m_asked.push_back({Asked::Take, bytes, align});
        for (uint32_t b = 0; b < m_sizes.size(); ++b)
            if (const uint64_t at = (m_tops[b] + align - 1) / align * align; at + bytes <= m_sizes[b]) {
                m_tops[b] = at + bytes;
                return {b, at};
            }
        if (!m_least)
            throw std::logic_error("a bake that asks for more memory than it said");
        m_sizes.push_back(std::max(m_least, (bytes + 0xfffff) & ~uint64_t(0xfffff)));
        m_tops.push_back(bytes);
        return {static_cast<uint32_t>(m_sizes.size() - 1), 0};
    }
    uint64_t mark() {
        m_asked.push_back({Asked::Mark});
        m_marks.push_back(m_tops);
        return m_marks.size() - 1;
    }
    void freeSince(uint64_t mark) {
        m_asked.push_back({Asked::FreeSince, mark});
        m_tops = m_marks[mark];
        m_tops.resize(m_sizes.size());
    }

    const std::vector<uint64_t>& sizes() const { return m_sizes; }
    std::vector<Asked>& asked() { return m_asked; }

    // The sizes of the blocks to add to `have` for all of it to have room.
    static std::vector<uint64_t> Missing(const std::vector<Asked>& asked, const std::vector<uint64_t>& have, uint64_t least) {
        Blocks b(have, least);
        for (const Asked& a : asked)
            if (a.what == Asked::Take)
                b.take(a.bytes, a.align);
            else if (a.what == Asked::Mark)
                b.mark();
            else
                b.freeSince(a.bytes);
        return {b.m_sizes.begin() + static_cast<ptrdiff_t>(have.size()), b.m_sizes.end()};
    }

private:
    std::vector<uint64_t> m_sizes, m_tops;
    uint64_t m_least;
    std::vector<std::vector<uint64_t>> m_marks;
    std::vector<Asked> m_asked;
};

} // namespace patina::gpu
