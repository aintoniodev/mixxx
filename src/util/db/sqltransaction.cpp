#include "util/db/sqltransaction.h"

#include <QSqlQuery>

#include "util/logger.h"
#include "util/assert.h"


namespace {

const mixxx::Logger kLogger("SqlTransaction");

bool execStatement(const QSqlDatabase& database, const QString& statement) {
    return QSqlQuery(database).exec(statement);
}

bool begin(QSqlDatabase* pDatabase, SqlTransaction::Mode mode) {
    switch (mode) {
    case SqlTransaction::Mode::Immediate:
        return execStatement(*pDatabase, QStringLiteral("BEGIN IMMEDIATE"));
    case SqlTransaction::Mode::Savepoint:
        return execStatement(*pDatabase, QStringLiteral("SAVEPOINT nested"));
    case SqlTransaction::Mode::Deferred:
        break;
    }
    return pDatabase->transaction();
}

inline bool beginTransaction(QSqlDatabase database, SqlTransaction::Mode mode) {
    if (!database.isOpen()) {
        // Should only happen during tests
        kLogger.warning()
                << "Failed to begin SQL database transaction on"
                << database.connectionName();
        return false;
    }
    if (begin(&database, mode)) {
        if (kLogger.debugEnabled()) {
            kLogger.debug()
                    << "Started new SQL database transaction on"
                    << database.connectionName();
        }
        return true;
    } else {
        kLogger.warning()
                << "Failed to begin SQL database transaction on"
                << database.connectionName();
        return false;
    }
}

} // anonymous namespace

SqlTransaction::SqlTransaction(
        const QSqlDatabase& database,
        Mode mode)
        : m_database(database), // implicitly shared (not copied)
          m_mode(mode),
          m_active(beginTransaction(m_database, mode)) {
}

SqlTransaction::SqlTransaction(
        SqlTransaction&& other)
        : m_database(std::move(other.m_database)), // implicitly shared (not moved)
          m_mode(other.m_mode),
          m_active(other.m_active) {
    other.release();
}

SqlTransaction::~SqlTransaction() {
    if (m_active && m_database.isOpen()) {
        rollback();
    }
}

void SqlTransaction::release() {
    m_active = false;
}

bool SqlTransaction::commit() {
    DEBUG_ASSERT(m_active);
    if (!m_database.isOpen()) {
        kLogger.warning()
                << "Failed to commit transaction: No open SQL database connection";
        return false;
    }
    const bool committed = m_mode == Mode::Savepoint
            ? execStatement(m_database, QStringLiteral("RELEASE nested"))
            : m_database.commit();
    if (committed) {
        if (kLogger.debugEnabled()) {
            kLogger.debug()
                    << "Committed SQL database transaction on"
                    << m_database.connectionName();
        }
        release(); // commit/rollback only once
        return true;
    } else {
        kLogger.warning()
                << "Failed to commit SQL database transaction on"
                 << m_database.connectionName();
        return false;
    }
}

bool SqlTransaction::rollback() {
    DEBUG_ASSERT(m_active);
    if (!m_database.isOpen()) {
        kLogger.warning()
                << "Failed to rollback transaction: No open SQL database connection";
        return false;
    }
    // Rolling back to a savepoint doesn't remove it
    const bool rolledBack = m_mode == Mode::Savepoint
            ? execStatement(m_database, QStringLiteral("ROLLBACK TO nested")) &&
                    execStatement(m_database, QStringLiteral("RELEASE nested"))
            : m_database.rollback();
    if (rolledBack) {
        if (kLogger.debugEnabled()) {
            kLogger.debug()
                    << "Rolled back SQL database transaction on"
                    << m_database.connectionName();
        }
        release(); // commit/rollback only once
        return true;
    } else {
        kLogger.warning()
                << "Failed to rollback SQL database transaction on"
                << m_database.connectionName();
        return false;
    }
}
