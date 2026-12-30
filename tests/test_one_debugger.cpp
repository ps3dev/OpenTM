#include "fake_dex.h"
#include "qt_app.h"

#include <tm_server/rpc_server.h>
#include <tm_dbg/debugger_window.h>
#include <tm_session/app_settings.h>
#include <tm_session/rpc_client.h>
#include <tm_session/stored_targets.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QApplication>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>

#include <memory>
#include <optional>

using namespace opentm::tm_ui;
using fake::wait_for;

namespace {

// several debuggers, a real session server and a simulated console
struct desk {
    fake::fake_dex                console;
    opentm::tm_server::rpc_server server;
    session_backend               backend;
    target_record                 ps3;

    desk() {
        forget();
        console.answers_load = true;
        server.set_allow_mutating(true);
        backend.k    = session_backend::kind::remote_tcp;
        backend.host = QStringLiteral("127.0.0.1");
        backend.port = 43900;
        while (!server.listen_tcp(backend.port) && backend.port < 43960) ++backend.port;
        ps3.id   = QStringLiteral("a");
        ps3.name = QStringLiteral("PS3Dev");
        ps3.host = QStringLiteral("127.0.0.1");
        ps3.port = console.port;
        ps3.type = opentm::tm_core::target_type::cfw_dex;
        auto s = app_settings();
        write_targets(s, {ps3});
    }
    ~desk() { forget(); }
    static void forget() {
        auto s = app_settings();
        write_targets(s, {});
        QSettings().remove(QStringLiteral("debugger/target"));
    }
};

// like main()
struct debugger {
    debugger_window     w;
    std::optional<bool> stays;
    QString             why;

    debugger(const desk& d, const target_record& target, const startup_request& startup = {}) : w(d.backend, target, startup) {
        QObject::connect(&w, &debugger_window::start_decided, &w, [this](bool on, const QString& text) { stays = on; why = text; if (on) w.show(); });
    }
    bool says(const char* text) const {
        for (auto* l : w.findChildren<QLabel*>()) if (l->text().contains(QLatin1String(text))) return true;
        return false;
    }
    QToolButton* button(const char* text) const {
        for (auto* b : w.findChildren<QToolButton*>()) if (b->text() == QLatin1String(text)) return b;
        return nullptr;
    }
    bool is_attached() const { return wait_for([&] { return button("Load...")->isEnabled(); }, 5000); }
    bool lists(const QString& text) const {
        for (auto* t : w.findChildren<QTreeWidget*>()) if (!t->findItems(text, Qt::MatchContains, 0).isEmpty()) return true;
        return false;
    }
};

struct answer {
    QTimer  timer;
    int     asked = 0;
    QString text;
    explicit answer(const char* press) {
        QObject::connect(&timer, &QTimer::timeout, [this, press] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box) return;
            ++asked;
            text = box->text();
            for (auto* b : box->buttons()) if (b->text().remove(QLatin1Char('&')) == QLatin1String(press)) { b->click(); return; }
            box->reject();
        });
        timer.start(10);
    }
};

startup_request waits_for(const char* name) {
    startup_request r;
    r.attach_to.emplace();
    r.attach_to->name = QString::fromLatin1(name);
    return r;
}

// another program on the session server, which does not react to what it is asked
struct silent_client {
    rpc_client rpc;
    explicit silent_client(const desk& d) {
        REQUIRE(rpc.connect_tcp(d.backend.host, d.backend.port));
        rpc.call(QStringLiteral("target.open"), {{"id", d.ps3.id}, {"name", d.ps3.name}, {"host", d.ps3.host}, {"port", d.ps3.port}, {"type", "PS3_DBG_DEX"}});
    }
    bool claims() {
        bool done = false;
        rpc.call(QStringLiteral("debug.claim"), {{"target", "a"}, {"id", "silent"}, {"take", true}}, [&](bool ok, const QJsonObject& r, const QString&) { done = ok && r.value("claimed").toBool(); });
        return wait_for([&] { return done; }, 2000);
    }
};

void settle(int ms = 200) { wait_for([] { return false; }, ms); }

} // namespace

TEST_CASE("a second debugger shows the first one instead", "[one_debugger]") {
    ensure_app();
    desk d;
    answer never("Cancel");
    const bool named = GENERATE(false, true);
    debugger first(d, d.ps3);
    CHECK(first.w.is_deciding());
    CHECK_FALSE(first.w.isVisible());
    REQUIRE(first.is_attached());
    CHECK(first.stays == true);
    first.w.showMinimized();
    settle();

    debugger second(d, named ? d.ps3 : target_record{});
    REQUIRE(wait_for([&] { return second.stays.has_value(); }, 5000));
    CHECK(second.stays == false);
    CHECK_FALSE(second.w.isVisible());
    CHECK(second.why == "PS3Dev is already being debugged, showing that window");
    CHECK(wait_for([&] { return !first.w.isMinimized(); }, 2000));
    CHECK(first.button("Load...")->isEnabled());
    CHECK(d.console.connections == 1);
    CHECK(never.asked == 0);
}

TEST_CASE("the last console is debugged already, and another one is open", "[one_debugger]") {
    ensure_app();
    desk d;
    fake::fake_dex other;
    auto ps3b = d.ps3;
    ps3b.id   = QStringLiteral("b");
    ps3b.name = QStringLiteral("Second");
    ps3b.port = other.port;
    { auto s = app_settings(); write_targets(s, {d.ps3, ps3b}); }
    debugger first(d, d.ps3), second(d, ps3b);   // one window for each
    REQUIRE(first.is_attached());
    REQUIRE(second.is_attached());
    CHECK(second.stays == true);

    QSettings().setValue(QStringLiteral("debugger/target/id"), "a");
    QSettings().setValue(QStringLiteral("debugger/target/host"), d.ps3.host);
    QSettings().setValue(QStringLiteral("debugger/target/port"), d.ps3.port);
    QSettings().setValue(QStringLiteral("debugger/target/type"), "PS3_DBG_DEX");
    debugger third(d, {});
    REQUIRE(wait_for([&] { return third.stays.has_value(); }, 5000));
    CHECK(third.stays == false);
}

TEST_CASE("a second debugger with something to do asks", "[one_debugger]") {
    ensure_app();
    desk d;
    d.console.program_runs = true;
    debugger first(d, d.ps3);
    REQUIRE(first.is_attached());
    REQUIRE(wait_for([&] { return first.says("attached to pid 0x1000500"); }, 5000));

    SECTION("show the other one") {
        answer a("Show That Window");
        debugger second(d, d.ps3, waits_for("running"));
        REQUIRE(wait_for([&] { return second.stays.has_value(); }, 5000));
        CHECK(second.stays == false);
        CHECK(a.asked == 1);
        CHECK(a.text.contains("PS3Dev is already being debugged"));
        CHECK(first.says("attached to pid 0x1000500"));
    }
    SECTION("cancel") {
        answer a("Cancel");
        debugger second(d, d.ps3, waits_for("running"));
        REQUIRE(wait_for([&] { return second.stays.has_value(); }, 5000));
        CHECK(second.stays == false);
        CHECK(first.says("attached to pid 0x1000500"));
    }
    SECTION("take over") {
        // a breakpoint of the first one
        auto* session = first.w.findChild<session_api*>();
        REQUIRE(session);
        session->debug_set_breakpoint(0x10200);
        REQUIRE(wait_for([&] { return d.console.trap_at == 0x10200; }, 3000));
        settle();
        answer a("Take Over");
        debugger second(d, d.ps3, waits_for("running"));
        REQUIRE(second.is_attached());
        CHECK(second.stays == true);
        CHECK(second.w.isVisible());
        CHECK(wait_for([&] { return first.says("another debugger has taken over PS3Dev"); }, 2000));
        CHECK_FALSE(first.button("Load...")->isEnabled());
        CHECK(first.button("Attach")->isEnabled());
        CHECK(wait_for([&] { return second.says("attached to pid 0x1000500"); }, 3000));
        CHECK(wait_for([&] { return second.lists("10200"); }, 3000));
        settle();
        CHECK(first.w.close());   // and that changes nothing either
        settle();
        CHECK(d.console.trap_at == 0x10200);
        CHECK(d.console.program_runs);
        CHECK(d.console.connections == 1);
        CHECK(second.button("Load...")->isEnabled());
    }
}

TEST_CASE("a console that another window debugs is not just selected", "[one_debugger]") {
    ensure_app();
    desk d;
    auto spare = d.ps3;
    spare.id   = QStringLiteral("spare");
    spare.name = QStringLiteral("Spare");
    spare.port = 9;
    { auto s = app_settings(); write_targets(s, {d.ps3, spare}); }
    debugger second(d, {});
    REQUIRE(wait_for([&] { return second.stays.has_value(); }, 5000));
    CHECK(second.stays == true);
    debugger first(d, d.ps3);
    REQUIRE(first.is_attached());

    const auto pick = [&](const char* name) {
        QMenu *tools = nullptr, *menu = nullptr;
        for (auto* m : second.w.findChildren<QMenu*>()) {
            if (m->title() == "&Tools") tools = m;
            if (m->title() == "Select &Target") menu = m;
        }
        REQUIRE(tools);
        REQUIRE(menu);
        emit tools->aboutToShow();
        settle();
        for (auto* a : menu->actions()) if (a->text().startsWith(QLatin1String(name))) { a->trigger(); return; }
        FAIL("not in the menu");
    };
    SECTION("a free one") {
        answer a("Cancel");
        pick("Spare");
        CHECK(a.asked == 0);
        CHECK(second.w.windowTitle() == "OpenTM Debugger - Spare");
    }
    SECTION("cancel") {
        answer a("Cancel");
        pick("PS3Dev");
        CHECK(a.asked == 1);
        CHECK(second.w.windowTitle() == "OpenTM Debugger");
    }
    SECTION("show") {
        first.w.showMinimized();
        settle();
        answer a("Show That Window");
        pick("PS3Dev");
        CHECK(a.asked == 1);
        CHECK(wait_for([&] { return !first.w.isMinimized(); }, 2000));
        CHECK(second.w.windowTitle() == "OpenTM Debugger");
        CHECK(first.button("Load...")->isEnabled());
    }
    SECTION("take over") {
        answer a("Take Over");
        pick("PS3Dev");
        CHECK(a.asked == 1);
        CHECK(second.is_attached());
        CHECK(wait_for([&] { return first.says("another debugger has taken over"); }, 2000));
        // and back, with the button this time
        first.button("Attach")->click();
        CHECK(first.is_attached());
        CHECK(a.asked == 2);
        CHECK(wait_for([&] { return second.says("another debugger has taken over"); }, 2000));
    }
}

TEST_CASE("a console is free again once its debugger has let go", "[one_debugger]") {
    ensure_app();
    desk d;
    answer keep("Keep Connection");
    auto first = std::make_unique<debugger>(d, d.ps3);
    REQUIRE(first->is_attached());
    if (GENERATE(false, true)) first.reset();
    else {
        first->button("Detach")->click();
        REQUIRE(wait_for([&] { return first->button("Attach")->isEnabled(); }, 5000));
    }
    settle();
    debugger second(d, d.ps3);
    CHECK(second.is_attached());
    CHECK(second.stays == true);
}

TEST_CASE("a debugger attaches again to its own console without a question", "[one_debugger]") {
    ensure_app();
    desk d;
    answer never("Cancel");
    debugger one(d, d.ps3);
    REQUIRE(one.is_attached());
    d.console.sock->disconnectFromHost();
    REQUIRE(wait_for([&] { return one.button("Attach")->isEnabled(); }, 5000));
    one.button("Attach")->click();
    CHECK(one.is_attached());
    CHECK(never.asked == 0);
}

TEST_CASE("the first debugger does not respond", "[one_debugger]") {
    ensure_app();
    desk d;
    silent_client first(d);
    REQUIRE(first.claims());
    SECTION("cancel") {
        answer a("Cancel");
        debugger second(d, d.ps3);
        REQUIRE(wait_for([&] { return second.stays.has_value(); }, 6000));
        CHECK(second.stays == false);
        CHECK(second.why.isEmpty());
        CHECK(a.asked == 1);
        CHECK(a.text.contains("does not respond"));
    }
    SECTION("take over") {
        answer a("Take Over");
        debugger second(d, d.ps3);
        REQUIRE(wait_for([&] { return second.stays.has_value(); }, 6000));
        CHECK(second.stays == true);
        CHECK(second.is_attached());
        CHECK(a.asked == 1);
    }
}

TEST_CASE("someone else comes while a debugger asks about closing", "[one_debugger]") {
    ensure_app();
    desk d;
    d.backend.start_server = [&d](QString*) { return d.backend.port; };
    debugger first(d, d.ps3);
    REQUIRE(first.is_attached());

    enum { nobody, takes_over, joins };
    const int comes = GENERATE(as<int>{}, nobody, takes_over, joins);
    std::unique_ptr<silent_client> other;
    int asked = 0;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!box) return;
        timer.stop();
        ++asked;
        if (comes != nobody) other = std::make_unique<silent_client>(d);
        if (comes == takes_over) CHECK(other->claims());
        settle();
        for (auto* b : box->buttons()) if (b->text().remove(QLatin1Char('&')) == QLatin1String("Disconnect and Exit")) { b->click(); return; }
        box->reject();
        FAIL_CHECK("no such button");
    });
    timer.start(10);
    first.w.close();
    CHECK(wait_for([&] { return !first.w.isVisible(); }, 5000));
    CHECK(asked == 1);
    CHECK(first.w.ends_background() == (comes == nobody));
    settle();
    const bool connected = d.console.sock && d.console.sock->state() == QAbstractSocket::ConnectedState;
    CHECK(connected == (comes != nobody));
}
