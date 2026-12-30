#pragma once

#include <tm_session/target_session.h>

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <utility>

class QIODevice;
class QLocalServer;
class QTcpServer;

namespace opentm::tm_server {

class rpc_server : public QObject {
    Q_OBJECT
public:
    explicit rpc_server(QObject* parent = nullptr);
    ~rpc_server() override;
    void set_allow_mutating(bool on) { allow_mutating_ = on; }
    void set_exit_with_owner(bool on) { exit_with_owner_ = on; }
    bool listen_tcp(quint16 port);
    bool listen_local(const QString& name);
    void announce_shutdown(const QString& reason);

signals:
    void log_message(QString line);

private:
    struct managed {
        opentm::tm_ui::target_session* session = nullptr;
        QString     handle;
        QString     name;
        QStringList tty;
        QIODevice*  debugger = nullptr;   // the client that debugs here
        QString     debugger_id;
        QList<QIODevice*> show_asked_by;  // who waits for it to show its window
        // folders that are served only while these clients are connected, the last one now
        QList<std::pair<QIODevice*, QString>> served_for;
        QString     lasting_dir;   // served again after them
    };

    struct method {
        std::function<QJsonObject(managed*, const QJsonObject&, QString&)> fn;
        bool        mutating      = false;
        bool        needs_target  = false;
        bool        needs_session = false;
        const char* help          = "";
    };

    void register_methods();
    void wire_session_events(managed* m);
    static QJsonObject status_json(const managed* m);

    managed* open_target(const QJsonObject& params, QString& err);
    managed* resolve_target(const QJsonObject& params, QString& err);
    void close_target(const QString& handle);
    static void serve(managed* m, const QString& dir);
    static void serve_for(managed* m, QIODevice* client, const QString& dir);
    void stop_serving_for(QIODevice* client);

    void on_new_tcp_client();
    void on_new_local_client();
    void attach(QIODevice* dev);
    void on_ready_read(QIODevice* dev);
    void handle_line(QIODevice* dev, const QByteArray& line);

    void send(QIODevice* dev, const QJsonObject& obj);
    void send_event(QIODevice* dev, const managed* m, const QString& name, const QJsonObject& params = {});
    // the same, and tells each client whether it asked for this
    void broadcast_reply(const managed* m, const QString& name, QJsonObject params);
    void broadcast_event(const QString& target, const QString& name, const QJsonObject& params);

    QTcpServer*        tcp_   = nullptr;
    QLocalServer*      local_ = nullptr;
    QList<QIODevice*>  clients_;
    QHash<QIODevice*, QByteArray> buffers_;
    QHash<QIODevice*, quint64>    client_ids_;
    quint64                       last_client_id_ = 0;
    QHash<QString, method>        methods_;
    QHash<QString, managed*>      sessions_;
    QIODevice*                    owner_ = nullptr;
    QIODevice*                    current_client_ = nullptr;

    bool allow_mutating_   = false;
    bool exit_with_owner_  = false;
    bool announced_        = false;
    static constexpr int kMaxTtyLines = 5000;
};

} // namespace opentm::tm_server
