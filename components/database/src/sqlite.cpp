#include "openember/database/sqlite.hpp"
#include <sqlite3.h>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <limits>
#include <thread>
#include <utility>

namespace openember::database {
namespace detail {
struct SqliteState {
    sqlite3* db = nullptr;
    std::thread::id owner = std::this_thread::get_id();
    bool internal_control = false;
    std::uint64_t transaction_token = 0;
    ~SqliteState() { if (db) sqlite3_close_v2(db); }
};
} // namespace detail
namespace {
[[noreturn]] void Invalid(const char* text) { throw Error(ErrorCode::InvalidArgument, text); }
[[noreturn]] void Misuse(const char* text) { throw Error(ErrorCode::Misuse, text); }
void Check(const std::shared_ptr<detail::SqliteState>& s) {
    if (!s || !s->db) Misuse("SQLite object has been moved or closed");
    if (s->owner != std::this_thread::get_id()) Misuse("SQLite connection belongs to another thread");
}
[[noreturn]] void Fail(int rc, const char* operation) {
    ErrorCode code;
    switch (rc & 255) {
        case SQLITE_BUSY: case SQLITE_LOCKED: code = ErrorCode::Busy; break;
        case SQLITE_CONSTRAINT: code = ErrorCode::Constraint; break;
        case SQLITE_READONLY: code = ErrorCode::ReadOnly; break;
        case SQLITE_CORRUPT: case SQLITE_NOTADB: code = ErrorCode::Corrupt; break;
        case SQLITE_IOERR: case SQLITE_CANTOPEN: case SQLITE_FULL: code = ErrorCode::Io; break;
        case SQLITE_MISUSE: code = ErrorCode::Misuse; break;
        default: code = ErrorCode::Other;
    }
    // Do not embed product SQL, bound values or credentials in diagnostics.
    throw Error(code, std::string("SQLite ") + operation + ": " + sqlite3_errstr(rc), rc);
}
void Result(int rc, const char* op) { if (rc != SQLITE_OK) Fail(rc, op); }
void Sql(std::string_view s) {
    if (s.empty() || s.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        s.find('\0') != std::string_view::npos) Invalid("SQL must be nonempty and contain no NUL");
}
int Authorize(void* p, int action, const char* first, const char* second, const char*, const char*) {
    const auto& s = *static_cast<detail::SqliteState*>(p);
    if (!s.internal_control && (action == SQLITE_TRANSACTION || action == SQLITE_SAVEPOINT ||
        (action == SQLITE_PRAGMA && first && sqlite3_stricmp(first, "user_version") == 0 && second)))
        return SQLITE_DENY;
    return SQLITE_OK;
}
void Raw(const std::shared_ptr<detail::SqliteState>& s, const std::string& sql) {
    Result(sqlite3_exec(s->db, sql.c_str(), nullptr, nullptr, nullptr), "execute");
}
void Control(const std::shared_ptr<detail::SqliteState>& s, const std::string& sql) {
    struct Guard { bool& value; ~Guard() { value = false; } } guard{s->internal_control};
    s->internal_control = true;
    Raw(s, sql);
}
bool Trivia(std::string_view tail) {
    while (!tail.empty()) {
        const auto c = tail.front();
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f') tail.remove_prefix(1);
        else if (tail.substr(0, 2) == "--") {
            const auto end = tail.find('\n');
            if (end == tail.npos) return true;
            tail.remove_prefix(end + 1);
        } else if (tail.substr(0, 2) == "/*") {
            const auto end = tail.find("*/", 2);
            if (end == tail.npos) return true;
            tail.remove_prefix(end + 2);
        } else return false;
    }
    return true;
}
sqlite3_stmt* Native(void* s) { return static_cast<sqlite3_stmt*>(s); }
} // namespace

Sqlite Sqlite::Open(const std::string& path, SqliteOptions o) {
    if (path.empty() || path.find('\0') != path.npos || o.busy_timeout_ms < 0 || o.busy_timeout_ms > 60000)
        Invalid("invalid SQLite path or busy timeout");
    int flags = SQLITE_OPEN_FULLMUTEX;
    switch (o.mode) {
        case SqliteOpenMode::Create: flags |= SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE; break;
        case SqliteOpenMode::Existing: flags |= SQLITE_OPEN_READWRITE; break;
        case SqliteOpenMode::ReadOnly: flags |= SQLITE_OPEN_READONLY; break;
        default: Invalid("invalid SQLite open mode");
    }
    if (o.journal != SqliteJournal::Delete && o.journal != SqliteJournal::Wal) Invalid("invalid SQLite journal");
    if (o.synchronous != SqliteSync::Full && o.synchronous != SqliteSync::Normal) Invalid("invalid SQLite sync policy");
    if (o.mode == SqliteOpenMode::Create && o.create_parent_directories && path != ":memory:") {
        std::error_code error;
        const auto parent = std::filesystem::path(path).parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent, error);
        if (error) throw Error(ErrorCode::Io, "cannot create SQLite parent directory", error.value());
    }
    auto state = std::make_shared<detail::SqliteState>();
    Result(sqlite3_open_v2(path.c_str(), &state->db, flags, nullptr), "open");
    Result(sqlite3_extended_result_codes(state->db, 1), "extended errors");
    Result(sqlite3_busy_timeout(state->db, o.busy_timeout_ms), "busy timeout");
    Sqlite out(state);
    Raw(state, o.foreign_keys ? "PRAGMA foreign_keys=ON" : "PRAGMA foreign_keys=OFF");
    {
        auto check = out.Prepare("PRAGMA foreign_keys");
        if (!check.Step() || check.Int64(0) != (o.foreign_keys ? 1 : 0))
            throw Error(ErrorCode::Other, "requested SQLite foreign key policy unavailable");
    }
    if (o.mode != SqliteOpenMode::ReadOnly) {
        auto journal = out.Prepare(o.journal == SqliteJournal::Wal ? "PRAGMA journal_mode=WAL" : "PRAGMA journal_mode=DELETE");
        if (!journal.Step()) Misuse("SQLite did not return a journal mode");
        const auto actual = journal.Text(0);
        if (actual != (o.journal == SqliteJournal::Wal ? "wal" : "delete") &&
            !(path == ":memory:" && o.journal == SqliteJournal::Delete && actual == "memory"))
            throw Error(ErrorCode::Other, "requested SQLite journal mode unavailable");
        // Finish the PRAGMA statement before changing other connection settings.
        journal.Step();
        Raw(state, o.synchronous == SqliteSync::Full ? "PRAGMA synchronous=FULL" : "PRAGMA synchronous=NORMAL");
        auto sync = out.Prepare("PRAGMA synchronous");
        if (!sync.Step() || sync.Int64(0) != (o.synchronous == SqliteSync::Full ? 2 : 1))
            throw Error(ErrorCode::Other, "requested SQLite synchronous policy unavailable");
    }
    Result(sqlite3_set_authorizer(state->db, Authorize, state.get()), "authorizer");
    return out;
}
Statement Sqlite::Prepare(std::string_view sql) const {
    Check(state_); Sql(sql);
    sqlite3_stmt* stmt = nullptr;
    const char* tail = nullptr;
    const int rc = sqlite3_prepare_v2(state_->db, sql.data(), static_cast<int>(sql.size()), &stmt, &tail);
    if (rc != SQLITE_OK) { sqlite3_finalize(stmt); Fail(rc, "prepare"); }
    if (!stmt || !Trivia(sql.substr(static_cast<std::size_t>(tail - sql.data())))) {
        sqlite3_finalize(stmt);
        Invalid("Prepare accepts exactly one SQL statement; use ExecuteScript for trusted scripts");
    }
    return Statement(state_, stmt);
}
void Sqlite::Execute(std::string_view sql) const {
    auto s = Prepare(sql);
    if (s.Step()) Misuse("Execute expects no rows; use Prepare/Step for queries or RETURNING");
}
void Sqlite::ExecuteScript(std::string_view sql) const {
    Check(state_); Sql(sql); Raw(state_, std::string(sql));
}
Transaction Sqlite::Begin(TransactionMode mode) const { Check(state_); return Transaction(state_, mode); }
int Sqlite::SchemaVersion() const { auto s = Prepare("PRAGMA user_version"); s.Step(); return static_cast<int>(s.Int64(0)); }
void Sqlite::Migrate(const std::vector<Migration>& migrations) const {
    for (std::size_t i = 0; i < migrations.size(); ++i) {
        if (migrations[i].version != static_cast<int>(i + 1)) Invalid("migrations must be consecutive from version 1");
        Sql(migrations[i].sql);
    }
    auto tx = Begin();
    const int current = SchemaVersion();
    if (current < 0 || static_cast<std::size_t>(current) > migrations.size())
        throw Error(ErrorCode::Misuse, "database schema is newer than this migration list; downgrade refused");
    for (std::size_t i = static_cast<std::size_t>(current); i < migrations.size(); ++i) {
        ExecuteScript(migrations[i].sql);
        Control(state_, "PRAGMA user_version=" + std::to_string(migrations[i].version));
    }
    tx.Commit();
}
std::int64_t Sqlite::Changes() const { Check(state_); return sqlite3_changes(state_->db); }
std::int64_t Sqlite::LastInsertRowId() const { Check(state_); return sqlite3_last_insert_rowid(state_->db); }
void Sqlite::BackupTo(Sqlite& destination, int timeout_ms) const {
    Check(state_); Check(destination.state_);
    if (timeout_ms < 0 || timeout_ms > 60000) Invalid("invalid backup timeout");
    if (state_ == destination.state_ || !sqlite3_get_autocommit(state_->db) || !sqlite3_get_autocommit(destination.state_->db))
        Misuse("backup requires different connections outside transactions");
    const auto* from = sqlite3_db_filename(state_->db, "main");
    const auto* to = sqlite3_db_filename(destination.state_->db, "main");
    if (from && to && *from && *to) {
        std::error_code error;
        if (std::filesystem::equivalent(from, to, error) && !error) Misuse("cannot back up a database onto itself");
    }
    sqlite3_backup* backup = sqlite3_backup_init(destination.state_->db, "main", state_->db, "main");
    if (!backup) Fail(sqlite3_extended_errcode(destination.state_->db), "backup init");
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    int rc;
    do {
        rc = sqlite3_backup_step(backup, 64);
        if (rc == SQLITE_DONE || (rc != SQLITE_OK && rc != SQLITE_BUSY && rc != SQLITE_LOCKED)) break;
        if (std::chrono::steady_clock::now() >= until) { rc = SQLITE_BUSY; break; }
        if (rc != SQLITE_OK) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (true);
    const int finished = sqlite3_backup_finish(backup);
    if (rc != SQLITE_DONE) Fail(rc, "backup step");
    Result(finished, "backup finish");
}

Statement::Statement(std::shared_ptr<detail::SqliteState> state, void* stmt) : state_(std::move(state)), statement_(stmt) {}
Statement::~Statement() { if (statement_) sqlite3_finalize(Native(statement_)); }
Statement::Statement(Statement&& other) noexcept
    : state_(std::move(other.state_)), statement_(std::exchange(other.statement_, nullptr)),
      row_(other.row_), done_(other.done_), failed_(other.failed_) {}
Statement& Statement::operator=(Statement&& other) noexcept {
    if (this != &other) {
        if (statement_) sqlite3_finalize(Native(statement_));
        state_ = std::move(other.state_); statement_ = std::exchange(other.statement_, nullptr);
        row_ = other.row_; done_ = other.done_; failed_ = other.failed_;
    }
    return *this;
}
void Statement::Check() const { database::Check(state_); if (!statement_) Misuse("statement has been moved"); }
Statement& Statement::Bind(int i, std::nullptr_t) {
    Check(); if (row_ || done_ || failed_) Misuse("Reset before rebinding");
    Result(sqlite3_bind_null(Native(statement_), i), "bind"); return *this;
}
Statement& Statement::Bind(int i, std::int64_t value) {
    Check(); if (row_ || done_ || failed_) Misuse("Reset before rebinding");
    Result(sqlite3_bind_int64(Native(statement_), i, value), "bind"); return *this;
}
Statement& Statement::Bind(int i, std::uint64_t value) {
    if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        Invalid("SQLite integer exceeds signed 64-bit range");
    return Bind(i, static_cast<std::int64_t>(value));
}
Statement& Statement::Bind(int i, double value) {
    Check(); if (row_ || done_ || failed_) Misuse("Reset before rebinding");
    if (!std::isfinite(value)) Invalid("SQLite binding must be finite");
    Result(sqlite3_bind_double(Native(statement_), i, value), "bind"); return *this;
}
Statement& Statement::Bind(int i, std::string_view value) {
    Check(); if (row_ || done_ || failed_) Misuse("Reset before rebinding");
    if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) Invalid("binding too large");
    Result(sqlite3_bind_text(Native(statement_), i, value.empty() ? "" : value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT), "bind");
    return *this;
}
Statement& Statement::BindBlob(int i, std::string_view value) {
    Check(); if (row_ || done_ || failed_) Misuse("Reset before rebinding");
    if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) Invalid("binding too large");
    Result(sqlite3_bind_blob(Native(statement_), i, value.empty() ? "" : value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT), "bind blob");
    return *this;
}
int Statement::ParameterIndex(std::string_view name) const {
    Check(); if (name.find('\0') != name.npos) Invalid("parameter name contains NUL");
    const int index = sqlite3_bind_parameter_index(Native(statement_), std::string(name).c_str());
    if (!index) Invalid("unknown parameter name");
    return index;
}
bool Statement::Step() {
    Check(); if (done_ || failed_) Misuse("Reset before stepping a completed or failed statement");
    row_ = false;
    const int rc = sqlite3_step(Native(statement_));
    if (rc == SQLITE_ROW) return row_ = true;
    if (rc == SQLITE_DONE) { done_ = true; return false; }
    failed_ = true; Fail(rc, "step");
}
void Statement::Reset(bool clear) {
    Check(); sqlite3_reset(Native(statement_)); // Prior Step error was already reported.
    row_ = done_ = failed_ = false;
    if (clear) Result(sqlite3_clear_bindings(Native(statement_)), "clear bindings");
}
int Statement::ColumnCount() const { Check(); return sqlite3_column_count(Native(statement_)); }
std::string Statement::ColumnName(int c) const {
    Check(); if (c < 0 || c >= ColumnCount()) Invalid("column index out of bounds");
    const auto* name = sqlite3_column_name(Native(statement_), c);
    if (!name) Fail(SQLITE_NOMEM, "read column name");
    return name;
}
void Statement::Column(int c) const { Check(); if (!row_) Misuse("column access requires a current row"); if (c < 0 || c >= ColumnCount()) Invalid("column index out of bounds"); }
ColumnType Statement::Type(int c) const {
    Column(c);
    switch (sqlite3_column_type(Native(statement_), c)) {
        case SQLITE_INTEGER: return ColumnType::Integer;
        case SQLITE_FLOAT: return ColumnType::Real;
        case SQLITE_TEXT: return ColumnType::Text;
        case SQLITE_BLOB: return ColumnType::Blob;
        default: return ColumnType::Null;
    }
}
std::int64_t Statement::Int64(int c) const { if (Type(c) != ColumnType::Integer) Misuse("column is not an integer"); return sqlite3_column_int64(Native(statement_), c); }
double Statement::Double(int c) const { const auto t = Type(c); if (t != ColumnType::Real && t != ColumnType::Integer) Misuse("column is not numeric"); return sqlite3_column_double(Native(statement_), c); }
std::string Statement::Text(int c) const {
    if (Type(c) != ColumnType::Text) Misuse("column is not text");
    const auto* p = sqlite3_column_text(Native(statement_), c);
    const int size = sqlite3_column_bytes(Native(statement_), c);
    if (!p) Fail(SQLITE_NOMEM, "read text");
    return {reinterpret_cast<const char*>(p), static_cast<std::size_t>(size)};
}
std::vector<std::uint8_t> Statement::Blob(int c) const {
    if (Type(c) != ColumnType::Blob) Misuse("column is not a blob");
    const auto* p = static_cast<const std::uint8_t*>(sqlite3_column_blob(Native(statement_), c));
    const int size = sqlite3_column_bytes(Native(statement_), c);
    if (!size) return {};
    if (!p) Fail(SQLITE_NOMEM, "read blob");
    return {p, p + size};
}

Transaction::Transaction(std::shared_ptr<detail::SqliteState> state, TransactionMode mode) : state_(std::move(state)) {
    Check(state_);
    if (!sqlite3_get_autocommit(state_->db)) Misuse("nested transactions are not supported");
    switch (mode) {
        case TransactionMode::Deferred: Control(state_, "BEGIN DEFERRED"); break;
        case TransactionMode::Immediate: Control(state_, "BEGIN IMMEDIATE"); break;
        case TransactionMode::Exclusive: Control(state_, "BEGIN EXCLUSIVE"); break;
        default: Invalid("invalid transaction mode");
    }
    token_ = ++state_->transaction_token;
}
Transaction::Transaction(Transaction&& other) noexcept
    : state_(std::move(other.state_)), active_(std::exchange(other.active_, false)), token_(other.token_) {}
Transaction::~Transaction() {
    if (active_ && state_ && state_->db && token_ == state_->transaction_token && !sqlite3_get_autocommit(state_->db)) {
        state_->internal_control = true;
        sqlite3_exec(state_->db, "ROLLBACK", nullptr, nullptr, nullptr);
        state_->internal_control = false;
    }
}
void Transaction::Commit() {
    Check(state_);
    if (!active_ || token_ != state_->transaction_token || sqlite3_get_autocommit(state_->db)) Misuse("transaction already ended");
    Control(state_, "COMMIT"); active_ = false;
}
void Transaction::Rollback() {
    Check(state_);
    if (!active_ || token_ != state_->transaction_token || sqlite3_get_autocommit(state_->db)) Misuse("transaction already ended");
    Control(state_, "ROLLBACK"); active_ = false;
}
} // namespace openember::database
