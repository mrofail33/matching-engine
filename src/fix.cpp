#include "me/fix.hpp"

#include <charconv>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>

namespace me::fix {
namespace {

template <typename Int>
std::optional<Int> parse_int(std::string_view text) {
    Int value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

// "101.25" -> 10125, without ever going through a double.
std::optional<Price> parse_price(std::string_view text) {
    const auto dot = text.find('.');
    const auto whole = parse_int<std::uint64_t>(text.substr(0, dot));
    if (!whole || *whole > static_cast<std::uint64_t>(std::numeric_limits<Price>::max()) / 100 - 1) {
        return std::nullopt;
    }
    std::uint64_t cents = 0;
    if (dot != std::string_view::npos) {
        const auto fraction = text.substr(dot + 1);
        if (fraction.empty() || fraction.size() > 2) return std::nullopt;
        const auto digits = parse_int<std::uint64_t>(fraction);
        if (!digits) return std::nullopt;
        cents = fraction.size() == 1 ? *digits * 10 : *digits;
    }
    return static_cast<Price>(*whole * 100 + cents);
}

std::string format_price(Price price) {
    const auto cents = price % 100;
    return std::to_string(price / 100) + (cents < 10 ? ".0" : ".") + std::to_string(cents);
}

unsigned checksum(std::string_view text) {
    return std::accumulate(text.begin(), text.end(), 0U,
                           [](unsigned sum, char c) { return sum + static_cast<unsigned char>(c); }) % 256;
}

std::string checksum_text(std::string_view text) {
    std::string digits = std::to_string(checksum(text));
    return std::string(3 - digits.size(), '0') + digits;
}

// Views into the caller's message, so parsing does not copy field values.
struct Fields {
    std::optional<std::string_view> msg_type, cl_ord_id, orig_cl_ord_id, side, quantity, ord_type, price, tif;
};

}  // namespace

std::variant<std::string_view, ParseError> checked_body(std::string_view message) {
    // Frame: 8=FIX.4.2 | 9=<body length> | <body> | 10=<checksum> |
    constexpr std::string_view kBegin = "8=FIX.4.2\x01" "9=";
    constexpr std::size_t kTrailer = 7;  // "10=nnn" plus delimiter.
    if (!message.starts_with(kBegin) || message.back() != kSoh) return ParseError::Malformed;

    const auto length_end = message.find(kSoh, kBegin.size());
    if (length_end == std::string_view::npos) return ParseError::Malformed;
    const std::size_t body_start = length_end + 1;
    if (message.size() < body_start + kTrailer) return ParseError::Malformed;

    const auto trailer = message.substr(message.size() - kTrailer);
    if (!trailer.starts_with("10=")) return ParseError::Malformed;
    const auto checked = message.substr(0, message.size() - kTrailer);
    const auto body = checked.substr(body_start);
    if (body.empty() || body.back() != kSoh) return ParseError::Malformed;

    const auto length = parse_int<std::size_t>(message.substr(kBegin.size(), length_end - kBegin.size()));
    if (!length || *length != body.size()) return ParseError::BadBodyLength;
    if (trailer.substr(3, 3) != checksum_text(checked)) return ParseError::BadChecksum;

    return body;
}

std::variant<Command, ParseError> parse(std::string_view message) {
    const auto decoded = checked_body(message);
    if (const auto* error = std::get_if<ParseError>(&decoded)) return *error;
    const auto body = std::get<std::string_view>(decoded);
    Fields fields;
    for (std::size_t start = 0; start < body.size();) {
        const auto end = body.find(kSoh, start);
        const auto field = body.substr(start, end - start);
        const auto equals = field.find('=');
        if (equals == std::string_view::npos) return ParseError::Malformed;
        const auto tag = parse_int<int>(field.substr(0, equals));
        const auto value = field.substr(equals + 1);
        if (!tag || value.empty()) return ParseError::Malformed;
        switch (*tag) {
            case 35: fields.msg_type = value; break;
            case 11: fields.cl_ord_id = value; break;
            case 41: fields.orig_cl_ord_id = value; break;
            case 54: fields.side = value; break;
            case 38: fields.quantity = value; break;
            case 40: fields.ord_type = value; break;
            case 44: fields.price = value; break;
            case 59: fields.tif = value; break;
            default: break;  // Unused tags are legal and ignored.
        }
        start = end + 1;
    }

    if (!fields.msg_type) return ParseError::MissingField;
    if (*fields.msg_type == "F") {
        if (!fields.orig_cl_ord_id) return ParseError::MissingField;
        const auto id = parse_int<OrderId>(*fields.orig_cl_ord_id);
        if (!id) return ParseError::InvalidValue;
        return Command{CancelOrder{*id}};
    }
    if (*fields.msg_type == "G") {
        if (!fields.orig_cl_ord_id || !fields.cl_ord_id || !fields.quantity || !fields.price) {
            return ParseError::MissingField;
        }
        const auto id = parse_int<OrderId>(*fields.orig_cl_ord_id);
        const auto new_id = parse_int<OrderId>(*fields.cl_ord_id);
        const auto quantity = parse_int<Quantity>(*fields.quantity);
        const auto price = parse_price(*fields.price);
        if (!id || !new_id || !quantity || !price || fields.ord_type.value_or("2") != "2") {
            return ParseError::InvalidValue;
        }
        return Command{ReplaceOrder{*id, *new_id, *price, *quantity}};
    }
    if (*fields.msg_type != "D") return ParseError::UnsupportedMessage;
    if (!fields.cl_ord_id || !fields.side || !fields.quantity || !fields.ord_type) return ParseError::MissingField;

    NewOrder order;
    const auto id = parse_int<OrderId>(*fields.cl_ord_id);
    const auto quantity = parse_int<Quantity>(*fields.quantity);
    if (!id || !quantity) return ParseError::InvalidValue;
    order.id = *id;
    order.quantity = *quantity;

    if (*fields.side == "1") order.side = Side::Buy;
    else if (*fields.side == "2") order.side = Side::Sell;
    else return ParseError::InvalidValue;

    if (*fields.ord_type == "1") {
        order.type = OrderType::Market;
    } else if (*fields.ord_type == "2") {
        if (!fields.price) return ParseError::MissingField;
        const auto price = parse_price(*fields.price);
        if (!price) return ParseError::InvalidValue;
        order.price = *price;
        order.type = fields.tif == "3"   ? OrderType::Ioc
                     : fields.tif == "4" ? OrderType::Fok
                                         : OrderType::Limit;
    } else {
        return ParseError::InvalidValue;
    }
    return Command{order};
}

std::string frame(std::string_view body) {
    std::string message = "8=FIX.4.2\x01" "9=" + std::to_string(body.size()) + kSoh;
    message += body;
    message += "10=" + checksum_text(message) + kSoh;
    return message;
}

std::string execution_body(const Event& event) {
    std::string body = "35=8";
    const auto add = [&body](int tag, const std::string& value) {
        body += kSoh;
        body += std::to_string(tag) + "=" + value;
    };
    add(11, std::to_string(event.order_id));
    switch (event.type) {
        case EventType::Accepted: add(150, "0"); break;
        case EventType::Trade: add(150, "2"); break;
        case EventType::Cancelled: add(150, "4"); break;
        case EventType::Rejected: add(150, "8"); break;
        case EventType::Replaced: add(150, "5"); break;
    }
    if (event.type == EventType::Replaced) add(41, std::to_string(event.resting_id));
    if (event.type == EventType::Rejected) {
        constexpr std::string_view kReasons[] = {"none", "duplicate order id", "invalid quantity",
                                                 "invalid price", "unknown order"};
        add(58, std::string(kReasons[static_cast<std::size_t>(event.reason)]));
    } else {
        add(54, event.side == Side::Buy ? "1" : "2");
        add(event.type == EventType::Trade ? 32 : 38, std::to_string(event.quantity));
        if (event.type == EventType::Trade) {
            add(31, format_price(event.price));
            add(382, "1");
            add(375, std::to_string(event.resting_id));
        } else if (event.price > 0) {
            add(44, format_price(event.price));
        }
    }
    body += kSoh;
    return body;
}

std::string execution_report(const Event& event) {
    return frame(execution_body(event));
}

std::string_view to_string(ParseError error) {
    switch (error) {
        case ParseError::Malformed: return "malformed message";
        case ParseError::BadBodyLength: return "wrong body length";
        case ParseError::BadChecksum: return "wrong checksum";
        case ParseError::MissingField: return "missing required field";
        case ParseError::InvalidValue: return "invalid field value";
        case ParseError::UnsupportedMessage: return "unsupported message type";
    }
    return "unknown error";
}

}  // namespace me::fix
