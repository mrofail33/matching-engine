#include "me/wire.hpp"

#include <charconv>
#include <chrono>
#include <ctime>

#include "me/fix.hpp"

namespace me::wire {

Seq number(std::string_view text, bool allow_zero) {
    Seq n{};
    if (text.empty()) throw ProtocolError("missing number");
    const auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    if (ec != std::errc{} || p != text.end() || n > max_seq || (!allow_zero && n == 0))
        throw ProtocolError("invalid number");
    return n;
}

std::optional<std::string> take_frame(std::string& buffer) {
    constexpr std::string_view start =
        "8=FIX.4.2\x01"
        "9=";
    constexpr std::size_t trailer = 7;
    const std::string_view bytes(buffer);
    if (bytes.size() < start.size()) {
        if (!start.starts_with(bytes)) throw ProtocolError("invalid prefix");
        return std::nullopt;
    }
    if (!bytes.starts_with(start)) throw ProtocolError("invalid begin string");
    const auto end = bytes.find(fix::kSoh, start.size());
    if (end == bytes.npos && bytes.size() <= start.size() + 5) return std::nullopt;
    if (end == bytes.npos || end > start.size() + 5) throw ProtocolError("invalid length field");
    const auto length = number(bytes.substr(start.size(), end - start.size()));
    if (length > max_body) throw ProtocolError("oversize frame");
    const auto total = end + 1 + static_cast<std::size_t>(length) + trailer;
    if (bytes.size() < total) return std::nullopt;
    auto frame = buffer.substr(0, total);
    buffer.erase(0, total);
    return frame;
}

std::string now_utc() {
    std::time_t now = std::time(nullptr);
    std::tm utc{};
    char text[32]{};
    if (!gmtime_r(&now, &utc) || !std::strftime(text, sizeof text, "%Y%m%d-%H:%M:%S", &utc))
        throw std::runtime_error("UTC clock failure");
    return text;
}

std::string field(int tag, std::string_view value) {
    return std::to_string(tag) + "=" + std::string(value) + fix::kSoh;
}

namespace {
bool valid_stamp(std::string_view s) {
    if ((s.size() != 17 && s.size() != 21) || s[8] != '-' || s[11] != ':' || s[14] != ':' ||
        (s.size() == 21 && s[17] != '.'))
        return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (i == 8 || i == 11 || i == 14 || i == 17) continue;
        if (s[i] < '0' || s[i] > '9') return false;
    }
    const auto part = [s](std::size_t i, std::size_t n = 2) {
        return static_cast<unsigned>(number(s.substr(i, n), true));
    };
    const std::chrono::year_month_day date{std::chrono::year{static_cast<int>(part(0, 4))},
                                           std::chrono::month{part(4)}, std::chrono::day{part(6)}};
    return date.ok() && part(9) < 24 && part(12) < 60 && part(15) < 60;
}
}  // namespace

Message::Message(std::string_view frame) {
    const auto result = fix::checked_body(frame);
    if (const auto* error = std::get_if<fix::ParseError>(&result))
        throw ProtocolError(std::string(fix::to_string(*error)));
    auto body = std::get<std::string_view>(result);
    if (!body.starts_with("35=")) throw ProtocolError("message type must come first");
    while (!body.empty()) {
        const auto end = body.find(fix::kSoh);
        const auto item = body.substr(0, end);
        const auto sep = item.find('=');
        if (sep == item.npos || sep + 1 == item.size()) throw ProtocolError("empty field");
        const auto tag = static_cast<int>(number(item.substr(0, sep)));
        const auto value = item.substr(sep + 1);
        for (unsigned char c : value) {
            if (c < 32 || c > 126) throw ProtocolError("non-ASCII field");
        }
        if (tag == 8 || tag == 9 || tag == 10 || !fields_.emplace(tag, value).second)
            throw ProtocolError("duplicate or reserved tag");
        body.remove_prefix(end + 1);
    }
    if (get(49) != "CLIENT" || get(56) != "ENGINE") throw ProtocolError("wrong CompID");
    if (!valid_stamp(get(52))) throw ProtocolError("bad SendingTime");
    if ((!get(43).empty() && get(43) != "Y" && get(43) != "N") || (get(43) == "Y" && !valid_stamp(get(122))))
        throw ProtocolError("bad duplicate header");
    (void)sequence();
}

std::string_view Message::get(int tag) const {
    const auto it = fields_.find(tag);
    return it == fields_.end() ? std::string_view{} : it->second;
}

std::string Packet::encode(bool replay) const {
    const auto split = body.find(fix::kSoh) + 1;
    std::string header =
        body.substr(0, split) + field(49, "ENGINE") + field(56, "CLIENT") + field(34, std::to_string(seq));
    if (replay) header += field(43, "Y");
    header += field(52, replay ? now_utc() : stamp);
    if (replay) header += field(122, stamp);
    return fix::frame(header + body.substr(split));
}

}  // namespace me::wire
