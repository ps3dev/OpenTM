#include "fake_dex.h"

#ifdef __linux__
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif

#include <tm_launch/launch.h>
#include <tm_launch/single_instance.h>
#include <tm_server/rpc_server.h>
#include <tm_session/remote_session.h>
#include <tm_session/request_log.h>
#include <tm_session/target_session.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>

#include <optional>

using fake::fake_dex;
using fake::wait_for;

namespace {

void ensure_app() {
    if (QCoreApplication::instance()) return;
    static int   argc = 1;
    static char  name[] = "tm_core_tests";
    static char* argv[] = {name, nullptr};
    new QCoreApplication(argc, argv);
}

quint16 free_port() {
    QTcpServer s;
    REQUIRE(s.listen(QHostAddress::LocalHost));
    return s.serverPort();
}

struct result { int code = -1; QString text; };

// opentm_cli looks for the tray of the user, which is not to be the one of whoever runs the tests
struct other_user {
    QByteArray before = qgetenv("USER");
    other_user()  { qputenv("USER", "opentm-test-" + QByteArray::number(QCoreApplication::applicationPid())); }
    ~other_user() { if (before.isEmpty()) qunsetenv("USER"); else qputenv("USER", before); }
};

struct fake_tray {
    opentm::tm_launch::single_instance socket;
    QStringList                        asked;

    fake_tray(bool server_running, quint16 port) {
        QObject::connect(&socket, &opentm::tm_launch::single_instance::request_received, [this, server_running, port](const QByteArray& line, QLocalSocket* peer) {
            asked << QJsonDocument::fromJson(line).object().value("method").toString();
            peer->write(QJsonDocument(QJsonObject{{"ok", true}, {"server_running", server_running}, {"port", port}}).toJson(QJsonDocument::Compact) + "\n");
        });
        REQUIRE(socket.acquire(QLatin1String(opentm::tm_launch::supervisor_socket)));
    }
};

struct setup {
    other_user                    user;
    fake_dex                      console;
    opentm::tm_server::rpc_server server;
    quint16                       port = free_port();
    QTemporaryDir                 dir;
    std::optional<fake_tray>      tray;

    setup() {
        console.answers_load = true;
        server.set_allow_mutating(true);
        REQUIRE(server.listen_tcp(port));
        QFile f(dir.filePath("game.self"));
        REQUIRE(f.open(QIODevice::WriteOnly));
    }

    void run_tray(bool on) {
        if (on && !tray) tray.emplace(true, port);
        if (!on) tray.reset();
    }

    // the server and the console run in this process, so it must not block
    result cli(const QStringList& more, bool shared = true) {
        QProcess p;
        p.setWorkingDirectory(dir.path());
        p.setProcessChannelMode(QProcess::MergedChannels);
        run_tray(shared);
        QStringList args{"--quiet", "--linger", "0", "--timeout", "5", "--run-timeout", "2"};
        if (!more.contains("--target") && !more.contains("--host")) args << "--target" << QStringLiteral("127.0.0.1:%1").arg(console.port) << "--type" << "dex";
        p.start(QStringLiteral(OPENTM_CLI), args + more);
        wait_for([&] { return p.state() == QProcess::NotRunning; }, 15000);
        return {p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1, QString::fromLocal8Bit(p.readAll())};
    }
};

QByteArray bytes(const std::vector<std::byte>& v) { return {reinterpret_cast<const char*>(v.data()), static_cast<qsizetype>(v.size())}; }

} // namespace

TEST_CASE("opentm_cli leaves a shared connection on the server", "[cli]") {
    ensure_app();
    setup s;
    const auto first = s.cli({"--load", "game.self"});
    INFO(first.text.toStdString());
    CHECK(first.code == 0);
    CHECK(s.console.loads == 1);
    CHECK(bytes(s.console.last_load).contains("/app_home/game.self"));
    CHECK(s.console.connections == 1);
    REQUIRE(s.console.sock);
    CHECK(s.console.sock->state() == QAbstractSocket::ConnectedState);

    // the server runs in another folder than the command
    const auto folder = [&] { return s.server.findChild<opentm::tm_ui::target_session*>()->target().file_server_dir; };
    CHECK(QDir(folder()) == QDir(s.dir.path()));
    REQUIRE(QDir(s.dir.path()).mkdir("sub"));
    CHECK(s.cli({"--load", "/app_home/game.self", "--serve", "sub"}).code == 0);
    CHECK(QDir(folder()) == QDir(s.dir.filePath("sub")));
    s.console.loads = 1;

    const auto second = s.cli({"--load", "game.self"});   // takes the same one
    INFO(second.text.toStdString());
    CHECK(second.code == 0);
    CHECK(s.console.loads == 2);
    CHECK(s.console.connections == 1);
}

TEST_CASE("opentm_cli says when the shared way does not work", "[cli]") {
    ensure_app();
    setup s;
    SECTION("the server does not allow it") {
        s.server.set_allow_mutating(false);
        const auto r = s.cli({"--load", "game.self"});
        INFO(r.text.toStdString());
        CHECK(r.code == 4);
        CHECK(s.console.loads == 0);
    }
    SECTION("there is no such file") {
        const auto r = s.cli({"--load", "none.self"});
        CHECK(r.code == 1);
        CHECK(s.console.connections == 0);
    }
    SECTION("there is no server") {
        s.port = free_port();
        const auto r = s.cli({"--ps"});
        INFO(r.text.toStdString());
        CHECK(r.code == 2);
        CHECK(r.text.contains("does not answer"));
        CHECK(s.console.connections == 0);
    }
}

TEST_CASE("opentm_cli uses the session server of the tray if it runs", "[cli]") {
    ensure_app();
    setup s;
    const auto still_connected = [&] { return s.console.sock && s.console.sock->state() == QAbstractSocket::ConnectedState; };
    SECTION("it runs") {
        const fake_tray tray(true, s.port);
        const auto r = s.cli({"--load", "game.self"}, false);
        INFO(r.text.toStdString());
        CHECK(r.code == 0);
        CHECK(r.text.contains("using the session server"));
        CHECK(s.server.findChild<opentm::tm_ui::target_session*>() != nullptr);
        CHECK(s.cli({"--load", "game.self"}, false).code == 0);
        CHECK(s.console.loads == 2);
        CHECK(s.console.connections == 1);
        CHECK_FALSE(wait_for([&] { return !still_connected(); }, 500));
        CHECK(tray.asked == QStringList{"status", "status"});   // nothing started, nothing stopped
    }
    SECTION("the tray has none") {
        const fake_tray tray(false, s.port);
        const auto r = s.cli({"--load", "game.self"}, false);
        INFO(r.text.toStdString());
        CHECK(r.code == 0);
        CHECK(r.text.contains("connecting directly"));
        CHECK(s.console.loads == 1);
        CHECK(s.server.findChild<opentm::tm_ui::target_session*>() == nullptr);
        CHECK(wait_for([&] { return !still_connected(); }, 2000));
        CHECK(tray.asked == QStringList{"status"});
    }
}

TEST_CASE("opentm_cli takes port, type and address from the connection the server has", "[cli]") {
    ensure_app();
    setup s;
    CHECK(s.cli({"--ps"}).code == 0);
    REQUIRE(s.console.connections == 1);
    auto more = GENERATE(QStringList{"--target", "127.0.0.1"}, QStringList{"--target", "localhost"}, QStringList{"--target", "127.0.0.1:PORT"},
                         QStringList{"--target", "localhost:PORT", "--type", "dex"}, QStringList{"--host", "127.0.0.1"});
    more.replaceInStrings("PORT", QString::number(s.console.port));   // another one each time
    const auto r = s.cli(more + QStringList{"--load", "game.self"});
    INFO(more.join(' ').toStdString() << "\n" << r.text.toStdString());
    CHECK(r.code == 0);
    CHECK(s.console.loads == 1);
    CHECK(s.console.connections == 1);
    CHECK(s.server.findChildren<opentm::tm_ui::target_session*>().size() == 1);
}

TEST_CASE("opentm_cli still takes --host", "[cli]") {
    ensure_app();
    setup s;
    const QStringList host{"--host", "127.0.0.1", "--port", QString::number(s.console.port), "--type", "dex"};
    const auto r = s.cli(host + QStringList{"--load", "game.self"}, GENERATE(false, true));
    INFO(r.text.toStdString());
    CHECK(r.code == 0);
    CHECK(s.console.loads == 1);
    CHECK(r.text.contains("--host is deprecated"));
    CHECK(s.cli(host + QStringList{"--target", "a", "--ps"}).code == 1);
    const auto help = s.cli({"--help"}).text;
    CHECK(help.contains("--target <"));
    CHECK_FALSE(help.contains("--host"));
}

TEST_CASE("opentm_cli finds the program the same way with and without a server", "[cli]") {
    ensure_app();
    setup s;
    const bool shared = GENERATE(false, true);
    REQUIRE(QDir(s.dir.path()).mkdir("sub"));
    REQUIRE(QFile::rename(s.dir.filePath("game.self"), s.dir.filePath("sub/game.self")));
    CHECK(s.cli({"--load", "game.self"}, shared).code == 1);
    CHECK(s.console.connections == 0);
    const bool serve = GENERATE(false, true);
    const auto r = s.cli(serve ? QStringList{"--load", "game.self", "--serve", "sub"} : QStringList{"--load", "sub/game.self"}, shared);
    INFO(r.text.toStdString());
    CHECK(r.code == 0);
    CHECK(s.console.loads == 1);
    CHECK(bytes(s.console.last_load).contains("/app_home/game.self"));
}

TEST_CASE("opentm_cli ends its own connection", "[cli]") {
    ensure_app();
    setup s;
    const auto r = s.cli({"--load", "/app_home/game.self", "--serve", s.dir.path()}, false);
    INFO(r.text.toStdString());
    CHECK(r.code == 0);
    CHECK(s.console.loads == 1);
    CHECK(wait_for([&] { return !s.console.sock || s.console.sock->state() == QAbstractSocket::UnconnectedState; }, 2000));
}

TEST_CASE("a client of the server hears about file operations and refused protocols", "[cli]") {
    ensure_app();
    setup s;
    opentm::tm_ui::remote_session client;
    REQUIRE(client.attach_tcp("127.0.0.1", s.port));
    opentm::tm_ui::target_record r;
    r.id = r.name = "a";
    r.host = "127.0.0.1";
    r.port = s.console.port;
    r.type = opentm::tm_core::target_type::cfw_dex;
    client.set_target(r);
    REQUIRE(wait_for([&] { return s.server.findChild<opentm::tm_ui::target_session*>() != nullptr; }, 3000));
    auto* there = s.server.findChild<opentm::tm_ui::target_session*>();

    QString heard;
    QObject::connect(&client, &opentm::tm_ui::session_api::file_op_finished, [&](const QString& op, quint32 st) { heard = QStringLiteral("%1 %2").arg(op).arg(st, 0, 16); });
    QObject::connect(&client, &opentm::tm_ui::session_api::protocol_rejected, [&](quint32 proto, const QString& name, quint8 st) { heard = QStringLiteral("%1 %2 %3").arg(proto, 0, 16).arg(name).arg(st); });
    emit there->file_op_finished("mkdir", 0x80010009u);
    CHECK(wait_for([&] { return heard == "mkdir 80010009"; }, 3000));
    emit there->protocol_rejected(0x200, "DBGP", 2);
    CHECK(wait_for([&] { return heard == "200 DBGP 2"; }, 3000));
}

TEST_CASE("opentm_cli --stdio gives the program's stdout and stderr, until it ends", "[cli]") {
    ensure_app();
    setup s;
    const bool sdk    = GENERATE(false, true);
    const bool shared = GENERATE(false, true);
    QProcess p;
    p.setWorkingDirectory(s.dir.path());
    QStringList args{"--target", QStringLiteral("127.0.0.1:%1").arg(s.console.port), "--type", "dex", "--serve", ".", "--load", "/app_home/game.self", "--stdio", sdk ? "sdk" : "psl1ght", "--timeout", "5"};
    s.run_tray(shared);
    p.start(QStringLiteral(OPENTM_CLI), args);
    REQUIRE(wait_for([&] { return s.console.loads > 0; }, 8000));
    wait_for([] { return false; }, 200);
    s.console.prints(sdk ? 0 : 1, "out 1\nno end ");
    s.console.prints(sdk ? 1 : 2, "err\n");
    s.console.prints(sdk ? 0 : 1, "of line\n  \xc3");
    s.console.prints(sdk ? 0 : 1, "\xa4 \xff\n");   // as it is, also if it is no text
    CHECK_FALSE(wait_for([&] { return p.state() == QProcess::NotRunning; }, 2500));   // it still runs
    s.console.program_runs = false;
    REQUIRE(wait_for([&] { return p.state() == QProcess::NotRunning; }, 8000));
    const auto err = p.readAllStandardError();
    INFO(err.toStdString());
    CHECK(p.exitCode() == 0);
    CHECK(p.readAllStandardOutput() == "out 1\nno end of line\n  \xc3\xa4 \xff\n");
    CHECK(err.contains("err"));
    CHECK(err.contains("the program has ended"));
}

TEST_CASE("opentm_cli --stdio ends with an error if the program cannot run", "[cli]") {
    ensure_app();
    setup s;
    QProcess p;
    QStringList args{"--target", QStringLiteral("127.0.0.1:%1").arg(s.console.port), "--type", "dex", "--load", "/app_home/game.self", "--stdio", "psl1ght", "--quiet", "--timeout", "5"};
    SECTION("the connection is lost") {
        p.start(QStringLiteral(OPENTM_CLI), args);
        REQUIRE(wait_for([&] { return s.console.loads > 0; }, 8000));
        wait_for([] { return false; }, 300);
        s.console.server.close();
        s.console.sock->disconnectFromHost();
        CHECK(wait_for([&] { return p.state() == QProcess::NotRunning; }, 8000));
        CHECK(p.exitCode() == 2);
        CHECK(p.readAllStandardError().contains("lost the connection"));
    }
    SECTION("wrong value") {
        args.replace(args.indexOf("psl1ght"), "x");
        p.start(QStringLiteral(OPENTM_CLI), args);
        CHECK(p.waitForFinished(8000));
        CHECK(p.exitCode() == 1);
    }
    CHECK(p.readAllStandardOutput().isEmpty());
    p.kill();
    p.waitForFinished(2000);
}

namespace {

// another program that uses the same session server
struct other_client {
    opentm::tm_ui::remote_session session;
    QStringList                   log, heard;

    explicit other_client(setup& s) {
        using api = opentm::tm_ui::session_api;
        QObject::connect(&session, &api::log_message, [this](const QString& l) { log << l; });
        QObject::connect(&session, &api::directory_listed, [this](const QString& path) { heard << (session.reply_is_ours() ? "ours " : "other ") + path; });
        QObject::connect(&session, &api::file_op_finished, [this](const QString& op) { heard << (session.reply_is_ours() ? "ours " : "other ") + op; });
        QObject::connect(&session, &api::transfer_finished, [this] { heard << (session.reply_is_ours() ? "ours transfer" : "other transfer"); });
        QObject::connect(&session, &api::transfer_failed, [this](std::uint32_t r) { heard << (session.reply_is_ours() ? "ours " : "other ") + (r == api::transfer_dropped ? QStringLiteral("dropped") : QString::number(r, 16)); });
        QObject::connect(&session, &api::process_list_ready, [this] { heard << (session.reply_is_ours() ? "ours ps" : "other ps"); });
        REQUIRE(session.attach_tcp("127.0.0.1", s.port));
        opentm::tm_ui::target_record r;
        r.id = r.name = "a";
        r.host = "127.0.0.1";
        r.port = s.console.port;
        r.type = opentm::tm_core::target_type::cfw_dex;
        session.set_target(r);
        session.connect_to_target();
        REQUIRE(wait_for([this] { return session.is_session_ready(); }, 5000));
    }
};

} // namespace

TEST_CASE("opentm_cli does not take the reply to another program for its own", "[cli]") {
    ensure_app();
    setup s;
    other_client other(s);
    std::vector<fake_dex::file_request> asked;
    const auto of = [&](std::uint32_t op) {
        for (const auto& a : asked) if (a.op == op) return a.seq;
        return 0u;
    };
    result r;
    SECTION("its own is missing") {
        s.console.on_file = [&](fake_dex::file_request f) {
            asked.push_back(f);
            if (f.op == 0x08) other.session.make_directory("/dev_hdd0/b", 0777);
            if (f.op == 0x0a) s.console.answer_file(f.seq, 0x0b);
        };
        r = s.cli({"--rm", "/dev_hdd0/x"});
        CHECK(r.code == 3);
        CHECK(other.heard == QStringList{"ours mkdir"});
    }
    SECTION("its own is refused") {
        s.console.on_file = [&](fake_dex::file_request f) {
            asked.push_back(f);
            if (f.op == 0x08) other.session.make_directory("/dev_hdd0/b", 0777);
            if (f.op == 0x0a) { s.console.answer_file(f.seq, 0x0b); s.console.answer_file(of(0x08), 0x09, 0x80010006u); }
        };
        r = s.cli({"--rm", "/dev_hdd0/x"});
        CHECK(r.code == 4);
        CHECK(wait_for([&] { return other.heard == QStringList{"ours mkdir", "other delete"}; }, 2000));
    }
    SECTION("the same operation") {
        s.console.on_file = [&](fake_dex::file_request f) {
            asked.push_back(f);
            if (asked.size() == 1) other.session.delete_file("/dev_hdd0/b");
            else s.console.answer_file(f.seq, 0x09);
        };
        r = s.cli({"--rm", "/dev_hdd0/x"});
        CHECK(r.code == 3);
    }
    SECTION("a transfer") {
        // one of another program drops it; the console tells only about the later one
        const bool same_kind = GENERATE(false, true);
        s.console.on_file = [&](fake_dex::file_request f) {
            if (f.op != 0x12) return;
            asked.push_back(f);
            s.console.answer_file(f.seq, 0x11);
            if (asked.size() > 1) s.console.answer_file(0, 0x13, 0, f.id);
            else if (same_kind) other.session.upload_file(s.dir.filePath("game.self"), "/dev_hdd0/b");
            else other.session.download_file("/dev_hdd0/b", s.dir.filePath("b"), 0);
        };
        r = s.cli({"--upload", "game.self:/dev_hdd0/x"});
        CHECK(r.code == 4);
        CHECK(r.text.contains("dropped"));
        CHECK(wait_for([&] { return other.heard == QStringList{"other dropped", "ours transfer"}; }, 2000));
    }
    INFO(r.text.toStdString());
    CHECK(asked.size() == 2);
}

TEST_CASE("a dropped transfer does not take the results of later ones", "[cli]") {
    ensure_app();
    setup s;
    other_client other(s);
    int asked = 0;
    s.console.on_file = [&](fake_dex::file_request f) {
        if (f.op != 0x12) return;
        s.console.answer_file(f.seq, 0x11);
        if (++asked > 1) s.console.answer_file(0, 0x13, 0, f.id);
    };
    const bool first_up = GENERATE(false, true);
    if (first_up) other.session.upload_file(s.dir.filePath("game.self"), "/dev_hdd0/b");
    else other.session.download_file("/dev_hdd0/b", s.dir.filePath("b"), 0);
    REQUIRE(wait_for([&] { return asked == 1; }, 3000));
    CHECK(s.cli({"--upload", "game.self:/dev_hdd0/x"}).code == 0);
    CHECK(other.heard == QStringList{"ours dropped", "other transfer"});
    CHECK(s.cli({"--download", "/dev_hdd0/x:x"}).code == 0);
    CHECK(s.cli({"--upload", "game.self:/dev_hdd0/x"}).code == 0);
    CHECK(asked == 4);
}

TEST_CASE("a transfer that nobody asked for is not taken for another one", "[cli]") {
    opentm::tm_ui::request_log log;
    log.asking = 5;
    log.transfer_sent(1, 1);
    CHECK(log.transfer_accepted(1).isEmpty());
    CHECK(log.transfer_ended(77) == log.nobody);
    log.transfer_sent(2, 2, log.nobody);
    CHECK(log.transfer_accepted(2) == QList<quint64>{5});
    CHECK(log.transfer_ended(0) == log.nobody);
    CHECK(log.transfer_ended(0) == log.nobody);
}

TEST_CASE("two programs can list folders at the same time", "[cli]") {
    ensure_app();
    setup s;
    other_client other(s);
    std::vector<std::uint32_t> asked;
    s.console.on_file = [&](fake_dex::file_request f) {
        if (f.op != 0x1a) return;
        asked.push_back(f.seq);
        if (asked.size() == 1) other.session.list_directory("/other/");
        if (asked.size() == 2) for (auto seq : {asked[1], asked[0]}) s.console.answer_file(seq, 0x1b);
    };
    const auto r = s.cli({"--ls", "/dev_hdd0/"});
    INFO(r.text.toStdString());
    CHECK(r.code == 0);
    CHECK(r.text.contains(">>> /dev_hdd0/ ->"));
    CHECK_FALSE(r.text.contains(">>> /other/"));
    CHECK(wait_for([&] { return other.heard == QStringList{"ours /other/", "other /dev_hdd0/"}; }, 2000));
}

TEST_CASE("opentm_cli --wait-agent waits also if the server is connected already", "[cli]") {
    ensure_app();
    setup s;
    s.console.agent_ms = 2500;
    other_client other(s);
    CHECK_FALSE(s.console.agent_is_up);
    const auto r = s.cli({"--wait-agent", "--load", "game.self"});
    INFO(r.text.toStdString());
    CHECK(r.code == 0);
    CHECK(s.console.loads == 1);
    CHECK(s.console.loads_without_agent == 0);
    QElapsedTimer t;
    t.start();
    CHECK(s.cli({"--wait-agent", "--load", "game.self"}).code == 0);   // it is up, and will not say so again
    CHECK(t.elapsed() < 4000);
    CHECK(s.console.loads == 2);
}

TEST_CASE("opentm_cli --wait-agent waits for the session if the agent comes first", "[cli]") {
    ensure_app();
    setup s;
    s.console.agent_first = true;   // as a DEX console does
    const bool shared = GENERATE(false, true);
    QElapsedTimer t;
    t.start();
    const auto r = s.cli({"--wait-agent", "--load", "game.self"}, shared);
    INFO(r.text.toStdString());
    CHECK(r.code == 0);
    CHECK(s.console.loads == 1);
    CHECK(s.cli({"--wait-agent", "--load", "game.self"}, shared).code == 0);
    CHECK(t.elapsed() < 4500);   // one that waits for the time to run out takes 5 s
}

TEST_CASE("a client that comes between the agent and the session knows both", "[cli]") {
    ensure_app();
    setup s;
    s.console.agent_first = true;
    other_client first(s);
    other_client second(s);
    CHECK(first.session.agent_is_up());
    CHECK(wait_for([&] { return second.session.agent_is_up(); }, 1000));
}

TEST_CASE("asking again and again whether a program runs is not in the log", "[cli]") {
    ensure_app();
    setup s;
    other_client other(s);
    other.log.clear();
    other.session.check_processes();
    REQUIRE(wait_for([&] { return other.heard == QStringList{"ours ps"}; }, 2000));
    CHECK(other.log.filter("KE:").isEmpty());
    other.session.refresh_process_list();
    REQUIRE(wait_for([&] { return other.heard.size() == 2; }, 2000));
    CHECK(other.log.filter("KE:").size() == 2);
}

TEST_CASE("opentm_cli --stdio ends when the connection does not come back", "[cli]") {
    ensure_app();
    setup s;
    s.run_tray(true);
    QProcess p;
    p.start(QStringLiteral(OPENTM_CLI), {"--target", QStringLiteral("127.0.0.1:%1").arg(s.console.port), "--type", "dex", "--stdio", "psl1ght"});
    REQUIRE(wait_for([&] { return s.console.agent_is_up; }, 8000));
    CHECK_FALSE(wait_for([&] { return p.state() == QProcess::NotRunning; }, 500));
    s.server.findChild<opentm::tm_ui::target_session*>()->disconnect_from_target();
    CHECK(wait_for([&] { return p.state() == QProcess::NotRunning; }, 5000));
    CHECK(p.exitCode() == 2);
    CHECK(p.readAllStandardError().contains("connection to the console has ended"));
    p.kill();
    p.waitForFinished(2000);
}

#ifdef Q_OS_LINUX
TEST_CASE("a console that goes silent is noticed", "[cli]") {   // the waiting itself is up to the system
    ensure_app();
    fake_dex console;
    opentm::tm_core::tcp_connection conn;
    conn.set_single_socket(true);
    conn.connect_to_target(QHostAddress::LocalHost, console.port);
    REQUIRE(wait_for([&] { return conn.current_state() == opentm::tm_core::tcp_connection::state::awaiting_greeting; }, 3000));
    const auto value = [&](int level, int option) {
        int out = -1;
        socklen_t size = sizeof out;
        ::getsockopt(static_cast<int>(conn.findChildren<QTcpSocket*>().front()->socketDescriptor()), level, option, &out, &size);
        return out;
    };
    CHECK(value(SOL_SOCKET, SO_KEEPALIVE) == 1);
    CHECK(value(IPPROTO_TCP, TCP_KEEPIDLE) == 4);
    CHECK(value(IPPROTO_TCP, TCP_KEEPINTVL) == 2);
    CHECK(value(IPPROTO_TCP, TCP_USER_TIMEOUT) == 10000);
}
#endif

TEST_CASE("a session says when it gives up reconnecting", "[cli]") {
    ensure_app();
    fake_dex console;
    opentm::tm_ui::target_session session;
    opentm::tm_ui::target_record r;
    r.name = "a";
    r.host = "127.0.0.1";
    r.port = console.port;
    r.type = opentm::tm_core::target_type::cfw_dex;
    r.file_server_dir = QDir::tempPath();
    r.timeouts.reconnect_ms = 1;
    session.set_target(r);
    int ended = 0, attempts = 0;
    QObject::connect(&session, &opentm::tm_ui::session_api::connection_ended, [&] { ++ended; });
    QObject::connect(&session, &opentm::tm_ui::session_api::log_message, [&](const QString& l) { attempts += l.contains("reconnect attempt"); });
    session.connect_to_target();
    REQUIRE(wait_for([&] { return session.is_session_ready(); }, 3000));
    console.server.close();
    console.sock->disconnectFromHost();
    // Windows takes two seconds to notice that nobody listens
    const bool all = GENERATE(true, false);
    if (all) {
#ifndef Q_OS_WIN
        CHECK(wait_for([&] { return ended > 0; }, 10000));
        CHECK(attempts == 30);
#endif
    } else {
        REQUIRE(wait_for([&] { return attempts > 0; }, 5000));
        session.disconnect_from_target();
        CHECK(ended == 1);
    }
    CHECK_FALSE(wait_for([&] { return ended > 1; }, 100));
}

#ifdef Q_OS_LINUX   // elsewhere the settings of the user cannot be replaced for a test
TEST_CASE("opentm_cli knows the targets of the target manager", "[cli]") {
    ensure_app();
    const QTemporaryDir home;
    REQUIRE(QDir(home.path()).mkpath("OpenTM"));
    QFile f(home.filePath("OpenTM/OpenTM.conf"));
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write("[targets]\n1\\host=10.0.0.5\n1\\id=a\n1\\name=PS3Dev\n1\\port=1000\n1\\type=PS3_DBG_DEX\nsize=1\n");
    f.close();
    QProcess p;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("XDG_CONFIG_HOME", home.path());
    p.setProcessEnvironment(env);
    p.start(QStringLiteral(OPENTM_CLI), {"--target", "PS3Dve", "--ps"});
    REQUIRE(p.waitForFinished(15000));
    CHECK(p.exitCode() == 1);
    CHECK(QString::fromLocal8Bit(p.readAllStandardOutput()).contains("PS3Dev  10.0.0.5:1000  DEX"));
}
#endif
