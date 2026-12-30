#include "fake_dex.h"
#include "qt_app.h"

#include <tm_app/already_running.h>
#include <tm_launch/single_instance.h>

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QDir>
#include <QLocalSocket>
#include <QMessageBox>
#include <QPushButton>
#include <QThread>
#include <QTimer>

#include <functional>
#include <utility>

#ifdef Q_OS_UNIX
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace opentm::tm_ui;
using opentm::tm_launch::single_instance;

namespace {

QString test_key() { return QStringLiteral("opentm-test-%1").arg(QCoreApplication::applicationPid()); }

struct presser {
    QTimer      timer;
    int         asked = 0;
    QStringList texts;
    explicit presser(QStringList buttons, std::function<bool()> when = {}) {
        QObject::connect(&timer, &QTimer::timeout, [this, buttons, when] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box || (when && !when())) return;
            const auto press = buttons.value(asked, QStringLiteral("Cancel"));
            ++asked;
            texts << box->text();
            for (auto* b : box->buttons()) if (b->text().remove(QLatin1Char('&')) == press) { b->click(); return; }
            box->reject();
        });
        timer.start(10);
    }
};

} // namespace

TEST_CASE("the first window of the target manager just starts", "[already_running]") {
    ensure_app();
    single_instance one;
    CHECK(ask_running_window(one, test_key(), 300) == start_result::start);
    CHECK(single_instance::is_taken(test_key()));
}

TEST_CASE("a window that responds is shown", "[already_running]") {
    ensure_app();
    presser never({});
    QByteArray heard;
    // in a thread, as the question waits without an event loop
    QThread thread;
    auto* one = new single_instance;
    one->moveToThread(&thread);
    QObject::connect(&thread, &QThread::finished, one, &QObject::deleteLater);
    QObject::connect(one, &single_instance::request_received, one, [&heard](const QByteArray& line, QLocalSocket* peer) { heard = line; peer->write("ok\n"); });
    thread.start();
    bool acquired = false;
    QMetaObject::invokeMethod(one, [&] { acquired = one->acquire(test_key()); }, Qt::BlockingQueuedConnection);
    single_instance two;
    const auto result = ask_running_window(two, test_key(), 3000);
    thread.quit();
    thread.wait();
    CHECK(acquired);
    CHECK(result == start_result::shown);
    CHECK(heard == "raise");
    CHECK(never.asked == 0);
}

#ifdef Q_OS_UNIX
namespace {

// another process that has the socket and does not answer, or only once it gets SIGUSR1
struct hung_process {
    pid_t pid = -1;
    static void nothing(int) {}
    hung_process() {
        const auto path = QDir(QDir::tempPath()).filePath(single_instance::qualified(test_key())).toLocal8Bit();
        ::unlink(path.constData());
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        REQUIRE(path.size() < qsizetype(sizeof a.sun_path));
        memcpy(a.sun_path, path.constData(), static_cast<size_t>(path.size()));
        pid = ::fork();
        if (pid == 0) {
            const int s = ::socket(AF_UNIX, SOCK_STREAM, 0);
            if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(s, 50) != 0) ::_exit(1);
            ::signal(SIGPIPE, SIG_IGN);
            ::signal(SIGUSR1, nothing);
            ::pause();
            for (;;) {
                const int peer = ::accept(s, nullptr, nullptr);
                char line[64];
                if (peer >= 0 && ::read(peer, line, sizeof line) > 0 && ::write(peer, "ok\n", 3) < 0) {}
                ::close(peer);
            }
        }
        REQUIRE(pid > 0);
        REQUIRE(fake::wait_for([] { return single_instance::is_taken(test_key()); }, 3000));
    }
    void recovers() const { ::kill(pid, SIGUSR1); }
    bool has_ended() {
        if (pid > 0 && ::waitpid(pid, nullptr, WNOHANG) == pid) pid = 0;
        return pid == 0;
    }
    ~hung_process() {
        if (pid > 0) { ::kill(pid, SIGKILL); ::waitpid(pid, nullptr, 0); }
    }
};

} // namespace

TEST_CASE("a window that does not respond can be ended", "[already_running]") {
    ensure_app();
    hung_process hung;
    single_instance two;
    SECTION("cancel") {
        presser p({QStringLiteral("Cancel")});
        CHECK(ask_running_window(two, test_key(), 200) == start_result::cancelled);
        CHECK(p.asked == 1);
        CHECK(p.texts.value(0).contains("does not respond"));
        CHECK_FALSE(hung.has_ended());
    }
    SECTION("it recovers while the question is open") {
        bool told = false;
        presser p({QStringLiteral("End It and Start Again")}, [&] {
            if (!std::exchange(told, true)) hung.recovers();
            return true;
        });
        CHECK(ask_running_window(two, test_key(), 200) == start_result::shown);
        CHECK(p.asked == 1);
        fake::wait_for([] { return false; }, 200);
        CHECK_FALSE(hung.has_ended());
    }
    SECTION("try again, then end it") {
        presser p({QStringLiteral("Try Again"), QStringLiteral("End It and Start Again")});
        CHECK(ask_running_window(two, test_key(), 200) == start_result::start);
        CHECK(p.asked == 2);
        CHECK(fake::wait_for([&] { return hung.has_ended(); }, 2000));
        CHECK(single_instance::is_taken(test_key()));   // by the new one
    }
}
#endif
