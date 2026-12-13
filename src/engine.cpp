#include "engine.h"
#include "operators.h"

#include <SQLParser.h>
#include <util/sqlhelper.h>
#include <iostream>
#include <optional>
#include <stdexcept>

namespace minimax {
namespace {
using Error = std::runtime_error;

hsql::SQLParserResult parse(const std::string& sql) {
    if (sql.find('\0') != std::string::npos) throw Error("unexpected NUL in SQL");
    hsql::SQLParserResult result;
    if (!hsql::SQLParser::parse(sql, &result)) throw Error("parser failed");
    if (!result.isValid()) {
        throw Error("SQL at " + std::to_string(result.errorLine() + 1) + ":" +
                    std::to_string(result.errorColumn() + 1) + " " +
                    (result.errorMsg() ? result.errorMsg() : "parse error"));
    }
    return result;
}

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

Result create_table(const Storage& storage, const hsql::CreateStatement& stmt) {
    if (stmt.type != hsql::kCreateTable || stmt.schema || stmt.select || !stmt.columns ||
        stmt.ifNotExists || (stmt.tableConstraints && !stmt.tableConstraints->empty()))
        throw Error("expected CREATE TABLE name (columns) without table constraints");
    Schema schema;
    for (const auto* col : *stmt.columns) {
        for (auto constraint : *col->column_constraints)
            if (constraint != hsql::ConstraintType::NotNull) throw Error("unsupported column constraint");
        if (col->type.data_type == hsql::DataType::INT) {
            schema.push_back({col->name, 0});
        } else if (col->type.data_type == hsql::DataType::VARCHAR && col->type.length > 0) {
            schema.push_back({col->name, static_cast<size_t>(col->type.length)});
        } else throw Error("supported types: INT and VARCHAR(n) with n > 0");
    }
    storage.create(stmt.tableName, std::move(schema));
    return {{}, {}, "CREATE TABLE"};
}

Result insert_row(const Storage& storage, const hsql::InsertStatement& stmt) {
    if (stmt.type != hsql::kInsertValues || stmt.schema || stmt.columns)
        throw Error("expected INSERT INTO table VALUES (...) in schema order");
    Row row;
    for (auto* value : *stmt.values) row.push_back(literal(*value));
    storage.insert(stmt.tableName, row);
    return {{}, {}, "INSERT 1"};
}

struct Field {
    std::string table;
    Column column;
};
using Fields = std::vector<Field>;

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

struct Operand {
    std::optional<size_t> index;
    Value constant;
    bool is_int;
    const Value& get(const Row& row) const { return index ? row.at(*index) : constant; }
};

Operand bind_operand(const Fields& fields, const hsql::Expr& expr) {
    if (expr.type == hsql::kExprColumnRef) {
        auto index = resolve(fields, expr);
        return {index, {}, fields[index].column.is_int()};
    }
    auto value = literal(expr);
    return {std::nullopt, value, std::holds_alternative<int32_t>(value)};
}

Predicate bind_predicate(const Fields& fields, const hsql::Expr& expr) {
    using namespace hsql;
    if (expr.type != kExprOperator || !expr.expr) throw Error("expected a predicate");
    const auto op = expr.opType;
    if (op == kOpNot) {
        auto child = bind_predicate(fields, *expr.expr);
        return [child](const Row& row) { return !child(row); };
    }
    if (!expr.expr2) throw Error("expected a binary predicate");
    if (op == kOpAnd || op == kOpOr) {
        auto left = bind_predicate(fields, *expr.expr);
        auto right = bind_predicate(fields, *expr.expr2);
        return [left, right, op](const Row& row) {
            return op == kOpAnd ? left(row) && right(row) : left(row) || right(row);
        };
    }
    auto left = bind_operand(fields, *expr.expr);
    auto right = bind_operand(fields, *expr.expr2);
    if (left.is_int != right.is_int) throw Error("comparison type mismatch");
    using Compare = bool (*)(const Value&, const Value&);
    Compare compare;
    switch (op) {
        case kOpEquals: compare = [](const Value& a, const Value& b) { return a == b; }; break;
        case kOpNotEquals: compare = [](const Value& a, const Value& b) { return a != b; }; break;
        case kOpLess: compare = [](const Value& a, const Value& b) { return a < b; }; break;
        case kOpLessEq: compare = [](const Value& a, const Value& b) { return a <= b; }; break;
        case kOpGreater: compare = [](const Value& a, const Value& b) { return a > b; }; break;
        case kOpGreaterEq: compare = [](const Value& a, const Value& b) { return a >= b; }; break;
        default: throw Error("unsupported comparison operator");
    }
    return [left, right, compare](const Row& row) { return compare(left.get(row), right.get(row)); };
}

void bind_table(const Storage& storage, const hsql::TableRef& ref, Fields& fields) {
    if (ref.type != hsql::kTableName || ref.schema || (ref.alias && ref.alias->columns))
        throw Error("expected a base table with optional alias");
    const auto qualifier = identifier(ref.getName());
    if (!fields.empty() && fields.front().table == qualifier)
        throw Error("duplicate table qualifier: " + qualifier);
    for (const auto& col : storage.describe(ref.name)) fields.push_back({qualifier, col});
}

std::vector<size_t> bind_projection(const Fields& fields, const hsql::SelectStatement& stmt,
                                    std::vector<std::string>& names) {
    std::vector<size_t> indexes;
    for (auto* expr : *stmt.selectList) {
        if (expr->type == hsql::kExprStar) {
            if (expr->alias) throw Error("cannot alias *");
            const auto table = expr->table ? identifier(expr->table) : "";
            const auto start = indexes.size();
            for (size_t i = 0; i < fields.size(); ++i) {
                if (!table.empty() && table != fields[i].table) continue;
                indexes.push_back(i);
                names.push_back(fields[i].column.name);
            }
            if (indexes.size() == start) throw Error("unknown table qualifier: " + table);
        } else {
            const size_t index = resolve(fields, *expr);
            indexes.push_back(index);
            names.push_back(expr->alias ? identifier(expr->alias) : fields[index].column.name);
        }
    }
    return indexes;
}

Result query(const Storage& storage, const hsql::SelectStatement& stmt) {
    if (!stmt.fromTable || stmt.selectDistinct || stmt.groupBy || stmt.setOperations ||
        stmt.withDescriptions || stmt.limit || stmt.lockings)
        throw Error("expected SELECT columns FROM table [JOIN ... ON ...] [WHERE ...] [ORDER BY ...]");

    Fields fields;
    const auto* join = stmt.fromTable->join;
    const auto* left = join ? join->left : stmt.fromTable;
    bind_table(storage, *left, fields);
    Predicate condition;
    if (join) {
        if (join->type != hsql::kJoinInner || !join->condition || join->namedColumns ||
            stmt.fromTable->alias) throw Error("only INNER JOIN ... ON is supported");
        bind_table(storage, *join->right, fields);
        condition = bind_predicate(fields, *join->condition);
    }
    Predicate where;
    if (stmt.whereClause) where = bind_predicate(fields, *stmt.whereClause);
    Result result;
    auto indexes = bind_projection(fields, stmt, result.columns);
    std::vector<SortKey> keys;
    if (stmt.order) {
        for (const auto* order : *stmt.order) {
            if (order->null_ordering != hsql::Undefined) throw Error("NULL ordering unsupported");
            keys.push_back({resolve(fields, *order->expr), order->type == hsql::kOrderDesc});
        }
    }

    Plan plan = table_scan(storage.scan(left->name));
    if (join) {
        auto right = table_scan(storage.scan(join->right->name));
        plan = nested_loop_join(std::move(plan), std::move(right), std::move(condition));
    }
    if (where) plan = filter(std::move(plan), std::move(where));
    // 先排序再投影，允许 SELECT name FROM student ORDER BY score。
    if (!keys.empty()) plan = sort_rows(std::move(plan), std::move(keys));
    plan = project(std::move(plan), std::move(indexes));
    Row row;
    while (plan->next(row)) result.rows.push_back(std::move(row));
    return result;
}

Result execute_one(const Storage& storage, const hsql::SQLStatement& stmt) {
    if (stmt.hints) throw Error("SQL hints unsupported");
    switch (stmt.type()) {
        case hsql::kStmtCreate: return create_table(storage, static_cast<const hsql::CreateStatement&>(stmt));
        case hsql::kStmtInsert: return insert_row(storage, static_cast<const hsql::InsertStatement&>(stmt));
        case hsql::kStmtSelect: return query(storage, static_cast<const hsql::SelectStatement&>(stmt));
        default: throw Error("supported statements: CREATE TABLE, INSERT VALUES, SELECT");
    }
}
}  // namespace

std::vector<Result> Engine::execute(const std::string& sql) const {
    auto ast = parse(sql);
    std::vector<Result> results;
    for (auto* stmt : ast.getStatements()) results.push_back(execute_one(storage_, *stmt));
    return results;
}

void print_ast(const std::string& sql) {
    auto ast = parse(sql);
    for (auto* stmt : ast.getStatements()) {
        if (stmt->type() == hsql::kStmtCreate) {
            const auto& create = static_cast<const hsql::CreateStatement&>(*stmt);
            if (!create.columns) throw Error("expected a table with column definitions");
            std::cout << "CreateStatement\n\t" << create.tableName << '\n';
            for (const auto* col : *create.columns)
                std::cout << "\t\t" << col->name << " " << col->type << '\n';
        } else if (stmt->type() == hsql::kStmtInsert || stmt->type() == hsql::kStmtSelect) {
            hsql::printStatementInfo(stmt);
        } else throw Error("AST display supports CREATE TABLE, INSERT and SELECT");
    }
}
}  // namespace minimax
