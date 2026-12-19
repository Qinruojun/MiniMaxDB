#pragma once

#include "operators.h"
#include <SQLParser.h>

namespace minimax {
struct Field {
    std::string table;
    Column column;
};
using Fields = std::vector<Field>;

struct Operand {
    std::optional<size_t> index;
    Value constant;
    bool is_int; // 数值类型（包括 AVG 的浮点结果）
    const Value& get(const Row& row) const { return index ? row.at(*index) : constant; }
};
using BindOperand = std::function<Operand(const hsql::Expr&)>;
Predicate bind_condition(const hsql::Expr& expr, const BindOperand& bind);
Value literal(const hsql::Expr& expr);
size_t resolve(const Fields& fields, const hsql::Expr& expr);
Predicate bind_predicate(const Fields& fields, const hsql::Expr& expr);
std::function<Value(const Row&)> assignment(const Fields& fields, const hsql::Expr& expr,
                                             const Column& target);
Plan plan_sources(const Storage& storage, const hsql::SelectStatement& stmt, const Fields& fields,
                  size_t split, bool optimize, std::string& description);
}  // namespace minimax
