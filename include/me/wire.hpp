#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace me::wire {

using Seq = std::uint64_t;
inline constexpr Seq max_seq = 2'147'483'647;
inline constexpr std::size_t max_body = 16'384;
struct ProtocolError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Retain partial reads, consume exactly one frame, leave coalesced frames untouched.
std::optional<std::string> take_frame(std::string& buffer);
std::string now_utc();
std::string field(int tag, std::string_view value);
Seq number(std::string_view text, bool allow_zero = false);

// Views borrow the frame passed to the constructor. No repeating groups in this profile.
class Message {
public:
    explicit Message(std::string_view frame);
    std::string_view get(int tag) const;
    Seq sequence() const { return number(get(34)); }
    std::string_view type() const { return get(35); }

private:
    std::map<int, std::string_view> fields_;
};

struct Packet {
    Seq seq;
    std::string body;  // Starts with 35=... and contains no session header fields.
    std::string stamp;
    std::string encode(bool replay = false) const;
};

}  // namespace me::wire
