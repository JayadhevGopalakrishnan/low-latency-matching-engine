#include "matching/replay.hpp"

#include <charconv>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t begin = 0;
    while (true) {
        const auto end = line.find(',', begin);
        std::string field = line.substr(begin, end == std::string::npos ? end : end - begin);
        const auto first = field.find_first_not_of(" \t\r");
        const auto last = field.find_last_not_of(" \t\r");
        fields.push_back(first == std::string::npos ? "" : field.substr(first, last - first + 1));
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    return fields;
}
template<class T> T number(const std::string& text) {
    T result{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
        throw std::invalid_argument("invalid or out-of-range integer: " + text);
    return result;
}
matching::Command parse(const std::vector<std::string>& f) {
    using namespace matching;
    if (f[0] == "CANCEL" && f.size() == 2) {
        Order order;
        order.id = number<OrderId>(f[1]);
        return {CommandType::Cancel, order};
    } else if (f[0] == "NEW" && f.size() == 7) {
        if ((f[2] != "BUY" && f[2] != "SELL") ||
            (f[3] != "LIMIT" && f[3] != "MARKET") ||
            (f[6] != "GTC" && f[6] != "IOC"))
            throw std::invalid_argument("expected BUY/SELL, LIMIT/MARKET, GTC/IOC");
        return {CommandType::Submit, {number<OrderId>(f[1]), f[2] == "BUY" ? Side::Buy : Side::Sell,
                     f[3] == "LIMIT" ? OrderType::Limit : OrderType::Market,
                     number<Price>(f[4]), number<Quantity>(f[5]),
                     f[6] == "GTC" ? TimeInForce::GTC : TimeInForce::IOC}};
    } else if (f[0] == "BOOK" && f.size() == 1) {
        return {CommandType::Snapshot, {}};
    } else throw std::invalid_argument("expected NEW,id,side,type,price,quantity,tif; CANCEL,id; or BOOK");
}
}

int main(int argc, char** argv) {
    if (argc > 2 || (argc == 2 && std::string_view(argv[1]) == "--help")) {
        std::cout << "Usage: matching_cli [orders.csv]\n"
                     "Loads file/stdin into RAM until EOF, matches, then prints results.\n"
                     "No file or console I/O during matching. Prices are integer ticks.\n"
                     "NEW,1,BUY,LIMIT,10000,25,GTC\nCANCEL,1\nBOOK\n"
                     "Exit codes: 0 parsed all input, 1 I/O failure, 2 malformed rows.\n"
                     "Business-rule rejections are emitted as REJECTED events.\n";
        return argc > 2 ? 2 : 0;
    }
    std::ifstream file;
    if (argc == 2) {
        file.open(argv[1]);
        if (!file) { std::cerr << "Cannot open input file: " << argv[1] << '\n'; return 1; }
    }
    auto& input = argc == 2 ? static_cast<std::istream&>(file) : std::cin;
    // Phase 1: load and parse all input. No book operations are interleaved with disk reads.
    std::vector<matching::Command> commands;
    std::string line;
    std::size_t line_number = 0, errors = 0;
    while (std::getline(input, line)) {
        ++line_number;
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line[first] == '#') continue;
        const auto fields = split(line);
        if (fields == std::vector<std::string>{"action", "id", "side", "type", "price", "quantity", "tif"}) continue;
        try { commands.push_back(parse(fields)); }
        catch (const std::invalid_argument& error) {
            std::cerr << "Line " << line_number << ": " << error.what() << '\n';
            ++errors;
        }
    }
    if (input.bad()) { std::cerr << "Input failure\n"; return 1; }
    if (file.is_open()) {
        file.clear();
        file.close();
        if (file.fail()) { std::cerr << "Input close failure\n"; return 1; }
    }
    // Phase 2: matching and event capture access process memory only.
    const auto result = matching::replay(commands);
    // Phase 3: output occurs after every command has finished matching.
    std::cout << "event,order_id,maker_id,side,price,quantity,reason\n";
    for (const auto& row : result.rows)
        std::cout << row.type << ',' << row.order_id << ',' << row.maker_id << ','
                  << matching::name(row.side) << ',' << row.price << ',' << row.quantity
                  << ',' << matching::name(row.reason) << '\n';
    std::cout.flush();
    if (!std::cout) { std::cerr << "Output failure\n"; return 1; }
    return errors == 0 ? 0 : 2;
}

