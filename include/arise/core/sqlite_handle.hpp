#pragma once

#include <sqlite3.h>
#include <memory>

namespace arise {
namespace sqlite {

struct DbDeleter {
    void operator()(sqlite3* db) const {
        if (db) {
            sqlite3_close(db);
        }
    }
};

struct StmtDeleter {
    void operator()(sqlite3_stmt* stmt) const {
        if (stmt) {
            sqlite3_finalize(stmt);
        }
    }
};

using DbHandle = std::unique_ptr<sqlite3, DbDeleter>;
using StmtHandle = std::unique_ptr<sqlite3_stmt, StmtDeleter>;

} // namespace sqlite
} // namespace arise
