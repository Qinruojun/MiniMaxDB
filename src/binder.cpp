#include "planner.h"
#include <optional>
#include <stdexcept>

namespace minimax {
using Error = std::runtime_error;

Value literal(const hsql::Expr& expr) {
    if (expr.type == hsql::kExprLiteralString) return std::string(expr.name);
    const bool negative = expr.type == hsql::kExprOperator && expr.opType == hsql::kOpUnaryMinus;
    const auto& number = negative ? *expr.expr : expr;
    if (number.type != hsql::kExprLiteralInt || number.isBoolLiteral)
        throw Error("expected an integer or string literal");
    if (number.ival < INT32_MIN || number.ival > int64_t(INT32_MAX) + negative)
        throw Error("INT out of range");
    const auto value = negative ? -number.ival : number.ival;
    if (value > INT32_MAX) throw Error("INT out of range");
    return static_cast<int32_t>(value);
}

// 绑定阶段将列名解析为行内下标。空表上的错误查询也会被拒绝。
size_t resolve(const Fields& fields, const hsql::Expr& expr) {
    if (expr.type != hsql::kExprColumnRef) throw Error("expected column reference");
    const auto name = identifier(expr.name);
    const auto table = expr.table ? identifier(expr.table) : "";
    std::optional<size_t> found;
    for (size_t i = 0; i < fields.size(); ++i) {
        if (!table.empty() && table != fields[i].table) continue;
        if (name != fields[i].column.name) continue;
        if (found) throw Error("ambiguous column: " + name);
        found = i;
    }
    if (!found) throw Error("unknown column: " + (table.empty() ? name : table + "." + name));
    return *found;
}

Operand bind_operand(const Fields& fields, const hsql::Expr& expr) {
    if (expr.type == hsql::kExprColumnRef) {
        auto index = resolve(fields, expr);
        return {index, {}, fields[index].column.is_int()};
    }
    auto value = literal(expr);
    return {std::nullopt, value, std::holds_alternative<int32_t>(value)};
}

namespace {
// SQL 检查条件有真、假、未知三个结果。只有在 WHERE/HAVING 出口才把未知过滤掉。
using Truth = std::optional<bool>;
using Condition = std::function<Truth(const Row&)>;

long double numeric(const Value& v) {
    if (auto p = std::get_if<int32_t>(&v)) return *p;
    if (auto p = std::get_if<int64_t>(&v)) return *p;
    return std::get<double>(v);
}

// '_' 匹配一个 UTF-8 码点，'%' 记住最后一个可扩展的位置。
bool like(const std::string& text, const std::string& pattern) {
    auto advance = [](const std::string& s, size_t pos) {
        ++pos;
        while (pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xc0) == 0x80) ++pos;
        return pos;
    };
    size_t i = 0, j = 0, star = std::string::npos, retry = 0;
    while (i < text.size()) {
        if (j < pattern.size() && pattern[j] == '%') {
            star = ++j;
            retry = i;
            continue;
        }
        if (j < pattern.size()) {
            size_t next = advance(text, i);
            size_t end = advance(pattern, j);
            if (pattern[j] == '_' || text.compare(i, next - i, pattern, j, end - j) == 0) {
                i = next;
                j = end;
                continue;
            }
        }
        if (star == std::string::npos || retry >= text.size()) return false;
        i = retry = advance(text, retry);
        j = star;
    }
    return pattern.find_first_not_of('%', j) == std::string::npos;
}

Condition comparison(Operand left, Operand right, hsql::OperatorType op) {
    using namespace hsql;
    if (left.is_int != right.is_int) throw Error("comparison type mismatch");
    if (op == kOpLike || op == kOpNotLike) {
        if (left.is_int) throw Error("LIKE requires strings");
        return [left, right, op](const Row& row) -> Truth {
            auto a = std::get_if<std::string>(&left.get(row));
            auto b = std::get_if<std::string>(&right.get(row));
            if (!a || !b) return std::nullopt;
            return like(*a, *b) == (op == kOpLike);
        };
    }
    if (op != kOpEquals && op != kOpNotEquals && op != kOpLess && op != kOpLessEq &&
        op != kOpGreater && op != kOpGreaterEq) throw Error("unsupported comparison operator");
    return [left, right, op](const Row& row) -> Truth {
        const auto& a = left.get(row);
        const auto& b = right.get(row);
        if (std::holds_alternative<std::monostate>(a) || std::holds_alternative<std::monostate>(b))
            return std::nullopt;
        const bool equal = left.is_int ? numeric(a) == numeric(b) : a == b;
        const bool less = left.is_int ? numeric(a) < numeric(b) : a < b;
        switch (op) {
            case kOpEquals: return equal;
            case kOpNotEquals: return !equal;
            case kOpLess: return less;
            case kOpLessEq: return less || equal;
            case kOpGreater: return !less && !equal;
            default: return !less;
        }
    };
}

Condition logical(Condition a, Condition b, bool is_or) {
    return [a, b, is_or](const Row& row) -> Truth {
        auto x = a(row);
        if (x && *x == is_or) return is_or;
        auto y = b(row);
        if (y && *y == is_or) return is_or;
        if (!x || !y) return std::nullopt;
        return !is_or;
    };
}

Condition condition(const hsql::Expr& expr, const BindOperand& bind) {
    using namespace hsql;
    if (expr.type != kExprOperator || !expr.expr) throw Error("expected a predicate");
    auto op = expr.opType;
    if (op == kOpNot) {
        auto test = condition(*expr.expr, bind);
        return [test](const Row& row) -> Truth {
            auto value = test(row);
            if (!value) return std::nullopt;
            return !*value;
        };
    }
    if (op == kOpIsNull) {
        auto operand = bind(*expr.expr);
        return [operand](const Row& row) { return std::holds_alternative<std::monostate>(operand.get(row)); };
    }
    if (op == kOpBetween && expr.exprList && expr.exprList->size() == 2) {
        auto column = bind(*expr.expr);
        return logical(comparison(column, bind(*expr.exprList->at(0)), kOpGreaterEq),
                       comparison(column, bind(*expr.exprList->at(1)), kOpLessEq), false);
    }
    if (op == kOpIn && expr.exprList && !expr.exprList->empty()) {
        auto left = bind(*expr.expr);
        std::vector<Condition> tests;
        for (auto* item : *expr.exprList) tests.push_back(comparison(left, bind(*item), kOpEquals));
        return [tests](const Row& row) -> Truth {
            Truth result = false;
            for (const auto& test : tests) {
                auto hit = test(row);
                if (!hit) result = std::nullopt;
                else if (*hit) return true;
            }
            return result;
        };
    }
    if (!expr.expr2) throw Error("expected a binary predicate");
    if (op == kOpAnd || op == kOpOr)
        return logical(condition(*expr.expr, bind), condition(*expr.expr2, bind), op == kOpOr);
    return comparison(bind(*expr.expr), bind(*expr.expr2), op);
}
}  // namespace

Predicate bind_condition(const hsql::Expr& expr, const BindOperand& bind) {
    auto test = condition(expr, bind);
    return [test](const Row& row) { return test(row).value_or(false); };
}

Predicate bind_predicate(const Fields& fields, const hsql::Expr& expr) {
    return bind_condition(expr, [&](const hsql::Expr& e) { return bind_operand(fields, e); });
}

std::function<Value(const Row&)> assignment(const Fields& fields, const hsql::Expr& expr,
                                             const Column& target) {
    using namespace hsql;
    if (expr.type == kExprOperator && (expr.opType == kOpPlus || expr.opType == kOpMinus)) {
        auto left = bind_operand(fields, *expr.expr);
        auto right = bind_operand(fields, *expr.expr2);
        if (!left.is_int || !right.is_int || !target.is_int()) throw Error("type mismatch in SET");
        return [left, right, op = expr.opType](const Row& row) -> Value {
            int64_t a = std::get<int32_t>(left.get(row));
            int64_t b = std::get<int32_t>(right.get(row));
            const auto value = op == kOpPlus ? a + b : a - b;
            if (value < INT32_MIN || value > INT32_MAX) throw Error("INT out of range");
            return static_cast<int32_t>(value);
        };
    }
    auto operand = bind_operand(fields, expr);
    if (target.is_int() != operand.is_int) throw Error("type mismatch in SET");
    if (!operand.index && !operand.is_int && std::get<std::string>(operand.constant).size() > target.max_bytes)
        throw Error("string too long for " + target.name);
    return [operand](const Row& row) { return operand.get(row); };
}

}  // namespace minimax
