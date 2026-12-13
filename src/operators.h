#pragma once

#include "storage.h"
#include <functional>
#include <memory>

namespace minimax {
// 每次 next 只交付一行，算子对象持有游标及中间状态，析构时释放。
struct Operator {
    virtual ~Operator() = default;
    virtual bool next(Row& row) = 0;
};

using Plan = std::unique_ptr<Operator>;
using Predicate = std::function<bool(const Row&)>;
struct SortKey {
    size_t column;
    bool descending;
};

Plan table_scan(Cursor cursor);
Plan filter(Plan source, Predicate predicate);
Plan project(Plan source, std::vector<size_t> indexes);
Plan nested_loop_join(Plan left, Plan right, Predicate condition);
Plan sort_rows(Plan source, std::vector<SortKey> keys);
}  // namespace minimax
