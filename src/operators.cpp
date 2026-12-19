#include "operators.h"

#include <algorithm>
#include <unordered_map>

namespace minimax {
namespace {
class TableScan final : public Operator {
public:
    explicit TableScan(Cursor cursor) : cursor_(std::move(cursor)) {}
    bool next(Row& row) override { return cursor_.next(row); }
private:
    Cursor cursor_;
};

class Filter final : public Operator {
public:
    Filter(Plan source, Predicate test) : source_(std::move(source)), test_(std::move(test)) {}
    bool next(Row& row) override {
        while (source_->next(row))
            if (test_(row)) return true;
        return false;
    }
private:
    Plan source_;
    Predicate test_;
};

class Project final : public Operator {
public:
    Project(Plan source, std::vector<size_t> indexes)
        : source_(std::move(source)), indexes_(std::move(indexes)) {}
    bool next(Row& row) override {
        Row input;
        if (!source_->next(input)) return false;
        row.clear();
        for (auto index : indexes_) row.push_back(input.at(index));
        return true;
    }
private:
    Plan source_;
    std::vector<size_t> indexes_;
};

std::vector<Row> collect(Plan source) {
    std::vector<Row> rows;
    Row row;
    while (source->next(row)) rows.push_back(std::move(row));
    return rows;
}

class NestedLoopJoin final : public Operator {
public:
    NestedLoopJoin(Plan left, Plan right, Predicate condition, size_t outer_width = 0)
        : left_(std::move(left)), right_(collect(std::move(right))),
          condition_(std::move(condition)), pos_(right_.size()), outer_width_(outer_width) {}

    bool next(Row& row) override {
        for (;;) {
            if (pos_ == right_.size()) {
                if (unmatched_) {
                    unmatched_ = false;
                    row = current_;
                    row.resize(row.size() + outer_width_, std::monostate{});
                    return true;
                }
                if (!left_->next(current_)) return false;
                pos_ = 0;
                unmatched_ = outer_width_ != 0;
                if (right_.empty()) continue;
            }
            const auto& other = right_[pos_++];
            row = current_;
            row.insert(row.end(), other.begin(), other.end());
            if (condition_(row)) {
                unmatched_ = false;
                return true;
            }
        }
    }
private:
    Plan left_;
    std::vector<Row> right_;
    Predicate condition_;
    Row current_;
    size_t pos_;
    size_t outer_width_;
    bool unmatched_ = false;
};

class HashJoin final : public Operator {
public:
    HashJoin(Plan left, Plan right, size_t left_key, size_t right_key, Predicate condition)
        : left_(std::move(left)), key_(left_key), condition_(std::move(condition)) {
        Row row;
        while (right->next(row)) buckets_[row.at(right_key)].push_back(std::move(row));
    }

    bool next(Row& row) override {
        for (;;) {
            // 一个桶保存同键的所有右行，输出后从当前桶的下一个位置继续。
            while (bucket_ && pos_ < bucket_->size()) {
                const auto& match = bucket_->at(pos_++);
                row = current_;
                row.insert(row.end(), match.begin(), match.end());
                if (condition_(row)) return true;
            }
            if (!left_->next(current_)) return false;
            const auto it = buckets_.find(current_.at(key_));
            bucket_ = it == buckets_.end() ? nullptr : &it->second;
            pos_ = 0;
        }
    }

private:
    Plan left_;
    size_t key_;
    Predicate condition_;
    std::unordered_map<Value, std::vector<Row>> buckets_;
    const std::vector<Row>* bucket_ = nullptr;
    size_t pos_ = 0;
    Row current_;
};

class Sort final : public Operator {
public:
    Sort(Plan source, const std::vector<SortKey>& keys) : rows_(collect(std::move(source))) {
        std::stable_sort(rows_.begin(), rows_.end(), [&](const Row& a, const Row& b) {
            for (auto [index, descending] : keys) {
                if (a.at(index) != b.at(index))
                    return descending ? a[index] > b[index] : a[index] < b[index];
            }
            return false;
        });
    }
    bool next(Row& row) override {
        if (pos_ == rows_.size()) return false;
        row = std::move(rows_[pos_++]);
        return true;
    }
private:
    std::vector<Row> rows_;
    size_t pos_ = 0;
};
}  // namespace

Plan table_scan(Cursor cursor) {
    return std::make_unique<TableScan>(std::move(cursor));
}

Plan filter(Plan source, Predicate predicate) {
    return std::make_unique<Filter>(std::move(source), std::move(predicate));
}

Plan project(Plan source, std::vector<size_t> indexes) {
    return std::make_unique<Project>(std::move(source), std::move(indexes));
}

Plan nested_loop_join(Plan left, Plan right, Predicate condition) {
    return std::make_unique<NestedLoopJoin>(std::move(left), std::move(right), std::move(condition));
}

Plan left_join(Plan left, Plan right, size_t width, Predicate condition) {
    return std::make_unique<NestedLoopJoin>(std::move(left), std::move(right), std::move(condition), width);
}

Plan hash_join(Plan left, Plan right, size_t left_key, size_t right_key, Predicate condition) {
    return std::make_unique<HashJoin>(std::move(left), std::move(right), left_key, right_key,
                                      std::move(condition));
}

Plan sort_rows(Plan source, std::vector<SortKey> keys) {
    return std::make_unique<Sort>(std::move(source), keys);
}
}  // namespace minimax
