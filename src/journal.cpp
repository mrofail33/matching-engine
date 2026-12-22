#include "me/journal.hpp"

#include <libpq-fe.h>

#include <charconv>
#include <cstdlib>
#include <initializer_list>
#include <string>

#include "me/fix.hpp"

namespace me {
namespace {
using Result = std::unique_ptr<PGresult, decltype(&PQclear)>;
using wire::Seq;

Seq integer(const Result& rows, int row, int col) {
    std::string_view text = PQgetvalue(rows.get(), row, col);
    Seq n{};
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    if (ec != std::errc{} || end != text.end()) throw std::runtime_error("invalid counter in journal");
    return n;
}

void require(bool condition) {
    if (!condition) throw std::runtime_error("inconsistent journal, refusing recovery");
}
}  // namespace

struct Journal::Database {
    std::unique_ptr<PGconn, decltype(&PQfinish)> connection{nullptr, PQfinish};

    Result query(const char* sql, std::initializer_list<std::string> args = {}) {
        std::vector<const char*> params;
        for (const auto& s : args) params.push_back(s.c_str());
        Result res(PQexecParams(connection.get(), sql, static_cast<int>(params.size()), nullptr, params.data(),
                                nullptr, nullptr, 0),
                   PQclear);
        if (!res ||
            (PQresultStatus(res.get()) != PGRES_TUPLES_OK && PQresultStatus(res.get()) != PGRES_COMMAND_OK)) {
            // Keep connection options and raw FIX data out of diagnostics.
            const char* code = res ? PQresultErrorField(res.get(), PG_DIAG_SQLSTATE) : nullptr;
            throw std::runtime_error(std::string("PostgreSQL operation failed, SQLSTATE ") +
                                     (code ? code : "unavailable"));
        }
        return res;
    }
};

Journal::Journal() : db_(std::make_unique<Database>()) {
    const char* database = std::getenv("PGDATABASE");
    if (!database || !*database) throw std::runtime_error("set PGDATABASE to a dedicated demo database");
    db_->connection.reset(PQconnectdb("connect_timeout=5 application_name=me_gateway"));
    if (PQstatus(db_->connection.get()) != CONNECTION_OK) throw std::runtime_error("cannot connect to PostgreSQL");
    db_->query("SET client_min_messages TO warning");
    db_->query("SET statement_timeout TO '10s'");
    db_->query("SET synchronous_commit TO on");
    db_->query("SET search_path TO pg_catalog");
    auto lock = db_->query("SELECT pg_try_advisory_lock(771431, 42)");
    if (std::string_view(PQgetvalue(lock.get(), 0, 0)) != "t")
        throw std::runtime_error("another gateway owns the journal");

    // DDL and the first cursor are installed together. A connection failure
    // closes the process and PostgreSQL rolls back the unfinished transaction.
    db_->query("BEGIN");
    db_->query("CREATE SCHEMA IF NOT EXISTS me_demo");
    db_->query(R"(CREATE TABLE IF NOT EXISTS me_demo.session_state(
        id smallint PRIMARY KEY CHECK(id = 1),
        next_in bigint NOT NULL CHECK(next_in > 0),
        next_out bigint NOT NULL CHECK(next_out > 0),
        commands bigint NOT NULL CHECK(commands >= 0),
        reports bigint NOT NULL CHECK(reports >= 0)))");
    db_->query(R"(CREATE TABLE IF NOT EXISTS me_demo.commands(
        seq bigint PRIMARY KEY CHECK(seq > 0), frame text NOT NULL,
        first_out bigint NOT NULL, report_count bigint NOT NULL CHECK(report_count > 0)))");
    db_->query(R"(CREATE TABLE IF NOT EXISTS me_demo.outbox(
        seq bigint PRIMARY KEY CHECK(seq > 0), sent_at text NOT NULL, body text NOT NULL))");
    db_->query("INSERT INTO me_demo.session_state VALUES(1,1,1,0,0) ON CONFLICT DO NOTHING");
    db_->query("COMMIT");
}
Journal::~Journal() = default;

std::vector<wire::Packet> Journal::history(Seq first, Seq last) {
    auto rows = db_->query("SELECT seq,body,sent_at FROM me_demo.outbox WHERE seq BETWEEN $1 AND $2 ORDER BY seq",
                           {std::to_string(first), std::to_string(last)});
    std::vector<wire::Packet> packets;
    for (int i = 0; i < PQntuples(rows.get()); ++i) {
        packets.push_back({integer(rows, i, 0), PQgetvalue(rows.get(), i, 1), PQgetvalue(rows.get(), i, 2)});
    }
    return packets;
}

State Journal::restore(OrderBook& book) {
    const auto cursor =
        db_->query("SELECT next_in, next_out, commands, reports FROM me_demo.session_state WHERE id=1");
    require(PQntuples(cursor.get()) == 1);
    const State state{integer(cursor, 0, 0), integer(cursor, 0, 1), integer(cursor, 0, 2), integer(cursor, 0, 3)};
    require(state.incoming <= wire::max_seq && state.outgoing <= wire::max_seq);
    auto rows = db_->query("SELECT seq,frame,first_out,report_count FROM me_demo.commands ORDER BY seq");
    const auto reports = history(1, wire::max_seq);
    require(state.commands == static_cast<Seq>(PQntuples(rows.get())) && state.reports == reports.size());
    std::size_t pos = 0;
    for (int i = 0; i < PQntuples(rows.get()); ++i) {
        const std::string_view frame = PQgetvalue(rows.get(), i, 1);
        const wire::Message msg(frame);
        require(msg.sequence() == integer(rows, i, 0) && msg.sequence() < state.incoming);
        auto parsed = fix::parse(frame);
        require(std::holds_alternative<Command>(parsed));
        std::vector<Event> events;
        book.apply(std::get<Command>(parsed), events);
        require(events.size() == integer(rows, i, 3));
        auto seq = integer(rows, i, 2);
        for (const Event& ev : events) {
            require(pos < reports.size() && reports[pos].seq == seq++ && reports[pos].seq < state.outgoing &&
                    reports[pos].body == fix::execution_body(ev));
            ++pos;
        }
    }
    require(pos == reports.size());
    return state;
}

void Journal::commit(const State& state, Seq sequence, const std::string& command,
                     const std::vector<wire::Packet>& replies) {
    if (state.incoming > wire::max_seq || state.outgoing > wire::max_seq)
        throw std::runtime_error("sequence space exhausted");
    // The book is private to this process. Nothing reaches a peer before COMMIT.
    // A failed/ambiguous commit is fatal. Never continue with speculative state.
    db_->query("BEGIN");
    if (!command.empty()) {
        require(!replies.empty());
        db_->query("INSERT INTO me_demo.commands(seq,frame,first_out,report_count) VALUES($1,$2,$3,$4)",
                   {std::to_string(sequence), command, std::to_string(replies.front().seq),
                    std::to_string(replies.size())});
        for (const auto& packet : replies) {
            db_->query("INSERT INTO me_demo.outbox(seq,sent_at,body) VALUES($1,$2,$3)",
                       {std::to_string(packet.seq), packet.stamp, packet.body});
        }
    }
    auto changed = db_->query(
        "UPDATE me_demo.session_state SET next_in=$1, next_out=$2, commands=$3, reports=$4 "
        "WHERE id=1 RETURNING id",
        {std::to_string(state.incoming), std::to_string(state.outgoing), std::to_string(state.commands),
         std::to_string(state.reports)});
    require(PQntuples(changed.get()) == 1);
    db_->query("COMMIT");
}

}  // namespace me
