#include "engine.h"

#include <future>
#include <iostream>
#include <random>
#include <stdexcept>
#ifndef _WIN32
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace minimax;

namespace {
struct TestDir {
    fs::path path;
    TestDir() {
        do {
            path = fs::temp_directory_path() / ("minimax-tx-" + std::to_string(std::random_device{}()));
        } while (!fs::create_directory(path));
    }
    ~TestDir() { fs::remove_all(path); }
};

void check(bool condition, const std::string& what) {
    if (!condition) throw std::runtime_error(what);
}

template<class Fn>
void rejects(Fn fn, const std::string& reason) {
    try {
        fn();
    } catch (const std::exception& e) {
        check(std::string(e.what()).find(reason) != std::string::npos, e.what());
        return;
    }
    throw std::runtime_error("expected error: " + reason);
}

int value(Engine& db, const std::string& table) {
    auto result = db.execute("SELECT n FROM " + table).at(0);
    check(result.rows.size() == 1, "expected one row in " + table);
    return std::get<int32_t>(result.rows.at(0).at(0));
}

void setup(Engine& db) {
    db.execute("BEGIN TRANSACTION; CREATE TABLE a (n INT); CREATE TABLE b (n INT);"
               "INSERT INTO a VALUES (100); INSERT INTO b VALUES (20);"
               "CREATE INDEX ix ON a (n); COMMIT TRANSACTION;");
}

void isolation() {
    TestDir dir;
    Engine a(dir.path), b(dir.path);
    setup(a);
    check(fs::exists(dir.path / "a.tbl.ix.idx"), "CREATE INDEX did not publish tree");
    check(value(b, "a") == 100, "other session did not see commit");
    a.execute("BEGIN; UPDATE a SET n=n-1; CREATE TABLE c (n INT)");
    check(value(a, "a") == 99 && value(b, "a") == 100, "private write leaked");
    rejects([&] { b.execute("SELECT * FROM c"); }, "cannot open");
    a.execute("ROLLBACK TRANSACTION");
    rejects([&] { a.execute("SELECT * FROM c"); }, "cannot open");
    check(value(a, "a") == 100, "rollback");
    a.execute("BEGIN; DELETE FROM a");
    Engine observer(dir.path);
    check(value(observer, "a") == 100 && a.execute("SELECT * FROM a")[0].rows.empty(),
          "new session removed a live workspace");
    rejects([&] { a.execute("SELECT FROM"); }, "SQL at");
    rejects([&] { a.execute("SELECT * FROM a"); }, "aborted");
    a.execute("ROLLBACK; BEGIN; DELETE FROM a");
    rejects([&] { a.execute("SELECT bad FROM a"); }, "unknown column");
    rejects([&] { a.execute("COMMIT"); }, "aborted");
    a.execute("ROLLBACK");
    rejects([&] { a.execute("ROLLBACK"); }, "no active");
    a.execute("BEGIN");
    rejects([&] { a.execute("BEGIN"); }, "already active");
    a.execute("ROLLBACK");
    {
        Engine abandoned(dir.path);
        abandoned.execute("BEGIN; DELETE FROM a");
    }
    const std::string lookup = "SELECT n FROM a WHERE n=100";
    check(b.execute(lookup)[0].rows.size() == 1, "initial index");
    a.execute("BEGIN");
    b.execute("BEGIN; UPDATE a SET n=90; UPDATE b SET n=30; COMMIT");
    check(a.execute(lookup)[0].rows.size() == 1 && value(a, "b") == 20, "snapshot changed");
    a.execute("COMMIT");
    check(a.execute(lookup)[0].rows.empty() && value(a, "b") == 30, "stale page or index");

    // 发生冲突时，连同另一张表的改动一起放弃。
    a.execute("BEGIN; UPDATE a SET n=88; DELETE FROM b");
    b.execute("UPDATE a SET n=89");
    rejects([&] { a.execute("COMMIT"); }, "write conflict");
    check(!a.in_transaction() && value(a, "a") == 89 && value(a, "b") == 30, "partial conflict");
    a.execute("BEGIN; UPDATE a SET n=80");
    b.execute("BEGIN; UPDATE b SET n=40; COMMIT");
    a.execute("COMMIT");
    check(value(b, "a") == 80 && value(a, "b") == 40, "disjoint writes");
    a.execute("BEGIN; CREATE TABLE c (n INT)");
    b.execute("CREATE TABLE c (n INT)");
    rejects([&] { a.execute("COMMIT"); }, "write conflict");
    a.execute("BEGIN; UPDATE a SET n=0 WHERE n=999");
    b.execute("UPDATE a SET n=81");
    a.execute("COMMIT");
    check(value(a, "a") == 81, "zero-match UPDATE entered write set");
}


void row_conflicts() {
    TestDir dir;
    Engine a(dir.path), b(dir.path);
    a.execute("BEGIN; CREATE TABLE t (id INT, n INT); INSERT INTO t VALUES (1,10);"
              "INSERT INTO t VALUES (2,20); INSERT INTO t VALUES (3,30);"
              "CREATE INDEX ix ON t (n); COMMIT");
    auto rows = [&](Engine& e) { return e.execute("SELECT * FROM t ORDER BY id,n")[0].rows; };

    a.execute("BEGIN; UPDATE t SET n=n+1 WHERE id=2");
    b.execute("BEGIN; UPDATE t SET n=n+1 WHERE id=1; COMMIT");
    check(rows(a) == std::vector<Row>{{1,10},{2,21},{3,30}}, "old snapshot lost");
    a.execute("COMMIT");
    check(rows(b) == std::vector<Row>{{1,11},{2,21},{3,30}}, "same table disjoint updates");
    check(b.execute("SELECT id FROM t WHERE n=21")[0].rows == std::vector<Row>{{2}}, "merged index");

    a.execute("BEGIN; DELETE FROM t WHERE id=1; UPDATE t SET n=n+1 WHERE id=3;"
              "INSERT INTO t VALUES (4,40); UPDATE t SET n=n+1 WHERE id=4");
    b.execute("BEGIN; UPDATE t SET n=22 WHERE id=2; INSERT INTO t VALUES (3,30); COMMIT");
    a.execute("COMMIT");
    check(rows(b) == std::vector<Row>{{2,22},{3,30},{3,31},{4,41}},
          "merge by identity, including duplicate values");

    a.execute("BEGIN; UPDATE t SET n=99 WHERE id=4");
    b.execute("DELETE FROM t WHERE id=2");
    a.execute("COMMIT");
    check(rows(b) == std::vector<Row>{{3,30},{3,31},{4,99}}, "compaction changed identity");
    a.execute("BEGIN; DELETE FROM t WHERE id=3");
    b.execute("UPDATE t SET n=n+1 WHERE id=3; UPDATE t SET n=n-1 WHERE id=3");
    rejects([&]{ a.execute("COMMIT"); }, "write conflict");
    a.execute("BEGIN; UPDATE t SET n=77 WHERE id=4");
    b.execute("DELETE FROM t WHERE id=4; INSERT INTO t VALUES (4,99)");
    rejects([&]{ a.execute("COMMIT"); }, "write conflict");
    a.execute("BEGIN; INSERT INTO t VALUES (5,50)");
    b.execute("CREATE INDEX pk ON t (id)");
    rejects([&]{ a.execute("COMMIT"); }, "write conflict");
    a.execute("BEGIN; INSERT INTO t VALUES (5,50)");
    b.execute("INSERT INTO t VALUES (6,60)");
    a.execute("COMMIT");
    check(rows(b) == std::vector<Row>{{3,30},{3,31},{4,99},{5,50},{6,60}}, "concurrent inserts");
}

void copy_and_log() {
    TestDir dir;
    Engine a(dir.path), b(dir.path);
    a.execute("BEGIN; CREATE TABLE wide (id INT, payload VARCHAR(3000))");
    const auto text = std::string(3000, 'x');
    for (int i = 0; i < 32; ++i)
        a.execute("INSERT INTO wide VALUES (" + std::to_string(i) + ",'" + text + "')");
    a.execute("COMMIT");
    const auto table = dir.path / "wide.tbl";
    a.execute("BEGIN");
    bool shared = false;
    for (const auto& entry : fs::directory_iterator(dir.path / ".minimax")) {
        if (entry.is_directory() && fs::exists(entry.path() / "wide.tbl"))
            shared = fs::equivalent(table, entry.path() / "wide.tbl");
    }
    check(shared, "read snapshot copied table");
    a.execute("INSERT INTO wide VALUES (999,'private'); CREATE INDEX ix ON wide (id)");
    check(b.execute("SELECT id FROM wide WHERE id=999")[0].rows.empty(), "shared INSERT leaked");
    check(b.execute("SELECT id FROM wide WHERE id=1")[0].plan.find("IndexScan") == std::string::npos,
          "shared CREATE INDEX leaked");
    a.execute("ROLLBACK");
    a.execute("BEGIN; CREATE INDEX ix ON wide (id)");
    check(b.execute("SELECT id FROM wide WHERE id=1")[0].plan.find("IndexScan") == std::string::npos,
          "index header leaked from snapshot");
    a.execute("ROLLBACK");
    auto before = a.wal_bytes();
    a.execute("UPDATE wide SET id=100 WHERE id=10");
    auto bytes = a.wal_bytes() - before;
    check(bytes < 2 * page_size, "WAL logged unchanged pages");
    std::cout << "wide.tbl=" << fs::file_size(table) << " wal_bytes=" << bytes << '\n';
}

void concurrent_increment() {
    TestDir dir;
    Engine db(dir.path);
    setup(db);
    std::vector<std::future<void>> tasks;
    for (int i = 0; i < 4; ++i) {
        tasks.emplace_back(std::async(std::launch::async, [&] {
            Engine worker(dir.path);
            for (int j = 0; j < 10; ++j) worker.execute("UPDATE a SET n=n+1");
        }));
    }
    for (auto& task : tasks) task.get();
    check(value(db, "a") == 140, "lost concurrent increment");
}

#if defined(MINIMAX_TESTING) && !defined(_WIN32)
void crash(const fs::path& dir, wal::Stage stop) {
    auto pid = fork();
    check(pid >= 0, "fork failed");
    if (!pid) {
        static auto target = stop;
        wal::on_stage = [](wal::Stage stage) {
            if (stage == target) kill(getpid(), SIGKILL);
        };
        Engine writer(dir);
        writer.execute("BEGIN; UPDATE a SET n=n-10; UPDATE b SET n=n+10; COMMIT");
        _exit(1);
    }
    int status = 0;
    check(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) &&
          WTERMSIG(status) == SIGKILL, "child missed crash point");
}

void recovery() {
    for (auto stage : {wal::Stage::BeforePublish, wal::Stage::Published,
                       wal::Stage::InstalledData, wal::Stage::InstalledTable}) {
        TestDir dir;
        Engine reader(dir.path);
        setup(reader);
        check(reader.execute("SELECT n FROM a WHERE n=100")[0].rows.size() == 1, "prime cache");
        crash(dir.path, stage);
        const bool committed = stage != wal::Stage::BeforePublish;
        check(value(reader, "a") == (committed ? 90 : 100), "live session recovery");
        Engine reopened(dir.path);
        check(value(reopened, "a") + value(reopened, "b") == 120, "torn transfer");
        check(reopened.execute("SELECT n FROM a WHERE n=90")[0].rows.size() ==
              (committed ? 1u : 0u), "stale index after recovery");
        for (const auto& entry : fs::directory_iterator(dir.path / ".minimax")) {
            const auto name = entry.path().filename();
            check(name == "versions" || name == "lock" || name == "a.rows" || name == "b.rows", "orphaned " + name.string());
        }
    }
    TestDir dir;
    Engine db(dir.path);
    setup(db);
    crash(dir.path, wal::Stage::Published);
    auto file = dir.path / ".minimax" / "wal";
    fs::resize_file(file, fs::file_size(file) - 1);
    rejects([&] { Engine broken(dir.path); }, "checksum");
    check(fs::exists(file), "damaged WAL discarded");
}
#endif
}  // namespace

int main() {
    try {
        isolation();
        row_conflicts();
        copy_and_log();
        concurrent_increment();
#if defined(MINIMAX_TESTING) && !defined(_WIN32)
        recovery();
#endif
        std::cout << "transaction tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
