#include "fake_dex.h"

#include <catch2/catch_test_macros.hpp>

#include <tm_server/rpc_server.h>
#include <tm_session/debug_controller.h>
#include <tm_session/remote_session.h>
#include <tm_session/target_record_codec.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>

#include <functional>
#include <memory>
#include <optional>
#include <utility>

using namespace opentm;
using tm_ui::target_record;

using fake::wait_for;

namespace {

void ensure_app() {
    if (QCoreApplication::instance()) return;
    static int   argc = 1;
    static char  name[] = "tm_core_tests";
    static char* argv[] = {name, nullptr};
    new QCoreApplication(argc, argv);
}

struct client {
    tm_server::rpc_server server;
    QTcpSocket            socket;
    int                   id = 0;

    client() {
        quint16 port = 43800;
        while (!server.listen_tcp(port) && port < 43860) ++port;
        socket.connectToHost(QStringLiteral("127.0.0.1"), port);
        QElapsedTimer t;
        t.start();
        while (socket.state() != QAbstractSocket::ConnectedState && t.elapsed() < 2000) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        REQUIRE(socket.state() == QAbstractSocket::ConnectedState);
    }

    QJsonObject call(const QString& method, const QJsonObject& params) {
        socket.write(QJsonDocument(QJsonObject{{"id", ++id}, {"method", method}, {"params", params}}).toJson(QJsonDocument::Compact) + '\n');
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 2000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            while (socket.canReadLine()) {
                const auto o = QJsonDocument::fromJson(socket.readLine()).object();
                if (o.value("id").toInt() == id) return o;
            }
        }
        return {};
    }

    const target_record& record() const {
        const auto sessions = server.findChildren<tm_ui::target_session*>();
        REQUIRE(sessions.size() == 1);
        return sessions.front()->target();
    }
};

} // namespace

TEST_CASE("settings reach a console that is open under another handle", "[rpc_server]") {
    ensure_app();
    client c;
    // the debugger comes first, without settings
    REQUIRE(c.call("target.open", {{"id", "127.0.0.9:1000"}, {"host", "127.0.0.9"}, {"port", 1000}, {"type", "PS3_DBG_DEX"}, {"serve_dir", "/tmp"}}).value("ok").toBool());

    target_record r;
    r.id   = QStringLiteral("from-the-target-manager");
    r.name = QStringLiteral("my console");
    r.host = QStringLiteral("127.0.0.9");
    r.port = 1000;
    r.type = tm_core::target_type::cfw_dex;
    r.mac  = QStringLiteral("00:11:22:33:44:55");
    r.reset_mode = target_record::reset_ssm_mode;
    r.reset_kind = target_record::reset_quick_hard;
    const auto open = [&] { return c.call("target.open", {{"record", tm_ui::target_record_to_json(r)}}); };

    auto reply = open();
    CHECK(reply.value("ok").toBool());
    CHECK(reply.value("result").toObject().value("target").toString() == QStringLiteral("127.0.0.9:1000"));
    CHECK(c.record().mac == r.mac);
    CHECK(c.record().reset_mode == r.reset_mode);
    CHECK(c.record().reset_kind == r.reset_kind);
    CHECK(c.record().id == QStringLiteral("127.0.0.9:1000"));
    CHECK(c.record().file_server_dir == QStringLiteral("/tmp"));   // none in the record

    // and so do later edits
    r.reset_kind = target_record::reset_quick_soft;
    r.file_server_dir = QStringLiteral("/tmp/other");
    open();
    CHECK(c.record().reset_kind == target_record::reset_quick_soft);
    CHECK(c.record().file_server_dir == QStringLiteral("/tmp/other"));

    // a client without settings leaves them alone
    c.call("target.open", {{"id", "x"}, {"host", "127.0.0.9"}, {"port", 1000}, {"type", "PS3_DBG_DEX"}});
    CHECK(c.record().reset_kind == target_record::reset_quick_soft);
    CHECK(c.record().mac == r.mac);
}

TEST_CASE("one client at a time debugs a console", "[rpc_server]") {
    ensure_app();
    client c;
    REQUIRE(c.call("target.open", {{"id", "a"}, {"host", "127.0.0.9"}, {"port", 1000}, {"type", "PS3_DBG_DEX"}}).value("ok").toBool());
    REQUIRE(c.call("target.open", {{"id", "b"}, {"host", "127.0.0.8"}, {"port", 1000}, {"type", "PS3_DBG_DEX"}}).value("ok").toBool());

    struct other_client {
        QTcpSocket         socket;
        QList<QJsonObject> heard;
        explicit other_client(quint16 port) {
            QObject::connect(&socket, &QTcpSocket::readyRead, [this] { while (socket.canReadLine()) heard << QJsonDocument::fromJson(socket.readLine()).object(); });
            socket.connectToHost(QStringLiteral("127.0.0.1"), port);
        }
        void send(const QString& method, const QJsonObject& params) { socket.write(QJsonDocument(QJsonObject{{"id", 1}, {"method", method}, {"params", params}}).toJson(QJsonDocument::Compact) + '\n'); }
        bool hears(const std::function<bool(const QJsonObject&)>& what) {
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < 2000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                for (const auto& o : std::as_const(heard)) if (what(o)) return true;
            }
            return false;
        }
        bool hears_event(const QString& name) { return hears([&](const QJsonObject& o) { return o.value("event").toString() == name && o.value("target").toString() == "a"; }); }
    };
    auto first = std::make_unique<other_client>(c.socket.peerPort());
    const auto claim    = [&](const char* target, const char* id, bool take = false) { return c.call("debug.claim", {{"target", target}, {"id", id}, {"take", take}}).value("result").toObject(); };
    const auto debugger = [&] { return c.call("target.status", {{"target", "a"}}).value("result").toObject().value("debugger").toString(); };

    CHECK(debugger().isEmpty());
    CHECK_FALSE(c.call("debug.show", {{"target", "a"}}).value("result").toObject().value("asked").toBool());
    CHECK_FALSE(c.call("debug.claim", {{"target", "a"}}).value("ok").toBool());
    first->send("debug.claim", {{"target", "a"}, {"id", "one"}});
    REQUIRE(first->hears([](const QJsonObject& o) { return o.value("result").toObject().value("claimed").toBool(); }));

    CHECK(debugger() == "one");
    CHECK_FALSE(claim("a", "two").value("claimed").toBool(true));
    CHECK(claim("b", "two").value("claimed").toBool());   // another console
    CHECK(c.call("debug.show", {{"target", "a"}, {"token", "t"}}).value("result").toObject().value("asked").toBool());
    CHECK_FALSE(c.call("debug.shown", {{"target", "a"}}).value("ok").toBool());   // only the debugger can tell
    CHECK(first->hears([](const QJsonObject& o) { return o.value("event").toString() == "debugger_show" && o.value("params").toObject().value("token").toString() == "t"; }));

    SECTION("it tells whoever asked that its window is shown") {
        other_client asks(c.socket.peerPort());
        asks.send("debug.show", {{"target", "a"}});
        REQUIRE(asks.hears([](const QJsonObject& o) { return o.value("result").toObject().value("asked").toBool(); }));
        CHECK_FALSE(asks.hears_event("debugger_shown"));
        first->send("debug.shown", {{"target", "a"}});
        CHECK(asks.hears_event("debugger_shown"));
    }
    SECTION("it ends with the connection") {
        first.reset();
        QElapsedTimer t;
        t.start();
        while (!debugger().isEmpty() && t.elapsed() < 2000) {}
        CHECK(claim("a", "two").value("claimed").toBool());
    }
    SECTION("another one takes over") {
        CHECK(claim("a", "two", true).value("claimed").toBool());
        CHECK(first->hears_event("debugger_taken_over"));
        CHECK(debugger() == "two");
        first.reset();   // does not take the claim of the other one along
        for (int i = 0; i < 20; ++i) CHECK(debugger() == "two");
    }
    SECTION("the same one on a new connection") {
        CHECK(claim("a", "one").value("claimed").toBool());
        first.reset();
        for (int i = 0; i < 20; ++i) CHECK(debugger() == "one");
    }
}

TEST_CASE("a folder is served only while the client is connected", "[rpc_server]") {
    ensure_app();
    client c;
    const auto dir  = [&] { return c.record().file_server_dir; };
    const auto open = [&](QTcpSocket& from, const QString& now, const char* after) {
        QJsonObject params{{"id", "a"}, {"host", "127.0.0.9"}, {"port", 1000}, {"type", "PS3_DBG_DEX"}, {"serve_dir", now}};
        if (after) params["serve_dir_after"] = after;
        // an id that client::call does not use, or it takes the reply for its own
        from.write(QJsonDocument(QJsonObject{{"id", -1}, {"method", "target.open"}, {"params", params}}).toJson(QJsonDocument::Compact) + '\n');
        return wait_for([&] { return !c.server.findChildren<tm_ui::target_session*>().isEmpty() && dir() == now; }, 2000);
    };
    const auto connect = [&](QTcpSocket& s) {
        s.connectToHost(QStringLiteral("127.0.0.1"), c.socket.peerPort());
        return wait_for([&] { return s.state() == QAbstractSocket::ConnectedState; }, 2000);
    };
    QTcpSocket one, two;
    REQUIRE(connect(one));
    REQUIRE(connect(two));

    SECTION("the target was not open") {
        REQUIRE(open(one, "/tmp/one", "/tmp/stored"));
        one.disconnectFromHost();
        CHECK(wait_for([&] { return dir() == "/tmp/stored"; }, 2000));
    }
    SECTION("nor did the client know a folder") {
        REQUIRE(open(one, "/tmp/one", ""));
        one.disconnectFromHost();
        CHECK(wait_for([&] { return dir() != "/tmp/one"; }, 2000));
        CHECK_FALSE(dir().isEmpty());
    }
    SECTION("the target was open") {
        REQUIRE(open(c.socket, "/tmp/before", nullptr));
        REQUIRE(open(one, "/tmp/one", "/tmp/stored"));
        SECTION("one client") {
            one.disconnectFromHost();
            CHECK(wait_for([&] { return dir() == "/tmp/before"; }, 2000));
        }
        SECTION("a second one ends first, and the first keeps its folder") {
            REQUIRE(open(two, "/tmp/two", ""));
            two.disconnectFromHost();
            CHECK(wait_for([&] { return dir() == "/tmp/one"; }, 2000));
            one.disconnectFromHost();
            CHECK(wait_for([&] { return dir() == "/tmp/before"; }, 2000));
        }
        SECTION("the first one ends first") {
            REQUIRE(open(two, "/tmp/two", ""));
            one.disconnectFromHost();
            wait_for([] { return false; }, 200);
            CHECK(dir() == "/tmp/two");
            two.disconnectFromHost();
            CHECK(wait_for([&] { return dir() == "/tmp/before"; }, 2000));
        }
        SECTION("a debugger joins, and sends along the folder it sees") {
            REQUIRE(open(two, "/tmp/one", nullptr));
            wait_for([] { return false; }, 100);
            one.disconnectFromHost();
            CHECK(wait_for([&] { return dir() == "/tmp/before"; }, 2000));
        }
        SECTION("somebody chooses another one meanwhile") {
            CHECK(c.call("target.serve_dir", {{"target", "a"}, {"dir", "/tmp/chosen"}}).value("result").toObject().value("serve_dir").toString() == "/tmp/chosen");
            CHECK(dir() == "/tmp/chosen");
            one.disconnectFromHost();
            wait_for([] { return false; }, 200);
            CHECK(dir() == "/tmp/chosen");
        }
        SECTION("the target manager sends its settings meanwhile") {
            target_record r = c.record();
            r.file_server_dir = QStringLiteral("/tmp/edited");
            CHECK(c.call("target.open", {{"record", tm_ui::target_record_to_json(r)}}).value("ok").toBool());
            CHECK(dir() == "/tmp/one");
            one.disconnectFromHost();
            CHECK(wait_for([&] { return dir() == "/tmp/edited"; }, 2000));
        }
    }
}

TEST_CASE("all registers reach the client", "[rpc_server]") {
    ensure_app();
    client c;
    REQUIRE(c.call("target.open", {{"id", "a"}, {"host", "127.0.0.9"}, {"port", 1000}, {"type", "PS3_DBG_DEX"}}).value("ok").toBool());
    const auto sessions = c.server.findChildren<tm_ui::target_session*>();
    REQUIRE(sessions.size() == 1);

    target_record r;
    r.id   = QStringLiteral("a");
    r.host = QStringLiteral("127.0.0.9");
    r.port = 1000;
    r.type = tm_core::target_type::cfw_dex;
    tm_ui::remote_session remote;
    std::optional<tm_core::dbgp::ppu_registers> got;
    QObject::connect(&remote, &tm_ui::session_api::debug_registers_ready, [&got](quint64, const tm_core::dbgp::ppu_registers& regs) { got = regs; });
    REQUIRE(remote.attach_tcp(QStringLiteral("127.0.0.1"), c.socket.peerPort()));
    remote.set_target(r);

    tm_core::dbgp::ppu_registers sent;
    sent.thread_id = 0x10200b3;
    sent.pc        = 0x1079c;
    sent.gpr_mask  = 0xfffffffe;
    sent.fpr_mask  = 0x80000002;
    sent.spr_mask  = tm_core::dbgp::spr_pc;
    sent.gpr[31]   = 0xd0010ca0;
    sent.fpr[1]    = 0x3ff4000000000000;   // 1.25
    sent.fpr[31]   = 0xc008000000000000;
    sent.vmx_mask  = 0x80000003;
    sent.vmx[1]    = {0x3f80000040000000, 0xc040000000000001};
    sent.vmx[31]   = {0, 0xffffffffffffffff};
    sent.vscr      = 0x10000;
    // the client knows the target a moment after it is connected
    REQUIRE(wait_for([&] { emit sessions[0]->debug_registers_ready(sent.thread_id, sent); return got.has_value(); }, 3000));
    CHECK(got->gpr == sent.gpr);
    CHECK(got->fpr == sent.fpr);
    CHECK(got->gpr_mask == sent.gpr_mask);
    CHECK(got->fpr_mask == sent.fpr_mask);
    CHECK(got->vmx == sent.vmx);
    CHECK(got->vmx_mask == sent.vmx_mask);
    CHECK(got->vscr == sent.vscr);
    CHECK(got->pc == sent.pc);
}

TEST_CASE("SPU threads reach the client", "[rpc_server][spu]") {
    ensure_app();
    client c;
    REQUIRE(c.call("target.open", {{"id", "a"}, {"host", "127.0.0.9"}, {"port", 1000}, {"type", "PS3_DBG_DEX"}}).value("ok").toBool());
    const auto sessions = c.server.findChildren<tm_ui::target_session*>();
    REQUIRE(sessions.size() == 1);

    target_record r;
    r.id   = QStringLiteral("a");
    r.host = QStringLiteral("127.0.0.9");
    r.port = 1000;
    r.type = tm_core::target_type::cfw_dex;
    tm_ui::remote_session remote;
    QList<tm_core::dbgp::spu_group_info> groups;
    std::optional<tm_core::dbgp::spu_registers> regs;
    QByteArray store;
    QObject::connect(&remote, &tm_ui::session_api::debug_spu_groups_ready, [&](quint32 pid, const auto& now) { CHECK(pid == 0x1000500); groups = now; });
    QObject::connect(&remote, &tm_ui::session_api::debug_spu_registers_ready, [&](quint32, const auto& now) { regs = now; });
    QObject::connect(&remote, &tm_ui::session_api::debug_local_store_ready, [&](quint32 thread, quint32 address, const QByteArray& d, quint32) { CHECK((thread == 0x10100 && address == 0x2c0)); store = d; });
    REQUIRE(remote.attach_tcp(QStringLiteral("127.0.0.1"), c.socket.peerPort()));
    remote.set_target(r);

    tm_core::dbgp::spu_group_info group{0x04010100, 7, 100, "pair", {{0x10100, 0x04010100, "run/worker.spu.elf", "worker"}}};
    REQUIRE(wait_for([&] { emit sessions[0]->debug_spu_groups_ready(0x1000500, {group}); return !groups.isEmpty(); }, 3000));
    CHECK(groups[0].group_id == group.group_id);
    CHECK(groups[0].state == 7);
    CHECK(groups[0].priority == 100);
    CHECK(groups[0].name == "pair");
    REQUIRE(groups[0].threads.size() == 1);
    CHECK(groups[0].threads[0].thread_id == 0x10100);
    CHECK(groups[0].threads[0].group_id == group.group_id);
    CHECK(groups[0].threads[0].file == "run/worker.spu.elf");
    CHECK(groups[0].threads[0].name == "worker");

    tm_core::dbgp::spu_registers sent;
    sent.thread_id = 0x10100;
    sent.has_pc    = true;
    sent.pc        = 0x2f4;
    sent.gpr_mask  = {1, 0, 0x20000, 0x80000000};
    sent.gpr[81]   = {0x3f80000040000000, 1};
    sent.gpr[127]  = {0xffffffffffffffff, 0};
    emit sessions[0]->debug_spu_registers_ready(sent.thread_id, sent);
    emit sessions[0]->debug_local_store_ready(0x10100, 0x2c0, QByteArray::fromHex("1800c183"), 0);
    REQUIRE(wait_for([&] { return regs.has_value() && !store.isEmpty(); }, 3000));
    CHECK(regs->pc == 0x2f4);
    CHECK(regs->gpr == sent.gpr);
    CHECK(regs->gpr_mask == sent.gpr_mask);
    CHECK(store == QByteArray::fromHex("1800c183"));

    regs.reset();   // it runs
    emit sessions[0]->debug_spu_registers_ready(0x10100, {});
    REQUIRE(wait_for([&] { return regs.has_value(); }, 3000));
    CHECK_FALSE(regs->has_pc);
}
