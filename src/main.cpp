// Reads one FIX message per line from stdin and prints execution reports.
// '|' stands in for the unprintable SOH delimiter. A line that starts with
// "35=" is framed automatically, so sessions can be typed by hand.
#include <algorithm>
#include <iostream>
#include <string>

#include "me/engine.hpp"
#include "me/fix.hpp"

int main() {
    int bad_lines = 0;
    me::Engine engine([](const me::Event& event) {
        std::string report = me::fix::execution_report(event);
        std::replace(report.begin(), report.end(), me::fix::kSoh, '|');
        std::cout << report << '\n';
    });

    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty() || line.front() == '#') continue;
        std::replace(line.begin(), line.end(), '|', me::fix::kSoh);
        if (line.starts_with("35=")) {
            if (line.back() != me::fix::kSoh) line += me::fix::kSoh;
            line = me::fix::frame(line);
        }
        const auto result = me::fix::parse(line);
        if (const auto* command = std::get_if<me::Command>(&result)) {
            engine.submit(*command);
        } else {
            std::cerr << "rejected input: " << me::fix::to_string(std::get<me::fix::ParseError>(result)) << '\n';
            ++bad_lines;
        }
    }
    engine.stop();
    return bad_lines == 0 ? 0 : 1;
}
