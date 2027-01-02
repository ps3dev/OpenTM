#include "qt_app.h"
#include "recorded_stop.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <tm_dbg/debugger_panel.h>
#include <tm_dbg/debugger_window.h>
#include <tm_dbg/source_panel.h>
#include <tm_dbg/target_address_dialog.h>
#include <tm_dbg/variables_panel.h>
#include <tm_session/app_settings.h>
#include <tm_session/stored_targets.h>
#include <tm_session/session_api.h>
#include <tm_ui/app_prefs.h>
#include <tm_ui/close_question.h>
#include <tm_ui/panels/console_panel.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMessageBox>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTimer>
#include <QTreeWidget>

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>

using namespace opentm::tm_ui;
using opentm::tm_core::dbgp::ppu_thread_info;

namespace {

ppu_thread_info thread(std::uint64_t id, std::uint32_t state) {
    ppu_thread_info t;
    t.thread_id = id;
    t.state     = state;
    return t;
}

using opentm::tm_core::target_type;
using state = opentm::tm_core::tcp_connection::state;

target_record console(const char* id, const char* name, const char* host, quint16 port = 9, target_type type = target_type::cfw_dex) {
    target_record r;
    r.id   = QString::fromLatin1(id);
    r.name = QString::fromLatin1(name);
    r.host = QString::fromLatin1(host);
    r.port = port;
    r.type = type;
    return r;
}

// what the target manager has stored, for one test
struct stored {
    explicit stored(const QList<target_record>& records) { clear(); auto s = app_settings(); write_targets(s, records); }
    ~stored() { clear(); }
    static void clear() {
        auto s = app_settings();
        write_targets(s, {});
        QSettings().remove(QStringLiteral("debugger/target"));
    }
};

bool wait_for(const std::function<bool()>& done, int ms = 5000) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    return done();
}

QToolButton* button(const debugger_window& w, const char* text) {
    for (auto* b : w.findChildren<QToolButton*>()) {
        if (b->text() == QLatin1String(text)) return b;
    }
    return nullptr;
}

QMenu* target_menu(const debugger_window& w) {
    for (auto* m : w.findChildren<QMenu*>()) {
        if (m->title() == "Select &Target") return m;
    }
    return nullptr;
}

QStringList entries(const debugger_window& w) {
    QStringList out;
    for (auto* a : target_menu(w)->actions()) {
        if (a->isSeparator() && a->text().isEmpty()) continue;
        out << (a->isChecked() ? QStringLiteral("*") : QString()) + a->text();
    }
    return out;
}

bool choose(const debugger_window& w, const QString& text) {
    for (auto* a : target_menu(w)->actions()) {
        if (a->text() == text) { a->trigger(); return true; }
    }
    return false;
}

// a session server without a console: it says what is open and keeps what it is asked to open
struct fake_server {
    QTcpServer         tcp;
    QJsonArray         open;
    QList<QJsonObject> opened;
    int                lists   = 0;
    bool               answers = true;
    bool               connecting = false;
    bool               ready   = false;   // the console is there
    int                clients = 3;       // the tray, the debugger and the question
    QStringList        methods;
    QJsonArray         processes{QJsonObject{{"pid", "0x1000500"}, {"path", "/app_home/a.self"}}};
    QList<QJsonObject> loaded;
    QList<QTcpSocket*> clients_connected;

    fake_server() {
        REQUIRE(tcp.listen(QHostAddress::LocalHost));
        QObject::connect(&tcp, &QTcpServer::newConnection, &tcp, [this] {
            while (auto* c = tcp.nextPendingConnection()) {
                clients_connected << c;
                QObject::connect(c, &QTcpSocket::disconnected, &tcp, [this, c] { clients_connected.removeAll(c); });
                QObject::connect(c, &QTcpSocket::readyRead, c, [this, c] {
                    while (c->canReadLine()) take(c, QJsonDocument::fromJson(c->readLine()).object());
                });
            }
        });
    }

    void take(QTcpSocket* c, const QJsonObject& q) {
        const auto method = q.value("method").toString();
        const auto p      = q.value("params").toObject();
        QJsonObject result;
        methods << method;
        if (method == "server.status") {
            result = {{"clients", clients}, {"has_owner", true}};
        } else if (method == "target.list") {
            ++lists;
            if (!answers) return;
            result = {{"targets", open}};
        } else if (method == "target.open") {
            opened << p;
            result = {{"target", p.value("id")}};
        } else if (method == "process.load") {
            loaded << p;
        } else if (method == "target.connect") {
            connecting = true;
            result = {{"state", static_cast<int>(state::tcp_connecting)}};
        } else if (method == "target.status") {
            result = {{"state", static_cast<int>(connecting ? state::tcp_connecting : state::disconnected)}, {"connected", false}};
        }
        c->write(QJsonDocument(QJsonObject{{"id", q.value("id")}, {"ok", true}, {"result", result}}).toJson(QJsonDocument::Compact) + "\n");
        if (method == "target.connect" && ready) {
            event(c, "conn_state", {{"state", static_cast<int>(state::ready)}});
            event(c, "session_ready", {});
        }
        if (method == "target.disconnect") event(c, "conn_state", {{"state", static_cast<int>(state::disconnected)}});
        if (method == "process.terminate") processes = {};
        if (method == "process.list" || method == "process.terminate") event(c, "processes", {{"processes", processes}});
    }

    void event(QTcpSocket* c, const char* name, const QJsonObject& params) {
        c->write(QJsonDocument(QJsonObject{{"event", name}, {"target", "a"}, {"params", params}}).toJson(QJsonDocument::Compact) + "\n");
    }

    void now_running(const QJsonArray& now) {
        processes = now;
        for (auto* c : clients_connected) event(c, "processes", {{"processes", processes}});
    }

    session_backend backend() const {
        session_backend b;
        b.k    = session_backend::kind::remote_tcp;
        b.host = QStringLiteral("127.0.0.1");
        b.port = tcp.serverPort();
        return b;
    }
};

QJsonObject open_console(const char* handle, const char* name, const char* host, const char* serve_dir) {
    return {{"target", handle}, {"name", name}, {"host", host}, {"port", 9}, {"type", "PS3_DBG_DEX"}, {"serve_dir", serve_dir}};
}

} // namespace

TEST_CASE("threads of another process are not taken over", "[debugger_window]") {
    ensure_app();
    session_backend in_process;
    target_record r;
    r.host = QStringLiteral("127.0.0.1");   // nothing is connected, the events do not get to run
    r.port = 9;
    r.type = opentm::tm_core::target_type::cfw_dex;
    debugger_window w(in_process, r);
    auto* session = w.findChild<session_api*>();
    auto* panel   = w.findChild<debugger_panel*>();
    REQUIRE(session);
    REQUIRE(panel);

    QList<quint64> halted;
    QObject::connect(panel, &debugger_panel::halt_requested, [&](const QList<quint64>& ids) { halted = ids; });

    session_api::process_summary p;
    p.pid = 0x1000500;
    emit session->process_list_ready({p});

    // the kernel explorer of the target manager looks at another one
    emit session->threads_ready(0x1000300, {thread(0x99, 1), thread(0x9a, 1)});
    CHECK(halted.isEmpty());

    emit session->threads_ready(0x1000500, {thread(0x80, 1)});
    CHECK(halted == QList<quint64>{0x80});

    emit session->threads_ready(0x1000300, {thread(0x99, 6)});
    QStringList shown;
    for (auto* tree : w.findChildren<QTreeWidget*>()) {
        for (int i = 0; i < tree->topLevelItemCount(); ++i) shown << tree->topLevelItem(i)->text(0);
    }
    INFO(shown.join(QLatin1Char(' ')).toStdString());
    CHECK(shown.filter(QStringLiteral("80")).size() >= 1);
    CHECK(shown.filter(QStringLiteral("99")).isEmpty());
}

TEST_CASE("the debugger shows the output of the program, and remembers the tab", "[debugger_window]") {
    ensure_app();
    QSettings().remove(QStringLiteral("debugger/tty_channel"));
    session_backend in_process;
    target_record r;
    r.host = QStringLiteral("127.0.0.1");
    r.port = 9;
    r.type = opentm::tm_core::target_type::cfw_dex;
    {
        debugger_window w(in_process, r);
        auto* session = w.findChild<session_api*>();
        auto* tty     = w.findChild<console_panel*>();
        REQUIRE(session);
        REQUIRE(tty);
        CHECK(tty->current_channel_name() == "Program");
        emit session->tty_stream_text(0x03, QStringLiteral("out\n"));
        emit session->tty_stream_text(0x01, QStringLiteral("kernel\n"));
        emit session->tty_stream_text(0x04, QStringLiteral("err\n"));
        CHECK(tty->current_text() == "out\nerr\n");
        CHECK(tty->show_channel(QStringLiteral("SPU")));
        CHECK(tty->current_text() == "err\n");
        emit session->clear_console();
        CHECK(tty->current_text().isEmpty());
    }
    {
        debugger_window w(in_process, r);
        CHECK(w.findChild<console_panel*>()->current_channel_name() == "SPU");
    }
    QSettings().remove(QStringLiteral("debugger/tty_channel"));
}

TEST_CASE("Attach is only there when there is something to attach to", "[debugger_window]") {
    ensure_app();
    const stored none({});
    session_backend in_process;

    debugger_window empty(in_process, {});
    CHECK_FALSE(button(empty, "Attach")->isEnabled());
    CHECK(target_menu(empty)->menuAction()->isEnabled());
    CHECK(empty.windowTitle() == "OpenTM Debugger");

    debugger_window w(in_process, console("", "", "127.0.0.1"));   // attaches at once
    auto* session = w.findChild<session_api*>();
    REQUIRE(session);
    const auto can_attach = [&] {
        CHECK(button(w, "Attach")->isEnabled() == target_menu(w)->menuAction()->isEnabled());
        return button(w, "Attach")->isEnabled();
    };
    CHECK_FALSE(can_attach());
    CHECK(button(w, "Detach")->isEnabled());

    SECTION("it could not be reached") {
        emit session->connection_state_changed(state::error_state);
        CHECK(can_attach());
    }
    SECTION("connected, then lost") {
        emit session->connection_state_changed(state::ready);
        CHECK_FALSE(can_attach());
        emit session->session_ready(0, 0);
        CHECK_FALSE(can_attach());
        emit session->connection_state_changed(state::disconnected);
        CHECK(can_attach());
        emit session->connection_state_changed(state::tcp_connecting);   // the session tries again
        CHECK(can_attach());
        emit session->connection_state_changed(state::ready);
        CHECK_FALSE(can_attach());
    }
    SECTION("the console restarts") {
        emit session->connection_state_changed(state::ready);
        emit session->session_ready(0, 0);
        button(w, "Reset")->click();
        CHECK_FALSE(can_attach());
        emit session->connection_state_changed(state::disconnected);
        CHECK_FALSE(can_attach());
        emit session->connection_state_changed(state::tcp_connecting);
        CHECK_FALSE(can_attach());
        emit session->connection_state_changed(state::ready);
        emit session->session_ready(0, 0);
        CHECK_FALSE(can_attach());
        emit session->connection_state_changed(state::disconnected);   // this time by itself
        CHECK(can_attach());
    }
    SECTION("detached") {
        button(w, "Detach")->click();
        CHECK(wait_for(can_attach));
        CHECK_FALSE(button(w, "Detach")->isEnabled());
        CHECK(w.windowTitle() == "OpenTM Debugger - 127.0.0.1:9");
    }
}

TEST_CASE("Select Target has the targets of the target manager", "[debugger_window]") {
    ensure_app();
    session_backend in_process;
    {
        const stored none({});
        debugger_window w(in_process, {});
        CHECK(entries(w) == QStringList{"No targets in the target manager", "&Other Address..."});
    }
    auto dump = console("d", "dump", "10.0.0.9");
    dump.type = target_type::core_dump;
    const stored targets({console("a", "PS3Dev", "10.0.0.5", 1000), console("b", "Black & White", "10.0.0.6", 8530, target_type::decr_tcp), dump, console("c", "", "10.0.0.7", 1000)});
    {
        debugger_window w(in_process, {});
        CHECK(entries(w) == QStringList{"PS3Dev  (10.0.0.5:1000, DEX)", "Black && White  (10.0.0.6:8530, DECR)", "10.0.0.7:1000  (DEX)", "&Other Address..."});
        CHECK_FALSE(button(w, "Attach")->isEnabled());

        REQUIRE(choose(w, "Black && White  (10.0.0.6:8530, DECR)"));
        CHECK(w.windowTitle() == "OpenTM Debugger - Black & White");
        CHECK(w.findChild<session_api*>() == nullptr);   // only selected
        CHECK(button(w, "Attach")->isEnabled());
        REQUIRE(choose(w, "10.0.0.7:1000  (DEX)"));
        CHECK(w.windowTitle() == "OpenTM Debugger - 10.0.0.7:1000");
        REQUIRE(choose(w, "PS3Dev  (10.0.0.5:1000, DEX)"));
        CHECK(entries(w).front() == "*PS3Dev  (10.0.0.5:1000, DEX)");
    }
    {   // remembered, but not attached
        debugger_window w(in_process, {});
        CHECK(w.windowTitle() == "OpenTM Debugger - PS3Dev");
        CHECK(entries(w).front() == "*PS3Dev  (10.0.0.5:1000, DEX)");
        CHECK(w.findChild<session_api*>() == nullptr);
    }
    {   // edited in the target manager meanwhile
        auto s = app_settings();
        write_targets(s, {console("a", "Renamed", "127.0.0.1", 1000)});
        debugger_window w(in_process, {});
        CHECK(entries(w) == QStringList{"*Renamed  (127.0.0.1:1000, DEX)", "&Other Address..."});
    }
    {   // and removed: still the last one, but not in the list of the target manager
        auto s = app_settings();
        write_targets(s, {});
        debugger_window w(in_process, {});
        CHECK(entries(w) == QStringList{"No targets in the target manager", "*PS3Dev  (10.0.0.5:1000, DEX)", "&Other Address..."});
    }
    {   // the command line wins, and finds the stored name
        auto s = app_settings();
        write_targets(s, {console("a", "PS3Dev", "10.0.0.5", 1000), console("l", "Local", "127.0.0.1", 9)});
        debugger_window w(in_process, console("127.0.0.1:9", "127.0.0.1:9", "127.0.0.1", 9));
        CHECK(w.windowTitle() == "OpenTM Debugger - Local");
        CHECK(w.findChild<session_api*>() != nullptr);
    }
}

TEST_CASE("another target can be selected after the connection was lost", "[debugger_window]") {
    ensure_app();
    const stored targets({console("a", "One", "127.0.0.1"), console("b", "Two", "127.0.0.2")});
    session_backend in_process;
    debugger_window w(in_process, console("a", "", "127.0.0.1"));
    QPointer<session_api> session = w.findChild<session_api*>();
    REQUIRE(session);
    REQUIRE(choose(w, "Two  (127.0.0.2:9, DEX)"));
    CHECK(w.windowTitle() == "OpenTM Debugger - One");   // connecting
    emit session->connection_state_changed(state::error_state);
    REQUIRE(choose(w, "Two  (127.0.0.2:9, DEX)"));
    CHECK(w.windowTitle() == "OpenTM Debugger - Two");
    CHECK(button(w, "Attach")->isEnabled());
    CHECK_FALSE(button(w, "Detach")->isEnabled());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(session.isNull());
    button(w, "Attach")->click();
    REQUIRE(w.findChild<session_api*>());
    CHECK(w.findChild<session_api*>()->target().id == "b");
}

TEST_CASE("an address that is not stored can be typed", "[debugger_window]") {
    ensure_app();
    target_address_dialog d;
    auto* address = d.findChild<QLineEdit*>();
    auto* type    = d.findChild<QComboBox*>();
    auto* ok      = d.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
    CHECK_FALSE(ok->isEnabled());
    CHECK_FALSE(d.target());
    address->setText(QStringLiteral("10.0.0.5:1000"));
    REQUIRE(d.target());
    CHECK(ok->isEnabled());
    CHECK(d.target()->type == target_type::cfw_dex);   // follows the port
    CHECK(d.target()->id == "10.0.0.5:1000");
    address->setText(QStringLiteral("10.0.0.5:"));
    CHECK_FALSE(ok->isEnabled());
    address->setText(QStringLiteral("10.0.0.5"));
    CHECK(d.target()->port == 1000);
    type->setCurrentIndex(type->findData(static_cast<int>(target_type::decr_tcp)));
    CHECK(d.target()->port == 8530);
}

TEST_CASE("consoles on the session server can be selected as well", "[debugger_window]") {
    ensure_app();
    auto mine = console("a", "PS3Dev", "127.0.0.5");
    mine.file_server_dir = QStringLiteral("/stored");
    const stored targets({mine});
    fake_server server;

    SECTION("nothing is open") {
        debugger_window w(server.backend(), {});
        CHECK_FALSE(target_menu(w)->menuAction()->isEnabled());   // still asking
        REQUIRE(wait_for([&] { return target_menu(w)->menuAction()->isEnabled(); }));
        REQUIRE(choose(w, "PS3Dev  (127.0.0.5:9, DEX)"));
        CHECK(server.opened.isEmpty());
        button(w, "Attach")->click();
        CHECK_FALSE(button(w, "Attach")->isEnabled());
        REQUIRE(wait_for([&] { return !server.opened.isEmpty(); }));
        CHECK(server.opened.front().value("id").toString() == "a");
        CHECK(server.opened.front().value("serve_dir").toString() == "/stored");
        CHECK_FALSE(wait_for([&] { return button(w, "Attach")->isEnabled(); }, 300));   // not even for a moment
        CHECK(server.connecting);
    }
    SECTION("the only one is attached to, and keeps its folder") {
        server.open = {open_console("a", "PS3Dev", "127.0.0.5", "/chosen/in/the/target/manager")};
        debugger_window w(server.backend(), {});
        REQUIRE(wait_for([&] { return !server.opened.isEmpty(); }));
        CHECK(w.windowTitle() == "OpenTM Debugger - PS3Dev");
        CHECK(server.opened.front().value("serve_dir").toString() == "/chosen/in/the/target/manager");
    }
    SECTION("opened after the debugger was started") {
        debugger_window w(server.backend(), {});
        REQUIRE(wait_for([&] { return target_menu(w)->menuAction()->isEnabled(); }));
        server.open = {open_console("other handle", "x", "127.0.0.5", "/late")};
        REQUIRE(choose(w, "PS3Dev  (127.0.0.5:9, DEX)"));
        button(w, "Attach")->click();
        REQUIRE(wait_for([&] { return !server.opened.isEmpty(); }));
        CHECK(server.opened.front().value("serve_dir").toString() == "/late");
    }
    SECTION("several") {
        server.open = {open_console("a", "PS3Dev", "127.0.0.5", "/x"), open_console("127.0.0.6:9", "127.0.0.6:9", "127.0.0.6", "/y")};
        debugger_window w(server.backend(), {});
        REQUIRE(wait_for([&] { return target_menu(w)->menuAction()->isEnabled(); }));
        CHECK(entries(w) == QStringList{"PS3Dev  (127.0.0.5:9, DEX)", "Open on the session server", "127.0.0.6:9  (DEX)", "&Other Address..."});
        CHECK(server.opened.isEmpty());
        REQUIRE(choose(w, "127.0.0.6:9  (DEX)"));
        CHECK(w.windowTitle() == "OpenTM Debugger - 127.0.0.6:9");
    }
    SECTION("a server that does not answer") {
        server.answers = false;
        debugger_window w(server.backend(), {});
        CHECK(wait_for([&] { return target_menu(w)->menuAction()->isEnabled(); }, 6000));
        CHECK(server.lists == 1);
    }
}

TEST_CASE("the TTY pane has the font chosen in the target manager", "[debugger_window]") {
    ensure_app();
    app_settings().setValue(QStringLiteral("ui/console_font_size"), 17);
    debugger_window w(session_backend{}, {});
    CHECK(w.findChild<console_panel*>()->findChild<QPlainTextEdit*>()->font().pointSize() == 17);
    app_settings().remove(QStringLiteral("ui/console_font_size"));
}

TEST_CASE("closing the debugger asks about a connected console", "[debugger_window]") {
    ensure_app();
    const stored targets({console("a", "PS3Dev", "127.0.0.5")});
    app_settings().remove(QStringLiteral("ui/on_close"));
    fake_server server;
    server.ready = true;
    auto backend = server.backend();
    backend.start_server = [](QString*) -> quint16 { return 0; };   // the usual case: it uses the one of the tray

    int     asked = 0;
    QString press = QStringLiteral("Cancel");
    bool    remember = false;
    QString text;
    QTimer  answers;
    QObject::connect(&answers, &QTimer::timeout, [&] {
        auto* box = qobject_cast<close_question*>(QApplication::activeModalWidget());
        if (!box) return;
        ++asked;
        text = box->text();
        box->checkBox()->setChecked(remember);
        for (auto* b : box->buttons()) {
            if (b->text().remove(QLatin1Char('&')) == press) { b->click(); return; }
        }
        box->reject();
    });
    answers.start(10);

    const auto attach = [&](debugger_window& w) {
        w.show();
        REQUIRE(wait_for([&] { return target_menu(w)->menuAction()->isEnabled(); }));
        REQUIRE(choose(w, "PS3Dev  (127.0.0.5:9, DEX)"));
        button(w, "Attach")->click();
        REQUIRE(wait_for([&] { return button(w, "Load...")->isEnabled(); }));
        auto now = open_console("a", "PS3Dev", "127.0.0.5", "/x");
        now["state"] = static_cast<int>(state::ready);
        server.open = {now};
        wait_for([] { return false; }, 100);
    };

    SECTION("cancelled, then kept") {
        debugger_window w(backend, {});
        attach(w);
        CHECK_FALSE(w.close());
        CHECK(asked == 1);
        CHECK(text.contains("PS3Dev is still connected"));
        CHECK(w.isVisible());
        CHECK(button(w, "Load...")->isEnabled());
        press = QStringLiteral("Keep Connected");
        CHECK(w.close());
        CHECK(asked == 2);
        CHECK_FALSE(w.ends_background());
        CHECK_FALSE(server.methods.contains("target.disconnect"));
        CHECK(on_close() == close_preference::ask);
    }
    SECTION("disconnected, after the breakpoints are gone") {
        debugger_window w(backend, {});
        attach(w);
        emit w.findChild<session_api*>()->debug_breakpoint_added(0x10000, 0);
        press = QStringLiteral("Disconnect and Exit");
        w.close();
        CHECK(wait_for([&] { return !w.isVisible(); }));
        CHECK(asked == 1);
        CHECK(w.ends_background());
        const auto cleared = server.methods.indexOf("debug.clear_breakpoint");
        CHECK(cleared >= 0);
        CHECK(cleared < server.methods.indexOf("target.disconnect"));
    }
    SECTION("the answer is stored for both programs") {
        debugger_window w(backend, {});
        attach(w);
        press    = QStringLiteral("Keep Connected");
        remember = true;
        CHECK(w.close());
        CHECK(on_close() == close_preference::keep);
        w.show();
        CHECK(w.close());
        CHECK(asked == 1);
        set_on_close(close_preference::disconnect);
        w.show();
        w.close();
        CHECK(wait_for([&] { return !w.isVisible(); }));
        CHECK(asked == 1);
        CHECK(w.ends_background());
        CHECK(server.methods.contains("target.disconnect"));
    }
    SECTION("the target manager uses it too") {
        debugger_window w(backend, {});
        attach(w);
        server.clients = 4;
        CHECK(w.close());
        CHECK(asked == 0);
        CHECK_FALSE(w.ends_background());
        CHECK_FALSE(server.methods.contains("target.disconnect"));
    }
    SECTION("a server that was named is left alone") {
        backend.start_server = {};
        debugger_window w(backend, {});
        attach(w);
        CHECK(w.close());
        CHECK(asked == 0);
        CHECK_FALSE(w.ends_background());
    }
    SECTION("not attached") {
        server.clients = 2;
        debugger_window w(backend, {});
        w.show();
        REQUIRE(wait_for([&] { return target_menu(w)->menuAction()->isEnabled(); }));
        const bool kept_one = GENERATE(false, true);   // by the target manager, before
        if (kept_one) {
            auto now = open_console("a", "PS3Dev", "127.0.0.5", "/x");
            now["state"] = static_cast<int>(state::ready);
            server.open = {now};
        }
        CHECK(w.close());
        CHECK(asked == 0);
        CHECK(w.ends_background() == !kept_one);
    }
    app_settings().remove(QStringLiteral("ui/on_close"));
}

TEST_CASE("the debugger says why nothing can be loaded", "[debugger_window]") {
    ensure_app();
    const stored targets({console("a", "PS3Dev", "127.0.0.5")});
    fake_server server;   // connects, but the console never answers, as when another tool has it
    debugger_window w(server.backend(), {});
    CHECK(button(w, "Load...")->toolTip().contains("Attach to a console first"));
    REQUIRE(wait_for([&] { return target_menu(w)->menuAction()->isEnabled(); }));
    REQUIRE(choose(w, "PS3Dev  (127.0.0.5:9, DEX)"));
    button(w, "Attach")->click();
    REQUIRE(wait_for([&] { return server.connecting; }));
    CHECK(button(w, "Load...")->toolTip().contains("not ready"));
    const auto says = [&] {
        for (auto* l : w.findChildren<QLabel*>()) {
            if (l->text().contains("does not answer")) return true;
        }
        return false;
    };
    CHECK_FALSE(says());
    CHECK(wait_for(says, 10000));
}

TEST_CASE("the debugger opens with the size it was closed with", "[debugger_window]") {
    ensure_app();
    QSettings().remove(QStringLiteral("debugger/geometry"));
    QSettings().remove(QStringLiteral("debugger/panes"));
    const session_backend in_process;
    const auto settle = [] { wait_for([] { return false; }, 100); };
    const auto size_of = [](const QWidget& w) { return QStringLiteral("%1x%2").arg(w.width()).arg(w.height()).toStdString(); };
    std::string size;
    {
        debugger_window w(in_process, {});
        CHECK(size_of(w) == "1200x900");
        w.show();
        w.resize(700, 560);
        settle();
        size = size_of(w);   // not always 700x560: how small it gets depends on the font
        REQUIRE(size != "1200x900");
        CHECK(w.close());
    }
    {
        debugger_window w(in_process, {});
        w.show();
        settle();
        CHECK(size_of(w) == size);
        CHECK_FALSE(w.isMaximized());
        w.showMaximized();
        settle();
        CHECK(w.close());
    }
    {
        debugger_window w(in_process, {});
        w.show();
        settle();
        CHECK(w.isMaximized());
        w.showNormal();   // the size from before is still known
        settle();
        CHECK(size_of(w) == size);
    }
    QSettings().remove(QStringLiteral("debugger/geometry"));
    QSettings().remove(QStringLiteral("debugger/panes"));
}

namespace {

bool says(const debugger_window& w, const char* text) {
    for (auto* l : w.findChildren<QLabel*>()) {
        if (l->text().contains(QLatin1String(text))) return true;
    }
    return false;
}

// presses a button in the next question
struct answer {
    QTimer  timer;
    int     asked = 0;
    QString text;
    explicit answer(QMessageBox::StandardButton b) {
        QObject::connect(&timer, &QTimer::timeout, [this, b] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box) return;
            ++asked;
            text = box->text();
            box->button(b)->click();
        });
        timer.start(10);
    }
};

} // namespace

TEST_CASE("every pane of the debugger can be hidden, the disassembly as well", "[debugger_window]") {
    ensure_app();
    const auto forget = [] {
        QSettings().remove(QStringLiteral("debugger/geometry"));
        QSettings().remove(QStringLiteral("debugger/panes"));
    };
    forget();
    const session_backend in_process;
    const auto settle = [] { wait_for([] { return false; }, 100); };
    const auto pane = [](const debugger_window& w, const char* id) {
        auto* dock = w.findChild<QDockWidget*>(QLatin1String(id));
        REQUIRE(dock);
        return dock;
    };
    const auto view_entry = [](const debugger_window& w, const char* text) -> QAction* {
        for (auto* m : w.findChildren<QMenu*>()) {
            if (m->title() != "&View") continue;
            emit m->aboutToShow();
            for (auto* a : m->actions()) {
                if (a->text() == QLatin1String(text)) return a;
            }
        }
        return nullptr;
    };
    {
        debugger_window w(in_process, {});
        w.show();
        settle();
        const auto* source = pane(w, "pane_source");
        const auto* code   = pane(w, "pane_disassembly");
        const auto* right  = pane(w, "pane_variables");
        CHECK(right->isVisible());
        CHECK_FALSE(code->isVisible());   // these two are only there when they are asked for
        CHECK_FALSE(pane(w, "pane_registers")->isVisible());
        CHECK(source->width() > right->width());
        w.resize(1800, 1000);
        settle();
        CHECK(source->width() > 1000);   // it grows with the window
        CHECK(source->width() > right->width());
        pane(w, "pane_breakpoints")->hide();
        const int before = source->height();
        auto* entry = view_entry(w, "Disassembly");
        REQUIRE(entry);
        CHECK_FALSE(entry->isChecked());
        entry->trigger();
        settle();
        CHECK(code->isVisible());
        CHECK(code->height() > 100);
        CHECK(code->geometry().top() > source->geometry().bottom());
        CHECK(source->height() < before);
        view_entry(w, "Registers")->trigger();
        settle();
        CHECK_FALSE(pane(w, "pane_registers")->visibleRegion().isEmpty());   // in front of the variables
        view_entry(w, "Memory")->trigger();
        CHECK(w.close());
    }
    {
        debugger_window w(in_process, {});
        w.show();
        settle();
        CHECK(pane(w, "pane_disassembly")->isVisible());
        CHECK_FALSE(pane(w, "pane_memory")->isVisible());
        CHECK(pane(w, "pane_source")->isVisible());
        auto* reset = view_entry(w, "Reset Layout");
        REQUIRE(reset);
        reset->trigger();
        settle();
        CHECK_FALSE(pane(w, "pane_disassembly")->isVisible());
        CHECK(pane(w, "pane_memory")->isVisible());
        CHECK(pane(w, "pane_breakpoints")->isVisible());
        for (auto* d : w.findChildren<QDockWidget*>()) d->hide();
        settle();
        reset->trigger();
        settle();
        for (const auto* d : w.findChildren<QDockWidget*>()) CHECK(d->isVisibleTo(&w) == (d->objectName() != "pane_disassembly" && d->objectName() != "pane_registers"));
        CHECK(pane(w, "pane_source")->width() > pane(w, "pane_variables")->width());

        // floating ones are docked again, whichever they are
        const auto panes = w.findChildren<QDockWidget*>();
        QMap<QString, bool> shown;
        for (const auto* d : panes) shown[d->objectName()] = d->isVisibleTo(&w);
        const auto check_after_reset = [&] {
            reset->trigger();
            settle();
            for (auto* d : panes) {
                INFO(d->objectName().toStdString());
                CHECK_FALSE(d->isFloating());
                const bool is_upper = QStringList{"pane_source", "pane_disassembly", "pane_variables", "pane_registers", "pane_memory"}.contains(d->objectName());
                CHECK(w.dockWidgetArea(d) == (is_upper ? Qt::LeftDockWidgetArea : Qt::BottomDockWidgetArea));
                CHECK(d->isVisibleTo(&w) == shown.value(d->objectName()));
            }
            CHECK(w.tabifiedDockWidgets(pane(w, "pane_callstack")).size() == 5);
        };
        for (const char* id : {"pane_source", "pane_disassembly", "pane_callstack", "pane_tty"}) {
            pane(w, id)->show();
            pane(w, id)->setFloating(true);
            settle();
            REQUIRE(pane(w, id)->isFloating());
            check_after_reset();
        }
        for (auto* d : panes) d->setFloating(true);
        settle();
        check_after_reset();
    }
    forget();
}

TEST_CASE("where there is no source, the debugger offers the disassembly", "[debugger_window]") {
    ensure_app();
    QSettings().remove(QStringLiteral("debugger/panes"));
    debugger_window w({}, {});
    w.show();
    auto* panel  = w.findChild<debugger_panel*>();
    auto* source = w.findChild<source_panel*>();
    auto* code   = w.findChild<QDockWidget*>(QStringLiteral("pane_disassembly"));
    REQUIRE((panel && source && code));
    QPushButton* show = nullptr;
    for (auto* b : source->findChildren<QPushButton*>()) {
        if (b->text() == "Show Disassembly") show = b;
    }
    REQUIRE(show);
    CHECK_FALSE(show->isVisible());

    QList<quint64> set;
    QObject::connect(panel, &debugger_panel::breakpoint_add_requested, [&set](quint64 address) { set << address; });
    code->hide();
    REQUIRE(panel->load_symbols(QStringLiteral(OPENTM_SOURCE_DIR "/tests/data/variables-O0.elf")));
    panel->on_threads_ready(0x1000500, {thread(0x1, 6)});

    // in simple(), at a line of variables.cpp
    panel->on_thread_stopped(0x1, 0x106b0, 0);
    CHECK_FALSE(show->isVisible());
    CHECK(source->view()->current_line() == 81);
    auto* toggle = button(w, "Toggle Breakpoint");
    REQUIRE(toggle);
    REQUIRE(toggle->isEnabled());
    toggle->click();   // means the line, as there is no selected instruction to be seen
    REQUIRE(set.size() == 1);
    CHECK(set.takeFirst() == 0x106ac);

    // outside of the program
    panel->on_thread_stopped(0x1, 0x500500, 0);
    CHECK(show->isVisible());
    CHECK(says(w, "There is no source for 0x"));
    CHECK_FALSE(code->isVisible());   // not by itself
    CHECK(source->view()->current_line() == 0);
    show->click();
    CHECK(code->isVisible());
    panel->on_memory_ready(0x500400, QByteArray(0x200, '\0'));
    CHECK(wait_for([&] { return code->widget()->isVisible() && !code->widget()->visibleRegion().isEmpty(); }));
    REQUIRE(toggle->isEnabled());
    toggle->click();   // now it means the instruction
    REQUIRE(set.size() == 1);
    CHECK(set.takeFirst() == 0x500500);

    panel->on_thread_stopped(0x1, 0x106b0, 0);
    CHECK_FALSE(show->isVisible());

    // the message is only for as long as the program is there
    panel->on_thread_stopped(0x1, 0x500500, 0);
    CHECK(show->isVisible());
    panel->on_running_changed(true);
    CHECK_FALSE(show->isVisible());
    panel->on_thread_stopped(0x1, 0x500500, 0);
    CHECK(show->isVisible());
    panel->on_process_changed(0);
    CHECK_FALSE(show->isVisible());

    // no breakpoint at something that cannot be seen
    panel->on_threads_ready(0x1000500, {thread(0x1, 6)});
    panel->on_thread_stopped(0x1, 0x106b0, 0);
    auto* text = w.findChild<QDockWidget*>(QStringLiteral("pane_source"));
    REQUIRE(text);
    code->hide();
    CHECK(wait_for([&] { return toggle->isEnabled(); }));
    text->hide();
    CHECK(wait_for([&] { return !toggle->isEnabled(); }));
    text->show();
    CHECK(wait_for([&] { return toggle->isEnabled(); }));
    w.tabifyDockWidget(text, w.findChild<QDockWidget*>(QStringLiteral("pane_memory")));   // behind another tab
    w.findChild<QDockWidget*>(QStringLiteral("pane_memory"))->raise();
    CHECK(wait_for([&] { return !toggle->isEnabled(); }));
    text->raise();
    CHECK(wait_for([&] { return toggle->isEnabled(); }));
}

namespace {

void write(const QString& path, const QByteArray& data) {
    REQUIRE(QDir().mkpath(QFileInfo(path).path()));
    QFile f(path);
    REQUIRE(f.open(QIODevice::WriteOnly));
    REQUIRE(f.write(data) == data.size());
}

} // namespace

TEST_CASE("sources are found where the program was compiled", "[debugger_window]") {
    ensure_app();
    const QTemporaryDir dir;
    const auto sources = QDir(dir.path()).filePath(QStringLiteral("sources"));
    const auto program = QDir(dir.path()).filePath(QStringLiteral("elsewhere/same-name.elf"));
    for (const char* name : {"/one/part.cpp", "/two/part.cpp"}) {
        QFile f(QStringLiteral(OPENTM_SOURCE_DIR "/tests/data/same-name") + name);
        REQUIRE(f.open(QIODevice::ReadOnly));
        write(sources + name, f.readAll());
    }
    // compiled in this folder: the name in the program keeps its length
    QFile elf(QStringLiteral(OPENTM_SOURCE_DIR "/tests/data/same-name.elf"));
    REQUIRE(elf.open(QIODevice::ReadOnly));
    const auto there = QByteArray("/compiled/in/") + QByteArray(200, 'x');
    REQUIRE(sources.toUtf8().size() <= there.size());
    const auto data = elf.readAll().replace(there, sources.toUtf8().leftJustified(there.size(), '/'));
    REQUIRE(data.size() == elf.size());
    write(program, data);

    debugger_window w({}, {});
    w.show();
    auto* panel  = w.findChild<debugger_panel*>();
    auto* source = w.findChild<source_panel*>();
    REQUIRE((panel && source));
    REQUIRE(panel->load_symbols(program));
    panel->on_threads_ready(0x1000500, {thread(0x1, 6)});
    panel->on_thread_stopped(0x1, 0x10214, 0);
    CHECK(source->file() == sources + "/one/part.cpp");
    CHECK(source->view()->current_line() == 5);
    CHECK(source->view()->toPlainText().contains("return other();"));
    panel->on_thread_stopped(0x1, 0x10254, 0);
    CHECK(source->file() == sources + "/two/part.cpp");
    CHECK(source->view()->current_line() == 7);
    CHECK(source->view()->toPlainText().contains("return 2;"));
}

TEST_CASE("sources that were moved are looked for near the program", "[debugger_window]") {
    ensure_app();
    const QTemporaryDir dir;
    const auto program = QDir(dir.path()).filePath(QStringLiteral("game.elf"));
    write(dir.path() + "/main.cpp", "beside");
    write(dir.path() + "/source/part/draw.cpp", "below");
    write(dir.path() + "/there/main.cpp", "where it was compiled");

    source_panel panel;
    const QString gone = QStringLiteral("/not/here/main.cpp"), deeper = QStringLiteral("/not/here/part/draw.cpp"), other = QStringLiteral("/nor/here/main.cpp");
    panel.set_program(program, {gone, deeper}, {{gone, "main.cpp"}, {deeper, "part/draw.cpp"}});
    REQUIRE(panel.show_line(gone, 1));
    CHECK(panel.view()->toPlainText() == "beside");
    REQUIRE(panel.show_line(deeper, 1));
    CHECK(panel.view()->toPlainText() == "below");

    // the folder it was compiled in goes first
    const auto there = dir.path() + "/there/main.cpp";
    panel.set_program(program, {there}, {{there, "main.cpp"}});
    REQUIRE(panel.show_line(there, 1));
    CHECK(panel.view()->toPlainText() == "where it was compiled");

    // it could be either of the two
    panel.set_program(program, {gone, other}, {{gone, "main.cpp"}, {other, "main.cpp"}});
    CHECK_FALSE(panel.has(gone));
    CHECK_FALSE(panel.has(other));

    // given with its complete name, so there is nothing to go by
    panel.set_program(program, {gone});
    CHECK_FALSE(panel.has(gone));

    // a program that does not say where it was compiled
    panel.set_program(program, {"main.cpp"});
    CHECK(panel.has("main.cpp"));
}

namespace {

// the console, as far as the variables need it: one recorded place in the program
// runs out once, without the wait
void run_out(QTimer* timer) {
    bool done = false;
    const auto seen = QObject::connect(timer, &QTimer::timeout, [&done] { done = true; });
    const auto interval = timer->interval();
    timer->start(50);
    REQUIRE(wait_for([&] { return done; }));
    QObject::disconnect(seen);
    timer->setInterval(interval);
}

struct stopped_program {
    debugger_window      w{{}, {}};
    debugger_panel*      panel = w.findChild<debugger_panel*>();
    variables_panel*     variables = w.findChild<variables_panel*>();
    std::optional<recorded_stop> at;
    QList<std::pair<quint64, quint32>> asked;
    QList<std::pair<quint64, quint32>> waiting;

    std::string data = OPENTM_SOURCE_DIR "/tests/data/";

    explicit stopped_program(const std::string& program = "variables-O0") {
        data += program.starts_with("variables") ? "variables-" : program + "-";
        w.show();
        REQUIRE((panel && variables));
        QObject::connect(variables, &variables_panel::memory_requested, [this](quint64 address, quint32 length) { asked << std::pair(address, length); });
        QObject::connect(panel, &debugger_panel::memory_requested, [this](quint64 address, quint32 length) { waiting << std::pair(address, length); });
        REQUIRE(panel->load_symbols(QString::fromStdString(OPENTM_SOURCE_DIR "/tests/data/" + program + ".elf")));
        QCoreApplication::processEvents();
    }

    void stop(const char* place, quint64 thread = 0x1) {
        at.emplace(data + place + ".stop");
        panel->on_thread_stopped(thread, at->frame.pc, 0);
        send_registers(thread);
    }
    // at the same place, after the program has run
    void stop_again() {
        panel->on_running_changed(true);
        panel->on_thread_stopped(0x1, at->frame.pc, 0);
        send_registers();
    }
    void send_registers(quint64 thread = 0x1) {
        opentm::tm_core::dbgp::ppu_registers r;
        r.thread_id = thread;
        r.gpr_mask = r.fpr_mask = 0xffffffffu;
        r.spr_mask = 0xffff;
        r.pc = at->frame.pc;
        for (const auto& [number, value] : at->registers) (number == 65 ? r.lr : number < 32 ? r.gpr[number] : r.fpr[number - 32]) = value;
        for (const auto& [number, value] : at->vectors) {
            r.vmx[number] = value;
            r.vmx_mask |= 1u << number;
        }
        panel->on_registers_ready(thread, r);
    }
    // like the console: what comes after a gap is not there
    void answer(std::pair<quint64, quint32> q) {
        QByteArray out;
        for (quint32 i = 0; i < q.second; ++i) {
            // the recording has only a part of each page
            const auto b = at->read(q.first + i, 1);
            if (i % 0x100 == 0 && !has_page(q.first + i)) break;
            out.append(static_cast<char>(b.value_or(0)));
        }
        if (out.isEmpty()) panel->on_memory_read_failed(q.first, 0x80010005);
        else               panel->on_memory_ready(q.first, out);
    }
    bool has_page(quint64 page) const {
        const auto it = at->memory.lower_bound(page);
        return it != at->memory.end() && it->first < page + 0x100;
    }
    void answer_all() {
        for (int i = 0; i < 100 && !waiting.isEmpty(); ++i) answer(waiting.takeFirst());
        REQUIRE(waiting.isEmpty());
    }
    void set(quint64 address, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) at->memory[address + i] = static_cast<std::uint8_t>(value >> (8 * (3 - i)));
    }

    QTreeWidgetItem* row(const QString& name, QTreeWidgetItem* in = nullptr) const {
        auto* parent = in ? in : variables->view()->invisibleRootItem();
        for (int i = parent->childCount() - 1; i >= 0; --i) {
            if (parent->child(i)->text(0) == name) return parent->child(i);
        }
        return nullptr;
    }
    QString value(const QString& name, QTreeWidgetItem* in = nullptr) const {
        const auto* item = row(name, in);
        return item ? item->text(1) : QStringLiteral("(no row)");
    }
    static bool is_marked(const QTreeWidgetItem* item) { return item->data(1, Qt::BackgroundRole).isValid(); }
};

} // namespace

TEST_CASE("the variables of the function are shown where the program stops", "[debugger_window][variables]") {
    ensure_app();
    QSettings().remove(QStringLiteral("debugger/panes"));
    stopped_program p;
    CHECK(p.variables->note().contains("when the program stops"));
    p.stop("O0-simple");
    CHECK(p.value("i") == "(no row)");   // not before the memory is there
    p.answer_all();
    CHECK(p.variables->note().isEmpty());
    CHECK(p.variables->view()->topLevelItem(0)->text(0) == "number");
    CHECK(p.value("i") == "2");
    CHECK(p.value("number") == "1004");
    CHECK(p.value("paint") == "blue");
    CHECK(p.value("here") == "{x = 4, y = -4, weight = 1.5}");
    CHECK(p.row("here")->text(2) == "point");

    // the registers are read a second time for the same stop
    p.asked.clear();
    p.send_registers();
    CHECK(p.asked.isEmpty());

    // opened, it stays open, and what is different after a step is marked
    p.row("here")->setExpanded(true);
    p.answer_all();
    auto* here = p.row("here");
    CHECK(p.value("y", here) == "-4");
    CHECK_FALSE(p.is_marked(p.row("y", here)));
    const auto all = p.variables->view()->topLevelItemCount();

    const auto layout = [&] {
        opentm::tm_core::debug_info info;
        REQUIRE(info.load(OPENTM_SOURCE_DIR "/tests/data/variables-O0.elf"));
        for (const auto& v : info.variables_at(p.at->frame.pc)) {
            if (v.name == "here") return info.locate(v, p.at->frame).parts.at(0).number;
        }
        return std::uint64_t{0};
    }();
    REQUIRE(layout != 0);
    p.panel->on_running_changed(true);
    p.panel->on_running_changed(false);
    p.panel->on_thread_stopped(0x1, p.at->frame.pc, 0);
    p.set(layout + 4, 77);
    p.send_registers();
    p.answer_all();
    CHECK(p.row("here") == here);   // the same item, so the view does not jump
    CHECK(here->isExpanded());
    CHECK(p.value("y", here) == "77");
    CHECK(p.is_marked(p.row("y", here)));
    CHECK_FALSE(p.is_marked(p.row("x", here)));
    CHECK_FALSE(p.is_marked(p.row("i")));
    CHECK(p.variables->view()->topLevelItemCount() == all);

    // in another function
    p.stop("O0-area");
    p.answer_all();
    CHECK(p.value("i") == "(no row)");
    CHECK(p.value("result") == "42");
    auto* self = p.row("this");
    REQUIRE(self);
    CHECK_FALSE(self->isExpanded());
    CHECK(self->childIndicatorPolicy() == QTreeWidgetItem::ShowIndicator);
    self->setExpanded(true);
    p.answer_all();
    CHECK(p.value("width_", self) == "6");
    CHECK(p.value("corner_", self) == "{x = 1, y = 2, weight = 0.5}");

    // without -g
    p.panel->on_thread_stopped(0x1, 0x500500, 0);
    p.at->frame.pc = 0x500500;
    p.send_registers();
    CHECK(p.variables->view()->topLevelItemCount() == 0);
    CHECK(p.variables->note().contains("without -g"));
}

TEST_CASE("only what has changed is marked", "[debugger_window][variables]") {
    ensure_app();
    QSettings().remove(QStringLiteral("debugger/panes"));
    stopped_program p;
    p.stop("O0-simple");
    p.answer_all();
    const auto address_of = [&p](const char* name) {
        opentm::tm_core::debug_info info;
        REQUIRE(info.load(OPENTM_SOURCE_DIR "/tests/data/variables-O0.elf"));
        for (const auto& v : info.variables_at(p.at->frame.pc)) {
            if (v.name == name) return info.locate(v, p.at->frame).parts.at(0).number;
        }
        return std::uint64_t{0};
    };
    const auto i = address_of("i"), here = address_of("here");
    REQUIRE((i != 0 && here != 0));
    // the program runs on, and a thread stops at the same place with other values
    const auto stop_with = [&](quint64 thread, std::uint32_t value) {
        p.panel->on_running_changed(true);
        p.panel->on_running_changed(false);
        p.panel->on_thread_stopped(thread, p.at->frame.pc, 0);
        p.set(i, value);
        p.set(here + 4, value);
        p.send_registers(thread);
        p.answer_all();
        REQUIRE(p.value("i") == QString::number(value));
    };
    stop_with(0x1, 3);
    CHECK(p.is_marked(p.row("i")));
    stop_with(0x2, 4);   // this is not a change
    CHECK_FALSE(p.is_marked(p.row("i")));
    CHECK_FALSE(p.is_marked(p.row("here")));
    stop_with(0x2, 5);
    CHECK(p.is_marked(p.row("i")));
    stop_with(0x1, 6);
    CHECK_FALSE(p.is_marked(p.row("i")));

    // another form takes the mark from that row and what is in it only
    p.row("here")->setExpanded(true);
    p.answer_all();
    stop_with(0x1, 7);
    REQUIRE(p.is_marked(p.row("y", p.row("here"))));
    const std::unique_ptr<QMenu> menu(p.variables->menu_for(p.row("here")));
    for (auto* a : menu->actions()) {
        if (a->text() == "Hexadecimal") a->trigger();
    }
    CHECK(p.value("y", p.row("here")) == "0x7");
    CHECK_FALSE(p.is_marked(p.row("here")));
    CHECK_FALSE(p.is_marked(p.row("y", p.row("here"))));
    CHECK(p.is_marked(p.row("i")));
    stop_with(0x1, 8);
    CHECK(p.is_marked(p.row("y", p.row("here"))));
    CHECK_FALSE(p.is_marked(p.row("x", p.row("here"))));
}

TEST_CASE("an answer that comes too late is not taken for a new value", "[debugger_window][variables]") {
    ensure_app();
    QSettings().remove(QStringLiteral("debugger/panes"));
    stopped_program p;
    p.stop("O0-simple");
    const auto old = std::exchange(p.waiting, {});
    p.panel->on_thread_stopped(0x1, p.at->frame.pc, 0);
    p.send_registers();
    const auto fresh = std::exchange(p.waiting, {});
    // the first answers are for the stop before, and nothing may be shown with them
    for (const auto& q : old) p.answer(q);
    CHECK(p.value("i") == "(no row)");
    for (const auto& q : fresh) p.answer(q);
    p.answer_all();
    CHECK(p.value("i") == "2");
}

TEST_CASE("the variables are there again after an answer was lost", "[debugger_window][variables]") {
    ensure_app();
    stopped_program p;
    auto* give_up = p.variables->findChild<QTimer*>(QStringLiteral("variables_give_up"));
    REQUIRE(give_up);
    const auto stop_again = [&] {
        p.panel->on_running_changed(true);
        p.panel->on_running_changed(false);
        p.waiting.clear();
        p.asked.clear();
        p.stop("O0-simple");
    };
    p.stop("O0-simple");
    const auto lost = p.asked;
    REQUIRE_FALSE(lost.isEmpty());
    p.waiting.clear();
    p.asked.clear();
    run_out(give_up);
    REQUIRE(p.asked == lost);

    SECTION("the second answer comes") {
        p.answer_all();
        CHECK(p.value("i") == "2");
        // the first one was only late
        p.set(lost.last().first, 0x12345678);
        for (const auto& q : lost) p.answer(q);
        CHECK(p.value("i") == "2");
    }
    SECTION("neither comes") {
        p.waiting.clear();
        p.asked.clear();
        run_out(give_up);
        CHECK(p.asked.isEmpty());
        CHECK(p.value("i") == "not readable");
        stop_again();
        p.answer_all();
        CHECK(p.value("i") == "2");
    }
}

TEST_CASE("nothing is read for variables that nobody can see", "[debugger_window][variables]") {
    ensure_app();
    QSettings().remove(QStringLiteral("debugger/panes"));
    stopped_program p;
    auto* dock = p.w.findChild<QDockWidget*>(QStringLiteral("pane_variables"));
    dock->hide();
    p.stop("O0-simple");
    CHECK(p.asked.isEmpty());
    dock->show();
    CHECK(wait_for([&] { return !p.asked.isEmpty(); }));
    p.answer_all();
    CHECK(p.value("i") == "2");

    // memory that cannot be read
    p.at->memory.clear();
    p.panel->on_thread_stopped(0x1, p.at->frame.pc, 0);
    p.send_registers();
    p.answer_all();
    CHECK(p.value("i") == "not readable");

    // a number in another form
    p.stop("O0-simple");
    p.answer_all();
    const std::unique_ptr<QMenu> menu(p.variables->menu_for(p.row("number")));
    for (auto* a : menu->actions()) {
        if (a->text() == "Hexadecimal") a->trigger();
    }
    CHECK(p.value("number") == "0x3ec");
    CHECK(p.value("i") == "2");
}

TEST_CASE("a program from the command line is loaded once the console is ready", "[debugger_window]") {
    ensure_app();
    const stored targets({console("a", "PS3Dev", "127.0.0.5")});
    const QTemporaryDir dir;
    const auto file = dir.filePath("game.self");
    { QFile f(file); REQUIRE(f.open(QIODevice::WriteOnly)); }
    startup_request wanted;
    wanted.load.emplace();
    wanted.load->path = wanted.load->host_file = file;
    wanted.load->serve_dir = dir.path();
    wanted.load->arguments = {"two words", "x"};

    fake_server server;
    server.ready = true;

    SECTION("nothing is running") {
        server.processes = {};
        debugger_window w(server.backend(), console("a", "PS3Dev", "127.0.0.5"), wanted);
        REQUIRE(wait_for([&] { return !server.loaded.isEmpty(); }));
        CHECK(server.loaded.front().value("path").toString() == file);
        const auto o = server.loaded.front().value("options").toObject();
        CHECK(o.value("arguments").toArray() == QJsonArray{"two words", "x"});
        CHECK(o.value("enable_debug_module").toBool());
        CHECK_FALSE(o.value("reset_target").toBool());
        server.now_running({});   // the list comes again
        wait_for([] { return false; }, 100);
        CHECK(server.loaded.size() == 1);
    }
    SECTION("a running program is ended if the user agrees") {
        answer yes(QMessageBox::Yes);
        debugger_window w(server.backend(), console("a", "PS3Dev", "127.0.0.5"), wanted);
        REQUIRE(wait_for([&] { return !server.loaded.isEmpty(); }));
        CHECK(yes.asked == 1);
        CHECK(yes.text.contains("/app_home/a.self is still running"));
        CHECK(server.methods.indexOf("process.terminate") < server.methods.indexOf("process.load"));
    }
    SECTION("and left alone otherwise") {
        answer no(QMessageBox::Cancel);
        debugger_window w(server.backend(), console("a", "PS3Dev", "127.0.0.5"), wanted);
        REQUIRE(wait_for([&] { return no.asked > 0; }));
        wait_for([] { return false; }, 100);
        CHECK(no.asked == 1);
        CHECK(server.loaded.isEmpty());
        CHECK_FALSE(server.methods.contains("process.terminate"));
        CHECK(says(w, "attached to pid 0x1000500"));
    }
    SECTION("no target: the one selected last") {
        server.processes = {};
        { debugger_window w(server.backend(), {}); REQUIRE(wait_for([&] { return target_menu(w)->menuAction()->isEnabled(); })); REQUIRE(choose(w, "PS3Dev  (127.0.0.5:9, DEX)")); }
        CHECK(server.opened.isEmpty());
        debugger_window w(server.backend(), {}, wanted);
        CHECK(wait_for([&] { return server.loaded.size() == 1; }));
    }
    SECTION("no target at all: it waits for one") {
        server.processes = {};
        debugger_window w(server.backend(), {}, wanted);
        CHECK(wait_for([&] { return says(w, "choose a console"); }));
        CHECK(server.opened.isEmpty());
        REQUIRE(choose(w, "PS3Dev  (127.0.0.5:9, DEX)"));
        button(w, "Attach")->click();
        CHECK(wait_for([&] { return server.loaded.size() == 1; }));
    }
    SECTION("with a reset") {
        server.processes = {};
        wanted.load->reset = true;
        debugger_window w(server.backend(), console("a", "PS3Dev", "127.0.0.5"), wanted);
        REQUIRE(wait_for([&] { return !server.loaded.isEmpty(); }));
        const auto o = server.loaded.front().value("options").toObject();
        CHECK(o.value("reset_target").toBool());
        CHECK(o.value("reset_kind").toInt() == target_record::reset_full_soft);
        CHECK(says(w, "restarting the console"));
    }
}

TEST_CASE("the program named on the command line is the one that is debugged", "[debugger_window]") {
    ensure_app();
    const stored targets({console("a", "PS3Dev", "127.0.0.5")});
    startup_request wanted;
    wanted.attach_to.emplace();
    wanted.attach_to->name = "game";
    fake_server server;
    server.ready = true;
    const QJsonObject other{{"pid", "0x1000500"}, {"path", "/app_home/a.self"}};
    const QJsonObject game{{"pid", "0x1000600"}, {"path", "/app_home/game.self"}};
    debugger_window w(server.backend(), console("a", "PS3Dev", "127.0.0.5"), wanted);

    REQUIRE(wait_for([&] { return says(w, "waiting for game to start"); }));   // a.self is not touched
    CHECK_FALSE(server.methods.contains("thread.list"));
    CHECK(server.methods.filter("debug.") == QStringList{"debug.claim"});

    SECTION("it starts later") {
        server.now_running({});
        wait_for([] { return false; }, 50);
        CHECK(says(w, "waiting for game"));
        server.now_running({other, game});
        CHECK(wait_for([&] { return says(w, "attached to pid 0x1000600"); }));
        server.now_running({other});   // and ended
        CHECK(wait_for([&] { return says(w, "waiting for game"); }));
    }
    SECTION("it starts, and the console does not tell") {
        server.processes = {game};
        CHECK(wait_for([&] { return says(w, "attached to pid 0x1000600"); }));
        const auto lists = server.methods.count("process.list");
        wait_for([] { return false; }, 1300);
        CHECK(server.methods.count("process.list") == lists);   // and it stops asking
    }
    SECTION("a reset asks about the program that runs meanwhile") {
        answer no(QMessageBox::Cancel);
        button(w, "Reset")->click();
        CHECK(no.asked == 1);
        CHECK(no.text.contains("/app_home/a.self is still running"));
        CHECK_FALSE(server.methods.contains("target.reset"));
    }
}

TEST_CASE("the variables of a caller are shown when it is selected in the call stack", "[debugger_window][variables]") {
    ensure_app();
    stopped_program p("callers-Og");
    p.stop("moved");
    p.answer_all();
    auto* stack = p.w.findChild<QDockWidget*>(QStringLiteral("pane_callstack"))->findChild<QTreeWidget*>();
    REQUIRE(stack);
    const auto entry = [&](int i) { REQUIRE(i < stack->topLevelItemCount()); return stack->topLevelItem(i); };
    CHECK(entry(0)->text(2) == "game::player::moved (inlined)");
    CHECK(entry(0)->text(3).startsWith("callers.cpp:"));
    CHECK(entry(1)->text(3) == "callers.cpp:53");   // where it is inlined
    CHECK(entry(1)->text(1) == entry(0)->text(1));
    CHECK(entry(2)->text(1) == "0x0000000000010498");

    CHECK(p.value("this") == "0x10010000");
    CHECK(p.value("by") == "7");
    CHECK(p.value("to") == "optimized out");
    CHECK(p.variables->note().isEmpty());

    stack->setCurrentItem(entry(1));
    p.answer_all();
    CHECK(p.value("kept") == "12");
    CHECK(p.value("by") == "(no row)");
    CHECK(p.variables->note().contains("middle"));
    CHECK(p.w.findChild<source_panel*>()->view()->textCursor().blockNumber() + 1 == 53);

    stack->setCurrentItem(entry(2));
    p.answer_all();
    CHECK(p.value("count") == "4");
    CHECK(p.variables->note().contains("run_all"));

    // the next stop starts with the function the program is in
    p.stop("leaf");
    p.answer_all();
    CHECK(p.value("a") == "1432778743");
    CHECK(p.variables->note().isEmpty());
    CHECK(entry(0)->text(2).contains("leaf"));
    stack->setCurrentItem(entry(2));
    p.answer_all();
    CHECK(p.value("kept") == "12");
    CHECK_FALSE(p.is_marked(p.row("kept")));   // it had this value at the stop before
    CHECK(p.value("inside") == "optimized out");

    p.stop("changes");
    p.answer_all();
    CHECK(p.value("value") == "optimized out, was 4 at function entry");
}

TEST_CASE("a std::string and a std::vector are shown by what they contain", "[debugger_window][variables]") {
    ensure_app();
    stopped_program p("containers-O0");
    p.stop("start");
    p.answer_all();
    CHECK(p.value("brief") == "not valid");
    p.stop("filled");
    p.answer_all();
    CHECK(p.value("lengthy") == "\"a text that is too long to be inside\"");
    CHECK(p.value("words") == "size 2 {\"one\", \"a second one that is long\"}");
    p.row("numbers")->setExpanded(true);
    p.answer_all();
    REQUIRE(p.row("numbers")->childCount() == 4);
    CHECK_FALSE(p.is_marked(p.row("[1]", p.row("numbers"))));

    // an element changes
    std::vector<std::uint64_t> elements;   // reserve() has left a copy behind, and the list it was made of
    for (const auto& [address, b] : p.at->memory) {
        if (address % 4 == 0 && p.at->read(address, 8) == 0x1fffffffe) elements.push_back(address);
    }
    REQUIRE_FALSE(elements.empty());
    p.panel->on_running_changed(true);
    p.panel->on_running_changed(false);
    p.panel->on_thread_stopped(0x1, p.at->frame.pc, 0);
    for (const auto address : elements) p.set(address + 4, 9);
    p.send_registers();
    p.answer_all();
    CHECK(p.value("numbers") == "size 3 {1, 9, 3}");
    CHECK(p.is_marked(p.row("numbers")));
    CHECK(p.is_marked(p.row("[1]", p.row("numbers"))));
    CHECK_FALSE(p.is_marked(p.row("[0]", p.row("numbers"))));
}

TEST_CASE("what the call stack has read is not read again for a caller", "[debugger_window][variables][callstack]") {
    ensure_app();
    stopped_program p("callers-Og");
    p.stop("moved");
    p.answer_all();
    auto* stack = p.w.findChild<QDockWidget*>(QStringLiteral("pane_callstack"))->findChild<QTreeWidget*>();
    REQUIRE(stack->topLevelItemCount() > 2);
    p.asked.clear();
    stack->setCurrentItem(stack->topLevelItem(2));
    CHECK(p.asked.isEmpty());
    p.answer_all();
    CHECK(p.value("count") == "4");
}

TEST_CASE("vector registers are shown in the variables and in the registers", "[debugger_window][variables]") {
    ensure_app();
    stopped_program p("vectors-Og");
    p.stop("leaf");
    p.answer_all();
    CHECK(p.value("sum") == "{1.5, 2.25, 1.5, 104.5}");
    auto* sum = p.row("sum");
    REQUIRE(sum);
    sum->setExpanded(true);
    p.answer_all();
    CHECK(p.value("[3]", p.row("sum")) == "104.5");

    auto* registers = p.w.findChild<QDockWidget*>(QStringLiteral("pane_registers"))->findChild<QTableWidget*>();
    REQUIRE(registers);
    const auto find = [registers](const QString& name) -> QTableWidgetItem* {
        for (int i = 0; i < registers->rowCount(); ++i) {
            if (registers->item(i, 0)->text() == name) return registers->item(i, 1);
        }
        return nullptr;
    };
    REQUIRE((find("v2") && find("v31") && find("r31")));
    CHECK(find("v2")->text() == "3fc00000 40100000 3fc00000 42d10000");
    CHECK(find("v2")->toolTip().endsWith("1.5, 2.25, 1.5, 104.5"));
    CHECK(find("v31")->text() == "00000007 00000007 00000007 00000007");

    // nothing but a vector register is different at the next stop
    p.at->vectors[2][0] = 0x3f80000040100000;
    p.stop_again();
    p.answer_all();
    CHECK(p.value("sum") == "{1, 2.25, 1.5, 104.5}");
    CHECK(p.is_marked(p.row("sum")));
    CHECK_FALSE(p.is_marked(p.row("b")));

    // the variables of the caller, whose registers are on the stack
    auto* stack = p.w.findChild<QDockWidget*>(QStringLiteral("pane_callstack"))->findChild<QTreeWidget*>();
    REQUIRE(stack->topLevelItemCount() > 1);
    stack->setCurrentItem(stack->topLevelItem(1));
    p.answer_all();
    CHECK(p.value("numbers") == "{1, -2, 3, 4}");

    // as from a server that does not know them
    p.at->vectors.clear();
    p.stop_again();
    p.answer_all();
    CHECK(p.value("sum") == "not available");
    CHECK(find("v2")->text() == "not available");
}

TEST_CASE("variables with the same name in two files are different ones", "[debugger_window][variables]") {
    ensure_app();
    stopped_program p("statics");
    const auto stop = [&p](const char* place) {
        p.stop(place);
        p.answer_all();
        REQUIRE(p.row("Globals"));
        return p.row("Globals");
    };
    stop("first")->setExpanded(true);
    p.answer_all();
    auto* globals = p.row("Globals");
    CHECK(globals->text(2) == "statics.cpp");
    CHECK(p.value("count", globals) == "1");
    CHECK(p.value("where", globals) == "{x = 10, y = 20}");
    p.row("where", globals)->setExpanded(true);
    p.answer_all();
    const std::unique_ptr<QMenu> menu(p.variables->menu_for(p.row("count", globals)));
    for (auto* a : menu->actions()) {
        if (a->text() == "Hexadecimal") a->trigger();
    }
    CHECK(p.value("count", globals) == "0x1");

    globals = stop("second");
    CHECK(globals->text(2) == "statics.other.cpp");
    CHECK(p.value("count", globals) == "200");
    CHECK(p.value("where", globals) == "{x = 30, y = 40}");
    CHECK_FALSE(p.row("where", globals)->isExpanded());
    CHECK_FALSE(p.is_marked(p.row("count", globals)));
    CHECK_FALSE(p.is_marked(p.row("where", globals)));

    globals = stop("first");
    CHECK(p.value("count", globals) == "0x1");
    CHECK(p.row("where", globals)->isExpanded());
    CHECK_FALSE(p.is_marked(p.row("count", globals)));
    CHECK_FALSE(p.is_marked(p.row("where", globals)));
}

TEST_CASE("the global variables of the source file are read when they are opened", "[debugger_window][variables]") {
    ensure_app();
    stopped_program p("callers-Og");
    p.stop("moved");
    p.answer_all();
    auto* globals = p.row("Globals");
    REQUIRE(globals);
    CHECK(globals->text(2) == "callers.cpp");
    CHECK_FALSE(globals->isExpanded());
    CHECK(std::none_of(p.asked.begin(), p.asked.end(), [](const auto& q) { return q.first >= 0x10010000 && q.first < 0x10020000; }));
    globals->setExpanded(true);
    p.answer_all();
    globals = p.row("Globals");
    CHECK(p.value("game::lives", globals) == "3");
    CHECK(p.value("counter", globals) == "1432778748");
    CHECK_FALSE(p.is_marked(p.row("counter", globals)));

    p.stop("changes");   // another function, but the same variables
    p.answer_all();
    globals = p.row("Globals");
    CHECK(globals->isExpanded());
    CHECK(p.value("counter", globals) == "-1429409304");
    CHECK(p.is_marked(p.row("counter", globals)));
    CHECK_FALSE(p.is_marked(p.row("game::lives", globals)));

    p.stop("moved", 0x2);   // also in another thread
    p.answer_all();
    globals = p.row("Globals");
    CHECK(p.value("counter", globals) == "1432778748");
    CHECK(p.is_marked(p.row("counter", globals)));
    CHECK_FALSE(p.is_marked(p.row("game::lives", globals)));
}

TEST_CASE("the call stack is read as far as the callers go", "[debugger_window][callstack]") {
    ensure_app();
    stopped_program p;
    auto* stack = p.w.findChild<QDockWidget*>(QStringLiteral("pane_callstack"))->findChild<QTreeWidget*>();
    REQUIRE(stack);
    constexpr quint64 pc = 0x500500, from = 0xd0001000, sp = 0xd0002040, size = 0x20000;   // pc is in no function of the program
    p.at.emplace(p.data + "O0-simple.stop");
    p.at->frame.pc = pc;
    const auto put = [&](quint64 address, quint64 value) {
        p.set(address, static_cast<std::uint32_t>(value >> 32));
        p.set(address + 4, static_cast<std::uint32_t>(value));
    };
    const auto frames = [&](int callers, quint64 (*size_of)(int)) {
        p.at->memory.clear();
        for (quint64 page = from; page < from + size; page += 0x100) p.at->memory[page] = 0;
        auto at = sp;
        for (int i = 0; i < callers; ++i) {
            const auto caller = at + size_of(i);
            put(at, caller);
            put(caller + 16, 0x600000 + static_cast<quint64>(i) * 0x10);
            at = caller;
        }
        put(at, 0);
    };
    const auto stop = [&](quint64 thread = 0x1) {
        p.waiting.clear();
        auto t = ::thread(thread, 6);
        t.stack_addr = from;
        t.stack_size = size;
        p.panel->on_thread_stopped(thread, pc, 0);
        p.panel->on_threads_ready(0, {t});
        p.at->registers[1] = sp;
        p.send_registers(thread);
        p.waiting.erase(std::remove_if(p.waiting.begin(), p.waiting.end(), [&](const auto& q) { return q.first < from; }), p.waiting.end());   // the code
    };
    const auto address = [&](int i) { return stack->topLevelItem(i)->text(1); };

    SECTION("many callers, and one with a large frame") {
        frames(60, [](int i) -> quint64 { return i == 40 ? 0x9000 : 0x80; });
        stop();
        REQUIRE(p.waiting.size() == 1);
        p.answer(p.waiting.takeFirst());
        const auto at_once = stack->topLevelItemCount();   // these are there already
        CHECK(at_once > 10);
        CHECK(at_once < 40);
        p.answer_all();
        REQUIRE(stack->topLevelItemCount() == 61);
        CHECK(address(0) == "0x0000000000500500");
        CHECK(address(60) == "0x00000000006003b0");

        // the registers are read a second time for the same stop
        p.send_registers();
        CHECK(std::none_of(p.waiting.begin(), p.waiting.end(), [&](const auto& q) { return q.first >= from; }));
        CHECK(stack->topLevelItemCount() == 61);
    }

    SECTION("nothing more is read than there is") {
        frames(3, [](int) -> quint64 { return 0x80; });
        stop();
        REQUIRE(p.waiting.size() == 1);
        p.answer_all();
        CHECK(stack->topLevelItemCount() == 4);
        // the chain leaves the stack of the thread
        put(sp + 0x180, from + size + 0x100);
        stop();
        REQUIRE(p.waiting.size() == 1);
        p.answer(p.waiting.takeFirst());
        CHECK(p.waiting.isEmpty());
        CHECK(stack->topLevelItemCount() == 4);
    }

    SECTION("a part that cannot be read ends it") {
        frames(60, [](int) -> quint64 { return 0x80; });
        for (quint64 a = sp + 0xc00; a < from + size; ++a) p.at->memory.erase(a);
        stop();
        p.answer_all();
        CHECK(stack->topLevelItemCount() > 20);
        CHECK(stack->topLevelItemCount() < 30);
    }

    SECTION("a recursion without an end") {
        frames(400, [](int) -> quint64 { return 0x70; });
        stop();
        p.answer_all();
        REQUIRE(stack->topLevelItemCount() == 257);
        CHECK(stack->topLevelItem(256)->text(2) == "(more callers)");
        CHECK_FALSE(stack->topLevelItem(256)->flags().testFlag(Qt::ItemIsSelectable));
    }

    SECTION("an answer is lost") {
        auto* give_up = p.panel->findChild<QTimer*>(QStringLiteral("callstack_give_up"));
        REQUIRE(give_up);
        frames(60, [](int) -> quint64 { return 0x80; });
        stop();
        const auto lost = p.waiting;
        p.waiting.clear();

        SECTION("it is asked for once more") {
            run_out(give_up);
            REQUIRE(p.waiting == lost);
            p.answer_all();
            CHECK(stack->topLevelItemCount() == 61);
            run_out(give_up);
            CHECK(p.waiting.isEmpty());
            // it has only been late, and is not taken for anything else
            const auto code = p.w.findChild<QDockWidget*>(QStringLiteral("pane_disassembly"))->findChild<QTreeWidget*>();
            REQUIRE(code);
            const auto lines = code->topLevelItemCount();
            p.answer(lost.first());
            CHECK(code->topLevelItemCount() == lines);
            CHECK(stack->topLevelItemCount() == 61);
        }
        SECTION("and the next one too") {
            run_out(give_up);
            p.waiting.clear();
            run_out(give_up);
            CHECK(p.waiting.isEmpty());
            CHECK(stack->topLevelItemCount() == 1);
            stop();
            p.answer_all();
            CHECK(stack->topLevelItemCount() == 61);
        }
        SECTION("the program stops again before that is noticed") {
            p.panel->on_running_changed(true);
            p.panel->on_running_changed(false);
            stop();
            p.answer_all();
            CHECK(stack->topLevelItemCount() == 0);   // it could be the old one
            run_out(give_up);
            p.answer_all();
            CHECK(stack->topLevelItemCount() == 61);
            stop();
            p.answer_all();
            CHECK(stack->topLevelItemCount() == 61);
        }
    }

    SECTION("answers for the stop before are not used") {
        frames(60, [](int) -> quint64 { return 0x80; });
        stop();
        const auto old = p.waiting;
        p.panel->on_running_changed(true);
        p.panel->on_running_changed(false);
        stop(0x2);
        const auto fresh = p.waiting;
        p.waiting.clear();
        for (const auto& q : old) p.answer(q);
        CHECK(stack->topLevelItemCount() == 0);
        CHECK(p.waiting.isEmpty());
        for (const auto& q : fresh) p.answer(q);
        p.answer_all();
        CHECK(stack->topLevelItemCount() == 61);
    }
}

TEST_CASE("SPU threads are shown with their registers and local store", "[debugger_window][spu]") {
    ensure_app();
    stopped_program p("vectors-Og");
    auto* d = p.panel;
    auto* threads = p.w.findChild<QDockWidget*>(QStringLiteral("pane_threads"))->findChild<QTreeWidget*>();
    auto* registers = p.w.findChild<QDockWidget*>(QStringLiteral("pane_registers"))->findChild<QTableWidget*>();
    auto* memory = p.w.findChild<QDockWidget*>(QStringLiteral("pane_memory"));
    auto* halt = p.w.findChild<QPushButton*>(QStringLiteral("spu_group_button"));
    REQUIRE((threads && registers && memory && halt));
    auto* bytes = memory->findChild<QTreeWidget*>();
    auto* of    = memory->findChild<QComboBox*>();
    REQUIRE((bytes && of));

    QList<quint32> halted, resumed, read;
    QList<std::pair<quint32, quint32>> stores;
    int lists = 0;
    QObject::connect(d, &debugger_panel::spu_halt_requested, [&](quint32 g) { halted << g; });
    QObject::connect(d, &debugger_panel::spu_resume_requested, [&](quint32 g) { resumed << g; });
    QObject::connect(d, &debugger_panel::spu_registers_requested, [&](quint32 t) { read << t; });
    QObject::connect(d, &debugger_panel::local_store_requested, [&](quint32 t, quint32 a, quint32) { stores << std::pair(t, a); });
    QObject::connect(d, &debugger_panel::spu_groups_requested, [&] { ++lists; });

    p.stop("leaf");
    d->on_threads_ready(0, {thread(1, 6)});
    p.send_registers();
    p.answer_all();
    CHECK(lists == 1);
    CHECK(threads->topLevelItemCount() == 1);
    CHECK(halt->isHidden());
    CHECK(of->isHidden());
    CHECK(registers->item(0, 0)->text() != "r0");
    const int ppu_rows = registers->rowCount();

    opentm::tm_core::dbgp::spu_group_info group{0x04010100, 2, 100, "pair", {{0x10100, 0x04010100, "run/worker.spu.elf", "worker"}, {0x1010100, 0x04010100, "", ""}}};
    d->on_spu_groups_ready({group});
    REQUIRE(threads->topLevelItemCount() == 2);
    CHECK(threads->currentItem() == threads->topLevelItem(0));
    REQUIRE(threads->topLevelItem(1)->childCount() == 2);
    CHECK(threads->topLevelItem(1)->text(2) == "pair");
    const auto worker = [&] { return threads->topLevelItem(1)->child(0); };
    CHECK(worker()->text(0).toUInt(nullptr, 0) == 0x10100);
    CHECK(worker()->text(1) == "running");
    CHECK(worker()->text(2) == "worker");
    CHECK_FALSE(of->isHidden());

    // it runs, so there is only its local store
    threads->setCurrentItem(worker());
    CHECK(read.isEmpty());
    CHECK(registers->rowCount() == 0);
    CHECK(stores == QList<std::pair<quint32, quint32>>{{0x10100, 0}});
    d->on_local_store_ready(0x10100, 0x100, QByteArray(16, 'x'), 0);   // not what was asked for
    CHECK(bytes->topLevelItemCount() == 0);
    d->on_local_store_ready(0x10100, 0, QByteArray::fromHex("1800c183"), 0);
    REQUIRE(bytes->topLevelItemCount() == 1);
    CHECK(bytes->topLevelItem(0)->text(0) == "0x00000000");
    CHECK(bytes->topLevelItem(0)->text(1).startsWith("18 00 c1 83"));
    CHECK_FALSE(halt->isHidden());
    CHECK(halt->text() == "Halt SPU Group");
    halt->click();
    CHECK(halted == QList<quint32>{0x04010100});

    group.state = 7;
    d->on_spu_groups_ready({group});
    CHECK(read == QList<quint32>{0x10100});
    CHECK(threads->currentItem() == worker());
    CHECK(halt->text() == "Resume SPU Group");
    opentm::tm_core::dbgp::spu_registers regs;
    regs.thread_id = 0x10100;
    regs.has_pc    = true;
    regs.pc        = 0x2f4;
    regs.gpr_mask  = {0xffffffffu, 0xffffffffu, 0xffffffffu, 0x7fffffffu};
    regs.gpr[3]    = {0x3f80000040000000, 0xc040000000000001};
    d->on_spu_registers_ready(0x1010100, regs);   // of another one
    CHECK(registers->rowCount() == 0);
    d->on_spu_registers_ready(0x10100, regs);
    REQUIRE(registers->rowCount() == 129);
    CHECK(registers->item(0, 1)->text() == "000002f4");
    CHECK(registers->item(4, 0)->text() == "r3");
    CHECK(registers->item(4, 1)->text() == "3f800000 40000000 c0400000 00000001");
    CHECK(registers->item(4, 1)->toolTip().contains("1, 2, -3, "));
    CHECK(registers->item(128, 1)->text() == "not available");

    // the PPU thread is read again meanwhile, which takes nothing away
    d->on_threads_ready(0, {thread(1, 6)});
    p.send_registers();
    p.answer_all();
    CHECK(registers->rowCount() == 129);
    CHECK(threads->currentItem() == worker());
    CHECK(p.value("sum") == "{1.5, 2.25, 1.5, 104.5}");
    halt->click();
    CHECK(resumed == QList<quint32>{0x04010100});

    // the row of the group itself, and the PPU thread again
    threads->setCurrentItem(threads->topLevelItem(1));
    CHECK(registers->rowCount() == ppu_rows);
    CHECK_FALSE(halt->isHidden());
    CHECK(of->currentIndex() == 0);
    d->on_spu_groups_ready({group});
    CHECK(threads->currentItem() == threads->topLevelItem(1));
    threads->setCurrentItem(threads->topLevelItem(0));
    CHECK(halt->isHidden());

    // it ends while it is selected
    threads->setCurrentItem(worker());
    CHECK(registers->rowCount() == 0);
    d->on_spu_groups_ready({});
    CHECK(threads->topLevelItemCount() == 1);
    CHECK(threads->currentItem() == threads->topLevelItem(0));
    CHECK(registers->rowCount() == ppu_rows);
    CHECK(halt->isHidden());
    CHECK(of->isHidden());
    CHECK(bytes->topLevelItemCount() == 0);

    // a stop of the PPU is shown, whatever was selected
    d->on_spu_groups_ready({group});
    threads->setCurrentItem(worker());
    p.stop_again();
    d->on_threads_ready(0, {thread(1, 6)});
    CHECK(registers->rowCount() == ppu_rows);
    CHECK(threads->currentItem() == threads->topLevelItem(0));
    CHECK(threads->topLevelItemCount() == 2);

    d->on_session_invalidated();
    CHECK(threads->topLevelItemCount() == 0);
    CHECK(registers->rowCount() == 0);
}

TEST_CASE("the panes of an SPU thread follow when its group stops", "[debugger_window][spu]") {
    ensure_app();
    stopped_program p("vectors-Og");
    auto* d = p.panel;
    auto* threads = p.w.findChild<QDockWidget*>(QStringLiteral("pane_threads"))->findChild<QTreeWidget*>();
    auto* memory  = p.w.findChild<QDockWidget*>(QStringLiteral("pane_memory"));
    REQUIRE((threads && memory));
    auto* bytes = memory->findChild<QTreeWidget*>();
    QList<std::pair<quint32, quint32>> stores;
    QObject::connect(d, &debugger_panel::local_store_requested, [&](quint32 t, quint32 a, quint32) { stores << std::pair(t, a); });
    p.stop("leaf");
    d->on_threads_ready(0, {thread(1, 6)});

    opentm::tm_core::dbgp::spu_group_info group{0x04010100, 2, 100, "pair", {{0x10100, 0x04010100, "", "worker"}}};
    d->on_spu_groups_ready({group});
    threads->setCurrentItem(threads->topLevelItem(1)->child(0));
    d->on_local_store_ready(0x10100, 0, QByteArray::fromHex("1800c183"), 0);
    stores.clear();

    // what the user types meanwhile is not taken for the address
    memory->findChild<QLineEdit*>()->setText("0x1234");
    group.state = 7;
    d->on_spu_groups_ready({group});
    CHECK(stores == QList<std::pair<quint32, quint32>>{{0x10100, 0}});
    CHECK(bytes->topLevelItemCount() == 1);   // until the answer is there
    d->on_local_store_ready(0x10100, 0, QByteArray::fromHex("00200000"), 0);
    CHECK(bytes->topLevelItem(0)->text(1).startsWith("00 20 00 00"));

    // while it runs the bytes change all the time, and nothing is read by itself
    stores.clear();
    group.state = 2;
    d->on_spu_groups_ready({group});
    CHECK(stores.isEmpty());

    // a group that the user has collapsed stays so, a new one is open
    threads->topLevelItem(1)->setExpanded(false);
    opentm::tm_core::dbgp::spu_group_info second{0x04010200, 2, 100, "single", {{0x10200, 0x04010200, "", ""}}};
    d->on_spu_groups_ready({group, second});
    CHECK_FALSE(threads->topLevelItem(1)->isExpanded());
    CHECK(threads->topLevelItem(2)->isExpanded());
    d->on_threads_ready(0, {thread(1, 6)});
    CHECK_FALSE(threads->topLevelItem(1)->isExpanded());
    threads->topLevelItem(1)->setExpanded(true);
    d->on_spu_groups_ready({group, second});
    CHECK(threads->topLevelItem(1)->isExpanded());
}

TEST_CASE("the thread list says that the threads run after they are continued", "[debugger_window]") {
    ensure_app();
    stopped_program p("vectors-Og");
    auto* d = p.panel;
    auto* threads = p.w.findChild<QDockWidget*>(QStringLiteral("pane_threads"))->findChild<QTreeWidget*>();
    REQUIRE(threads);
    const auto states = [threads] {
        QStringList out;
        for (int i = 0; i < threads->topLevelItemCount(); ++i) out << threads->topLevelItem(i)->text(1);
        return out.join(QLatin1Char(' '));
    };
    QList<quint64> read;
    QObject::connect(d, &debugger_panel::registers_requested, [&](quint64 t) { read << t; });

    p.stop("leaf");
    d->on_threads_ready(0, {thread(1, 6), thread(2, 6), thread(3, 3)});
    CHECK(states() == "STOP STOP SLEEP");
    d->on_running_changed(true);
    CHECK(states() == "running running SLEEP");

    // its registers cannot be read now
    read.clear();
    threads->setCurrentItem(threads->topLevelItem(1));
    CHECK(read.isEmpty());

    // the console has refused to continue them
    d->on_running_changed(false);
    CHECK(states() == "STOP STOP SLEEP");
    threads->setCurrentItem(threads->topLevelItem(0));
    CHECK(read == QList<quint64>{1});

    d->on_running_changed(true);
    d->on_thread_stopped(1, p.at->frame.pc, 0);
    d->on_threads_ready(0, {thread(1, 6), thread(2, 6), thread(3, 3)});
    CHECK(states() == "STOP STOP SLEEP");
}

TEST_CASE("the source of an SPU program is shown where its thread stands", "[debugger_window][spu]") {
    ensure_app();
    const QString dir = OPENTM_SOURCE_DIR "/tests/data/";
    debugger_window w{{}, {}};
    w.show();
    auto* d = w.findChild<debugger_panel*>();
    auto* source = w.findChild<source_panel*>();
    auto* threads = w.findChild<QDockWidget*>(QStringLiteral("pane_threads"))->findChild<QTreeWidget*>();
    REQUIRE((d && source && threads));
    QStringList said;
    QList<std::pair<quint32, quint32>> code_reads;   // thread and length, without those of the Memory pane
    QList<quint64> breakpoints;
    QObject::connect(d, &debugger_panel::log_message, [&](const QString& line) { said << line; });
    QObject::connect(d, &debugger_panel::local_store_requested, [&](quint32 t, quint32 a, quint32 n) { if (a == 0 && n != 0x200) code_reads << std::pair(t, n); });
    QObject::connect(d, &debugger_panel::breakpoint_add_requested, [&](quint64 a) { breakpoints << a; });

    REQUIRE(d->load_symbols(dir + "spu-programs.elf"));
    CHECK(said.filter("SPU programs in it: 3, with source lines: 2").size() == 1);

    opentm::tm_core::symbol_table ppu;
    REQUIRE(ppu.load((dir + "spu-programs.elf").toStdString()));
    const auto start = opentm::tm_core::functions_named(ppu, "start");
    REQUIRE(start.size() == 1);
    d->on_thread_stopped(1, start[0]->address, 0);
    CHECK(source->file() == "spu-programs.c");
    d->on_threads_ready(0, {thread(1, 6)});
    using group_info = opentm::tm_core::dbgp::spu_group_info;
    group_info pair{0x100, 7, 100, "pair", {{0x10, 0x100, "first.elf", "a"}, {0x11, 0x100, "second.elf", "b"}, {0x12, 0x100, "other.elf", "c"}}};
    d->on_spu_groups_ready({pair});
    const auto select = [&](int child) { threads->setCurrentItem(threads->topLevelItem(1)->child(child)); };
    const auto stands = [&](quint32 t, quint32 pc) {
        opentm::tm_core::dbgp::spu_registers r;
        r.thread_id = t;
        r.has_pc    = true;
        r.pc        = pc;
        d->on_spu_registers_ready(t, r);
    };
    const auto programs = opentm::tm_core::load_spu_programs((dir + "spu-programs.elf").toStdString());
    REQUIRE(programs.size() == 3);
    const auto answer = [&](const opentm::tm_core::spu_program* p) {
        REQUIRE(!code_reads.isEmpty());
        const auto [t, length] = code_reads.takeFirst();
        QByteArray store(static_cast<qsizetype>(length), '\0');
        if (p) {
            for (const auto& c : p->code) store.replace(c.address, static_cast<qsizetype>(c.bytes.size()), QByteArray(reinterpret_cast<const char*>(c.bytes.data()), static_cast<qsizetype>(c.bytes.size())));
        }
        d->on_local_store_ready(t, 0, store, 0);
    };
    auto* button = source->findChild<QPushButton*>();
    REQUIRE(button);

    select(0);
    stands(0x10, 0x88);
    CHECK(code_reads.size() == 1);
    answer(&programs[0]);
    CHECK(source->file() == "spu-first.c");
    CHECK(source->view()->current_line() == 8);

    // the same place again: nobody wants the text to jump while reading it
    source->view()->go_to_line(1);
    d->on_spu_groups_ready({pair});
    stands(0x10, 0x88);
    CHECK(source->view()->textCursor().blockNumber() == 0);
    stands(0x10, 0xc0);
    CHECK(source->view()->current_line() == 11);
    CHECK(code_reads.isEmpty());   // known by now

    // a line in a header
    select(1);
    stands(0x11, 0x94);
    answer(&programs[1]);
    CHECK(source->file() == "spu-shared.h");
    CHECK(source->view()->current_line() == 2);
    stands(0x11, 0x4000);
    CHECK(source->view()->current_line() == 0);
    const auto says = [&](const char* text) {
        for (const auto* l : source->findChildren<QLabel*>()) {
            if (l->isVisibleTo(source) && l->text().contains(QLatin1String(text))) return true;
        }
        return false;
    };
    CHECK(says("There is no source for"));

    // a program that is not in the .elf
    select(2);
    stands(0x12, 0x80);
    answer(nullptr);
    CHECK(says("is not in the .elf"));

    // while it runs there is no current line
    select(0);
    stands(0x10, 0x88);
    CHECK(source->view()->current_line() == 8);
    CHECK_FALSE(says("is not in the .elf"));
    pair.state = 2;
    d->on_spu_groups_ready({pair});
    CHECK(source->view()->current_line() == 0);
    CHECK(source->file() == "spu-first.c");

    emit source->breakpoint_toggled("spu-first.c", 8);
    CHECK(breakpoints.isEmpty());
    CHECK(said.last().contains("SPU programs are not supported yet"));

    // the PPU stops
    d->on_thread_stopped(1, start[0]->address, 0);
    CHECK(source->file() == "spu-programs.c");
    CHECK(source->view()->current_line() == 6);

    // another program: nothing of the old one is left
    REQUIRE(d->load_symbols(dir + "vectors-Og.elf"));
    d->on_spu_groups_ready({pair});
    select(0);
    CHECK(code_reads.isEmpty());
}
