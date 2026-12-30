#include "single_instance.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QThread>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#endif

namespace opentm::tm_launch {

namespace {

// the process at the other end, 0 = the system does not tell
qint64 peer_process(const QLocalSocket& s) {
#if defined(Q_OS_WIN)
    ULONG pid = 0;
    return GetNamedPipeServerProcessId(reinterpret_cast<HANDLE>(s.socketDescriptor()), &pid) ? static_cast<qint64>(pid) : 0;
#elif defined(Q_OS_LINUX)
    ucred who{};
    socklen_t size = sizeof who;
    return ::getsockopt(static_cast<int>(s.socketDescriptor()), SOL_SOCKET, SO_PEERCRED, &who, &size) == 0 ? who.pid : 0;
#elif defined(Q_OS_MACOS)
    pid_t pid = 0;
    socklen_t size = sizeof pid;
    return ::getsockopt(static_cast<int>(s.socketDescriptor()), SOL_LOCAL, LOCAL_PEERPID, &pid, &size) == 0 ? pid : 0;
#else
    Q_UNUSED(s);
    return 0;
#endif
}

bool end_process(qint64 pid) {
#ifdef Q_OS_WIN
    const HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!process) return false;
    const bool ok = TerminateProcess(process, 1);
    CloseHandle(process);
    return ok;
#else
    return ::kill(static_cast<pid_t>(pid), SIGKILL) == 0;   // one that hangs may not react to anything less
#endif
}

} // namespace

single_instance::single_instance(QObject* parent) : QObject(parent) {}
single_instance::~single_instance() = default;

QString single_instance::qualified(const QString& key) {
    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty()) user = qEnvironmentVariable("USERNAME");
    if (user.isEmpty()) user = QStringLiteral("default");
    user.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]")), QStringLiteral("_")); //let's hope this works on all three OSes
    return QStringLiteral("%1-%2").arg(key, user);
}

bool single_instance::acquire(const QString& key) {
    const auto name = qualified(key);
    {
        QLocalSocket probe;
        probe.connectToServer(name);
        if (probe.waitForConnected(500)) return false;
    }
    QLocalServer::removeServer(name);

    server_ = new QLocalServer(this);
    if (!server_->listen(name)) {
        delete server_;
        server_ = nullptr;
        return false;
    }
    connect(server_, &QLocalServer::newConnection, this, &single_instance::on_new_connection);
    return true;
}

void single_instance::on_new_connection() {
    while (auto* peer = server_->nextPendingConnection()) {
        connect(peer, &QLocalSocket::readyRead, this, [this, peer] {
            while (peer->canReadLine()) {
                const auto line = peer->readLine().trimmed();
                if (line.isEmpty()) continue;
                emit request_received(line, peer);
                peer->flush();
                peer->disconnectFromServer();
            }
        });
        connect(peer, &QLocalSocket::disconnected, peer, &QObject::deleteLater);
    }
}

bool single_instance::is_taken(const QString& key) {
    QLocalSocket s;
    s.connectToServer(qualified(key));
    return s.waitForConnected(500);
}

bool single_instance::end_owner(const QString& key, int timeout_ms) {
    {
        QLocalSocket s;
        s.connectToServer(qualified(key));
        if (!s.waitForConnected(500)) return true;
        const auto pid = peer_process(s);
        if (pid <= 1 || pid == QCoreApplication::applicationPid() || !end_process(pid)) return false;
    }
    QDeadlineTimer deadline(timeout_ms);
    while (is_taken(key)) {
        if (deadline.hasExpired()) return false;
        QThread::msleep(50);
    }
    return true;
}

QByteArray single_instance::request(const QString& key, const QByteArray& line, int timeout_ms)
{
    QLocalSocket s;
    s.connectToServer(qualified(key));
    if (!s.waitForConnected(timeout_ms)) return {};

    s.write(line.trimmed());
    s.write("\n");
    if (!s.waitForBytesWritten(timeout_ms)) return {};

    QByteArray reply;
    while (!reply.contains('\n')) {
        if (!s.waitForReadyRead(timeout_ms)) break;
        reply += s.readAll();
    }
    return reply.trimmed();
}

} // namespace opentm::tm_launch
