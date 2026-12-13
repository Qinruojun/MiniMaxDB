#include "engine.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace minimax;

namespace {
void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

template<class Action>
void rejects(Action action, const std::string& expected) {
    try {
        action();
    } catch (const std::exception& e) {
        check(std::string(e.what()).find(expected) != std::string::npos,
              "expected '" + expected + "', got '" + e.what() + "'");
        return;
    }
    throw std::runtime_error("expected rejection: " + expected);
}

void storage_test(const fs::path& dir) {
    {
        Storage storage(dir);
        storage.create("log_rows", {{"id", 0}, {"payload", 1000}});
        for (int i = 0; i < 11; ++i)
            storage.insert("log_rows", {i - 5, std::string(1000, char('a' + i))});
        rejects([&] { storage.insert("log_rows", {9, std::string(1001, 'x')}); }, "too long");
        rejects([&] { storage.create("../outside", {{"x", 0}}); }, "invalid identifier");
        rejects([&] { storage.create("wide", {{"x", 4096}}); }, "too wide");
    }
    Storage reopened(dir);
    auto cursor = reopened.scan("log_rows");
    Row row;
    for (int i = 0; i < 11; ++i) {
        check(cursor.next(row), "lost record at page boundary");
        check(row == Row{i - 5, std::string(1000, char('a' + i))}, "record failed round trip");
    }
    check(!cursor.next(row), "unexpected extra record");
    const auto file = dir / "log_rows.tbl";
    check(fs::file_size(file) == 4 * page_size, "expected header and three data pages");
    fs::resize_file(file, fs::file_size(file) - 1);
    rejects([&] { reopened.scan("log_rows"); }, "incomplete page");
}

void query_test(const fs::path& dir) {
    Engine db(dir);
    db.execute("CREATE TABLE t (id INT, name VARCHAR(16));"
               "INSERT INTO t VALUES (-2147483648, '中文');"
               "INSERT INTO t VALUES (0, '');"
               "INSERT INTO t VALUES (2147483647, 'a;b');");
    auto result = db.execute("SELECT name AS label, id FROM T "
                             "WHERE (id < 0 OR id > 5) AND NOT (name = '') ORDER BY id DESC;").at(0);
    check(result.columns == std::vector<std::string>{"label", "id"}, "projection labels");
    check(result.rows == std::vector<Row>{{"a;b", INT32_MAX}, {"中文", INT32_MIN}}, "filter/order");
    check(db.execute("SELECT * FROM t WHERE id < -5;").at(0).rows.size() == 1, "negative literal");
    check(db.execute("SELECT * FROM t WHERE id = 3;").at(0).rows.empty(), "empty filter");
    db.execute("INSERT INTO t VALUES (010, 'decimal');");
    check(db.execute("SELECT id FROM t WHERE name = 'decimal'").at(0).rows == std::vector<Row>{{10}},
          "leading zero must not change the numeric base");

    db.execute("CREATE TABLE a (id INT, n INT); CREATE TABLE b (id INT, n INT);"
               "INSERT INTO a VALUES (1, 2); INSERT INTO a VALUES (1, 1);"
               "INSERT INTO a VALUES (3, 9);");
    const std::string join = "SELECT a.n, b.n FROM a JOIN b ON a.id = b.id ORDER BY a.n, b.n DESC";
    check(db.execute(join).at(0).rows.empty(), "empty join");
    db.execute("INSERT INTO b VALUES (1, 3); INSERT INTO b VALUES (1, 4);");
    check(db.execute(join).at(0).rows == std::vector<Row>{{1,4}, {1,3}, {2,4}, {2,3}},
          "many-to-many join or multi-key sort");
    check(db.execute("SELECT x.* FROM a x JOIN a y ON x.id = y.id WHERE x.n < y.n")
              .at(0).rows == std::vector<Row>{{1,1}}, "self join");
}

void error_test(const fs::path& dir) {
    Engine db(dir);
    db.execute("CREATE TABLE empty_table (id INT);");
    auto bad = [&](const std::string& sql, const std::string& message) {
        rejects([&] { db.execute(sql); }, message);
    };
    bad("SELECT FROM", "SQL at");
    bad("INSERT INTO empty_table VALUES (1) @ invalid", "SQL at");
    bad("INSERT INTO empty_table VALUES (1) 'unfinished", "SQL at");
    bad("INSERT INTO empty_table VALUES (9999999999999999999999)", "SQL at");
    bad("CREATE TABLE invalid (id INT, ID INT)", "duplicate column");
    bad("CREATE TABLE empty_table (x INT)", "already exists");
    bad("SELECT missing FROM empty_table", "unknown column");
    bad("SELECT * FROM empty_table WHERE id = '0'", "type mismatch");
    bad("SELECT id FROM empty_table x JOIN empty_table y ON x.id = y.id", "ambiguous");
    bad("SELECT * FROM absent", "cannot open table");
    bad("INSERT INTO empty_table VALUES (2147483648)", "out of range");
    bad("INSERT INTO empty_table VALUES (-2147483649)", "out of range");
    bad("INSERT INTO empty_table VALUES ('bad')", "type mismatch");
    bad("INSERT INTO empty_table VALUES (1, 2)", "wrong number");
    bad("SELECT DISTINCT id FROM empty_table", "expected SELECT");
    bad("SELECT * FROM empty_table LIMIT 1", "expected SELECT");
    bad("DELETE FROM empty_table", "supported statements");
    check(db.execute("SELECT * FROM empty_table").at(0).rows.empty(), "rejected writes changed table");
}
}  // namespace

int main() {
    char dir[] = "/tmp/minimaxdb-tests-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    try {
        storage_test(dir);
        query_test(dir);
        error_test(dir);
        fs::remove_all(dir);
        std::cout << "storage, queries and error handling passed\n";
    } catch (const std::exception& error) {
        std::cerr << "Failed: " << error.what() << "\nTest data: " << dir << '\n';
        return 1;
    }
}
