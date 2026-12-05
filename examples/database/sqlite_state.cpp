#include "openember/database/sqlite.hpp"
#include <iostream>

// Product-owned schema and update policy: record each invocation atomically.
int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: database_sqlite_state /path/to/state.db\n";
        return 2;
    }
    try {
        auto db = openember::database::Sqlite::Open(argv[1]);
        db.Migrate({{1, R"sql(
            CREATE TABLE app_state (
                key TEXT PRIMARY KEY,
                value INTEGER NOT NULL CHECK(value >= 0)
            );
        )sql"}});
        auto tx = db.Begin();
        auto increment = db.Prepare(R"sql(
            INSERT INTO app_state(key, value) VALUES(:key, 1)
            ON CONFLICT(key) DO UPDATE SET value = value + 1;
        )sql");
        increment.Bind(increment.ParameterIndex(":key"), "invocations");
        increment.Step();
        auto read = db.Prepare("SELECT value FROM app_state WHERE key = ?");
        read.Bind(1, "invocations");
        if (!read.Step()) return 1; // Transaction rolls back on this path.
        const auto count = read.Int64(0);
        read.Step();
        tx.Commit();
        std::cout << count << '\n';
        return 0;
    } catch (const openember::database::Error& error) {
        std::cerr << error.what() << " (native code " << error.NativeCode() << ")\n";
        return 1;
    }
}
