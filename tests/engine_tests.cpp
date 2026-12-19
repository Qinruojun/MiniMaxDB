#include "engine.h"

#include <random>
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

void reporting_test(const fs::path& dir) {
    Engine db(dir / "reports");
    auto run = [&](const std::string& sql) { return db.execute(sql).at(0); };
    auto bad = [&](const std::string& sql, const std::string& reason) {
        rejects([&] { run(sql); }, reason);
    };
    db.execute("CREATE TABLE marks (tag VARCHAR(16), points INT);"
               "CREATE TABLE summary (tag VARCHAR(16), n INT);");
    const Value null = std::monostate{};
    check(run("SELECT COUNT(*),SUM(points),AVG(points),MIN(tag),MAX(tag) FROM marks").rows ==
          std::vector<Row>{{int64_t(0),null,null,null,null}}, "empty global group");
    check(run("SELECT tag,COUNT(*) FROM marks GROUP BY tag").rows.empty(), "empty groups");
    bad("SELECT SUM(tag) FROM marks", "INT column");
    bad("SELECT tag FROM marks GROUP BY points", "GROUP BY");
    bad("SELECT points FROM marks GROUP BY points HAVING MIN(tag)>0", "type mismatch");
    bad("SELECT DISTINCT tag FROM marks ORDER BY points", "must be selected");
    db.execute("BEGIN; INSERT INTO marks (points,tag) VALUES (2,'中文');"
               "INSERT INTO marks VALUES ('中文',1); INSERT INTO marks VALUES ('中文',2);"
               "INSERT INTO marks VALUES ('z',2147483647); INSERT INTO marks VALUES ('z',1); COMMIT");
    check(run("SELECT tag, SUM(points) AS total FROM marks GROUP BY tag "
              "HAVING AVG(points)>1.5 AND MIN(points)=1 ORDER BY total DESC").rows ==
          std::vector<Row>{{"z",int64_t(2147483648LL)},{"中文",int64_t(5)}}, "wide sum and HAVING");
    check(run("SELECT AVG(DISTINCT points), COUNT(DISTINCT points) FROM marks WHERE tag LIKE '中_'").rows ==
          std::vector<Row>{{1.5,int64_t(2)}}, "distinct aggregates");
    check(run("SELECT DISTINCT tag AS label FROM marks WHERE points BETWEEN 1 AND 2 "
              "AND tag NOT LIKE 'z%' ORDER BY label LIMIT 1").rows ==
          std::vector<Row>{{"中文"}}, "distinct, like and between");
    check(run("SELECT * FROM marks LIMIT 0").rows.empty(), "limit zero");
    check(run("SELECT tag FROM marks LIMIT 5 OFFSET 7").rows.empty(), "offset past end");
    check(run("SELECT COUNT(*),COUNT(s.n) FROM marks m LEFT JOIN summary s ON m.tag=s.tag").rows ==
          std::vector<Row>{{int64_t(5),int64_t(0)}}, "empty right input");
    check(run("SELECT * FROM marks m LEFT JOIN summary s ON m.tag=s.tag WHERE NOT (s.n>2)").rows.empty(),
          "NOT unknown stays unknown");
    check(run("INSERT INTO summary(n,tag) SELECT COUNT(*),tag FROM marks GROUP BY tag").message ==
          "INSERT 2", "insert select with mapping");
    check(run("SELECT n FROM summary ORDER BY n").rows == std::vector<Row>{{2},{3}}, "insert result");
    check(run("INSERT INTO summary SELECT * FROM summary").message == "INSERT 2", "self insert");
    bad("INSERT INTO summary(tag,tag) VALUES ('x','z')", "duplicate column");
    bad("INSERT INTO summary SELECT tag,SUM(points) FROM marks GROUP BY tag ORDER BY tag DESC", "out of range");
    check(run("SELECT * FROM summary").rows.size() == 4, "partial insert on conversion error");
    db.execute("BEGIN; CREATE TABLE temp_rows (v INT); CREATE INDEX ix ON temp_rows(v)");
    check(run("DESCRIBE temp_rows").rows == std::vector<Row>{{"v","INT","ix"}}, "describe index");
    check(run("SHOW TABLES").rows.size() == 3, "transactional SHOW");
    db.execute("ROLLBACK");
    check(run("SHOW TABLES").rows == std::vector<Row>{{"marks"},{"summary"}}, "rolled back metadata");
    check(run("SHOW COLUMNS marks").rows == std::vector<Row>{{"tag","VARCHAR(16)",null},{"points","INT",null}},
          "show columns");
}

void mutation_test(const fs::path& dir) {
    Engine db(dir, 2);
    db.execute("CREATE TABLE items (id INT, n INT, label VARCHAR(2000));"
               "INSERT INTO items VALUES (1, 2, 'a');"
               "INSERT INTO items VALUES (3, 2147483647, 'b');"
               "INSERT INTO items VALUES (5, 6, 'c');");
    auto file = dir / "items.tbl";
    check(fs::file_size(file) == 2 * page_size, "short VARCHAR should share a page");
    rejects([&] { db.execute("UPDATE items SET n=n+1"); }, "out of range");
    check(db.execute("SELECT n FROM items WHERE id=1").at(0).rows == std::vector<Row>{{2}},
          "failed update changed earlier rows");
    db.execute("UPDATE items SET id=n, n=id WHERE id=1");
    check(db.execute("SELECT n FROM items WHERE id=2").at(0).rows == std::vector<Row>{{1}},
          "assignments must read old values");
    auto updated = db.execute("UPDATE items SET label='" + std::string(2000, 'x') + "'");
    check(updated.at(0).message == "UPDATE 3" && fs::file_size(file) == 3 * page_size,
          "growing rows must spill to another page");
    check(db.execute("DELETE FROM items WHERE n=1").at(0).message == "DELETE 1", "delete count");
    check(fs::file_size(file) == 2 * page_size, "delete should compact pages");
    rejects([&] { db.execute("UPDATE items SET id='bad' WHERE id=0"); }, "type mismatch");
    check(db.execute("DELETE FROM items").at(0).message == "DELETE 2", "delete all");
    check(Engine(dir).execute("SELECT * FROM items").at(0).rows.empty(), "reopen after delete");
}

void index_test(const fs::path& dir) {
    Engine db(dir, 3);
    db.execute("CREATE TABLE scores (id INT, score INT, label VARCHAR(20));"
               "CREATE INDEX ix ON scores (score);");
    check(db.execute("SELECT * FROM scores WHERE score=1").at(0).rows.empty(), "empty index");
    db.execute("INSERT INTO scores VALUES (1, 10, 'aa');"
               "INSERT INTO scores VALUES (2, 10, 'bb');"
               "INSERT INTO scores VALUES (3, -20, 'aa');"
               "CREATE INDEX pk ON scores (id);");
    rejects([&] { db.execute("CREATE INDEX bad_ix ON scores (label)"); }, "INT column");
    rejects([&] { db.execute("CREATE INDEX other ON scores (score)"); }, "already exists");
    auto compare = [&](const std::string& sql, const std::string& expected) {
        auto result = db.execute(sql).at(0);
        check(result.plan.find(expected) != std::string::npos, result.plan);
        auto baseline = Engine(dir, 3, false).execute(sql).at(0);
        check(result.rows == baseline.rows, "different optimized results: " + sql);
    };
    compare("SELECT id FROM scores WHERE -20 < score AND score <= 10 ORDER BY id", "IndexScan");
    compare("SELECT id FROM scores WHERE 10 = score OR id=3 ORDER BY id", "TableScan");
    compare("SELECT id FROM scores WHERE score > 2147483647", "IndexScan");
    compare("SELECT id FROM scores WHERE score < -2147483648", "IndexScan");
    compare("SELECT id FROM scores WHERE score=10 AND label='aa'", "IndexScan");
    compare("SELECT x.id,y.id FROM scores x JOIN scores y ON y.label=x.label AND y.id>x.id "
            "WHERE y.score < 11 AND x.id>0 ORDER BY x.id,y.id", "HashJoin");
    compare("SELECT x.id,y.id FROM scores x JOIN scores y ON x.id<y.id ORDER BY x.id,y.id",
            "NestedLoopJoin");
    db.execute("UPDATE scores SET score=score+1 WHERE id=1");
    compare("SELECT id FROM scores WHERE score=11", "IndexScan");
    db.execute("DELETE FROM scores WHERE id=2");
    compare("SELECT id FROM scores WHERE score=10", "IndexScan");
    db.execute("INSERT INTO scores VALUES (4, 11, 'x')");
    compare("SELECT id FROM scores WHERE score=11 ORDER BY id", "IndexScan");
    auto result = Engine(dir).execute("SELECT id FROM scores WHERE score=11 ORDER BY id").at(0);
    check(result.rows == std::vector<Row>{{1},{4}} && result.plan.find("IndexScan") != std::string::npos,
          "persisted index after restart");
}

void tree_and_cache_test(const fs::path& dir) {
    // 三级树，键 7 横跨多个叶页。叶页 408 项，内部页最多 510 个孩子。
    const auto file = dir / "tree.idx";
    std::vector<IndexEntry> entries;
    for (uint32_t i = 0; i < 210000; ++i)
        entries.push_back({int32_t(i % 100) - 50, {1 + i / 100, uint16_t(i % 100)}});
    BPlusTree::build(file, std::move(entries));
    BufferPool pool(2);
    auto hits = BPlusTree::search(pool, file, {7, 7});
    check(hits.size() == 2100 && hits.front().slot == 57 && hits.back().page == 2100,
          "duplicate keys spanning leaves");
    check(BPlusTree::search(pool, file, {-50, -49}).size() == 4200, "negative range");
    check(BPlusTree::search(pool, file, {50, 60}).empty(), "above max");
    BufferPool cache(2);
    for (size_t page : {0, 1, 0, 2, 0, 1}) cache.read(file, page);
    auto stats = cache.stats();
    check(stats.hits == 2 && stats.misses == 4 && stats.evictions == 2, "LRU order");
}

void legacy_test(const fs::path& dir) {
    // v0.1 定长记录 (id INT, tag VARCHAR(8))，独立构造旧文件。
    Page head{'M','M','D','1',2,0,0,0,2,0,0,'i','d',3,8,0,'t','a','g'};
    Page data{'D','A','T','A',2,0,0,0,1,0,0,0,1,0,'a'};
    data[22] = 2;
    data[26] = 1;
    data[28] = 'b';
    std::ofstream out(dir / "old_rows.tbl", std::ios::binary);
    write_page(out, head);
    write_page(out, data);
    out.close();
    Engine db(dir);
    db.execute("INSERT INTO old_rows VALUES (3, 'c'); CREATE INDEX old_id ON old_rows (id);");
    check(db.execute("SELECT tag FROM old_rows WHERE id=2").at(0).rows == std::vector<Row>{{"b"}},
          "old fixed-width data page");
    db.execute("UPDATE old_rows SET tag='changed' WHERE id=1");
    check(Engine(dir).execute("SELECT tag FROM old_rows ORDER BY id").at(0).rows ==
          std::vector<Row>{{"changed"},{"b"},{"c"}}, "migration after rewrite");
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
    check(db.execute("SELECT DISTINCT id FROM empty_table LIMIT 1")[0].rows.empty(), "empty DISTINCT");
    bad("SELECT id, COUNT(*) FROM empty_table", "GROUP BY");
    bad("SELECT COUNT(DISTINCT *) FROM empty_table", "COUNT");
    bad("DROP TABLE empty_table", "supported statements");
    check(db.execute("SELECT * FROM empty_table").at(0).rows.empty(), "rejected writes changed table");
}
}  // namespace

static fs::path make_test_directory() {
    const auto root = fs::temp_directory_path();
    std::random_device random;
    for (int attempt = 0; attempt < 10; ++attempt) {
        auto path = root / ("minimaxdb-tests-" + std::to_string(random()));
        if (fs::create_directory(path)) return path;
    }
    throw std::runtime_error("could not create a unique test directory");
}

int main() {
    fs::path dir;
    try {
        dir = make_test_directory();
        storage_test(dir);
        query_test(dir);
        reporting_test(dir);
        error_test(dir);
        mutation_test(dir);
        index_test(dir);
        tree_and_cache_test(dir);
        legacy_test(dir);
        fs::remove_all(dir);
        std::cout << "storage, queries and error handling passed\n";
    } catch (const std::exception& error) {
        std::cerr << "Failed: " << error.what() << "\nTest data: " << dir << '\n';
        return 1;
    }
}
