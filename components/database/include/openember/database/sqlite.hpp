#pragma once
#include "openember/database/error.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openember::database {
namespace detail { struct SqliteState; }
enum class SqliteOpenMode { Create, Existing, ReadOnly };
enum class SqliteJournal { Delete, Wal };
enum class SqliteSync { Full, Normal };
struct SqliteOptions {
    SqliteOpenMode mode = SqliteOpenMode::Create;
    SqliteJournal journal = SqliteJournal::Delete;
    SqliteSync synchronous = SqliteSync::Full;
    int busy_timeout_ms = 1000;
    bool create_parent_directories = true;
    bool foreign_keys = true;
};
enum class ColumnType { Null, Integer, Real, Text, Blob };
enum class TransactionMode { Deferred, Immediate, Exclusive };
struct Migration { int version; std::string sql; };

class Statement {
 public:
    ~Statement();
    Statement(Statement&&) noexcept;
    Statement& operator=(Statement&&) noexcept;
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    Statement& Bind(int index, std::nullptr_t);
    Statement& Bind(int index, std::int64_t value);
    Statement& Bind(int index, std::uint64_t value);
    Statement& Bind(int index, int value) { return Bind(index, static_cast<std::int64_t>(value)); }
    Statement& Bind(int index, double value);
    Statement& Bind(int index, std::string_view value);
    Statement& BindBlob(int index, std::string_view bytes);
    int ParameterIndex(std::string_view name) const;
    // A row is valid until the next Step/Reset. DONE must be Reset before reuse.
    bool Step();
    void Reset(bool clear_bindings = true);
    int ColumnCount() const;
    std::string ColumnName(int column) const;
    ColumnType Type(int column) const;
    bool IsNull(int column) const { return Type(column) == ColumnType::Null; }
    std::int64_t Int64(int column) const;
    double Double(int column) const;
    std::string Text(int column) const;
    std::vector<std::uint8_t> Blob(int column) const;
 private:
    friend class Sqlite;
    Statement(std::shared_ptr<detail::SqliteState>, void*);
    std::shared_ptr<detail::SqliteState> state_;
    void* statement_ = nullptr;
    bool row_ = false, done_ = false, failed_ = false;
    void Check() const;
    void Column(int) const;
};

class Transaction {
 public:
    ~Transaction(); // Rolls back if not committed; never throws.
    Transaction(Transaction&&) noexcept;
    Transaction& operator=(Transaction&&) = delete;
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    void Commit();
    void Rollback();
 private:
    friend class Sqlite;
    Transaction(std::shared_ptr<detail::SqliteState>, TransactionMode);
    std::shared_ptr<detail::SqliteState> state_;
    bool active_ = true;
    std::uint64_t token_ = 0;
};

// One owning thread per connection and its statements/transactions. Open it in
// the product's database worker. No background threads, timers or default schema.
class Sqlite {
 public:
    static Sqlite Open(const std::string& path, SqliteOptions options = {});
    Sqlite(Sqlite&&) noexcept = default;
    Sqlite& operator=(Sqlite&&) noexcept = default;
    Sqlite(const Sqlite&) = delete;
    Sqlite& operator=(const Sqlite&) = delete;
    Statement Prepare(std::string_view sql) const;
    void Execute(std::string_view sql) const;
    void ExecuteScript(std::string_view sql) const; // Trusted product SQL, multiple statements.
    Transaction Begin(TransactionMode mode = TransactionMode::Immediate) const;
    int SchemaVersion() const;
    void Migrate(const std::vector<Migration>& migrations) const;
    std::int64_t Changes() const;
    std::int64_t LastInsertRowId() const;
    // Overwrites the explicitly opened destination using SQLite's backup API.
    void BackupTo(Sqlite& destination, int timeout_ms = 1000) const;
 private:
    explicit Sqlite(std::shared_ptr<detail::SqliteState> state) : state_(std::move(state)) {}
    std::shared_ptr<detail::SqliteState> state_;
};
} // namespace openember::database
