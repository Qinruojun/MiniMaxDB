#include "btree.h"

#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace minimax {
namespace {
constexpr size_t header = 12;
constexpr size_t leaf_width = 10;   // INT + page + slot
constexpr size_t branch_width = 8;  // 子树最大键 + 子页号
constexpr size_t leaf_capacity = (page_size - header) / leaf_width;
constexpr size_t fanout = (page_size - header) / branch_width;
struct Child {
    int32_t maximum;
    uint32_t page;
};
}  // namespace

void BPlusTree::build(const std::filesystem::path& file, std::vector<IndexEntry> entries) {
    std::stable_sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        return a.key < b.key;
    });
    std::ofstream output(file, std::ios::binary);
    std::vector<Child> level;
    uint32_t number = 0;
    // 空表也有一个空根叶页。页号从 0 开始，0 作为末叶的后继标记。
    size_t first = 0;
    do {
        const size_t count = std::min(leaf_capacity, entries.size() - first);
        Page page{'L','E','A','F'};
        write_uint(page.data() + 4, count, 4);
        if (first + count < entries.size()) write_uint(page.data() + 8, number + 1, 4);
        for (size_t i = 0; i < count; ++i) {
            const auto& entry = entries[first + i];
            auto* dest = page.data() + header + i * leaf_width;
            write_uint(dest, entry.key, 4);
            write_uint(dest + 4, entry.id.page, 4);
            write_uint(dest + 8, entry.id.slot, 2);
        }
        first += count;
        write_page(output, page);
        level.push_back({count ? entries[first - 1].key : 0, number++});
    } while (first < entries.size());

    while (level.size() > 1) {
        std::vector<Child> parents;
        const size_t groups = (level.size() + fanout - 1) / fanout;
        for (size_t g = 0; g < groups; ++g) {
            // 均分子页，避免末尾只剩一个孩子。
            const auto begin = g * level.size() / groups;
            const auto end = (g + 1) * level.size() / groups;
            Page page{'N','O','D','E'};
            write_uint(page.data() + 4, end - begin, 4);
            for (size_t i = begin; i < end; ++i) {
                auto* dest = page.data() + header + (i - begin) * branch_width;
                write_uint(dest, level[i].maximum, 4);
                write_uint(dest + 4, level[i].page, 4);
            }
            write_page(output, page);
            parents.push_back({level[end - 1].maximum, number++});
        }
        level = std::move(parents);
    }
    output.close();
    if (!output) throw std::runtime_error("cannot write index");
}

std::vector<RowId> BPlusTree::search(BufferPool& pool, const std::filesystem::path& file,
                                     KeyRange range) {
    std::vector<RowId> result;
    if (range.low > range.high) return result;
    const auto bytes = std::filesystem::file_size(file);
    if (!bytes || bytes % page_size) throw std::runtime_error("invalid index size");
    size_t number = bytes / page_size - 1;
    Page page = pool.read(file, number);
    while (std::equal(page.begin(), page.begin() + 4, "NODE")) {
        const auto count = read_uint(page.data() + 4, 4);
        if (!count || count > fanout) throw std::runtime_error("invalid index branch");
        // 取第一个最大键 >= 下界的子页，重复键跨叶时也能从最左边开始。
        size_t lo = 0, hi = count;
        while (lo < hi) {
            const auto mid = (lo + hi) / 2;
            if (read_int(page.data() + header + mid * branch_width) < range.low) lo = mid + 1;
            else hi = mid;
        }
        if (lo == count) return result;
        auto child = read_uint(page.data() + header + lo * branch_width + 4, 4);
        if (child >= number) throw std::runtime_error("invalid index child");
        number = child;
        page = pool.read(file, number);
    }
    for (;;) {
        const auto count = read_uint(page.data() + 4, 4);
        if (!std::equal(page.begin(), page.begin() + 4, "LEAF") || count > leaf_capacity)
            throw std::runtime_error("invalid index leaf");
        for (size_t i = 0; i < count; ++i) {
            const auto* entry = page.data() + header + i * leaf_width;
            const auto key = read_int(entry);
            if (key > range.high) return result;
            if (key >= range.low)
                result.push_back({read_uint(entry + 4, 4), uint16_t(read_uint(entry + 8, 2))});
        }
        const auto next = read_uint(page.data() + 8, 4);
        if (!next) return result;
        if (next != number + 1 || next >= bytes / page_size)
            throw std::runtime_error("invalid index leaf link");
        number = next;
        page = pool.read(file, number);
    }
}
}  // namespace minimax
