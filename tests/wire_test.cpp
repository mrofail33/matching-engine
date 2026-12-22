#include <gtest/gtest.h>
#include "me/fix.hpp"
#include "me/wire.hpp"

namespace me::wire {
namespace {
std::string make_frame(std::string extra = {}, std::string stamp = "20260228-23:59:59.012") {
    return fix::frame(field(35, "0") + field(49, "CLIENT") + field(56, "ENGINE") + field(34, "42") +
                      field(52, stamp) + extra);
}

TEST(Wire, EverySplitPoint) {
    const auto frame = make_frame();
    for (std::size_t i = 0; i < frame.size(); ++i) {
        auto bytes = frame.substr(0, i);
        EXPECT_FALSE(take_frame(bytes).has_value());
        bytes.append(frame.substr(i));
        EXPECT_EQ(take_frame(bytes), frame);
        EXPECT_TRUE(bytes.empty());
    }
}

TEST(Wire, CoalescedAndPartialFrames) {
    const auto a = make_frame(), b = make_frame(field(112, "probe"));
    auto bytes = a + b + a.substr(0, 8);
    EXPECT_EQ(take_frame(bytes), a);
    EXPECT_EQ(take_frame(bytes), b);
    EXPECT_FALSE(take_frame(bytes));
    EXPECT_EQ(bytes, a.substr(0, 8));
}

TEST(Wire, BoundsBodyLengthBeforeBuffering) {
    for (auto length : {"-1", "0", "16385", "1x", "99999999999999"}) {
        std::string bytes = field(8, "FIX.4.2") + field(9, length);
        EXPECT_THROW(take_frame(bytes), ProtocolError);
    }
    auto incomplete = field(8, "FIX.4.2") + "9=000000";
    EXPECT_THROW(take_frame(incomplete), ProtocolError);
}

TEST(Wire, RequiresCompIdsAndChecksum) {
    const auto no_ids = fix::frame(field(35, "0") + field(34, "1") + field(52, now_utc()));
    EXPECT_THROW((void)Message(no_ids), ProtocolError);
    auto frame = make_frame();
    frame[frame.size() - 2] ^= 1;
    EXPECT_THROW((void)Message(frame), ProtocolError);
}

TEST(Wire, RejectsDuplicatesAndNul) {
    for (const auto& extra : {field(34, "100"), field(10, "333"), field(11, "a") + field(11, "b"),
                              field(58, std::string("a\0b", 3)), field(49, "other")}) {
        EXPECT_THROW((void)Message(make_frame(extra)), ProtocolError);
    }
}

TEST(Wire, ChecksCalendarAndTime) {
    EXPECT_EQ(Message(make_frame({}, "20240229-00:00:00")).sequence(), 42U);
    for (auto stamp : {"20260229-00:00:00", "20260102-24:00:00", "20261203-01:60:00", "20261203-01:00:60",
                       "20261203-01:00:00.1", "missing"}) {
        EXPECT_THROW((void)Message(make_frame({}, stamp)), ProtocolError);
    }
}

TEST(Wire, RequiresOriginalTimeOnDuplicates) {
    EXPECT_THROW((void)Message(make_frame(field(43, "Y"))), ProtocolError);
    const auto frame = make_frame(field(43, "Y") + field(122, now_utc()));
    EXPECT_EQ(Message(frame).get(43), "Y");
}

TEST(Wire, PositiveSequenceRange) {
    EXPECT_EQ(number("2147483647"), max_seq);
    EXPECT_EQ(number("0", true), 0U);
    for (const char* value : {"", "0", "-3", "2147483648", " 5", "5.1", "1x"})
        EXPECT_THROW(number(value), ProtocolError);
}

TEST(Wire, ReplaysOriginalSequenceAndTimeWithFreshChecksum) {
    const Packet packet{14, field(35, "8") + field(11, "42"), "20260505-10:10:10"};
    const auto orig = packet.encode(), replay = packet.encode(true);
    ASSERT_TRUE(std::holds_alternative<std::string_view>(fix::checked_body(replay)));
    EXPECT_EQ(orig.find(field(43, "Y")), std::string::npos);
    EXPECT_NE(replay.find(field(34, "14") + field(43, "Y")), std::string::npos);
    EXPECT_NE(replay.find(field(122, packet.stamp) + field(11, "42")), std::string::npos);
}

TEST(Wire, VerifiesBadLengthAndBadPrefix) {
    auto frame = make_frame();
    frame[frame.find("9=") + 2] = '9';
    EXPECT_THROW((void)Message(frame), ProtocolError);
    std::string bytes = "8=FIX.4.4";
    EXPECT_THROW(take_frame(bytes), ProtocolError);
}
}  // namespace
}  // namespace me::wire
