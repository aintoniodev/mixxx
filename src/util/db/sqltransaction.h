#pragma once

#include <QSqlDatabase>


class SqlTransaction final {
  public:
    enum class Mode {
        /// Acquires the write lock with the first modification
        Deferred,
        /// Acquires the write lock immediately
        Immediate,
        /// Nested within an active transaction. A rollback only reverts
        /// the modifications since the savepoint has been created.
        Savepoint,
    };

    explicit SqlTransaction(
            const QSqlDatabase& database,
            Mode mode = Mode::Deferred);
    SqlTransaction(SqlTransaction&& other);
    ~SqlTransaction();

    operator bool() const {
        return m_active;
    }

    bool commit();
    bool rollback();

    void release();

    // Disable copy construction and copy/move assignment
    SqlTransaction(const SqlTransaction&) = delete;
    SqlTransaction& operator=(const SqlTransaction&) = delete;
    SqlTransaction& operator=(SqlTransaction&&) = delete;

  private:
    QSqlDatabase m_database;
    const Mode m_mode;
    bool m_active;
};
