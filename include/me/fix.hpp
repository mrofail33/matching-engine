#pragma once

#include <string>
#include <string_view>
#include <variant>

#include "me/types.hpp"

namespace me::fix {

inline constexpr char kSoh = '\x01';  // FIX field delimiter.

enum class ParseError {
    Malformed,
    BadBodyLength,
    BadChecksum,
    MissingField,
    InvalidValue,
    UnsupportedMessage,
};

// Validate length and checksum once, returning a view into the input frame.
[[nodiscard]] std::variant<std::string_view, ParseError> checked_body(std::string_view message);

// Parses a FIX 4.2 NewOrderSingle (35=D), OrderCancelRequest (35=F) or
// OrderCancelReplaceRequest (35=G, limit orders only).
// ClOrdID must be numeric in this engine; prices allow up to two decimals.
[[nodiscard]] std::variant<Command, ParseError> parse(std::string_view message);

// Wraps body fields (starting at 35=) with BeginString, BodyLength and CheckSum.
[[nodiscard]] std::string frame(std::string_view body);

// Unframed report fields for the session layer and deterministic journal replay.
[[nodiscard]] std::string execution_body(const Event& event);

// Formats an event as a simplified ExecutionReport (35=8).
[[nodiscard]] std::string execution_report(const Event& event);

[[nodiscard]] std::string_view to_string(ParseError error);

}  // namespace me::fix
