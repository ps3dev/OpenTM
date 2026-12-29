#include "qt_app.h"

#include <catch2/catch_test_macros.hpp>

#include <tm_dbg/debugger_panel.h>
#include <tm_dbg/debugger_window.h>
#include <tm_dbg/target_address_dialog.h>
#include <tm_session/app_settings.h>
#include <tm_session/stored_targets.h>
#include <tm_session/session_api.h>
#include <tm_ui/panels/console_panel.h>

#include <QComboBox>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QToolButton>
#include <QTreeWidget>

#include <functional>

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

    fake_server() {
        REQUIRE(tcp.listen(QHostAddress::LocalHost));
        QObject::connect(&tcp, &QTcpServer::newConnection, &tcp, [this] {
            while (auto* c = tcp.nextPendingConnection()) {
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
        if (method == "target.list") {
            ++lists;
            if (!answers) return;
            result = {{"targets", open}};
        } else if (method == "target.open") {
            opened << p;
            result = {{"target", p.value("id")}};
        } else if (method == "target.connect") {
            connecting = true;
            result = {{"state", static_cast<int>(state::tcp_connecting)}};
        } else if (method == "target.status") {
            result = {{"state", static_cast<int>(connecting ? state::tcp_connecting : state::disconnected)}, {"connected", false}};
        }
        c->write(QJsonDocument(QJsonObject{{"id", q.value("id")}, {"ok", true}, {"result", result}}).toJson(QJsonDocument::Compact) + "\n");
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
