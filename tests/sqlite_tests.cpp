#include "sqlite/sqlite.hpp"

namespace {
void expect(bool value) {
    if (!value) throw std::runtime_error("SQLite contract failed");
}
}
int main() {
    using namespace sqlite;
    auto db = open(":memory:", SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    execute(db.get(), "CREATE TABLE t(a UNIQUE)");
    {
        Transaction tx(db.get());
        Statement write(db.get(), "INSERT INTO t VALUES(?)");
        write.bind(1, 3);
        write.run();
        try {
            write.bind(1, 3);
            write.run();
            expect(false);
        } catch (const Error& error) { expect(error.code == SQLITE_CONSTRAINT); }
    }
    Pool pool(8192);
    const char* sql = "SELECT ?,?,?,?,(SELECT count(*) FROM t)";
    {
        Statement s(db.get(), sql, &pool);
        s.bind(1, std::string_view{});
        s.bind(2, Bytes{});
        s.bindNull(3);
        s.bind(4, std::string_view("a\0b", 3));
        expect(s.row() && s.type(0) == SQLITE_TEXT && s.text(0).empty() && s.type(1) == SQLITE_BLOB &&
               s.bytes(1).empty() && s.null(2) && s.textView(3).size() == 3 && s.integer(4) == 0);
    }
    Statement cleared(db.get(), sql, &pool);
    expect(cleared.row() && cleared.null(0) && cleared.null(1) && cleared.null(2) && cleared.null(3));
    {
        std::stop_source stop;
        stop.request_stop();
        Progress guard(db.get(), 1, stop.get_token());
        try {
            Statement s(db.get(), "SELECT 1");
            (void)s.row();
            expect(false);
        } catch (const Error& error) { expect(error.code == SQLITE_INTERRUPT); }
    }
    expect(Statement(db.get(), "SELECT 1").row());
}
