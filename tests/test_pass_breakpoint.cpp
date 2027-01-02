#include <catch2/catch_test_macros.hpp>

#include <tm_core/dbgshl_cmd.h>
#include <tm_core/tcp_connection.h>
#include <tm_session/debug_controller.h>
#include <tm_session/session_controller.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>
#include <functional>
#include <map>
#include <set>

namespace core = opentm::tm_core;
namespace cmd  = opentm::tm_core::dbgshl::cmd;
using opentm::tm_ui::debug_controller;
using opentm::tm_ui::session_controller;

namespace {

void put(std::vector<std::byte>& v, std::uint64_t x, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) v.push_back(static_cast<std::byte>((x >> (8 * i)) & 0xff));
}

std::uint64_t get(const std::vector<std::byte>& v, std::size_t at, int bytes) {
    std::uint64_t x = 0;
    for (int i = 0; i < bytes; ++i) x = (x << 8) | std::to_integer<std::uint8_t>(v.at(at + i));
    return x;
}

constexpr std::uint32_t nop = 0x60000000, blr = 0x4e800020, bctr = 0x4e800420, trap = 0x7fe00008;

// Runs threads the way the console does: a breakpoint stops a thread before the
// instruction, also when the thread is continued from right there. Reading memory
// gives a trap where a breakpoint is.
struct fake_console {
    QTcpServer  server;
    QTcpSocket* sock = nullptr;
    std::map<std::uint64_t, std::uint32_t> code;      // what is not in here is a nop
    std::map<std::uint64_t, std::uint64_t> pc;        // by thread
    std::map<std::uint64_t, std::uint64_t> goes;      // where branches that are taken go
    std::set<std::uint64_t> breakpoints, waits;       // waits: needs another thread to run
    std::uint64_t watch = 0, touches = 0;             // the instruction at `touches` hits the watchpoint
    std::uint64_t lr = 0, ctr = 0;
    std::uint64_t end = 0x20000;                      // running past it means running on
    std::vector<std::size_t> continued;               // how many threads each time
    std::vector<std::byte> rx;
    int requests = 0;
    struct spu_group { std::uint32_t state = 7; std::vector<std::uint32_t> threads; };
    std::map<std::uint32_t, spu_group> spu;
    std::vector<std::uint32_t> spu_continued, store_lengths;
    bool store_answers = true;
    int lost = 0;                                     // how many answers about SPU threads do not come

    void spu_event(std::uint32_t reason, std::uint32_t group, std::uint32_t thread = 0) {
        std::vector<std::byte> b;
        for (std::uint32_t x : {reason, group, thread, 0x80u, 0u, 0u}) put(b, x, 4);
        send(cmd::stop_event, 0, b);
    }

    static constexpr std::uint16_t echo = 0x7777;     // a category that only this test knows

    void send(std::uint32_t command, std::uint32_t id, const std::vector<std::byte>& payload, std::uint32_t result = 0) {
        core::deci3_frame f;
        f.direction = core::deci3_direction::target_to_host;
        f.category  = 0x0200;
        f.session_b = 0x02100000;
        for (std::uint32_t x : {command, id, static_cast<std::uint32_t>(payload.size()), 0x01010200u, result}) put(f.payload, x, 4);
        f.payload.insert(f.payload.end(), payload.begin(), payload.end());
        f.payload.push_back(std::byte{0});
        std::vector<std::byte> out;
        core::encode_frame(f, out);
        sock->write(reinterpret_cast<const char*>(out.data()), static_cast<qint64>(out.size()));
    }

    void stop(std::uint64_t thread, std::uint32_t reason) {
        std::vector<std::byte> b;
        put(b, reason, 4); put(b, thread, 8); put(b, 0, 4); put(b, pc[thread], 8); put(b, 0xd0100000, 8);
        send(cmd::stop_event, 0, b);
    }

    void run(std::uint64_t thread, bool alone) {
        int left = 100000;   // a program that got away would never end
        for (auto& at = pc[thread]; at < end && left-- > 0;) {
            if (breakpoints.contains(at)) return stop(thread, core::dbgp::stop_reason_breakpoint);
            if (watch != 0 && at == touches) return stop(thread, core::dbgp::stop_reason_watchpoint);
            if (alone && waits.contains(at)) return;
            const auto to = goes.find(at);
            at = to != goes.end() ? to->second : at + 4;
        }
    }

    void on_request(const std::vector<std::byte>& p) {
        const auto command = static_cast<std::uint32_t>(get(p, 0, 4)) | 0x80000000u;
        const auto id      = static_cast<std::uint32_t>(get(p, 4, 4));
        const std::vector<std::byte> body(p.begin() + 16, p.end() - 1);
        std::vector<std::byte> reply;
        switch (command) {
        case cmd::read_memory: {
            const auto base = get(body, 0, 8);
            put(reply, base, 8);
            for (std::uint64_t a = base; a < base + get(body, 8, 8); a += 4) put(reply, breakpoints.contains(a) ? trap : code.contains(a) ? code[a] : nop, 4);
            return send(command, id, reply);
        }
        case cmd::read_ppu_registers:
            put(reply, get(body, 0, 8), 8);
            for (std::uint32_t x : {0u, 0u, 0u, 0u, 0x000f000fu, 0u, 0u}) put(reply, x, 4);
            put(reply, pc[get(body, 0, 8)], 8); put(reply, 0, 4); put(reply, lr, 8); put(reply, ctr, 8);
            return send(command, id, reply);
        case cmd::set_ppu_breakpoint:
        case cmd::step_ppu_thread:
            return send(command, id, reply, breakpoints.insert(get(body, 0, 8)).second ? 0 : 0xffffffffu);
        case cmd::clear_ppu_breakpoint:
            return send(command, id, reply, breakpoints.erase(get(body, 0, 8)) != 0 ? 0 : 0x80010005u);
        case cmd::set_data_watchpoint:
            watch = body.back() == std::byte{core::dbgp::watch_off} ? 0 : 1;
            return send(command, id, reply);
        case cmd::continue_ppu_thread:
            send(command, id, reply);
            continued.push_back(body.size() / 8);
            for (std::size_t i = 0; i < body.size(); i += 8) run(get(body, i, 8), body.size() == 8);
            return;
        case cmd::get_thread_list:
            for (auto n : {std::size_t{1}, spu.size()}) put(reply, n, 4);
            put(reply, 0x1000099, 8);
            for (const auto& [group, g] : spu) put(reply, group, 4);
            return send(command, id, reply);
        case cmd::get_spu_group_info: {
            const auto group = static_cast<std::uint32_t>(get(body, 0, 4));
            if (!spu.contains(group)) return send(command, id, reply, 0x80010005u);
            put(reply, spu[group].state, 4); put(reply, group, 4); put(reply, 100, 4); put(reply, spu[group].threads.size(), 4);
            for (auto t : spu[group].threads) put(reply, t, 4);
            for (char c : {'p', 'a', 'i', 'r', '\0'}) reply.push_back(static_cast<std::byte>(c));
            return send(command, id, reply);
        }
        case cmd::get_spu_thread_info:
            if (lost > 0) { --lost; return; }
            put(reply, 0x04010100, 4); put(reply, get(body, 0, 4), 4);
            for (char c : {'a', '.', 'e', 'l', 'f', '\0', 'w', '\0'}) reply.push_back(static_cast<std::byte>(c));
            return send(command, id, reply);
        case cmd::continue_spu_group:
            spu_continued.push_back(static_cast<std::uint32_t>(get(body, 0, 4)));
            spu[spu_continued.back()].state = 2;
            return send(command, id, body);
        case cmd::stop_spu_group: {
            const auto group = static_cast<std::uint32_t>(get(body, 0, 4));
            spu[group].state = 7;
            send(command, id, body);
            for (auto t : spu[group].threads) spu_event(core::dbgp::event_spu_stopped, group, t);
            return;
        }
        case cmd::read_spu_local_store: {
            const auto address = get(body, 4, 4), length = get(body, 8, 4);
            store_lengths.push_back(static_cast<std::uint32_t>(length));
            if (!store_answers) return;
            if (address + length > 0x40000) return send(command, id, reply, 0xffffffffu);
            reply.assign(body.begin(), body.begin() + 8);
            for (auto a = address; a < address + length; ++a) put(reply, a / 0x100, 1);
            return send(command, id, reply);
        }
        default:
            return send(command, id, reply);
        }
    }

    void read() {
        const auto got = sock->readAll();
        const auto* d  = reinterpret_cast<const std::byte*>(got.constData());
        rx.insert(rx.end(), d, d + got.size());
        for (auto r = core::decode_frame(rx); r.frame; r = core::decode_frame(rx)) {
            const auto frame = *r.frame;
            rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(r.consumed));
            if (frame.category == echo) {
                std::vector<std::byte> out;
                core::encode_frame(frame, out);
                sock->write(reinterpret_cast<const char*>(out.data()), static_cast<qint64>(out.size()));
                continue;
            }
            ++requests;
            on_request(frame.payload);
        }
    }
};

struct bench {
    int argc = 1;
    char name[6] = "tests";
    char* argv[2] = {name, nullptr};
    std::unique_ptr<QCoreApplication> app{QCoreApplication::instance() ? nullptr : new QCoreApplication(argc, argv)};
    fake_console         ps3;
    core::tcp_connection conn;
    session_controller   session{nullptr};
    debug_controller     dbg{&conn, &session};
    std::vector<std::pair<quint64, quint64>> stops;
    int answers = 0, echoes = 0;

    static constexpr quint64 main = 0x1000099, other = 0x100009a;

    bench() {
        REQUIRE(ps3.server.listen(QHostAddress::LocalHost));
        QObject::connect(&conn, &core::tcp_connection::frame_received, &dbg, &debug_controller::on_frame_received);
        QObject::connect(&conn, &core::tcp_connection::frame_received, [this](const core::deci3_frame& f) { ++(f.category == fake_console::echo ? echoes : answers); });
        QObject::connect(&dbg, &debug_controller::thread_stopped, [this](quint64 t, quint64 a, quint32) { stops.emplace_back(t, a); });
        conn.set_single_socket(true);
        conn.connect_to_target(QHostAddress::LocalHost, ps3.server.serverPort());
        REQUIRE(until([&] { return ps3.server.hasPendingConnections(); }));
        ps3.sock = ps3.server.nextPendingConnection();
        QObject::connect(ps3.sock, &QTcpSocket::readyRead, [this] { ps3.read(); });
        ps3.sock->write(QByteArray(6, '\0'));
        REQUIRE(until([&] { return conn.current_state() == core::tcp_connection::state::ready; }));
    }

    static bool until(const std::function<bool()>& f, int ms = 3000) {
        QElapsedTimer t;
        t.start();
        while (!f() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents, 5);
        return f();
    }
    // Until everything is answered, however slow the computer is: an echo comes back after
    // what was sent before it. If there was anything else, that may have led to more.
    void settle() {
        until([] { return false; }, 60);   // for the timers of the debugger
        for (int round = 0; round < 100; ++round) {
            const int seen = answers + ps3.requests, before = echoes;
            core::deci3_frame f;
            f.category = fake_console::echo;
            REQUIRE(conn.send_frame(f));
            REQUIRE(until([&] { return echoes > before; }));
            if (answers + ps3.requests == seen) return;
        }
        FAIL("the debugger and the console never stop talking");
    }

    // stands at a breakpoint that is set, like after a stop there
    void at_breakpoint(quint64 address, quint64 thread = main) {
        dbg.set_breakpoint(address);
        settle();
        ps3.pc[thread] = address;
        ps3.stop(thread, core::dbgp::stop_reason_breakpoint);
        settle();
        stops.clear();
    }
    bool stopped_once_at(quint64 address, quint64 thread = main) {
        settle();
        return stops == std::vector<std::pair<quint64, quint64>>{{thread, address}} && !dbg.is_running();
    }
};

} // namespace

TEST_CASE("going on from a breakpoint gets past it and keeps it", "[debug_controller]") {
    bench b;
    using set = std::set<std::uint64_t>;
    b.at_breakpoint(0x1000);

    SECTION("a step moves by one instruction") {
        b.dbg.step_to(b.main, 0x1004);
        CHECK(b.stopped_once_at(0x1004));
        CHECK(b.ps3.breakpoints == set{0x1000});
        b.dbg.step_to(b.main, 0x1008);
        b.settle();
        CHECK(b.stops.back().second == 0x1008);
        CHECK(b.ps3.breakpoints == set{0x1000});
    }
    SECTION("a resume runs on") {
        b.dbg.resume({b.main});
        b.settle();
        CHECK(b.stops.empty());
        CHECK(b.dbg.is_running());
        CHECK(b.ps3.pc[b.main] == b.ps3.end);
        CHECK(b.ps3.breakpoints == set{0x1000});
    }
    SECTION("a resume in a loop stops there again, one round later") {
        b.ps3.goes[0x1010] = 0x1000;
        b.dbg.resume({b.main});
        CHECK(b.stopped_once_at(0x1000));
        CHECK(b.ps3.continued.size() == 2);
    }
    SECTION("the next instruction has a breakpoint, too") {
        b.dbg.set_breakpoint(0x1004);
        b.settle();
        SECTION("resume") { b.dbg.resume({b.main}); }
        SECTION("step") { b.dbg.step_to(b.main, 0x1004); }
        CHECK(b.stopped_once_at(0x1004));
        CHECK(b.ps3.breakpoints == set{0x1000, 0x1004});
    }
    SECTION("stepping over a call keeps the breakpoint on during the call") {
        b.ps3.code[0x1000] = 0x48001001;   // bl 0x2000
        b.ps3.goes = {{0x1000, 0x2000}, {0x2008, 0x1004}};
        SECTION("and it comes back") {
            b.dbg.step_to(b.main, 0x1004);
            CHECK(b.stopped_once_at(0x1004));
        }
        SECTION("and it calls itself") {
            b.ps3.goes[0x2004] = 0x1000;
            b.dbg.step_to(b.main, 0x1004);
            CHECK(b.stopped_once_at(0x1000));
        }
        CHECK(b.ps3.breakpoints == set{0x1000});
    }
    SECTION("a conditional branch") {
        b.ps3.code[0x1000] = 0x41820020;   // beq 0x1020
        SECTION("taken") { b.ps3.goes[0x1000] = 0x1020; }
        SECTION("not taken") {}
        b.dbg.resume({b.main});
        b.settle();
        CHECK(b.stops.empty());
        CHECK(b.ps3.pc[b.main] == b.ps3.end);
        CHECK(b.ps3.breakpoints == set{0x1000});
    }
    SECTION("a branch through a register") {
        SECTION("lr") { b.ps3.code[0x1000] = blr; b.ps3.lr = 0x3000; b.ps3.ctr = 0x5000; }
        SECTION("ctr") { b.ps3.code[0x1000] = bctr; b.ps3.ctr = 0x3000; b.ps3.lr = 0x5000; }
        b.ps3.goes[0x1000] = 0x3000;
        b.dbg.resume({b.main});
        b.settle();
        CHECK(b.stops.empty());
        CHECK(b.ps3.pc[b.main] == b.ps3.end);
        CHECK(b.ps3.breakpoints == set{0x1000});
    }
    SECTION("reading memory shows the instruction and not the trap") {
        QByteArray seen;
        QObject::connect(&b.dbg, &debug_controller::memory_ready, [&](quint64, QByteArray d) { seen = d; });
        b.ps3.code[0x1004] = blr;
        b.dbg.set_breakpoint(0x1004);
        b.settle();
        b.dbg.read_memory(0xffe, 0x10);
        b.settle();
        CHECK(seen.toHex() == "0000" "60000000" "4e800020" "60000000" "6000");
        b.dbg.clear_breakpoint(0x1004);
        b.ps3.code[0x1004] = trap;   // one that belongs to the program
        b.settle();
        b.dbg.read_memory(0x1004, 4);
        b.settle();
        CHECK(seen.toHex() == "7fe00008");
    }
    SECTION("a branch to itself stays, and is reported") {
        b.ps3.code[0x1000] = 0x48000000;
        b.ps3.goes[0x1000] = 0x1000;
        b.dbg.step_to(b.main, 0x1000);
        CHECK(b.stopped_once_at(0x1000));
        CHECK(b.ps3.breakpoints == set{0x1000});
    }
    SECTION("two threads stand at breakpoints") {
        b.at_breakpoint(0x1800, b.other);
        b.dbg.resume({b.main, b.other});
        b.settle();
        // main runs into the other one's breakpoint, which is a real stop
        CHECK(b.ps3.pc[b.other] == b.ps3.end);
        REQUIRE(b.stops.size() == 1);
        CHECK(b.stops[0] == std::pair<quint64, quint64>{b.main, 0x1800});
        CHECK(b.ps3.breakpoints == set{0x1000, 0x1800});
    }
    SECTION("an instruction that waits for another thread") {
        b.ps3.pc[b.other] = 0x4000;
        b.ps3.waits = {0x1000};
        b.dbg.resume({b.main, b.other});
        CHECK(b.until([&] { return b.ps3.pc[b.main] == b.ps3.end; }));
        b.settle();
        CHECK(b.stops.empty());
        CHECK(b.ps3.breakpoints == set{0x1000});
    }
    SECTION("halting before it got anywhere puts everything back") {
        b.ps3.waits = {0x1000};
        b.dbg.resume({b.main});
        b.settle();
        CHECK(b.ps3.breakpoints == set{0x1004});
        b.dbg.halt({b.main});
        b.settle();
        CHECK_FALSE(b.dbg.is_running());
        CHECK(b.ps3.breakpoints == set{0x1000});
    }
    SECTION("removing it meanwhile does not bring it back") {
        b.ps3.waits = {0x1000};
        b.dbg.resume({b.main});
        b.settle();
        b.dbg.clear_breakpoint(0x1000);
        b.dbg.halt({b.main});
        b.settle();
        CHECK(b.ps3.breakpoints.empty());
        CHECK(b.dbg.breakpoints().isEmpty());
    }
    SECTION("detaching removes it and resumes right away") {
        b.dbg.clear_breakpoint(0x1000);
        b.dbg.resume({b.main});
        b.settle();
        CHECK(b.ps3.continued.size() == 1);
        CHECK(b.ps3.pc[b.main] == b.ps3.end);
        CHECK(b.ps3.breakpoints.empty());
    }
}

TEST_CASE("going on from the watchpoint gets past it and keeps it", "[debug_controller]") {
    bench b;
    b.dbg.set_watchpoint(0x9000, core::dbgp::watch_write);
    b.ps3.touches = 0x1010;
    b.ps3.pc[b.main] = 0x1000;
    b.settle();
    b.dbg.resume({b.main});
    REQUIRE(b.stopped_once_at(0x1010));
    b.stops.clear();

    SECTION("resume") {
        b.dbg.resume({b.main});
        b.settle();
        CHECK(b.stops.empty());
        CHECK(b.ps3.pc[b.main] == b.ps3.end);
    }
    SECTION("step") {
        b.dbg.step_to(b.main, 0x1014);
        CHECK(b.stopped_once_at(0x1014));
    }
    SECTION("resume with a breakpoint at the same place") {
        b.dbg.set_breakpoint(0x1010);
        b.settle();
        b.dbg.resume({b.main});
        b.settle();
        CHECK(b.stops.empty());
        CHECK(b.ps3.pc[b.main] == b.ps3.end);
        CHECK(b.ps3.breakpoints == std::set<std::uint64_t>{0x1010});
    }
    CHECK(b.ps3.watch != 0);
}

TEST_CASE("SPU groups are listed with their threads, and again when something changes", "[debug][spu]") {
    bench b;
    b.ps3.spu[0x04010100] = {7, {0x00010100, 0x01010100}};
    QList<core::dbgp::spu_group_info> groups;
    int lists = 0;
    QObject::connect(&b.dbg, &debug_controller::spu_groups_ready, [&](quint32, const auto& now) { groups = now; ++lists; });

    // nobody has asked for them yet
    b.dbg.set_process(0x1010200);
    b.ps3.spu_event(core::dbgp::event_spu_stopped, 0x04010100, 0x00010100);
    b.until([] { return false; }, 300);
    CHECK(lists == 0);

    b.dbg.refresh_spu_groups();
    REQUIRE(b.until([&] { return lists == 1; }));
    REQUIRE(groups.size() == 1);
    CHECK(groups[0].name == "pair");
    CHECK(groups[0].state == core::dbgp::spu_group_stopped);
    REQUIRE(groups[0].threads.size() == 2);
    CHECK(groups[0].threads[1].thread_id == 0x01010100);
    CHECK(groups[0].threads[1].file == "a.elf");
    CHECK(groups[0].threads[1].name == "w");

    b.dbg.resume_spu_group(0x04010100);
    REQUIRE(b.until([&] { return lists == 2; }));
    CHECK(groups[0].state == core::dbgp::spu_group_running);
    b.dbg.halt_spu_group(0x04010100);   // an answer and an event for each thread, but one list
    REQUIRE(b.until([&] { return lists == 3; }));
    CHECK(groups[0].state == core::dbgp::spu_group_stopped);
    b.until([] { return false; }, 400);
    CHECK(lists <= 4);

    b.ps3.spu.clear();
    lists = 0;
    b.ps3.spu_event(core::dbgp::event_spu_group_ended, 0x04010100);
    REQUIRE(b.until([&] { return lists == 1; }));
    CHECK(groups.isEmpty());
}

TEST_CASE("an SPU group with the number of one that is gone is continued as well", "[debug][spu]") {
    bench b;
    b.dbg.set_process(0x1010200);
    b.dbg.resume({bench::main});
    b.settle();
    REQUIRE(b.dbg.is_running());
    b.ps3.spu_continued.clear();

    b.ps3.spu_event(core::dbgp::event_spu_at_start, 0x04010100, 0x00010100);
    b.settle();
    CHECK(b.ps3.spu_continued == std::vector<std::uint32_t>{0x04010100});

    // stopped by the user: that is no reason to continue it
    b.ps3.spu_event(core::dbgp::event_spu_stopped, 0x04010100, 0x00010100);
    b.ps3.spu_event(core::dbgp::event_spu_stopped, 0x04010200, 0x00010200);
    b.settle();
    CHECK(b.ps3.spu_continued.size() == 1);

    b.ps3.spu_event(core::dbgp::event_spu_group_ended, 0x04010100);
    b.ps3.spu_event(core::dbgp::event_spu_at_start, 0x04010100, 0x00010100);
    b.settle();
    CHECK(b.ps3.spu_continued == std::vector<std::uint32_t>{0x04010100, 0x04010100});
}

TEST_CASE("an SPU group is continued once when it starts, also if it was known before", "[debug][spu]") {
    bench b;
    b.dbg.set_process(0x1010200);
    b.ps3.spu[0x04010100] = {core::dbgp::spu_group_idle, {0x00010100, 0x01010100}};
    b.dbg.resume({bench::main});
    b.settle();
    REQUIRE(b.dbg.is_running());

    // in the order of the console: each thread is there, then each waits
    for (const std::uint32_t group : {0x04010100u, 0x04010200u}) {   // the second one is new
        INFO(group);
        b.ps3.spu_continued.clear();
        for (auto reason : {core::dbgp::event_spu_thread, core::dbgp::event_spu_at_start}) {
            for (const std::uint32_t thread : {0x00010000u, 0x01010000u}) b.ps3.spu_event(reason, group, thread | (group & 0xffff));
            b.settle();
            CHECK(b.ps3.spu_continued.size() == (reason == core::dbgp::event_spu_at_start ? 1 : 0));
        }
    }

    // it starts while the program stands, so it waits for Resume
    b.dbg.halt({bench::main});
    b.ps3.stop(bench::main, core::dbgp::stop_reason_halted);
    b.settle();
    REQUIRE_FALSE(b.dbg.is_running());
    b.ps3.spu_continued.clear();
    b.ps3.spu_event(core::dbgp::event_spu_group_ended, 0x04010100);
    b.ps3.spu_event(core::dbgp::event_spu_at_start, 0x04010100, 0x00010100);
    b.settle();
    CHECK(b.ps3.spu_continued.empty());
    b.dbg.resume({bench::main});
    b.settle();
    CHECK(std::count(b.ps3.spu_continued.begin(), b.ps3.spu_continued.end(), 0x04010100u) == 1);
}

TEST_CASE("SPU groups are listed even if an answer is lost", "[debug][spu]") {
    bench b;
    b.dbg.set_process(0x1010200);
    b.ps3.spu[0x04010100] = {7, {0x00010100, 0x01010100}};
    QList<core::dbgp::spu_group_info> groups;
    int lists = 0, left = 0;
    QObject::connect(&b.dbg, &debug_controller::spu_groups_ready, [&](quint32, const auto& now) { groups = now; ++lists; left = b.ps3.lost; });

    SECTION("once") {
        b.ps3.lost = 1;
        b.dbg.refresh_spu_groups();
        REQUIRE(b.until([&] { return lists == 1; }, 8000));
        CHECK(groups[0].threads[0].name == "w");
        CHECK(groups[0].threads[1].name == "w");
    }
    SECTION("always") {
        b.ps3.lost = 1000;
        b.dbg.refresh_spu_groups();
        REQUIRE(b.until([&] { return lists == 1; }, 20000));
        REQUIRE(groups.size() == 1);
        CHECK(groups[0].name == "pair");
        REQUIRE(groups[0].threads.size() == 2);
        CHECK(groups[0].threads[1].thread_id == 0x01010100);
        CHECK(left == 1000 - 6);   // it does not go on for ever
    }
    SECTION("always, while there are events") {
        b.ps3.lost = 1000;
        b.dbg.refresh_spu_groups();
        QTimer events;
        QObject::connect(&events, &QTimer::timeout, [&] { b.ps3.spu_event(core::dbgp::event_spu_stopped, 0x04010100, 0x00010100); });
        events.start(50);
        REQUIRE(b.until([&] { return lists == 1; }, 20000));
        CHECK(left == 1000 - 6);   // they do not start the count again
    }
}

TEST_CASE("the local store is read in parts that the console can send", "[debug][spu]") {
    bench b;
    b.dbg.set_process(0x1010200);
    std::optional<QByteArray> data;
    quint32 status = 0;
    QObject::connect(&b.dbg, &debug_controller::local_store_ready, [&](quint32 thread, quint32, const QByteArray& d, quint32 st) { CHECK(thread == 0x00010100); data = d; status = st; });

    b.dbg.read_local_store(0x00010100, 0x1f0, 0x900);
    REQUIRE(b.until([&] { return data.has_value(); }));
    CHECK(data->size() == 0x900);
    CHECK(static_cast<int>(data->at(0)) == 1);
    CHECK(static_cast<int>(data->at(0x10)) == 2);
    CHECK(static_cast<int>(data->at(0x8ff)) == 0xa);
    CHECK(b.ps3.store_lengths == std::vector<std::uint32_t>{0x400, 0x400, 0x100});

    // the console loses answers if it is asked for all at once
    b.ps3.store_lengths.clear();
    b.ps3.store_answers = false;
    b.dbg.read_local_store(0x00010100, 0, 0x40000);
    b.settle();
    CHECK(b.ps3.store_lengths.size() == 1);
    b.ps3.store_answers = true;
    data.reset();
    b.dbg.read_local_store(0x00010100, 0, 0x40000);
    REQUIRE(b.until([&] { return data.has_value(); }));
    CHECK(data->size() == 0x40000);

    // it ends at 256 KB
    data.reset();
    b.dbg.read_local_store(0x00010100, 0x3fff0, 0x200);
    REQUIRE(b.until([&] { return data.has_value(); }));
    CHECK(data->size() == 0x10);
    CHECK(status == 0);
    data.reset();
    b.dbg.read_local_store(0x00010100, 0x40000, 0x10);
    REQUIRE(data.has_value());
    CHECK(data->isEmpty());
    CHECK(status != 0);
}
