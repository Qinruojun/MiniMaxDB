#pragma once

#include "buffer_pool.h"
#include <vector>

namespace minimax {
struct RowId {
    uint32_t page;
    uint16_t slot;
};

struct IndexEntry {
    int32_t key;
    RowId id;
};

struct KeyRange {
    int64_t low = INT32_MIN;
    int64_t high = INT32_MAX;
};

// 静态 B+ 树。整批构建，内部页保存每个孩子的最大键，叶子按键有序串联。
class BPlusTree {
public:
    static void build(const std::filesystem::path& file, std::vector<IndexEntry> entries);
    static std::vector<RowId> search(BufferPool& pool, const std::filesystem::path& file,
                                     KeyRange range);
};
}  // namespace minimax
