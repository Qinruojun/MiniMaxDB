#pragma once

#include "operators.h"
#include <SQLParser.h>

namespace minimax {
struct Field {
    std::string table;
    Column column;
};
using Fields = std::vector<Field>;

Value literal(const hsql::Expr& expr);
size_t resolve(const Fields& fields, const hsql::Expr& expr);
Predicate bind_predicate(const Fields& fields, const hsql::Expr& expr);
std::function<Value(const Row&)> assignment(const Fields& fields, const hsql::Expr& expr,
                                             const Column& target);
Plan plan_sources(const Storage& storage, const hsql::SelectStatement& stmt, const Fields& fields,
                  size_t split, bool optimize, std::string& description);
}  // namespace minimax
