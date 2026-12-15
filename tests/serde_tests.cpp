#include "serde/binary.hpp"
#include <sstream>

namespace {
void expect(bool ok) { if (!ok) throw std::logic_error("serde fixture mismatch"); }
void rejects(auto fn) {
    try { fn(); } catch (const std::runtime_error&) { return; }
    throw std::logic_error("invalid binary accepted");
}
}
int main() {
    using namespace serde;
    const Buffer fixture{0x34,0x12,0xac,2,1,0,0,0,0,0,0,0,128,3,'a',0,'b'};
    Writer out(fixture.size());
    out.fixed<std::uint16_t>(0x1234);
    out.count(300);
    out.integer(-1);
    out.fixed(-0.0);
    out.text(std::string_view("a\0b", 3));
    expect(out.data() == fixture);
    rejects([&] { out.byte(0); });
    auto parse = [](View v) {
        Reader in(v);
        expect(in.fixed<std::uint16_t>() == 0x1234 && in.count() == 300 && in.integer() == -1);
        expect(std::bit_cast<std::uint64_t>(in.fixed<double>()) == (1ULL << 63));
        expect(in.text() == std::string_view("a\0b", 3));
        in.finish();
    };
    parse(fixture);
    for (std::size_t n = 0; n < fixture.size(); ++n) rejects([&] { parse(View(fixture).first(n)); });
    for (auto v : {Buffer{128,0}, Buffer(10,255), Buffer{255,255,255,255,255,255,255,255,255,2}})
        rejects([&] { Reader(v).count(); });
    rejects([] { checkedBytes(UINT64_MAX, 2, SIZE_MAX); });
    rejects([&] { Reader(fixture).finish(); });
    Writer numbers(32);
    numbers.integer(INT64_MIN);
    numbers.integer(INT64_MAX);
    constexpr std::uint64_t nan = 0x7ff8000000000042ULL;
    numbers.fixed(std::bit_cast<double>(nan));
    Reader in(numbers.data());
    expect(in.integer() == INT64_MIN && in.integer() == INT64_MAX &&
           std::bit_cast<std::uint64_t>(in.fixed<double>()) == nan);
    in.finish();
    std::stringstream stream;
    write(stream, fixture);
    StreamReader input(stream, fixture.size());
    Buffer copy(fixture.size());
    input.read(std::span(copy).first(2));
    input.read(std::span(copy).subspan(2));
    input.finish();
    expect(copy == fixture);
    rejects([&] { input.read(copy); });
    rejects([&] { StreamReader(stream, copy.size()).read(copy); });
    stream.setstate(std::ios::badbit);
    rejects([&] { write(stream, copy); });
}
