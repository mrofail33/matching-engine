#include "me/fix.hpp"

#include <gtest/gtest.h>

#include <algorithm>

namespace me::fix {
namespace {

std::string soh(std::string text) {
    std::replace(text.begin(), text.end(), '|', kSoh);
    return text;
}

std::variant<Command, ParseError> parse_body(const std::string& body) { return parse(frame(soh(body))); }

void expect_error(const std::variant<Command, ParseError>& result, ParseError error) {
    ASSERT_TRUE(std::holds_alternative<ParseError>(result));
    EXPECT_EQ(std::get<ParseError>(result), error);
}

TEST(Fix, ParsesLimitOrder) {
    const auto result = parse_body("35=D|11=42|54=1|38=100|40=2|44=101.25|");
    ASSERT_TRUE(std::holds_alternative<Command>(result));
    const auto& order = std::get<NewOrder>(std::get<Command>(result));
    EXPECT_EQ(order.id, 42U);
    EXPECT_EQ(order.side, Side::Buy);
    EXPECT_EQ(order.type, OrderType::Limit);
    EXPECT_EQ(order.price, 10125);
    EXPECT_EQ(order.quantity, 100U);
}

TEST(Fix, ParsesMarketIocAndCancel) {
    const auto market = parse_body("35=D|11=1|54=2|38=5|40=1|");
    EXPECT_EQ(std::get<NewOrder>(std::get<Command>(market)).type, OrderType::Market);
    const auto ioc = parse_body("35=D|11=1|54=2|38=5|40=2|44=10|59=3|");
    EXPECT_EQ(std::get<NewOrder>(std::get<Command>(ioc)).type, OrderType::Ioc);
    const auto cancel = parse_body("35=F|11=2|41=1|");
    EXPECT_EQ(std::get<CancelOrder>(std::get<Command>(cancel)).id, 1U);
}

TEST(Fix, ParsesFillOrKillAndReplace) {
    const auto fok = parse_body("35=D|11=1|54=1|38=5|40=2|44=10|59=4|");
    EXPECT_EQ(std::get<NewOrder>(std::get<Command>(fok)).type, OrderType::Fok);

    const auto result = parse_body("35=G|11=2|41=1|54=1|38=7|40=2|44=10.50|");
    const auto& replace = std::get<ReplaceOrder>(std::get<Command>(result));
    EXPECT_EQ(replace.id, 1U);
    EXPECT_EQ(replace.new_id, 2U);
    EXPECT_EQ(replace.price, 1050);
    EXPECT_EQ(replace.quantity, 7U);
    expect_error(parse_body("35=G|11=2|41=1|38=7|"), ParseError::MissingField);
    expect_error(parse_body("35=G|11=2|41=1|38=7|40=1|44=10|"), ParseError::InvalidValue);
}

TEST(Fix, ParsesPriceForms) {
    const auto price = [](const std::string& text) {
        return std::get<NewOrder>(std::get<Command>(parse_body("35=D|11=1|54=1|38=1|40=2|44=" + text + "|"))).price;
    };
    EXPECT_EQ(price("7"), 700);
    EXPECT_EQ(price("7.5"), 750);
    EXPECT_EQ(price("7.05"), 705);
}

// Expected value worked out separately, so frame() is not only checked by parse().
TEST(Fix, ChecksumMatchesHandComputedValue) {
    // "8=FIX.4.2|9=5|35=0|" sums to 929 with SOH delimiters; 929 % 256 = 161.
    EXPECT_EQ(frame(soh("35=0|")), soh("8=FIX.4.2|9=5|35=0|10=161|"));
}

TEST(Fix, RejectsCorruptFrames) {
    std::string message = frame(soh("35=D|11=1|54=1|38=100|40=2|44=10|"));
    std::string flipped = message;
    flipped[flipped.find("38=100") + 3] = '9';
    expect_error(parse(flipped), ParseError::BadChecksum);

    std::string wrong_length = message;
    ++wrong_length[wrong_length.find("9=") + 2];
    expect_error(parse(wrong_length), ParseError::BadBodyLength);

    for (std::size_t length = 0; length < message.size(); ++length) {
        EXPECT_TRUE(std::holds_alternative<ParseError>(parse(std::string_view(message).substr(0, length))));
    }
}

TEST(Fix, RejectsBadFields) {
    expect_error(parse_body("35=D|11=1|54=1|40=1|"), ParseError::MissingField);
    expect_error(parse_body("35=D|11=1|54=1|38=5|40=2|"), ParseError::MissingField);
    expect_error(parse_body("35=D|11=1|54=9|38=5|40=1|"), ParseError::InvalidValue);
    expect_error(parse_body("35=D|11=1|54=1|38=-5|40=1|"), ParseError::InvalidValue);
    expect_error(parse_body("35=D|11=1|54=1|38=5|40=2|44=1.234|"), ParseError::InvalidValue);
    expect_error(parse_body("35=D|11=1|54=1|38=5|40=2|44=99999999999999999999|"), ParseError::InvalidValue);
    expect_error(parse_body("35=A|11=1|"), ParseError::UnsupportedMessage);
    expect_error(parse_body("35=D|junk|"), ParseError::Malformed);
}

TEST(Fix, FormatsTradeReport) {
    const auto report = execution_report({.type = EventType::Trade, .order_id = 3, .resting_id = 1,
                                          .side = Side::Buy, .price = 10105, .quantity = 50});
    EXPECT_NE(report.find(soh("|32=50|31=101.05|")), std::string::npos);
}

}  // namespace
}  // namespace me::fix
