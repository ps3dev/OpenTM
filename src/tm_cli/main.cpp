// opentm_cli - one-shot DECI3 driver.
//
//   opentm_cli build/foo.self arg1 arg2
//   opentm_cli --target 192.0.2.11 --type dex --ls /dev_hdd0/
//   opentm_cli --target PS3Dev --detach build/foo.self
//   opentm_cli --target 192.0.2.10 --power-on --wait-agent
//              --pass-on "RESULT: OK" --fail-on "ASSERT" build/foo.self
//
// The exit code reports the operation, not the connection:
//   0 everything asked for succeeded
//     (a program has run and ended, or started with --detach; the console does not tell its exit code)
//   1 usage error
//   2 could not reach the console, or the session never came up
//   3 timed out waiting for the agent, a reply or a pattern
//   4 the target refused an operation (lv2 status, transfer result)
//   5 --fail-on matched
//   130 ended by Ctrl+C (0 with --stdio, where it is the way to end it)

#include <tm_launch/launch.h>
#include <tm_session/app_settings.h>
#include <tm_session/console_path.h>
#include <tm_session/find_target.h>
#include <tm_session/load_reply.h>
#include <tm_session/remote_session.h>
#include <tm_session/server_usage.h>
#include <tm_session/stored_targets.h>
#include <tm_session/target_address.h>
#include <tm_session/target_session.h>

#include <tm_core/target_type.h>
#include <tm_core/tty_stream.h>

#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

#include <cerrno>
#include <csignal>
#include <cstdio>

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <utility>

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QHostInfo>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QTextStream>
#include <QTimer>

namespace {

enum cli_exit {
    exit_ok = 0, exit_usage = 1, exit_unreachable = 2,
    exit_timeout = 3, exit_refused = 4, exit_pattern = 5, exit_interrupted = 130
};

std::atomic<int> g_interrupts{0};

extern "C" void on_signal(int) { ++g_interrupts; }

bool g_to_stderr = false;

QTextStream& out() {
    static QTextStream to_stdout(stdout), to_stderr(stderr);
    return g_to_stderr ? to_stderr : to_stdout;
}

bool g_only_errors = false;

void emit_line(const QString& tag, const QString& line) {
    if (g_only_errors && !tag.startsWith(QLatin1Char('!'))) return;
    out() << tag << line << Qt::endl;
    out().flush();
}

// a whole drive, or the files of the user
bool is_wide_open(const QString& served) {
    const QDir dir(QDir(served).canonicalPath());
    if (served.isEmpty() || dir.path().isEmpty()) return false;
    if (dir.isRoot() || QDir(QStorageInfo(dir).rootPath()) == dir) return true;   // also one that is mounted in a folder
    const auto home = dir.relativeFilePath(QFileInfo(QDir::homePath()).canonicalFilePath());
    return home == QLatin1String(".") || !(home.startsWith(QLatin1String("..")) || QDir::isAbsolutePath(home));
}

bool split_pair(const QString& text, QString* left, QString* right, bool host_is_left) {
    const int at = host_is_left ? text.lastIndexOf(QLatin1Char(':')) : text.indexOf(QLatin1Char(':'));
    if (at <= 0 || at == text.size() - 1) return false;
    *left  = text.left(at);
    *right = text.mid(at + 1);
    return !left->isEmpty();
}

QList<QHostAddress> addresses_of(const QString& host) {
    const QHostAddress literal(host);
    return literal.isNull() ? QHostInfo::fromName(host).addresses() : QList<QHostAddress>{literal};
}

bool same_host(const QString& a, const QString& b) {
    const auto of_b = addresses_of(b);
    for (const auto& one : addresses_of(a)) if (of_b.contains(one)) return true;
    return false;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("OpenTM"));   // where the stored targets are
    QCoreApplication::setApplicationName(QStringLiteral("opentm_cli"));

    QCommandLineParser p;
    p.setApplicationDescription(QStringLiteral(
        "Headless DECI3 driver for PS3 devkits and DEX consoles.\n\n"
        "Given a program, this runs it on the console like one on this computer: its\n"
        "stdout and stderr are those of this command, which stays until it has ended.\n"
        "Ctrl+C ends it, a second one leaves at once. All that follows the program goes\n"
        "to it, so options come first:\n"
        "  opentm_cli build/game.self arg1 arg2\n"
        "  opentm_cli --target PS3Dev --replace build/game.self > out.txt 2> err.txt\n\n"
        "Exit codes: 0 ok, 1 usage, 2 unreachable, 3 timeout, 4 target refused,\n"
        "5 --fail-on matched, 130 Ctrl+C.\n\n"
        "If the session server of the OpenTM tray runs, it is used, and the console\n"
        "stays connected there. Otherwise this connects by itself, and disconnects\n"
        "at the end."));
    const auto o_help = p.addHelpOption();
    p.setOptionsAfterPositionalArgumentsMode(QCommandLineParser::ParseAsPositionalArguments);
    p.addPositionalArgument("program", "A .self of this computer, or a path on the console like /dev_hdd0/...", "[program.self");
    p.addPositionalArgument("arguments", "For the program.", "[arguments...]]");

    QCommandLineOption o_host({"H", "host"}, "Deprecated, use --target.", "host");
    o_host.setFlags(QCommandLineOption::HiddenFromHelp);
    const QCommandLineOption o_target("target", "Console to use: the name of a target stored in the target manager, or an address with an optional port. Defaults to the only one open on the session server, or the only one stored.", "name|host[:port]");
    const QCommandLineOption o_port({"P", "port"}, "TCP port. Defaults to the one of the stored target, or the type's usual port.", "port");
    const QCommandLineOption o_type({"t", "type"}, "decr | dex. Defaults to the one of the stored target, or the one the port is usual for, or decr.", "type", "decr");
    const QCommandLineOption o_serve("serve", "Host dir exposed as /app_home/. Defaults to the one the program is in.", "dir");

    const QCommandLineOption o_power_on("power-on", "Power the target on.");
    const QCommandLineOption o_power_off("power-off", "Shut the target down.");
    const QCommandLineOption o_force("force", "Make --power-off a forced power off.");
    const QCommandLineOption o_reset("reset", "Reset the target using its configured mode, before the program is loaded.");
    const QCommandLineOption o_wol("wol", "Send a Wake on LAN packet (needs --mac).");
    const QCommandLineOption o_mac("mac", "Target MAC, for --wol.", "mac");

    const QCommandLineOption o_replace("replace", "End the program that runs on the console, if there is one, and then run this one.");
    const QCommandLineOption o_detach("detach", "Only start the program and leave it running, without its output. Exit 0 means that it was loaded.");
    const QCommandLineOption o_verbose("verbose", "Show messages, the wire log and what the console itself prints on stderr, next to the program's output.");

    const QCommandLineOption o_wait("wait-agent", "Run the actions once the debug agent is up, not at session ready.");
    const QCommandLineOption o_ls("ls", "List a kit directory.", "path");
    QCommandLineOption o_load("load", "Deprecated, use --detach.", "path");
    o_load.setFlags(QCommandLineOption::HiddenFromHelp);
    const QCommandLineOption o_install("install", "Install a .pkg.", "path");
    const QCommandLineOption o_ps("ps", "Fetch the process list.");

    const QCommandLineOption o_upload("upload", "Push HOST:KIT.", "host:kit");
    const QCommandLineOption o_download("download", "Pull KIT:HOST.", "kit:host");
    const QCommandLineOption o_mkdir("mkdir", "Create a directory on the target.", "path");
    const QCommandLineOption o_rm("rm", "Delete a file or directory.", "path");
    const QCommandLineOption o_mv("mv", "Rename FROM:TO on the target.", "from:to");
    const QCommandLineOption o_chmod("chmod", "Set permissions, MODE:PATH with MODE octal.", "mode:path");
    const QCommandLineOption o_touch("touch", "Set both timestamps to now.", "path");

    const QCommandLineOption o_sref("settings-refresh", "Dump the target's XMB settings.");
    const QCommandLineOption o_scommit("settings-commit", "Send the XMB settings commit.");
    const QCommandLineOption o_sapply("settings-apply", "Send the XMB settings transfer for FILE.", "file");

    const QCommandLineOption o_pass("pass-on", "Exit 0 as soon as target output matches this regex, and end the program that was run.", "regex");
    const QCommandLineOption o_fail("fail-on", "Exit 5 as soon as target output matches this regex, and end the program that was run.", "regex");
    const QCommandLineOption o_tty_out("tty-out", "Also write target output to this file.", "file");

    const QCommandLineOption o_stdio("stdio", "Watch the program that runs already: write what it prints to stdout and stderr of this command until Ctrl+C, "
                                              "which leaves it running. Messages go to stderr.");

    const QCommandLineOption o_timeout("timeout", "Give up reaching the console after N seconds (default 15).", "sec", "15");
    const QCommandLineOption o_run_timeout("run-timeout", "Give up waiting for replies or patterns after N more seconds (default 60). A program that is run has no limit unless this is given, and is ended then; with --stdio it is not ended.", "sec", "60");
    const QCommandLineOption o_linger("linger", "Keep reading N seconds after the last reply (default 5).", "sec", "5");
    const QCommandLineOption o_quiet("quiet", "Suppress per-frame wire lines. With --stdio, all messages but errors.");

    const QList<QCommandLineOption> for_running{o_target, o_port, o_type, o_serve, o_reset, o_replace, o_detach, o_wait, o_pass, o_fail, o_tty_out, o_timeout, o_run_timeout, o_verbose};
    const QList<QCommandLineOption> for_actions{o_power_on, o_power_off, o_force, o_wol, o_mac, o_ls, o_stdio, o_install, o_ps, o_upload, o_download, o_mkdir, o_rm, o_mv, o_chmod, o_touch, o_sref, o_scommit, o_sapply, o_linger, o_quiet};
    p.addOptions(for_running);
    const auto help = p.helpText();   // without the other actions, which come below
    p.addOptions(for_actions);
    p.addOptions({o_host, o_load});
    if (!p.parse(app.arguments())) {
        QTextStream(stderr) << "error: " << p.errorText() << Qt::endl;
        return exit_usage;
    }
    if (p.isSet(o_help) || p.isSet(QStringLiteral("help-all"))) {
        QCommandLineParser actions;
        actions.addOptions(for_actions);
        const auto text = actions.helpText();
        out() << help << "\nOther actions, which can be combined. They run in this order, whatever order they are given in:\n"
                         "  power, reset -> mkdir -> upload -> download -> rename -> chmod ->\n"
                         "  touch -> rm -> ls -> ps -> settings -> install -> program\n"
              << text.mid(text.indexOf(QLatin1Char('\n'), text.indexOf(QStringLiteral("\n\n")) + 2) + 1);
        out().flush();
        return exit_ok;
    }

    const auto given     = p.positionalArguments();
    const bool runs      = !given.isEmpty();
    const bool passes_on = runs || p.isSet(o_stdio);   // stdout belongs to the program on the console
    g_to_stderr   = passes_on;
    g_only_errors = runs ? !p.isSet(o_verbose) : passes_on && p.isSet(o_quiet);
    const auto wrong = [](const QString& text) {
        out() << "error: " << text << Qt::endl;
        return static_cast<int>(exit_usage);
    };
    if (runs && p.isSet(o_load)) return wrong(QStringLiteral("--load is the old way to give a program, use only one"));
    if (p.isSet(o_load) && p.isSet(o_stdio)) return wrong(QStringLiteral("--stdio watches a program that runs already. To run one with its output, give it without --load"));
    if (!runs && (p.isSet(o_replace) || p.isSet(o_detach))) return wrong(QStringLiteral("--replace and --detach need a program to run"));
    const bool detaches = p.isSet(o_detach);
    if (detaches && (p.isSet(o_pass) || p.isSet(o_fail) || p.isSet(o_tty_out))) return wrong(QStringLiteral("--pass-on, --fail-on and --tty-out need the output, which --detach leaves out"));
    if (p.isSet(o_load)) QTextStream(stderr) << "note: --load is deprecated, use --detach and the program instead" << Qt::endl;
    if (p.isSet(o_host) && p.isSet(o_target)) return wrong(QStringLiteral("--host is the old name of --target, use only one"));
    if (!p.isSet(o_host) && !p.isSet(o_target) && (p.isSet(o_port) || p.isSet(o_type))) return wrong(QStringLiteral("--port and --type need a --target"));
    const QString type_s = p.value(o_type).toLower();
    if (type_s != QLatin1String("decr") && type_s != QLatin1String("dex")) return wrong(QStringLiteral("--type must be decr or dex"));
    using namespace opentm::tm_ui;
    const auto given_type = type_s == QLatin1String("dex") ? opentm::tm_core::target_type::cfw_dex : opentm::tm_core::target_type::decr_tcp;

    // a console takes one connection; if there is a session server, it is the one to have it
    session_backend server;
    server.port = opentm::tm_launch::running_server();
    const bool shared = server.port != 0;
    if (shared) {
        server.k = session_backend::kind::remote_tcp;
        // the tray says it runs as soon as it is started, which can be before it listens
        opentm::tm_launch::wait_until_listening(server.port, 5000);
    }
    const auto open_consoles = shared ? ask_server_usage(server, 0).open : QList<target_record>{};

    target_choice wanted;
    if (p.isSet(o_target)) {
        target_query query{p.value(o_target)};
        if (p.isSet(o_port)) {
            bool ok = false;
            query.port = p.value(o_port).toUShort(&ok);
            if (!ok || query.port == 0) {
                out() << "error: --port is not a port number" << Qt::endl;
                return exit_usage;
            }
        }
        if (p.isSet(o_type)) query.type = given_type;
        auto settings = app_settings();
        wanted = find_target(attachable_targets(settings), query, [](const QString& host) { return QHostInfo::fromName(host).error() == QHostInfo::NoError; });
        if (!wanted.target) {
            out() << "error: " << wanted.error << Qt::endl;
            return exit_usage;
        }
    } else if (!p.isSet(o_host)) {
        auto settings = app_settings();
        wanted = only_target(open_consoles, attachable_targets(settings));
        if (!wanted.target) return wrong(wanted.error);
    } else {
        QTextStream(stderr) << "note: --host is deprecated, use --target instead" << Qt::endl;
        target_record r;
        r.name = QStringLiteral("cli");
        r.type = given_type;
        r.host = p.value(o_host);
        r.port = p.isSet(o_port) ? static_cast<quint16>(p.value(o_port).toUShort()) : opentm::tm_core::default_deci3_port(r.type);
        if (shared) r.id = r.name = format_target_address(r.host, r.port);   // others see it
        wanted = {r, {}, false, !p.isSet(o_port), !p.isSet(o_type)};
    }
    auto rec = *wanted.target;
    if (shared) {
        if (const auto open = find_open_target(open_consoles, wanted, same_host)) {
            rec.id   = open->id;   // under another one the server would open it again
            rec.name = open->name;
            rec.host = open->host;
            rec.port = open->port;
            rec.type = open->type;
        }
    }
    const auto stored_dir = rec.file_server_dir;
    if (p.isSet(o_serve)) rec.file_server_dir = p.value(o_serve);
    if (runs && p.isSet(o_reset) && rec.reset_mode == target_record::reset_release_mode) {
        return wrong(QStringLiteral("the target is set to restart into Release Mode, where nothing can be loaded"));
    }
    if (p.isSet(o_mac))   rec.mac             = p.value(o_mac);
    if (p.isSet(o_wol) && rec.mac.isEmpty()) {
        out() << "error: --wol needs --mac" << Qt::endl;
        return exit_usage;
    }

    // the server runs in another directory
    const auto host_path = [shared](const QString& path) { return shared ? QFileInfo(path).absoluteFilePath() : path; };
    auto       load_path    = runs ? given.front() : p.value(o_load);
    const bool loads        = runs || p.isSet(o_load);
    const bool load_is_here = loads && !is_console_path(load_path);
    if (runs && load_is_here) {
        const QFileInfo file(load_path);
        if (!file.isFile()) return wrong(QStringLiteral("no such file: %1").arg(load_path));
        if (p.isSet(o_serve)) {
            const QFileInfo dir(p.value(o_serve));
            if (!dir.isDir()) return wrong(QStringLiteral("no such directory: %1").arg(p.value(o_serve)));
            const auto inside = QDir(dir.canonicalFilePath()).relativeFilePath(file.canonicalFilePath());
            if (inside.startsWith(QLatin1String("../")) || QDir::isAbsolutePath(inside)) {
                return wrong(QStringLiteral("the console cannot read %1, it is not in the --serve directory").arg(load_path));
            }
            load_path = QStringLiteral("/app_home/") + inside;
        }
    } else if (load_is_here && !QFileInfo(load_path).isFile()) {
        // the console gets it by its name from the served folder
        if (!p.isSet(o_serve) || !QFileInfo(QDir(rec.file_server_dir).filePath(QFileInfo(load_path).fileName())).isFile()) {
            out() << "error: no such file: " << load_path << Qt::endl;
            return exit_usage;
        }
    }
    if (p.isSet(o_serve))  rec.file_server_dir = host_path(rec.file_server_dir);
    else if (load_is_here) rec.file_server_dir = QFileInfo(load_path).absolutePath();   // whatever else is served, it is not this one
    else if (shared)       rec.file_server_dir.clear();   // leave it as it is there

    if ((p.isSet(o_serve) || load_is_here) && is_wide_open(rec.file_server_dir)) {
        emit_line(QStringLiteral("!!  "), QStringLiteral("programs on the console can read and write everything in %1").arg(QDir::toNativeSeparators(QDir(rec.file_server_dir).absolutePath())));
    }

    QRegularExpression pass_re(p.value(o_pass));
    QRegularExpression fail_re(p.value(o_fail));
    if (p.isSet(o_pass) && !pass_re.isValid()) {
        out() << "error: bad --pass-on regex" << Qt::endl; return exit_usage;
    }
    if (p.isSet(o_fail) && !fail_re.isValid()) {
        out() << "error: bad --fail-on regex" << Qt::endl; return exit_usage;
    }

    QString up_from, up_to, dl_from, dl_to, mv_from, mv_to, chmod_mode, chmod_path;
    if (p.isSet(o_upload) && !split_pair(p.value(o_upload), &up_from, &up_to, true)) {
        out() << "error: --upload wants HOST:KIT" << Qt::endl; return exit_usage;
    }
    if (p.isSet(o_download) && !split_pair(p.value(o_download), &dl_from, &dl_to, false)) {
        out() << "error: --download wants KIT:HOST" << Qt::endl; return exit_usage;
    }
    if (p.isSet(o_mv) && !split_pair(p.value(o_mv), &mv_from, &mv_to, false)) {
        out() << "error: --mv wants FROM:TO" << Qt::endl; return exit_usage;
    }
    if (p.isSet(o_chmod) && !split_pair(p.value(o_chmod), &chmod_mode, &chmod_path, false)) {
        out() << "error: --chmod wants MODE:PATH" << Qt::endl; return exit_usage;
    }
    if (p.isSet(o_upload) && !QFileInfo::exists(up_from)) {
        out() << "error: no such file: " << up_from << Qt::endl; return exit_usage;
    }

    QFile tty_file;
    if (p.isSet(o_tty_out)) {
        tty_file.setFileName(p.value(o_tty_out));
        if (!tty_file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            out() << "error: cannot write " << tty_file.fileName() << Qt::endl;
            return exit_usage;
        }
    }

    std::unique_ptr<session_api> session;
    remote_session* remote = nullptr;
    if (shared) {
        const auto address = format_target_address(server.host, server.port);
        remote = new remote_session;
        session.reset(remote);
        if (!remote->attach_tcp(server.host, server.port)) {
            out() << "error: the session server at " << address << " does not answer" << Qt::endl;
            return exit_unreachable;
        }
        remote->keep_server_settings(true);
        if (!p.isSet(o_load)) remote->serve_only_meanwhile(rec.file_server_dir, stored_dir);
        emit_line(QStringLiteral(">>> "), QStringLiteral("using the session server at %1, the console stays connected there").arg(address));
    } else {
        emit_line(QStringLiteral(">>> "), QStringLiteral("no session server runs, connecting directly"));
        session = std::make_unique<target_session>();
    }
    auto& ts = *session;

    int  code     = exit_unreachable;   // until a session proves otherwise
    bool acted    = false;
    struct { int transfer = 0, listing = 0, file_op = 0, load = 0, install = 0, ps = 0; } owed;
    auto pending_total = [&owed]() {
        return owed.transfer + owed.listing + owed.file_op + owed.load + owed.install + owed.ps;
    };
    bool settled  = false;
    const bool watching = p.isSet(o_pass) || p.isSet(o_fail);

    const bool stays    = watching || passes_on;

    // of the program that is run
    enum class run_step { none, look, end_other, loading, running, ending_it };
    run_step      step = run_step::none;
    std::uint32_t ours = 0;            // its process id, 0 = not known
    bool          list_asked = false;  // and not answered yet
    QElapsedTimer since_asked, since_step;
    int           nothing_there = 0;
    bool          listed = false;      // the console lists only programs that are fake-signed, and can end only those
    bool          not_listed = false;  // it was asked, and does not
    bool          over = false;        // the program has ended, its last output may still come
    bool          by_user = false;     // Ctrl+C
    bool          matched = false;     // --pass-on or --fail-on
    QList<std::uint32_t> ended;        // these have ended since the load was sent
    QTimer        run_tick;
    run_tick.setInterval(250);
    auto go_to = [&](run_step next) {
        step = next;
        nothing_there = 0;
        list_asked = false;
        since_asked.invalidate();   // the first look is at once
        since_step.start();
        if (!run_tick.isActive()) run_tick.start();
    };

    auto quit_now = [&app, &settled]() {
        if (settled) return;
        settled = true;
        QTimer::singleShot(0, &app, &QCoreApplication::quit);
    };
    auto linger_then_quit = [&]() {
        if (settled) return;
        QTimer::singleShot(p.value(o_linger).toInt() * 1000, &app, &QCoreApplication::quit);
    };

    std::function<void()> load_program;

    // a program this command has started does not outlive it, if the console can end it
    auto finish = [&]() {
        if (settled || over || step == run_step::ending_it) return;
        if (step == run_step::running) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("ending the program"));
            if (ours != 0 && !not_listed) ts.terminate_process(ours);
            go_to(run_step::ending_it);
        } else if (step == run_step::loading) {   // it can still start, so the reply is needed
            emit_line(QStringLiteral(">>> "), QStringLiteral("waiting for the load, to end the program"));
            go_to(run_step::ending_it);
        } else {
            quit_now();
        }
    };

    // one reply accounted for; the worst result wins. Events we did not ask for
    // (the agent pushes its own settings transfer) are ignored, not counted.
    auto done_one = [&](int& counter, int result) {
        if (counter <= 0) return;
        --counter;
        if (result != exit_ok && code == exit_ok) code = result;
        if (pending_total() > 0 || watching) return;
        if (!passes_on) linger_then_quit();
        else if (code != exit_ok) finish();
    };

    const bool shows_log = !passes_on || p.isSet(o_verbose);
    if (!p.isSet(o_quiet) && shows_log) {
        QObject::connect(&ts, &session_api::wire_line, [](const QString& l) { emit_line(QStringLiteral("    "), l); });
    }
    if (shows_log) QObject::connect(&ts, &session_api::log_message, [](const QString& l) { emit_line(QString(), l); });
    QObject::connect(&ts, &session_api::error, [](const QString& l) { emit_line(QStringLiteral("!!  "), l); });
    if (shows_log) QObject::connect(&ts, &session_api::status_message, [](const QString& l) { emit_line(QStringLiteral("--  "), l); });

    const bool needs_files = p.isSet(o_ls) || p.isSet(o_upload) || p.isSet(o_download)
                             || p.isSet(o_mkdir) || p.isSet(o_rm) || p.isSet(o_mv)
                             || p.isSet(o_chmod) || p.isSet(o_touch)
                             || p.isSet(o_sref) || p.isSet(o_sapply) || p.isSet(o_scommit);
    const bool needs_dbgp = loads || p.isSet(o_install) || p.isSet(o_ps);

    QObject::connect(&ts, &session_api::protocol_rejected, [&](quint32 proto, QString name) {
        const bool fatal = (proto == 0x00000100u && needs_files) || (proto == 0x00000200u && (needs_dbgp || needs_files));
        if (fatal) {
            emit_line(QStringLiteral("!!  "),QStringLiteral("%1 is owned by another connection - close the other target ""manager, or wait for the kit to drop the stale session").arg(name));
            code = exit_unreachable;
            quit_now();
        }
    });

    QObject::connect(&ts, &session_api::tty_text, [&](const QString& t) {
        for (const auto& l : t.split('\n', Qt::SkipEmptyParts)) {
            const QString line = l.trimmed();
            if (!passes_on) emit_line(QStringLiteral("TTY | "), line);
            if (tty_file.isOpen()) {
                tty_file.write(line.toUtf8());
                tty_file.write("\n");
                tty_file.flush();
            }
            if (settled || (runs && step != run_step::loading && step != run_step::running)) continue;   // of another program
            if (p.isSet(o_fail) && fail_re.match(line).hasMatch()) {
                matched = true;
                emit_line(QStringLiteral(">>> "), QStringLiteral("--fail-on matched"));
                code = exit_pattern;
                finish();
            } else if (p.isSet(o_pass) && pass_re.match(line).hasMatch()) {
                matched = true;
                emit_line(QStringLiteral(">>> "), QStringLiteral("--pass-on matched"));
                if (code == exit_ok || code == exit_unreachable) code = exit_ok;
                finish();
            }
        }
    });

    if (passes_on && !detaches) {
#ifdef Q_OS_WIN
        // or every line end of the program gets another "\r"
        _setmode(_fileno(stdout), _O_BINARY);
        _setmode(_fileno(stderr), _O_BINARY);
#endif
        QObject::connect(&ts, &session_api::tty_stream_text, [&](std::uint8_t stream, const QString&, const QByteArray& bytes) {
            // not from the console itself, nor from the program before
            if (runs && g_only_errors && (opentm::tm_core::is_console_stream(stream) || step < run_step::loading)) return;
            auto* to = opentm::tm_core::is_program_stdout(stream) ? stdout : stderr;
            std::fwrite(bytes.constData(), 1, static_cast<std::size_t>(bytes.size()), to);
            if (std::fflush(to) != 0 && errno == EPIPE && to == stdout && runs) finish();   // like "| head", which has seen enough
        });
    }

    // The console tells when a program ends, but not always; so it is asked as well.
    auto program_ended = [&](const QString& how) {
        if (settled || std::exchange(over, true)) return;
        emit_line(QStringLiteral(">>> "), how);
        QTimer::singleShot(200, &app, [&, expected = step == run_step::running && p.isSet(o_pass)] {
            if (expected && !matched) {
                emit_line(QStringLiteral("!!  "), QStringLiteral("--pass-on did not match"));
                if (code == exit_ok) code = exit_timeout;
            }
            quit_now();
        });
    };
    if (runs) {
        QObject::connect(&ts, &session_api::process_ended, [&](quint32 pid, bool killed, quint64 exit_code) {
            if (step == run_step::loading || (step == run_step::ending_it && owed.load > 0)) ended.append(pid);   // the reply says which is ours
            if ((step != run_step::running && step != run_step::ending_it) || owed.load > 0 || ours == 0 || pid != ours) return;
            if (killed && step == run_step::running) {
                emit_line(QStringLiteral("!!  "), QStringLiteral("another program has ended this one"));
                if (code == exit_ok) code = exit_refused;
            }
            // without fake-signing it is always 0
            const bool known = listed || exit_code != 0;
            program_ended(killed ? QStringLiteral("the program was ended") : known ? QStringLiteral("the program has ended, exit code %1").arg(exit_code) : QStringLiteral("the program has ended"));
        });
        // only after a timeout: a new question makes the session drop the one before
        const auto ask = [&] {
            if (list_asked && since_asked.elapsed() < 2000) return;
            if (step == run_step::running && since_asked.isValid() && since_asked.elapsed() < 1000) return;   // its end is told anyway
            list_asked = true;
            since_asked.start();
            ts.check_processes();
        };
        const auto give_up = [&](int with, const QString& why) {
            emit_line(QStringLiteral("!!  "), why);
            if (code == exit_ok || code == exit_interrupted) code = with;
            quit_now();
        };
        QObject::connect(&run_tick, &QTimer::timeout, [&, ask, give_up] {
            if (settled || over) return;
            const auto passed = since_step.elapsed();
            switch (step) {
            case run_step::look:
                if (pending_total() > 0) { since_step.start(); return; }   // what comes before the program
                if (code != exit_ok) return quit_now();
                if (p.isSet(o_reset)) return load_program();   // ends whatever runs
                if (passed > std::max(p.value(o_timeout).toInt(), 1) * 1000) return give_up(exit_timeout, QStringLiteral("the debug agent of the console does not answer"));
                return ask();
            case run_step::end_other:
                if (passed > 10000) return give_up(exit_refused, QStringLiteral("the program that runs on the console did not end"));
                return ask();
            case run_step::loading:
                if (passed > (p.isSet(o_reset) ? 130 : 60) * 1000) return give_up(exit_timeout, QStringLiteral("no reply to the load"));   // leaving earlier can hang the console, which still reads the file
                return;
            case run_step::running:
                if (p.isSet(o_run_timeout) && passed > p.value(o_run_timeout).toInt() * 1000) {
                    emit_line(QStringLiteral("!!  "), QStringLiteral("timeout, the program ran for %1s").arg(p.value(o_run_timeout)));
                    code = exit_timeout;
                    return finish();
                }
                return ask();
            case run_step::ending_it:
                if (owed.load > 0) {
                    if (passed > (p.isSet(o_reset) ? 130 : 60) * 1000) give_up(exit_timeout, QStringLiteral("no reply to the load, the program may still start"));
                    return;
                }
                if (not_listed) {
                    const QFileInfo file(load_path);
                    const auto fake = file.completeBaseName() + QStringLiteral(".fake.self");
                    const bool there = load_is_here && file.dir().exists(fake);
                    emit_line(QStringLiteral("!!  "), QStringLiteral("the program still runs: the console can end only programs that are fake-signed (fself)%1. --reset restarts the console.")
                                                          .arg(there ? QStringLiteral(", like %1").arg(file.dir().filePath(fake)) : QString()));
                    if (code == exit_interrupted) code = exit_refused;
                    return quit_now();
                }
                if (passed > 10000) return give_up(exit_refused, QStringLiteral("the program did not end"));
                return ask();
            case run_step::none: return;
            }
        });
        QObject::connect(&ts, &session_api::process_list_ready, [&, give_up](const QList<session_api::process_summary>& there) {
            if (settled || over || !list_asked || !ts.reply_is_ours()) return;
            list_asked = false;
            if (step == run_step::running || (step == run_step::ending_it && owed.load == 0)) {
                listed = listed || !there.isEmpty();
                if (!listed) {   // it can run all the same, and then only its end is told
                    not_listed = true;
                    return;
                }
                not_listed = false;
            }
            nothing_there = there.isEmpty() ? nothing_there + 1 : 0;
            if (step == run_step::look || step == run_step::end_other) {
                if (there.isEmpty()) return load_program();
                if (step == run_step::end_other) return;
                const auto name = QString::fromStdString(there.front().info.self_path);
                if (!p.isSet(o_replace)) return give_up(exit_refused, QStringLiteral("%1 is running on the console. Use --replace to end it first, or --reset to restart the console.").arg(name));
                emit_line(QStringLiteral(">>> "), QStringLiteral("ending %1").arg(name));
                go_to(run_step::end_other);
                for (const auto& one : there) ts.terminate_process(one.pid);
            } else if (step == run_step::running && nothing_there >= 2) {   // what it printed last can come after it
                program_ended(QStringLiteral("the program has ended"));
            } else if (step == run_step::ending_it) {
                if (nothing_there >= 2) return quit_now();
                if (ours != 0 || there.isEmpty()) return;
                ours = there.front().pid;   // a server from before this does not tell it with the reply
                ts.terminate_process(ours);
            }
        });
        QObject::connect(&ts, &session_api::connection_state_changed, [&](opentm::tm_core::tcp_connection::state now) {
            using state = opentm::tm_core::tcp_connection::state;
            if ((now != state::disconnected && now != state::error_state) || settled || over) return;
            if (step < run_step::end_other) return;
            if (owed.load > 0 && p.isSet(o_reset)) return;   // the reset does that
            emit_line(QStringLiteral("!!  "), step == run_step::end_other ? QStringLiteral("lost the connection before the program was loaded")
                                              : owed.load > 0             ? QStringLiteral("lost the connection while the console loaded the program, it may still start")
                                                                          : QStringLiteral("lost the connection while the program was running"));
            code = exit_unreachable;
            quit_now();
        });
    }

    QObject::connect(&ts, &session_api::load_ext_reply, [&](std::uint32_t status, std::uint32_t pid) {
        if (!ts.reply_is_ours()) {   // of another program that uses the session server
            if (status == 0 && !settled && (step == run_step::running || (step == run_step::ending_it && owed.load == 0))) {
                // the console runs one at a time, so ours is gone; the new one is not to be ended
                emit_line(QStringLiteral("!!  "), QStringLiteral("another program was loaded, this one has ended"));
                if (code == exit_ok) code = exit_refused;
                quit_now();
            }
            return;
        }
        if (runs && owed.load > 0) {
            if (status != 0) {
                emit_line(QStringLiteral("!!  "), QStringLiteral("not loaded: %1").arg(load_reply_text(status)));
                if (status == 0x80028f90u) emit_line(QStringLiteral("!!  "), QStringLiteral("the console does not list the running program, so it is not fake-signed and cannot be ended from here. --reset restarts the console."));
                --owed.load;
                if (code == exit_ok) code = exit_refused;
                return quit_now();
            }
            ours = pid;
            const bool to_be_ended = step == run_step::ending_it;
            emit_line(QStringLiteral(">>> "), QStringLiteral("the program runs, process 0x%1").arg(pid, 0, 16));
            --owed.load;
            if (detaches && !to_be_ended) {
                // it may still need its files
                if (!remote || rec.file_server_dir.isEmpty()) return quit_now();
                return remote->keep_serving(quit_now);
            }
            go_to(run_step::running);
            if (ended.contains(ours)) program_ended(QStringLiteral("the program has ended"));
            else if (to_be_ended) finish();
            return;
        }
        emit_line(QStringLiteral(">>> "), QStringLiteral("load reply: lv2 status 0x%1").arg(status, 8, 16, QChar('0')));
        done_one(owed.load, status == 0 ? exit_ok : exit_refused);
    });
    QObject::connect(&ts, &session_api::install_reply, [&](std::uint32_t status) {
        if (!ts.reply_is_ours()) return;
        emit_line(status == 0 ? QStringLiteral(">>> ") : QStringLiteral("!!  "), QStringLiteral("install reply: lv2 status 0x%1").arg(status, 8, 16, QChar('0')));
        done_one(owed.install, status == 0 ? exit_ok : exit_refused);
    });
    QObject::connect(&ts, &session_api::file_op_finished, [&](QString op, quint32 status) {
        if (!ts.reply_is_ours()) return;
        emit_line(status == 0 ? QStringLiteral(">>> ") : QStringLiteral("!!  "), status == 0 ? QStringLiteral("%1 ok").arg(op) : QStringLiteral("%1 failed, status 0x%2").arg(op).arg(status, 8, 16, QChar('0')));
        done_one(owed.file_op, status == 0 ? exit_ok : exit_refused);
    });
    QObject::connect(&ts, &session_api::transfer_finished, [&]() {
        if (owed.transfer <= 0 || !ts.reply_is_ours()) return;   // the agent's own settings push
        emit_line(QStringLiteral(">>> "), QStringLiteral("transfer complete"));
        done_one(owed.transfer, exit_ok);
    });
    QObject::connect(&ts, &session_api::transfer_failed, [&](std::uint32_t result) {
        if (!ts.reply_is_ours()) return;
        emit_line(QStringLiteral("!!  "), result == session_api::transfer_dropped ? QStringLiteral("the console dropped the transfer, because another one was started") : QStringLiteral("transfer refused, result=0x%1").arg(result, 0, 16));
        done_one(owed.transfer, exit_refused);
    });
    QObject::connect(&ts, &session_api::directory_listed, [&](const QString& path, std::vector<opentm::tm_core::dfmp_file_entry> entries) {
        if (!ts.reply_is_ours()) return;
        emit_line(QStringLiteral(">>> "), QStringLiteral("%1 -> %2 entries").arg(path).arg(static_cast<int>(entries.size())));
        for (const auto& e : entries) {
            emit_line(QStringLiteral("      "), QStringLiteral("%1%2  %3B").arg(QString::fromStdString(e.name), e.is_directory() ? QStringLiteral("/") : QString()).arg(e.size));
        }
        done_one(owed.listing, exit_ok);
    });
    QObject::connect(&ts, &session_api::process_list_ready, [&](QList<session_api::process_summary> ps) {
        if (!ts.reply_is_ours()) return;
        if (passes_on && owed.ps <= 0) return;   // only looking whether the program still runs
        emit_line(QStringLiteral(">>> "), QStringLiteral("%1 process(es)").arg(ps.size()));
        for (const auto& s : ps) {
            emit_line(QStringLiteral("      "), QStringLiteral("pid 0x%1  %2").arg(s.pid, 8, 16, QChar('0')).arg(QString::fromStdString(s.info.self_path)));
        }
        done_one(owed.ps, exit_ok);
    });

    QObject::connect(&ts, &session_api::connection_ended, [&] {
        if (settled || over || !acted || (!stays && pending_total() == 0)) return;
        emit_line(QStringLiteral("!!  "), QStringLiteral("the connection to the console has ended"));
        code = exit_unreachable;
        quit_now();
    });

    if (remote) {
        QObject::connect(remote, &remote_session::server_lost, [&](const QString&) {
            if (over) return;
            code = exit_unreachable;
            quit_now();
        });
        // what the server refuses gets no reply from the console
        QObject::connect(remote, &session_api::error, [&](const QString& message) {
            if (over) return;
            const auto method = message.section(QLatin1Char(':'), 0, 0);
            if (method == QLatin1String("target.open") || method == QLatin1String("target.connect")) {
                code = exit_unreachable;
                quit_now();
            } else if (runs && !settled && step != run_step::none && (method == QLatin1String("process.load") || method == QLatin1String("process.list") || method == QLatin1String("process.terminate"))) {
                code = exit_refused;
                quit_now();
            } else if (method == QLatin1String("process.load"))    done_one(owed.load, exit_refused);
            else if (method == QLatin1String("process.list"))      done_one(owed.ps, exit_refused);
            else if (method == QLatin1String("package.install"))   done_one(owed.install, exit_refused);
            else if (method == QLatin1String("fs.list"))           done_one(owed.listing, exit_refused);
            else if (method == QLatin1String("fs.upload") || method == QLatin1String("fs.download")) done_one(owed.transfer, exit_refused);
            else if (method.startsWith(QLatin1String("fs.")))      done_one(owed.file_op, exit_refused);
            else if ((method.startsWith(QLatin1String("target.")) || method.startsWith(QLatin1String("settings."))) && code == exit_ok) code = exit_refused;
        });
    }
    ts.set_target(rec);
    if (remote && !runs) remote->serve_now();

    if (p.isSet(o_wol)) {
        emit_line(QStringLiteral(">>> "), QStringLiteral("wake on lan -> %1").arg(rec.mac));
        ts.wake_on_lan();
    }

    bool powered = false;
    auto run_power = [&]() {
        if (powered) return;
        powered = true;
        if (code == exit_unreachable) code = exit_ok;
        if (p.isSet(o_power_on)) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("power on"));
            ts.power_on();
        }
    };

    load_program = [&]() {
        load_options opts;
        opts.arguments    = given.mid(1);
        opts.reset_target = p.isSet(o_reset);
        if (opts.reset_target) {   // said, or it is left out if the console is in that mode already
            opts.reset_kind = rec.reset_kind;
            opts.reset_mode = rec.reset_mode;
        }
        emit_line(QStringLiteral(">>> "), opts.reset_target ? QStringLiteral("reset, then run %1 when the agent is back").arg(load_path) : QStringLiteral("run %1").arg(load_path));
        ++owed.load;
        go_to(run_step::loading);
        if (remote) remote->serve_now();   // not before, or a program that still runs loses its files
        ts.load_executable(load_is_here && !is_console_path(load_path) ? host_path(load_path) : load_path, opts);
    };

    auto run_actions = [&]() {
        if (acted) return;
        acted = true;
        if (code == exit_unreachable) code = exit_ok;


        if (p.isSet(o_power_off)) {
            emit_line(QStringLiteral(">>> "), p.isSet(o_force) ? QStringLiteral("power off (forced)") : QStringLiteral("power off"));
            if (p.isSet(o_force)) ts.power_off_force(); else ts.power_off();
        }

        const bool reset_with_load = p.isSet(o_reset) && loads;
        if (p.isSet(o_reset) && !reset_with_load) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("reset"));
            // the server may not know how this target is to be reset
            if (remote && wanted.stored) ts.reset_into(rec.reset_kind, rec.reset_mode); else ts.reset_current();
        }
        if (p.isSet(o_mkdir)) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("mkdir %1").arg(p.value(o_mkdir)));
            ++owed.file_op; ts.make_directory(p.value(o_mkdir), 0777u);
        }
        if (p.isSet(o_upload)) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("upload %1 -> %2").arg(up_from, up_to));
            ++owed.transfer; ts.upload_file(host_path(up_from), up_to);
        }
        if (p.isSet(o_download)) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("download %1 -> %2").arg(dl_from, dl_to));
            ++owed.transfer; ts.download_file(dl_from, host_path(dl_to), 0);
        }
        if (p.isSet(o_mv)) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("rename %1 -> %2").arg(mv_from, mv_to));
            ++owed.file_op; ts.rename_file(mv_from, mv_to);
        }
        if (p.isSet(o_chmod)) {
            bool mode_ok = false;
            const auto mode = chmod_mode.toUInt(&mode_ok, 8);
            if (!mode_ok) {
                emit_line(QStringLiteral("!!  "), QStringLiteral("--chmod mode must be octal"));
                code = exit_usage;
            } else {
                emit_line(QStringLiteral(">>> "), QStringLiteral("chmod 0%1 %2").arg(mode, 0, 8).arg(chmod_path));
                ++owed.file_op; ts.set_permissions(chmod_path, mode);
            }
        }
        if (p.isSet(o_touch)) {
            const auto now = static_cast<std::uint64_t>(QDateTime::currentSecsSinceEpoch());
            emit_line(QStringLiteral(">>> "), QStringLiteral("touch %1").arg(p.value(o_touch)));
            ++owed.file_op; ts.set_times(p.value(o_touch), now, now);
        }
        if (p.isSet(o_rm)) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("rm %1").arg(p.value(o_rm)));
            ++owed.file_op; ts.delete_file(p.value(o_rm));
        }
        if (p.isSet(o_ls)) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("ls %1").arg(p.value(o_ls)));
            ++owed.listing; ts.list_directory(p.value(o_ls));
        }
        if (p.isSet(o_ps)) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("process list"));
            ++owed.ps; ts.refresh_process_list();
        }
        if (p.isSet(o_sref)) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("settings refresh"));
            ts.settings_refresh();
        }
        if (p.isSet(o_sapply)) {
            const QString f = p.value(o_sapply);
            const auto sz = static_cast<std::uint32_t>(QFileInfo(f).size());
            emit_line(QStringLiteral(">>> "), QStringLiteral("settings apply %1 (%2B) - NO reset").arg(f).arg(sz));
            ts.settings_apply(host_path(f), sz);
            QTimer::singleShot(900, &app, [&ts] { ts.settings_commit(); });
        } else if (p.isSet(o_scommit)) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("settings commit"));
            ts.settings_commit();
        }
        if (p.isSet(o_install)) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("install %1").arg(p.value(o_install)));
            ++owed.install; ts.install_package(host_path(p.value(o_install)));
        }
        if (p.isSet(o_load)) {
            load_options opts;
            opts.reset_target = reset_with_load;
            if (remote && wanted.stored) {
                opts.reset_kind = rec.reset_kind;
                opts.reset_mode = rec.reset_mode;
            }
            emit_line(QStringLiteral(">>> "), reset_with_load ? QStringLiteral("reset, then load %1 when the agent is back").arg(p.value(o_load)) : QStringLiteral("load %1").arg(p.value(o_load)));
            ++owed.load; ts.load_executable(load_is_here ? host_path(load_path) : load_path, opts);
        }

        if (runs) go_to(run_step::look);
        else if (pending_total() == 0 && !stays) linger_then_quit();
    };

    QObject::connect(&ts, &session_api::session_ready, [&](std::uint16_t tok, std::uint16_t sub) {
        emit_line(QStringLiteral(">>> "), QStringLiteral("session ready (token=0x%1 sub=0x%2)").arg(tok, 4, 16, QChar('0')).arg(sub, 4, 16, QChar('0')));
        if (code == exit_unreachable) code = exit_ok;
        run_power();
        if (!p.isSet(o_wait) || ts.agent_is_up()) run_actions();
    });
    QObject::connect(&ts, &session_api::debug_agent_ready, [&]() {
        emit_line(QStringLiteral(">>> "), QStringLiteral("debug agent ready"));
        if (p.isSet(o_wait) && ts.is_session_ready()) run_actions();   // it can come before the session
    });

    const int timeout_s = p.value(o_timeout).toInt();
    QTimer::singleShot(timeout_s * 1000, &app, [&]() {
        if (acted || settled) return;
        if (p.isSet(o_wait) && code == exit_ok) {
            emit_line(QStringLiteral(">>> "), QStringLiteral("no agent announcement in %1s - it was probably already up, continuing").arg(timeout_s));
            run_actions();
            return;
        }
        emit_line(QStringLiteral("!!  "), QStringLiteral("timeout after %1s waiting for the console").arg(timeout_s));
        if (code == exit_ok) code = exit_timeout;
        quit_now();
    });

    const int run_timeout_s = p.value(o_run_timeout).toInt();
    QTimer::singleShot((timeout_s + run_timeout_s) * 1000, &app, [&]() {
        if (settled) return;
        if (step != run_step::none && (step != run_step::look || pending_total() == 0)) return;   // has its own limits
        if (passes_on && pending_total() == 0 && !p.isSet(o_run_timeout)) return;
        if (pending_total() > 0 || stays) {
            emit_line(QStringLiteral("!!  "), QStringLiteral("timeout after %1s waiting for a reply").arg(run_timeout_s));
            code = exit_timeout;
        }
        quit_now();
    });

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#ifdef Q_OS_UNIX
    if (runs) {
        std::signal(SIGHUP, on_signal);    // the terminal is closed
        std::signal(SIGPIPE, SIG_IGN);     // seen when writing
    }
#endif
    bool   warned = false;
    QElapsedTimer since_interrupt;
    QTimer interrupt_poll;
    QObject::connect(&interrupt_poll, &QTimer::timeout, &app, [&]() {
        if (g_interrupts.exchange(0) == 0) return;
        std::signal(SIGINT, on_signal);    // Windows takes it back each time
        if (step >= run_step::loading) {
            // "timeout" sends it twice, to the command and to its group
            if (since_interrupt.isValid() && since_interrupt.elapsed() < 500) return;
            since_interrupt.start();
            // without the session server, leaving while the console reads the file hangs its debug agent
            if (by_user && owed.load > 0 && !remote && !p.isSet(o_reset) && !std::exchange(warned, true)) {
                emit_line(QStringLiteral("!!  "), QStringLiteral("the console still loads the program, and can hang if this ends now. Ctrl+C again to leave anyway"));
                return;
            }
            if (by_user) {
                emit_line(QStringLiteral("!!  "), QStringLiteral("interrupted again, the program may still run"));
                code = exit_interrupted;
                return quit_now();
            }
            if (code == exit_ok) code = exit_interrupted;
            by_user = true;
            return finish();
        }
        emit_line(QStringLiteral("!!  "), remote ? QStringLiteral("interrupted") : QStringLiteral("interrupted - deregistering before exit"));
        if (code == exit_ok && (!p.isSet(o_stdio) || watching)) code = exit_interrupted;   // with --stdio it is the way to end it
        quit_now();
    });
    interrupt_poll.start(100);

    emit_line(QStringLiteral(">>> "), QStringLiteral("connect %1:%2 (%3)").arg(rec.host).arg(rec.port).arg(rec.type == opentm::tm_core::target_type::cfw_dex ? QStringLiteral("dex") : QStringLiteral("decr")));
    ts.connect_to_target();

    app.exec();
    if (!remote) ts.disconnect_from_target();   // the server keeps it, for the others
    if (tty_file.isOpen()) tty_file.close();
    if (!g_only_errors || code != exit_ok) out() << (code == exit_ok ? QStringLiteral(">>> done") : QStringLiteral(">>> FAILED (exit %1)").arg(code)) << Qt::endl;
    out().flush();
    return code;
}
