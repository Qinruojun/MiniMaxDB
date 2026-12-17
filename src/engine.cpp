#include "engine.h"
#include "planner.h"

#include <SQLParser.h>
#include <util/sqlhelper.h>
#include <iostream>
#include <map>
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

Result execute_create(const Storage& storage, const hsql::CreateStatement& stmt) {
    if (stmt.type == hsql::kCreateIndex) {
        if (!stmt.indexName || stmt.ifNotExists || !stmt.indexColumns || stmt.indexColumns->size() != 1)
            throw Error("expected CREATE INDEX name ON table (integer_column)");
        storage.create_index(stmt.tableName, stmt.indexName, stmt.indexColumns->front());
        return {{}, {}, "CREATE INDEX"};
    }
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

Fields table_fields(const Storage& storage, const std::string& table) {
    Fields fields;
    for (const auto& col : storage.describe(table)) fields.push_back({identifier(table), col});
    return fields;
}

Predicate match_rows(const Fields& fields, const hsql::Expr* where) {
    if (where) return bind_predicate(fields, *where);
    return [](const Row&) { return true; };
}

Result update_rows(const Storage& storage, const hsql::UpdateStatement& stmt) {
    if (stmt.table->schema) throw Error("schema names unsupported");
    const auto table = identifier(stmt.table->name);
    auto fields = table_fields(storage, table);
    std::map<size_t, std::function<Value(const Row&)>> assignments;
    for (const auto* clause : *stmt.updates) {
        const auto name = identifier(clause->column);
        size_t i = 0;
        while (i < fields.size() && fields[i].column.name != name) ++i;
        if (i == fields.size()) throw Error("unknown column: " + name);
        if (assignments.count(i)) throw Error("duplicate assignment: " + name);
        assignments[i] = assignment(fields, *clause->value, fields[i].column);
    }
    auto changed = storage.rewrite(table, match_rows(fields, stmt.where), [&](Row& row) {
        const Row old = row;  // 所有赋值读取同一份旧行，支持 SET a=b, b=a。
        for (const auto& [index, evaluate] : assignments) row[index] = evaluate(old);
    });
    return {{}, {}, "UPDATE " + std::to_string(changed)};
}

Result delete_rows(const Storage& storage, const hsql::DeleteStatement& stmt) {
    if (stmt.schema) throw Error("schema names unsupported");
    auto fields = table_fields(storage, stmt.tableName);
    auto changed = storage.rewrite(stmt.tableName, match_rows(fields, stmt.expr), {});
    return {{}, {}, "DELETE " + std::to_string(changed)};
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

Result query(const Storage& storage, const hsql::SelectStatement& stmt, bool optimize) {
    if (!stmt.fromTable || stmt.selectDistinct || stmt.groupBy || stmt.setOperations ||
        stmt.withDescriptions || stmt.limit || stmt.lockings)
        throw Error("expected SELECT columns FROM table [JOIN ... ON ...] [WHERE ...] [ORDER BY ...]");

    Fields fields;
    const auto* join = stmt.fromTable->join;
    const auto* left = join ? join->left : stmt.fromTable;
    bind_table(storage, *left, fields);
    const size_t split = fields.size();
    if (join) {
        if (join->type != hsql::kJoinInner || !join->condition || join->namedColumns ||
            stmt.fromTable->alias) throw Error("only INNER JOIN ... ON is supported");
        bind_table(storage, *join->right, fields);
    }
    Result result;
    auto indexes = bind_projection(fields, stmt, result.columns);
    std::vector<SortKey> keys;
    if (stmt.order) {
        for (const auto* order : *stmt.order) {
            if (order->null_ordering != hsql::Undefined) throw Error("NULL ordering unsupported");
            keys.push_back({resolve(fields, *order->expr), order->type == hsql::kOrderDesc});
        }
    }

    Plan plan = plan_sources(storage, stmt, fields, split, optimize, result.plan);
    // 排序键可以是未出现在投影列表中的列。
    if (!keys.empty()) {
        plan = sort_rows(std::move(plan), std::move(keys));
        result.plan += " -> Sort";
    }
    plan = project(std::move(plan), std::move(indexes));
    result.plan += " -> Project";
    Row row;
    while (plan->next(row)) result.rows.push_back(std::move(row));
    return result;
}

Result execute_one(const Storage& storage, const hsql::SQLStatement& stmt, bool optimize) {
    switch (stmt.type()) {
        case hsql::kStmtCreate: return execute_create(storage, static_cast<const hsql::CreateStatement&>(stmt));
        case hsql::kStmtInsert: return insert_row(storage, static_cast<const hsql::InsertStatement&>(stmt));
        case hsql::kStmtSelect: return query(storage, static_cast<const hsql::SelectStatement&>(stmt), optimize);
        case hsql::kStmtUpdate: return update_rows(storage, static_cast<const hsql::UpdateStatement&>(stmt));
        case hsql::kStmtDelete: return delete_rows(storage, static_cast<const hsql::DeleteStatement&>(stmt));
        default: throw Error("supported statements: CREATE TABLE/INDEX, INSERT VALUES, UPDATE, DELETE, SELECT");
    }
}
}  // namespace

std::vector<Result> Engine::execute(const std::string& sql) {
    try {
        auto ast = parse(sql);
        std::vector<Result> results;
        for (auto* stmt : ast.getStatements()) {
            if (stmt->hints) throw Error("SQL hints unsupported");
            const auto* tx = stmt->type() == hsql::kStmtTransaction
                ? static_cast<const hsql::TransactionStatement*>(stmt) : nullptr;
            if (failed_ && (!tx || tx->command != hsql::kRollbackTransaction))
                throw Error("transaction aborted; use ROLLBACK");
            if (tx) {
                const auto command = tx->command;
                if (command == hsql::kRollbackTransaction) {
                    rollback();
                    results.push_back({{}, {}, "ROLLBACK"});
                    continue;
                }
                if (command == hsql::kBeginTransaction) {
                    begin();
                    results.push_back({{}, {}, "BEGIN"});
                } else if (command == hsql::kCommitTransaction) {
                    commit();
                    results.push_back({{}, {}, "COMMIT"});
                } else throw Error("unknown transaction command");
            } else {
                results.push_back(run(stmt->type() == hsql::kStmtSelect, [&](const Storage& view) {
                    return execute_one(view, *stmt, optimize_);
                }));
            }
        }
        return results;
    } catch (...) {
        failed_ = in_transaction();
        throw;
    }
}

void print_ast(const std::string& sql) {
    auto ast = parse(sql);
    for (auto* stmt : ast.getStatements()) {
        if (stmt->type() == hsql::kStmtCreate) {
            const auto& create = static_cast<const hsql::CreateStatement&>(*stmt);
            if (create.type == hsql::kCreateIndex) {
                std::cout << "CreateIndex\n\t" << create.tableName << '\n';
                for (const auto* name : *create.indexColumns) std::cout << "\t\t" << name << '\n';
                continue;
            }
            if (!create.columns) throw Error("expected a table with column definitions");
            std::cout << "CreateStatement\n\t" << create.tableName << '\n';
            for (const auto* col : *create.columns)
                std::cout << "\t\t" << col->name << " " << col->type << '\n';
        } else if (stmt->type() == hsql::kStmtInsert || stmt->type() == hsql::kStmtSelect ||
                   stmt->type() == hsql::kStmtTransaction) {
            hsql::printStatementInfo(stmt);
        } else if (stmt->type() == hsql::kStmtUpdate) {
            const auto& update = static_cast<const hsql::UpdateStatement&>(*stmt);
            std::cout << "UpdateStatement\n\t" << update.table->name << '\n';
            for (auto* clause : *update.updates) {
                std::cout << "\tSET " << clause->column << '\n';
                hsql::printExpression(clause->value, 2);
            }
            if (update.where) hsql::printExpression(update.where, 1);
        } else if (stmt->type() == hsql::kStmtDelete) {
            const auto& del = static_cast<const hsql::DeleteStatement&>(*stmt);
            std::cout << "DeleteStatement\n\t" << del.tableName << '\n';
            if (del.expr) hsql::printExpression(del.expr, 1);
        } else throw Error("unsupported AST display");
    }
}
}  // namespace minimax
