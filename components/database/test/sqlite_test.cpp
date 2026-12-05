#include "openember/database/sqlite.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <thread>
namespace d = openember::database;
void Check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Reject(const std::function<void()>& action, std::optional<d::ErrorCode> code = {}) {
    try { action(); } catch (const d::Error& e) { Check(!code || e.Code() == *code, "wrong error category"); return; }
    throw std::runtime_error("invalid database operation accepted");
}
std::int64_t Scalar(d::Sqlite& db, const std::string& sql) {
    auto s = db.Prepare(sql); Check(s.Step(), "missing scalar row"); return s.Int64(0);
}
int main(int argc, char** argv) {
    try {
        Check(argc == 3, "test case and directory required");
        const std::string name = argv[1];
        const auto directory = std::filesystem::path(argv[2]) / ("sqlite-" + name);
        if (name == "crash_writer") {
            auto db = d::Sqlite::Open(argv[2]);
            db.Execute("CREATE TABLE t(n INTEGER)");
            { auto tx = db.Begin(); db.Execute("INSERT INTO t VALUES(1)"); tx.Commit(); }
            auto tx = db.Begin(); db.Execute("INSERT INTO t VALUES(2)");
            std::_Exit(0); // Bypass all C++ and SQLite cleanup.
        }
        std::filesystem::create_directories(directory);
        struct Cleanup { std::filesystem::path p; ~Cleanup() { std::filesystem::remove_all(p); } } cleanup{directory};
        const auto path = (directory / "state" / "app.db").string();
        auto db = d::Sqlite::Open(path);
        if (name == "values") {
            db.Execute("CREATE TABLE t(i INTEGER, f REAL, t TEXT, b BLOB, n, e TEXT, z BLOB)");
            const std::string binary("a\0'\xff", 4);
            { auto s = db.Prepare("INSERT INTO t VALUES(:i,?,?,?,?,?,?)");
              s.Bind(s.ParameterIndex(":i"), std::numeric_limits<std::int64_t>::max()).Bind(2, .25)
               .Bind(3, binary).BindBlob(4, binary).Bind(5, nullptr).Bind(6, std::string_view{}).BindBlob(7, {});
              Check(!s.Step() && db.Changes() == 1 && db.LastInsertRowId() == 1, "insert failed"); }
            auto reopened = d::Sqlite::Open(path);
            auto q = reopened.Prepare("SELECT * FROM t"); Check(q.ColumnCount() == 7 && q.ColumnName(0) == "i", "column metadata");
            Reject([&] { q.Int64(0); }, d::ErrorCode::Misuse);
            Check(q.Step() && q.Int64(0) == std::numeric_limits<std::int64_t>::max() && q.Double(1) == .25 &&
                  q.Text(2) == binary && q.Type(3) == d::ColumnType::Blob, "typed values");
            const auto blob = q.Blob(3);
            Check(std::string(blob.begin(), blob.end()) == binary && q.IsNull(4) && q.Text(5).empty() &&
                  q.Type(5) == d::ColumnType::Text && q.Blob(6).empty() && q.Type(6) == d::ColumnType::Blob, "NULL/empty/binary semantics");
            Reject([&] { q.Text(0); }, d::ErrorCode::Misuse);
            Reject([&] { q.Int64(1); }, d::ErrorCode::Misuse);
            Reject([&] { q.Int64(-1); }); Reject([&] { q.Text(7); });
            Check(!q.Step(), "extra row"); Reject([&] { q.Step(); }, d::ErrorCode::Misuse);
        } else if (name == "statements") {
            db.Execute("CREATE TABLE t(n INTEGER UNIQUE, s TEXT)");
            auto s = db.Prepare("INSERT INTO t VALUES(?,?)");
            s.Bind(1, 1).Bind(2, "'); DROP TABLE t; --"); Check(!s.Step(), "insert");
            Reject([&] { s.Step(); }, d::ErrorCode::Misuse);
            s.Reset(); s.Bind(1, 1); Reject([&] { s.Step(); }, d::ErrorCode::Constraint);
            s.Reset(); s.Bind(1, 2).Bind(2, "ok"); Check(!s.Step(), "reuse after constraint");
            Check(Scalar(db, "SELECT count(*) FROM t") == 2, "bind injection/duplicate execution");
            Reject([&] { db.Prepare("INSERT INTO t VALUES(3,'a'); INSERT INTO t VALUES(4,'b')"); }, d::ErrorCode::InvalidArgument);
            Reject([&] { db.Prepare(std::string("SELECT 1\0; SELECT 2", 19)); });
            auto q = db.Prepare("SELECT ?; -- trailing comment\n /* another comment */");
            Reject([&] { q.Bind(2, 1); }); Reject([&] { q.ParameterIndex(":missing"); });
            Reject([&] { q.Bind(1, std::numeric_limits<std::uint64_t>::max()); });
            Reject([&] { q.Bind(1, std::numeric_limits<double>::quiet_NaN()); });
            q.Bind(1, -3); Check(q.Step() && q.Int64(0) == -3, "valid bind after rejected input");
        } else if (name == "transactions") {
            db.Execute("CREATE TABLE t(n INTEGER UNIQUE)");
            { auto tx = db.Begin(); db.Execute("INSERT INTO t VALUES(1)"); }
            Check(Scalar(db, "SELECT count(*) FROM t") == 0, "destructor did not roll back");
            try { auto tx = db.Begin(); db.Execute("INSERT INTO t VALUES(2)"); throw std::runtime_error("product failure"); } catch (...) {}
            Check(Scalar(db, "SELECT count(*) FROM t") == 0, "exception did not roll back");
            { auto tx = db.Begin(); Reject([&] { db.Begin(); }, d::ErrorCode::Misuse); db.Execute("INSERT INTO t VALUES(3)"); tx.Commit(); Reject([&] { tx.Commit(); }); }
            Reject([&] { db.Execute("BEGIN"); }); Reject([&] { db.ExecuteScript("SAVEPOINT s"); });
            Check(Scalar(db, "SELECT n FROM t") == 3, "commit failed");
        } else if (name == "migrations") {
            const std::vector<d::Migration> first{{1, "CREATE TABLE t(n INTEGER); INSERT INTO t VALUES(1);"}};
            db.Migrate(first); db.Migrate(first); Check(db.SchemaVersion() == 1 && Scalar(db, "SELECT count(*) FROM t") == 1, "non-idempotent migration");
            Reject([&] { db.Migrate({first[0], {2, "CREATE TABLE later(n); INSERT INTO absent VALUES(1);"}}); });
            Check(db.SchemaVersion() == 1 && Scalar(db, "SELECT count(*) FROM sqlite_master WHERE name='later'") == 0, "failed migration partially committed");
            db.Migrate({first[0], {2, "ALTER TABLE t ADD COLUMN name TEXT"}});
            Reject([&] { db.Migrate(first); }, d::ErrorCode::Misuse);
            Reject([&] { db.Migrate({{2, "SELECT 1"}}); }, d::ErrorCode::InvalidArgument);
            Reject([&] { db.Execute("PRAGMA user_version=0"); });
            Reject([&] { db.Migrate({first[0], {2, "SELECT 1"}, {3, "COMMIT; CREATE TABLE escaped(n)"}}); });
            Check(db.SchemaVersion() == 2, "migration escaped transaction");
        } else if (name == "busy") {
            db.Execute("CREATE TABLE t(n)");
            d::SqliteOptions o; o.busy_timeout_ms = 30;
            auto second = d::Sqlite::Open(path, o);
            auto tx = db.Begin(); db.Execute("INSERT INTO t VALUES(1)");
            const auto start = std::chrono::steady_clock::now();
            Reject([&] { second.Begin(); }, d::ErrorCode::Busy);
            Check(std::chrono::steady_clock::now() - start < std::chrono::seconds(1), "busy timeout unbounded");
            tx.Commit(); auto resumed = second.Begin(); second.Execute("INSERT INTO t VALUES(2)"); resumed.Commit();
            Check(Scalar(second, "SELECT count(*) FROM t") == 2, "busy connection not reusable");
        } else if (name == "readonly") {
            d::SqliteOptions o; o.mode = d::SqliteOpenMode::ReadOnly;
            db.Migrate({{1, "CREATE TABLE t(n)"}});
            auto read = d::Sqlite::Open(path, o); Check(read.SchemaVersion() == 1, "readonly schema");
            Reject([&] { read.Execute("INSERT INTO t VALUES(1)"); }, d::ErrorCode::ReadOnly);
            Reject([&] { d::Sqlite::Open((directory / "missing/readonly.db").string(), o); }, d::ErrorCode::Io);
            Check(!std::filesystem::exists(directory / "missing"), "readonly open created directory");
            o.mode = d::SqliteOpenMode::Existing;
            Reject([&] { d::Sqlite::Open((directory / "missing.db").string(), o); });
            o = {}; o.journal = d::SqliteJournal::Wal;
            auto wal = d::Sqlite::Open((directory / "wal.db").string(), o);
            auto q = wal.Prepare("PRAGMA journal_mode"); q.Step(); Check(q.Text(0) == "wal", "WAL not selected");
            Check(Scalar(wal, "PRAGMA synchronous") == 2 && Scalar(wal, "PRAGMA foreign_keys") == 1, "durable defaults missing");
        } else if (name == "backup") {
            db.Execute("CREATE TABLE t(n)"); db.Execute("INSERT INTO t VALUES(42)");
            auto target = d::Sqlite::Open((directory / "copy.db").string());
            db.BackupTo(target); Check(Scalar(target, "SELECT n FROM t") == 42, "backup content");
            Reject([&] { db.BackupTo(db); }, d::ErrorCode::Misuse);
            auto same = d::Sqlite::Open(path); Reject([&] { db.BackupTo(same); }, d::ErrorCode::Misuse);
            auto tx = db.Begin(); Reject([&] { db.BackupTo(target); }, d::ErrorCode::Misuse);
        } else if (name == "corrupt") {
            const auto file = directory / "corrupt.db";
            { std::ofstream out(file); out << "original damaged database; do not overwrite"; }
            Reject([&] { d::Sqlite::Open(file.string()); }, d::ErrorCode::Corrupt);
            std::ifstream in(file); std::string text((std::istreambuf_iterator<char>(in)), {});
            Check(text == "original damaged database; do not overwrite", "corrupt file replaced");
        } else if (name == "thread") {
            bool rejected = false;
            std::thread other([&] { try { db.Prepare("SELECT 1"); } catch (const d::Error& e) { rejected = e.Code() == d::ErrorCode::Misuse; } });
            other.join(); Check(rejected, "foreign thread used connection");
        } else if (name == "lifetime") {
            auto statement = [] { auto connection = d::Sqlite::Open(":memory:"); return connection.Prepare("SELECT 17"); }();
            Check(statement.Step() && statement.Int64(0) == 17, "statement outlived connection handle");
            auto moved = std::move(statement); Reject([&] { statement.Step(); }, d::ErrorCode::Misuse);
            Check(moved.Int64(0) == 17, "moved statement row lost");
            auto connection = std::move(db); Reject([&] { db.Prepare("SELECT 1"); }, d::ErrorCode::Misuse);
            Check(Scalar(connection, "SELECT 7") == 7, "moved connection");
        } else if (name == "rollback_token") {
            db.Execute("CREATE TABLE t(n INTEGER UNIQUE)"); db.Execute("INSERT INTO t VALUES(1)");
            std::optional<d::Transaction> old(db.Begin());
            Reject([&] { db.Execute("INSERT OR ROLLBACK INTO t VALUES(1)"); }, d::ErrorCode::Constraint);
            auto next = db.Begin(); old.reset(); db.Execute("INSERT INTO t VALUES(2)"); next.Commit();
            Check(Scalar(db, "SELECT count(*) FROM t") == 2, "old guard rolled back a new transaction");
        } else throw std::runtime_error("unknown test case");
        std::cout << "SQLite " << name << " passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
