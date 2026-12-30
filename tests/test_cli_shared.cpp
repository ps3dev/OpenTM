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

#include <QFileInfo>
#include <QStorageInfo>
#include <QTimer>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>

#include <optional>

#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/types.h>
#endif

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
    CHECK(help.indexOf("--replace") < help.indexOf("Other actions"));
    CHECK(help.indexOf("--upload <") > help.indexOf("Other actions"));
    CHECK(help.count("--serve <") == 1);
    CHECK_FALSE(help.contains("--load"));
    CHECK(r.text.contains("--load is deprecated"));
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

namespace {

struct running_cli {
    QProcess p;

    running_cli(setup& s, const QStringList& args, bool shared) {
        s.run_tray(shared);
        p.setWorkingDirectory(s.dir.path());
        p.start(QStringLiteral(OPENTM_CLI), QStringList{"--target", QStringLiteral("127.0.0.1:%1").arg(s.console.port), "--type", "dex", "--timeout", "5"} + args);
    }
    ~running_cli() { p.kill(); p.waitForFinished(2000); }
    bool ends(int ms = 8000) { return wait_for([&] { return p.state() == QProcess::NotRunning; }, ms); }
};

// and opentm_cli has asked for it: a program that is gone before that looks like one that is never listed
bool runs(setup& s) { return wait_for([&] { return s.console.program_runs && s.console.loads > 0 && s.console.lists_since_load > 0; }, 8000) && !wait_for([] { return false; }, 300); }

} // namespace

TEST_CASE("opentm_cli runs a program like one of this computer", "[cli]") {
    ensure_app();
    setup s;
    const bool shared  = GENERATE(false, true);
    const bool verbose = GENERATE(false, true);
    QStringList args{"game.self", "one", "--ls", "", "-x y"};
    if (verbose) args.prepend("--verbose");
    running_cli cli(s, args, shared);
    REQUIRE(runs(s));
    CHECK(bytes(s.console.last_load).contains(QByteArray("/app_home/game.self\0\0\0\0\4one\0--ls\0\0-x y\0", 39)));
    s.console.prints(0, "agent\n");
    s.console.prints(1, "out\n\xff");
    s.console.prints(2, "err\n");
    CHECK_FALSE(cli.ends(1500));
    s.console.program_runs = false;
    s.console.prints(1, "last");
    REQUIRE(cli.ends());
    const auto err = cli.p.readAllStandardError();
    INFO(err.toStdString());
    CHECK(cli.p.exitCode() == 0);
    CHECK(cli.p.readAllStandardOutput() == "out\n\xfflast");
    if (verbose) CHECK((err.contains("agent\n") && err.contains("err\n") && err.contains("the program has ended")));
    else CHECK(err == "err\n");
    CHECK(s.console.kills == 0);
}

TEST_CASE("opentm_cli does not disturb a program that runs, unless told to", "[cli]") {
    ensure_app();
    setup s;
    s.console.one_at_a_time = true;
    s.console.program_runs  = true;
    const bool shared = GENERATE(false, true);
    SECTION("not told") {
        running_cli cli(s, {"game.self"}, shared);
        REQUIRE(cli.ends());
        CHECK(cli.p.exitCode() == 4);
        CHECK(cli.p.readAllStandardError().contains("/app_home/running.self is running on the console. Use --replace"));
        CHECK(s.console.loads == 0);
        CHECK(s.console.kills == 0);
    }
    SECTION("told") {
        running_cli cli(s, {"--replace", "game.self"}, shared);
        REQUIRE(runs(s));
        CHECK(s.console.kills == 1);
        s.console.program_runs = false;
        REQUIRE(cli.ends());
        CHECK(cli.p.exitCode() == 0);
        CHECK(s.console.kills == 1);
    }
}

TEST_CASE("opentm_cli restarts the console and then runs the program", "[cli]") {
    ensure_app();
    setup s;
    s.console.agent_first  = true;
    s.console.program_runs = true;
    running_cli cli(s, {"--reset", "game.self"}, GENERATE(false, true));
    REQUIRE(wait_for([&] { return s.console.loads > 0; }, 15000));
    CHECK(s.console.resets == 1);
    CHECK(s.console.loads_before_reset == 0);
    wait_for([] { return false; }, 300);
    s.console.program_runs = false;
    REQUIRE(cli.ends());
    CHECK(cli.p.exitCode() == 0);
}

TEST_CASE("opentm_cli ends the program with the command", "[cli]") {
    ensure_app();
    setup s;
    const bool shared = GENERATE(false, true);
    SECTION("the output matches") {
        const bool good = GENERATE(false, true);
        running_cli cli(s, {"--pass-on", "GOOD", "--fail-on", "BAD", "game.self"}, shared);
        REQUIRE(runs(s));
        s.console.prints(1, good ? "GOOD\n" : "BAD\n");
        REQUIRE(cli.ends());
        CHECK(cli.p.exitCode() == (good ? 0 : 5));
        CHECK(s.console.kills == 1);
    }
    SECTION("the time is over") {
        running_cli cli(s, {"--run-timeout", "1", "game.self"}, shared);
        REQUIRE(cli.ends());
        CHECK(cli.p.exitCode() == 3);
        CHECK(s.console.kills == 1);
    }
#ifdef Q_OS_UNIX
    SECTION("Ctrl+C") {
        running_cli cli(s, {"game.self"}, shared);
        REQUIRE(runs(s));
        ::kill(static_cast<pid_t>(cli.p.processId()), SIGINT);
        REQUIRE(cli.ends());
        INFO(cli.p.readAllStandardError().toStdString());
        CHECK(cli.p.exitCode() == 130);
        CHECK(s.console.kills == 1);
        CHECK_FALSE(s.console.program_runs);
    }
    SECTION("Ctrl+C before the load is answered") {
        s.console.load_ms = 1500;
        running_cli cli(s, {"game.self"}, shared);
        REQUIRE(wait_for([&] { return s.console.loads > 0; }, 8000));
        wait_for([] { return false; }, 200);
        ::kill(static_cast<pid_t>(cli.p.processId()), SIGINT);
        CHECK_FALSE(cli.ends(500));
        REQUIRE(cli.ends());
        CHECK(cli.p.exitCode() == 130);
        CHECK(s.console.kills == 1);
    }
    SECTION("one Ctrl+C that arrives twice, as from timeout") {
        running_cli cli(s, {"game.self"}, shared);
        REQUIRE(runs(s));
        ::kill(static_cast<pid_t>(cli.p.processId()), SIGINT);
        wait_for([] { return false; }, 150);
        ::kill(static_cast<pid_t>(cli.p.processId()), SIGINT);
        REQUIRE(cli.ends());
        CHECK(cli.p.exitCode() == 130);
        CHECK(s.console.kills == 1);
        CHECK_FALSE(s.console.program_runs);
    }
    SECTION("Ctrl+C twice") {
        s.console.can_be_killed = false;
        running_cli cli(s, {"game.self"}, shared);
        REQUIRE(runs(s));
        ::kill(static_cast<pid_t>(cli.p.processId()), SIGINT);
        CHECK_FALSE(cli.ends(800));
        ::kill(static_cast<pid_t>(cli.p.processId()), SIGINT);
        REQUIRE(cli.ends(1000));
        CHECK(cli.p.exitCode() == 130);
    }
#endif
}

TEST_CASE("opentm_cli notices the end of a program that the console does not list", "[cli]") {
    ensure_app();
    setup s;
    s.console.lists_programs = false;
    s.console.one_at_a_time  = true;
    const bool shared = GENERATE(false, true);
    SECTION("it ends by itself") {
        running_cli cli(s, {"--verbose", "game.self"}, shared);
        REQUIRE(runs(s));
        CHECK_FALSE(cli.ends(2000));   // the empty list means nothing
        s.console.program_ends(7);
        s.console.prints(1, "last\n");
        REQUIRE(cli.ends(1500));
        CHECK(cli.p.exitCode() == 0);
        CHECK(cli.p.readAllStandardOutput() == "last\n");
        CHECK(cli.p.readAllStandardError().contains("exit code 7"));
    }
    SECTION("it is not fake-signed, so the exit code is always 0") {
        running_cli cli(s, {"--verbose", "game.self"}, shared);
        REQUIRE(runs(s));
        s.console.program_ends(0);
        REQUIRE(cli.ends(1500));
        const auto err = cli.p.readAllStandardError();
        CHECK(err.contains("the program has ended"));
        CHECK_FALSE(err.contains("exit code"));
    }
    SECTION("one runs already") {
        s.console.program_runs = true;
        running_cli cli(s, {"--replace", "game.self"}, shared);
        REQUIRE(cli.ends());
        CHECK(cli.p.exitCode() == 4);
        CHECK(cli.p.readAllStandardError().contains("not fake-signed"));
    }
    SECTION("its test has passed") {
        running_cli cli(s, {"--pass-on", "GOOD", "game.self"}, shared);
        REQUIRE(runs(s));
        s.console.prints(1, "GOOD\n");
        REQUIRE(cli.ends(3000));
        CHECK(cli.p.exitCode() == 0);
        CHECK(cli.p.readAllStandardError().contains("the program still runs"));
    }
#ifdef Q_OS_UNIX
    SECTION("Ctrl+C") {
        REQUIRE(QFile::copy(s.dir.filePath("game.self"), s.dir.filePath("game.fake.self")));
        running_cli cli(s, {"game.self"}, shared);
        REQUIRE(runs(s));
        ::kill(static_cast<pid_t>(cli.p.processId()), SIGINT);
        REQUIRE(cli.ends(3000));
        CHECK(cli.p.exitCode() == 4);
        CHECK(cli.p.readAllStandardError().contains("game.fake.self"));
    }
#endif
}

TEST_CASE("opentm_cli does not leave while the console loads", "[cli]") {
    ensure_app();
    setup s;
    s.console.load_ms = 2500;
    const bool shared = GENERATE(false, true);
    SECTION("the time is over") {
        running_cli cli(s, {"--run-timeout", "1", "game.self"}, shared);
        REQUIRE(wait_for([&] { return s.console.loads > 0; }, 8000));
        CHECK_FALSE(cli.ends(2300));
        REQUIRE(cli.ends());
        CHECK(cli.p.exitCode() == 3);
        CHECK(s.console.kills == 1);
    }
#ifdef Q_OS_UNIX
    SECTION("Ctrl+C twice") {
        running_cli cli(s, {"game.self"}, false);
        REQUIRE(wait_for([&] { return s.console.loads > 0; }, 8000));
        for (int i = 0; i < 2; ++i) {
            wait_for([] { return false; }, 650);
            ::kill(static_cast<pid_t>(cli.p.processId()), SIGINT);
        }
        CHECK_FALSE(cli.ends(500));
        REQUIRE(cli.ends());
        CHECK(cli.p.readAllStandardError().contains("still loads"));
        CHECK(s.console.kills == 1);
    }
#endif
}

TEST_CASE("opentm_cli says if another one ends its program", "[cli]") {
    ensure_app();
    setup s;
    running_cli cli(s, {"game.self"}, GENERATE(false, true));
    REQUIRE(runs(s));
    s.console.program_ends(0, true);
    REQUIRE(cli.ends(1500));
    CHECK(cli.p.exitCode() == 4);
}

TEST_CASE("opentm_cli does not end the program of someone else", "[cli]") {
    ensure_app();
    setup s;
    running_cli cli(s, {"game.self"}, true);
    REQUIRE(runs(s));
    auto* there = s.server.findChild<opentm::tm_ui::target_session*>();
    REQUIRE(there);
    there->load_executable("/dev_hdd0/other.self", {});
    REQUIRE(cli.ends());
    CHECK(cli.p.exitCode() == 4);
    CHECK(cli.p.readAllStandardError().contains("another program was loaded"));
    CHECK(s.console.kills == 0);
    CHECK(s.console.program_runs);
}

TEST_CASE("opentm_cli finds a program below the served folder", "[cli]") {
    ensure_app();
    setup s;
    REQUIRE(QDir(s.dir.path()).mkpath("a/b"));
    REQUIRE(QFile::copy(s.dir.filePath("game.self"), s.dir.filePath("a/b/deep.self")));
    {
        running_cli cli(s, {"--serve", "a", "a/b/deep.self"}, GENERATE(false, true));
        REQUIRE(runs(s));
        CHECK(bytes(s.console.last_load).contains("/app_home/b/deep.self"));
        s.console.program_runs = false;
        REQUIRE(cli.ends());
        CHECK(cli.p.exitCode() == 0);
    }
    const auto bad = QList<QStringList>{{"--serve", "a", "game.self"}, {"none.self"}, {"--load", "game.self", "game.self"}, {"--replace"}, {"--replace", "--load", "game.self"}};
    for (const auto& args : bad) {
        INFO(args.join(' ').toStdString());
        CHECK(s.cli(args).code == 1);
    }
    CHECK(s.console.loads == 1);
}

TEST_CASE("opentm_cli --stdio watches a program that runs", "[cli]") {
    ensure_app();
    setup s;
    s.console.program_runs = true;
    const bool shared = GENERATE(false, true);
    running_cli cli(s, {"--stdio"}, shared);
    REQUIRE(wait_for([&] { return s.console.agent_is_up; }, 8000));
    wait_for([] { return false; }, 300);
    s.console.prints(1, "out 1\nno end ");
    s.console.prints(2, "err\n");
    s.console.prints(1, "of line\n  \xc3");
    s.console.prints(1, "\xa4 \xff\n");   // as it is, also if it is no text
    CHECK_FALSE(cli.ends(500));
#ifdef Q_OS_UNIX
    ::kill(static_cast<pid_t>(cli.p.processId()), SIGINT);
    REQUIRE(cli.ends());
    CHECK(cli.p.exitCode() == 0);
#endif
    CHECK(cli.p.readAllStandardOutput() == "out 1\nno end of line\n  \xc3\xa4 \xff\n");
    CHECK(cli.p.readAllStandardError().contains("err"));
    CHECK(s.console.program_runs);
    CHECK(s.console.kills == 0);
    CHECK(s.cli({"--stdio", "--load", "game.self"}).code == 1);
}

TEST_CASE("opentm_cli ends with an error if the connection is lost", "[cli]") {
    ensure_app();
    setup s;
    running_cli cli(s, {"game.self"}, false);
    REQUIRE(runs(s));
    s.console.server.close();
    s.console.sock->disconnectFromHost();
    REQUIRE(cli.ends());
    CHECK(cli.p.exitCode() == 2);
    CHECK(cli.p.readAllStandardError().contains("lost the connection"));
    CHECK(cli.p.readAllStandardOutput().isEmpty());
}

TEST_CASE("opentm_cli looks at output that comes after the end of the program", "[cli]") {
    ensure_app();
    setup s;
    const bool shared = GENERATE(false, true);
    const int  late   = GENERATE(0, 50);
    const auto [prints, code] = GENERATE(table<std::string, int>({{"GOOD\n", 0}, {"BAD\n", 5}, {"other\n", 3}}));
    INFO(prints);
    running_cli cli(s, {"--pass-on", "GOOD", "--fail-on", "BAD", "game.self"}, shared);
    REQUIRE(runs(s));
    s.console.program_ends(0);
    if (late > 0) wait_for([] { return false; }, late);
    s.console.prints(1, prints);
    REQUIRE(cli.ends(1500));
    CHECK(cli.p.exitCode() == code);
    CHECK(cli.p.readAllStandardOutput().toStdString() == prints);
    CHECK(cli.p.readAllStandardError().contains("--pass-on did not match") == (code == 3));
}

TEST_CASE("opentm_cli takes no lost connection for a failure once the program has ended", "[cli]") {
    ensure_app();
    setup s;
    running_cli cli(s, {"game.self"}, false);
    REQUIRE(runs(s));
    s.console.program_ends(0);
    s.console.server.close();
    s.console.sock->disconnectFromHost();
    REQUIRE(cli.ends());
    CHECK(cli.p.exitCode() == 0);
}

TEST_CASE("opentm_cli says at once if the connection is lost while the console loads", "[cli]") {
    ensure_app();
    setup s;
    s.console.load_ms = 60000;
    running_cli cli(s, {"game.self"}, false);
    REQUIRE(wait_for([&] { return s.console.loads > 0; }, 8000));
    s.console.server.close();
    s.console.sock->disconnectFromHost();
    REQUIRE(cli.ends(3000));
    CHECK(cli.p.exitCode() == 2);
    CHECK(cli.p.readAllStandardError().contains("lost the connection"));
}

TEST_CASE("opentm_cli says why it does not come to the program", "[cli]") {
    ensure_app();
    setup s;
    s.console.on_file = [&](fake_dex::file_request f) { s.console.answer_file(f.seq, f.op + 1, 0x80010009u); };
    running_cli cli(s, {"--mkdir", "/dev_hdd0/x", "game.self"}, GENERATE(false, true));
    REQUIRE(cli.ends());
    const auto err = cli.p.readAllStandardError();
    INFO(err.toStdString());
    CHECK(cli.p.exitCode() == 4);
    CHECK(err.contains("mkdir failed, status 0x80010009"));
    CHECK(s.console.loads == 0);
}

TEST_CASE("opentm_cli asks once a second whether the program still runs", "[cli]") {
    ensure_app();
    setup s;
    running_cli cli(s, {"game.self"}, GENERATE(false, true));
    REQUIRE(runs(s));
    const int before = s.console.lists;
    CHECK_FALSE(cli.ends(3000));
    CHECK(s.console.lists - before >= 2);
    CHECK(s.console.lists - before <= 4);
}

TEST_CASE("opentm_cli --detach starts a program and leaves it running", "[cli]") {
    ensure_app();
    setup s;
    s.console.one_at_a_time = true;
    const bool shared = GENERATE(false, true);
    QElapsedTimer t;
    t.start();
    {
        running_cli cli(s, {"--detach", "game.self", "--one"}, shared);
        REQUIRE(cli.ends());
        INFO(cli.p.readAllStandardError().toStdString());
        CHECK(cli.p.exitCode() == 0);
        CHECK(cli.p.readAllStandardOutput().isEmpty());
        CHECK(t.elapsed() < 4000);
        CHECK(bytes(s.console.last_load).contains(QByteArray("game.self\0\0\0\0\1--one\0", 20)));
    }
    CHECK(s.console.program_runs);
    CHECK(s.console.kills == 0);
    {
        running_cli cli(s, {"--detach", "game.self"}, shared);
        REQUIRE(cli.ends());
        CHECK(cli.p.exitCode() == 4);
        CHECK(s.console.loads == 1);
    }
    CHECK(s.cli({"--detach"}).code == 1);
    CHECK(s.cli({"--detach", "--pass-on", "x", "game.self"}).code == 1);
}

#ifdef Q_OS_UNIX
TEST_CASE("opentm_cli ends the program if nobody reads its output any more", "[cli]") {
    ensure_app();
    setup s;
    s.run_tray(GENERATE(false, true));
    const QStringList args{"--target", QStringLiteral("127.0.0.1:%1").arg(s.console.port), "--type", "dex", "game.self"};
    QProcess p;
    p.setWorkingDirectory(s.dir.path());
    const auto ends = [&] { return wait_for([&] { return p.state() == QProcess::NotRunning; }, 8000); };
    SECTION("the reader is gone") {
        p.start("/bin/sh", QStringList{"-c", "\"$0\" \"$@\" | head -n 1", QStringLiteral(OPENTM_CLI)} + args);
        REQUIRE(runs(s));
        s.console.prints(1, "first\n");
        CHECK_FALSE(wait_for([] { return false; }, 300));
        CHECK(s.console.program_runs);
        s.console.prints(1, "more\n");
        REQUIRE(ends());
        CHECK(p.readAllStandardOutput() == "first\n");
    }
    SECTION("the terminal is closed") {
        p.start(QStringLiteral(OPENTM_CLI), args);
        REQUIRE(runs(s));
        ::kill(static_cast<pid_t>(p.processId()), SIGHUP);
        REQUIRE(ends());
    }
    CHECK(s.console.kills == 1);
    CHECK_FALSE(s.console.program_runs);
}
#endif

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
    p.start(QStringLiteral(OPENTM_CLI), {"--target", QStringLiteral("127.0.0.1:%1").arg(s.console.port), "--type", "dex", "--stdio"});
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

TEST_CASE("opentm_cli needs no --target if there is only one", "[cli]") {
    ensure_app();
    setup s;
    const QTemporaryDir home;
    REQUIRE(QDir(home.path()).mkpath("OpenTM"));
    const auto store = [&](int n) {
        QFile f(home.filePath("OpenTM/OpenTM.conf"));
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write("[targets]\n");
        for (int i = 1; i <= n; ++i) f.write(QStringLiteral("%1\\host=127.0.0.1\n%1\\id=t%1\n%1\\name=Kit%1\n%1\\port=%2\n%1\\type=PS3_DBG_DEX\n").arg(i).arg(i == 1 ? s.console.port : 1).toUtf8());
        f.write(QStringLiteral("size=%1\n").arg(n).toUtf8());
    };
    const auto cli = [&](bool shared) {
        s.run_tray(shared);
        QProcess p;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("XDG_CONFIG_HOME", home.path());
        p.setProcessEnvironment(env);
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start(QStringLiteral(OPENTM_CLI), {"--quiet", "--linger", "0", "--timeout", "5", "--ps"});
        wait_for([&] { return p.state() == QProcess::NotRunning; }, 15000);
        return result{p.exitCode(), QString::fromLocal8Bit(p.readAll())};
    };
    const bool shared = GENERATE(false, true);
    store(0);
    CHECK(cli(shared).code == 1);
    store(2);
    const auto two = cli(shared);
    CHECK(two.code == 1);
    CHECK((two.text.contains("Kit1") && two.text.contains("Kit2")));
    CHECK(s.console.connections == 0);
    store(1);
    CHECK(cli(shared).code == 0);
    CHECK(s.console.connections == 1);
    if (!shared) return;
    store(2);   // one of them is open now
    CHECK(cli(true).code == 0);
    CHECK(s.console.connections == 1);
}
#endif

TEST_CASE("opentm_cli serves its folder only while it runs", "[cli]") {
    ensure_app();
    setup s;
    const auto folder = [&] { return QDir(s.server.findChild<opentm::tm_ui::target_session*>()->target().file_server_dir); };
    REQUIRE(QDir(s.dir.path()).mkdir("before"));
    REQUIRE(s.cli({"--load", "/app_home/game.self", "--serve", "before"}).code == 0);   // leaves the program running
    const QDir before(s.dir.filePath("before"));
    REQUIRE(folder() == before);
    s.console.program_runs = false;

    QStringList more{"game.self"};
    SECTION("the folder of the program") {}
    SECTION("another one") { more = QStringList{"--serve", ".", "game.self"}; }
    QTimer watch;
    QDir   when_loaded;
    int    changed = 0;
    QObject::connect(&watch, &QTimer::timeout, [&] {
        if (s.console.loads == 2 && when_loaded == QDir()) when_loaded = folder();
        changed += folder() != before;
    });
    watch.start(0);
    const auto ended = s.cli(more);
    INFO(ended.text.toStdString());
    CHECK(when_loaded == QDir(s.dir.path()));
    CHECK(bytes(s.console.last_load).contains("/app_home/game.self"));
    CHECK_FALSE(ended.text.contains("read and write everything"));
    CHECK(s.console.loads == 2);
    CHECK(wait_for([&] { return folder() == before; }, 2000));

    s.console.program_runs = true;   // so it is refused, and that one keeps its folder all the time
    changed = 0;
    CHECK(s.cli(QStringList{"--detach"} + more).code == 4);
    CHECK(s.cli(more).code == 4);
    watch.stop();
    CHECK(changed == 0);
    CHECK(folder() == before);

    s.console.program_runs = false;
    CHECK(s.cli(QStringList{"--detach"} + more).code == 0);
    wait_for([] { return false; }, 200);
    CHECK(folder() == QDir(s.dir.path()));
}

TEST_CASE("opentm_cli warns when it serves too much", "[cli]") {
    ensure_app();
    setup s;
    const auto warns = [&](const QStringList& args) { return s.cli(args).text.contains("programs on the console can read and write everything in"); };
    CHECK(warns({"--serve", "/", "--detach", "game.self"}));
    CHECK(warns({"--serve", QDir::homePath(), "--ps"}));
    CHECK_FALSE(warns({"--serve", ".", "--ps"}));
    for (const auto& drive : QStorageInfo::mountedVolumes()) {
        if (drive.isRoot() || !drive.isReady() || !QFileInfo(drive.rootPath()).isDir()) continue;
        INFO(drive.rootPath().toStdString());
        CHECK(warns({"--serve", drive.rootPath(), "--ps"}));
        break;
    }
    CHECK_FALSE(warns({"--ps"}));
}
