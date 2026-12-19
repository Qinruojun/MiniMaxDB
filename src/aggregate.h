#pragma once

#include "planner.h"

namespace minimax {
struct Aggregate {
    std::string function;
    std::optional<size_t> column;
    bool distinct;
    std::string label;
};

// 聚合后的行先放分组键，再放 SELECT、HAVING 和 ORDER BY 需要的聚合值。
class Grouping {
public:
    Grouping(const Fields& fields, const hsql::SelectStatement& stmt);
    bool active() const { return active_; }
    size_t bind(const hsql::Expr& expr);
    std::string label(size_t index) const;
    Plan apply(Plan input, std::string& plan) const;
private:
    Operand operand(const hsql::Expr& expr);
    const Fields& fields_;
    bool active_ = false;
    std::vector<size_t> keys_;
    std::vector<Aggregate> functions_;
    Predicate having_;
};
}  // namespace minimax
