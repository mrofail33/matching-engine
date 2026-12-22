#include "me/session.hpp"

#include <utility>

#include "me/fix.hpp"

namespace me {
using wire::field;
using wire::number;
using wire::ProtocolError;
using wire::Seq;
using namespace std::chrono_literals;

Session::Session(Journal& journal, State& state, OrderBook& book, Send send)
    : journal_(journal), state_(state), book_(book), send_(std::move(send)) {}

// Session messages consume sequence numbers but are gap-filled during replay.
// An empty body records an inbound message that needs no response.
void Session::publish(std::string body, Seq next_in) {
    state_.incoming = next_in;
    if (body.empty()) {
        journal_.commit(state_, 0, {}, {});
        return;
    }
    const wire::Packet packet{state_.outgoing++, std::move(body), wire::now_utc()};
    journal_.commit(state_, 0, {}, {});
    send_(packet.encode());
    sent_ = Clock::now();
}

void Session::replay(Seq begin, Seq end) {
    Seq cursor = begin;
    const auto gap = [&](Seq next) {
        if (next <= cursor) return;
        const auto body = field(35, "4") + field(123, "Y") + field(36, std::to_string(next));
        send_(wire::Packet{cursor, body, wire::now_utc()}.encode(true));
    };
    for (const auto& packet : journal_.history(begin, end)) {
        gap(packet.seq);
        send_(packet.encode(true));
        cursor = packet.seq + 1;
    }
    gap(end + 1);
    sent_ = Clock::now();
}

void Session::order(const wire::Message& msg, const std::string& frame) {
    const auto parsed = fix::parse(frame);
    const auto tif = msg.get(59);
    const bool supported =
        tif.empty() || tif == "0" || (msg.type() == "D" && msg.get(40) == "2" && (tif == "3" || tif == "4"));
    if (!msg.get(55).empty() && msg.get(55) != "DEMO") {
        publish(field(35, "3") + field(45, std::to_string(msg.sequence())) + field(58, "unknown symbol"),
                msg.sequence() + 1);
        return;
    }
    if (!supported || !std::holds_alternative<Command>(parsed)) {
        const auto reason = !supported ? std::string_view("unsupported TimeInForce")
                                       : fix::to_string(std::get<fix::ParseError>(parsed));
        publish(field(35, "3") + field(45, std::to_string(msg.sequence())) + field(58, reason),
                msg.sequence() + 1);
        return;
    }

    const auto& command = std::get<Command>(parsed);
    if (msg.type() != "D" && !msg.get(54).empty()) {
        const auto* cancel = std::get_if<CancelOrder>(&command);
        const auto side = book_.side_of(cancel ? cancel->id : std::get<ReplaceOrder>(command).id);
        if ((msg.get(54) != "1" && msg.get(54) != "2") ||
            (side && msg.get(54) != (*side == Side::Buy ? "1" : "2"))) {
            publish(field(35, "3") + field(45, std::to_string(msg.sequence())) + field(58, "side mismatch"),
                    msg.sequence() + 1);
            return;
        }
    }
    std::vector<Event> events;
    book_.apply(command, events);
    const auto stamp = wire::now_utc();
    std::vector<wire::Packet> replies;
    for (const Event& event : events) replies.push_back({state_.outgoing++, fix::execution_body(event), stamp});
    ++state_.incoming;
    ++state_.commands;
    state_.reports += replies.size();
    journal_.commit(state_, msg.sequence(), frame, replies);
    for (const auto& packet : replies) send_(packet.encode());
    sent_ = Clock::now();
}

bool Session::receive(const std::string& frame) {
    const wire::Message msg(frame);
    const Seq seq = msg.sequence();
    const auto type = msg.type();
    if (!logged_in_) {
        if (type != "A" || msg.get(98) != "0" || (!msg.get(141).empty() && msg.get(141) != "N"))
            throw ProtocolError("expected non-resetting logon");
        const Seq seconds = number(msg.get(108));
        if (seconds > 120) throw ProtocolError("heartbeat interval out of range");
        if (seq != state_.incoming) {
            publish(field(35, "5") + field(58, "Expected MsgSeqNum " + std::to_string(state_.incoming)),
                    state_.incoming);
            return false;
        }
        logged_in_ = true;
        received_ = Clock::now();
        interval_ = std::chrono::seconds(seconds);
        publish(field(35, "A") + field(98, "0") + field(108, msg.get(108)), seq + 1);
        return true;
    }
    if (type == "A") throw ProtocolError("duplicate logon");
    if (seq < state_.incoming) {
        if (msg.get(43) == "Y") return true;  // Never reapply an old order.
        publish(field(35, "5") + field(58, "sequence too low"), state_.incoming);
        return false;
    }
    if (seq > state_.incoming) {
        // No speculative buffer. Ask for everything from the gap onwards.
        publish(field(35, "2") + field(7, std::to_string(state_.incoming)) + field(16, "0"), state_.incoming);
        return true;
    }

    received_ = Clock::now();
    if (type == "0") {
        if (msg.get(112) == probe_) probe_.clear();
        publish({}, seq + 1);
    } else if (type == "1") {
        if (msg.get(112).empty() || msg.get(112).size() > 64) throw ProtocolError("bad TestReqID");
        publish(field(35, "0") + field(112, msg.get(112)), seq + 1);
    } else if (type == "2") {
        const auto first = number(msg.get(7));
        auto last = number(msg.get(16), true);
        if (last == 0 || last >= state_.outgoing) last = state_.outgoing - 1;
        if (first > last) throw ProtocolError("bad resend range");
        publish({}, seq + 1);
        replay(first, last);
    } else if (type == "4") {
        const auto next = number(msg.get(36));
        if (msg.get(123) != "Y" || msg.get(43) != "Y" || next <= seq || next - seq > 10000)
            throw ProtocolError("expected forward gap fill");
        publish({}, next);
    } else if (type == "5") {
        publish(field(35, "5"), seq + 1);
        return false;
    } else if (type == "D" || type == "F" || type == "G") {
        order(msg, frame);
    } else {
        publish(field(35, "3") + field(45, std::to_string(seq)) + field(58, "unsupported message"), seq + 1);
    }
    return true;
}

bool Session::tick(Clock::time_point now) {
    if (!logged_in_) return now - received_ < 5s;
    if (!probe_.empty() && now - probe_at_ >= interval_) {
        publish(field(35, "5") + field(58, "heartbeat timeout"), state_.incoming);
        return false;
    }
    if (probe_.empty() && now - received_ >= interval_ * 3 / 2) {
        probe_ = "ping-" + std::to_string(state_.outgoing);
        probe_at_ = now;
        publish(field(35, "1") + field(112, probe_), state_.incoming);
    } else if (now - sent_ >= interval_) {
        publish(field(35, "0"), state_.incoming);
    }
    return true;
}
}  // namespace me
