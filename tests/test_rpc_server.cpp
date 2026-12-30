#include <catch2/catch_test_macros.hpp>

#include <tm_server/rpc_server.h>
#include <tm_session/debug_controller.h>
#include <tm_session/target_record_codec.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>

#include <functional>
#include <memory>
#include <utility>

using namespace opentm;
using tm_ui::target_record;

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
