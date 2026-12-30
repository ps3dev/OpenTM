#pragma once

#include "startup_request.h"

#include <tm_session/load_options.h>
#include <tm_session/session_api.h>
#include <tm_session/session_factory.h>
#include <tm_session/target_record.h>

#include <QHash>
#include <QList>
#include <QMainWindow>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>
#include <optional>

class QActionGroup;
class QLabel;
class QDockWidget;
class QMenu;
class QPlainTextEdit;
class QTimer;
class QToolBar;
class QToolButton;

namespace opentm::tm_ui {

class debugger_panel;

class debugger_window : public QMainWindow {
    Q_OBJECT
public:
    explicit debugger_window(const session_backend& backend, const target_record& target, const startup_request& startup = {}, QWidget* parent = nullptr);
    ~debugger_window() override;

    void attach();
    // let the process run on and give the console free
    void detach();
    void load_program();
    void reset_console();
    // resume the process rather than leaving it stopped behind 
    void closeEvent(QCloseEvent* e) override;
    // after closing: neither the tray nor the server is needed any more
    bool ends_background() const { return ends_background_; }
    // At the start it is not known yet whether this window is needed: another one may debug the console.
    // Then start_decided tells, with a line for the terminal if there is something to say.
    bool is_deciding() const { return deciding_; }
    // to the front, with the activation token of the desktop if there is one
    void show_in_front(const QString& token);

signals:
    void start_decided(bool stays, const QString& why);

private:
    struct program_to_load {
        QString      path;
        QString      host_file;   // for the symbols, empty if it is on the console
        QString      serve_dir;   // empty = leave as it is
        bool         run_to_main = false;
        load_options options;
    };
    enum class detach_step { none, asking, releasing, disconnecting };
    enum class link_state { none, connecting, up, down };

    void build_ui();
    void build_panes();
    void save_layout();
    void restore_layout();
    void reset_layout();
    static QStringList pane_order();
    void choose_first_target();
    void attach_at_start(bool named);
    // which consoles the session server has open; done gets false if it did not answer
    void ask_open_targets(std::function<void(bool ok)> done);
    void open_session(bool take_over = false);
    // one debugger per console
    enum class other_debugger { show, take_over, cancel };
    bool is_debugged_elsewhere(const target_record& r) const;   // as last heard
    other_debugger ask_about_other(const target_record& r, bool responds = true);
    enum class show_result { shown, no_debugger, no_response };
    void show_other(const QString& handle, std::function<void(show_result)> done);
    void meet_other_debugger(const QString& handle);
    void on_taken_over();
    void choose_target(const target_record& r);
    void decide_start(bool stays, const QString& why = {});
    bool can_attach() const;   // apart from having a target
    void select_target(const target_record& r);
    void ask_for_address();
    void fill_target_menu();
    void show_target();
    void wire_session();
    void drop_session();
    void refresh_buttons();
    bool may_close();
    void begin_detach(bool disconnect_console);
    void finish_release();
    void finish_detach();
    void request_load(const program_to_load& program);   // asks before it ends a running program
    void start_load(const program_to_load& program);
    void load_from_command_line();
    bool is_waiting() const { return startup_.attach_to && pid_ == 0 && ready_ && detach_ == detach_step::none; }
    std::uint32_t running_pid() const { return pid_ != 0 ? pid_ : other_pid_; }
    QString running_name() const;
    void expect_restart(const QString& program);
    void build_reset_button(QToolBar* bar);
    QString reset_choice_text() const;
    void load_symbols_beside(const QString& host_path);
    void ask_for_process_list();
    void try_symbols_for(const QString& kit_path);
    void append_log(const QString& line);
    void set_state(const QString& text);

    session_backend  backend_;
    target_record    target_;      // the selected one, no host = none
    QList<target_record> open_targets_;   // on the session server, as last heard
    QStringList      debugged_;            // handles of those that another debugger has
    const QString    debugger_id_;         // of this one, for the session server
    bool             deciding_ = false;
    bool             asking_server_ = false;
    link_state       link_         = link_state::none;
    session_api*     session_ = nullptr;
    bool             ready_        = false;
    bool             asked_for_processes_ = false;
    std::uint32_t    pid_          = 0;
    startup_request  startup_;             // what is left to do from the command line
    std::uint32_t    other_pid_    = 0;    // what runs while we wait for the program in startup_
    QString          other_path_;
    QTimer*          look_again_   = nullptr;
    detach_step      detach_       = detach_step::none;
    bool             detach_disconnects_ = true;
    bool             closing_         = false;   // asking whether to
    bool             closes_when_detached_ = false;
    bool             ends_background_ = false;
    std::optional<program_to_load> pending_load_;   // until the running process has ended
    bool             restarting_   = false;         // we have reset the console and it is not back yet
    int              restarts_     = 0;
    QString          restarting_for_;               // the program that is loaded then, if any
    QString          self_path_;
    bool             warned_stale_ = false;

    debugger_panel*  panel_    = nullptr;
    QLabel*          state_    = nullptr;
    QLabel*          server_warning_ = nullptr;
    QMenu*           target_menu_ = nullptr;
    QActionGroup*    target_group_ = nullptr;
    QToolButton*     attach_btn_  = nullptr;
    QToolButton*     detach_btn_  = nullptr;
    QToolButton*     load_btn_    = nullptr;
    QToolButton*     reset_btn_   = nullptr;
    int              reset_kind_  = target_record::reset_full_soft;
    int              reset_mode_  = target_record::reset_debug_mode;
    QHash<QString, QDockWidget*> docks_;
};

} // namespace opentm::tm_ui
