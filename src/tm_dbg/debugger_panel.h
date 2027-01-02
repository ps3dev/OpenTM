#pragma once

#include <tm_core/dbgp_codec.h>
#include <tm_core/ppc_disasm.h>
#include <tm_core/ppc_stack.h>
#include <tm_core/elf_symbols.h>
#include <tm_core/dwarf_line.h>
#include <tm_core/source_lookup.h>
#include <tm_core/spu_programs.h>
#include <tm_core/line_step.h>

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QWidget>

#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

class QAction;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QToolButton;
class QTableWidget;
class QTabWidget;
class QTimer;
class QToolBar;
class QTreeWidget;
class QTreeWidgetItem;

namespace opentm::tm_ui {

class source_panel;
class variables_panel;
class console_panel;

class debugger_panel : public QWidget {
    Q_OBJECT
public:
    explicit debugger_panel(QWidget* parent = nullptr);
    struct pane_spec {
        QString  title;
        QString  id;
        QWidget* body = nullptr;
    };
    const QList<pane_spec>& panes() const { return panes_; }
    console_panel* tty() const { return tty_; }
    variables_panel* variables() const { return variables_; }
    QToolBar* run_toolbar() const { return toolbar_; }
    // the pane with the disassembly has come into view
    void on_disassembly_shown();
    void on_code_panes_changed() { refresh_breakpoint_button(); }   // the source or the disassembly is shown or hidden

    void append_log_line(const QString& line);
    bool load_symbols(const QString& path, QString* error = nullptr);
    bool has_symbols() const { return !symbols_.empty(); }
    void clear_symbols();

    void set_supported(bool on, const QString& why = {});
    // for the next process: go on to main() as soon as it can be resumed
    void set_run_to_main(bool on) { run_to_main_ = on; }

public slots:
    void on_threads_ready(std::uint32_t pid, QList<opentm::tm_core::dbgp::ppu_thread_info> threads);
    void on_modules_ready(std::uint32_t pid, QList<opentm::tm_core::dbgp::prx_info> modules);
    void on_spu_groups_ready(QList<opentm::tm_core::dbgp::spu_group_info> groups);
    void on_spu_registers_ready(quint32 thread_id, opentm::tm_core::dbgp::spu_registers regs);
    void on_local_store_ready(quint32 thread_id, quint32 address, QByteArray data, quint32 status);
    void on_process_ready(quint32 pid, opentm::tm_core::dbgp::process_info info);
    void on_memory_ready(quint64 address, QByteArray data);
    void on_memory_read_failed(quint64 address, quint32 status);
    void on_registers_ready(quint64 thread_id, opentm::tm_core::dbgp::ppu_registers regs);
    void on_breakpoint_added(quint64 address, quint32 status);
    void on_breakpoint_removed(quint64 address, quint32 status);
    void on_watchpoint_changed(quint64 address, quint32 mode, quint32 status);
    void on_thread_stopped(quint64 thread_id, quint64 address, quint32 reason);
    void on_running_changed(bool running);
    void on_halt_finished(quint32 status);
    void on_session_invalidated();
    void on_process_changed(quint32 pid);
    void release_process();

signals:
    void log_message(QString line);
    void memory_requested(quint64 address, quint32 length);
    void memory_write_requested(quint64 address, QByteArray data);
    void registers_requested(quint64 thread_id);
    void gpr_write_requested(quint64 thread_id, unsigned index, quint64 value);
    void breakpoint_add_requested(quint64 address);
    void breakpoint_clear_requested(quint64 address);
    void watchpoint_set_requested(quint64 address, quint32 mode);
    void watchpoint_clear_requested();
    void resume_requested(QList<quint64> thread_ids);
    void halt_requested(QList<quint64> thread_ids);
    void step_requested(quint64 thread_id, QList<quint64> addresses, QList<quint64> others);
    void threads_requested(std::uint32_t pid);
    void modules_requested(std::uint32_t pid);
    void thread_list_refresh_requested();
    void disassembly_requested();
    void spu_groups_requested();
    void spu_halt_requested(quint32 group);
    void spu_resume_requested(quint32 group);
    void spu_registers_requested(quint32 thread_id);
    void local_store_requested(quint32 thread_id, quint32 address, quint32 length);

private:
    void build_ui();
    void add_pane(const QString& title, const QString& id, QWidget* body);
    void refresh_actions();
    void refresh_breakpoint_button();
    void go_to_address();
    void show_code_at(quint64 address, quint64 source_address = 0);
    void show_source_at(quint64 address);
    void refresh_source();
    void toggle_breakpoint_at_line(const QString& file, int line);
    void start_run_to_main();
    void end_run_to_main();
    void request_disassembly(quint64 address);
    void toggle_breakpoint_here();
    void toggle_breakpoint();
    bool disassembly_on_screen() const;
    bool source_on_screen() const;
    void step_into();
    void step_over();
    void step_out();
    bool by_line() const;
    void step_line(opentm::tm_core::line_stepper::mode mode);
    void do_step(const opentm::tm_core::line_stepper::action& next);
    void end_step();
    opentm::tm_core::step_registers step_registers_now() const;
    void do_resume();
    void do_halt();
    void edit_register(int row, int column);
    void thread_selected();
    void refresh_breakpoints();
    void remove_selected_breakpoint();
    void remove_all_breakpoints();
    void clear_typed_breakpoint();
    void set_typed_watchpoint();
    void breakpoint_activated();
    void request_callstack();
    void show_variables();
    void follow_callstack();
    void take_stack(quint64 address, const QByteArray& bytes);
    void show_callstack(const opentm::tm_core::stack_walk& walk);
    void forget_stack();
    void add_stack(quint64 address, const QByteArray& bytes);
    void give_up_stack();
    bool stack_waits_for(quint64 address) const;
    quint64 end_of_stack() const;
    void stack_frame_activated();
    void go_to_memory();
    void show_memory(quint64 address, const QByteArray& data, int digits = 16);
    void show_registers(const opentm::tm_core::dbgp::ppu_registers& regs);
    void put_vector_register(int row, const QString& name, const std::array<std::uint64_t, 2>& value);
    void show_spu_groups();
    void clear_memory();
    void select_spu_thread(quint32 thread_id);
    void select_ppu_row();
    void show_ppu_threads_running(bool running);
    void leave_spu_thread();
    void read_spu_thread();
    void ask_for_spu_program();
    void take_spu_code(quint32 thread_id, const QByteArray& local_store);
    void show_spu_source();
    const opentm::tm_core::spu_program* spu_program_of(quint32 thread_id) const;
    const opentm::tm_core::spu_program* spu_program_with(const QString& file) const;
    void toggle_spu_group();
    void refresh_spu_button();
    const opentm::tm_core::dbgp::spu_group_info* spu_group_of(quint32 thread_id) const;
    void redraw_disassembly();
    quint64 selected_address() const;
    QList<quint64> process_threads() const;
    QString symbol_for(quint64 address) const;
    QString source_for(quint64 address, bool full_path = false) const;
    std::optional<quint64> step_destination(quint64 pc, bool over) const;

    opentm::tm_core::ppc_disassembler disasm_;
    opentm::tm_core::symbol_table     symbols_;
    opentm::tm_core::line_table       lines_;
    opentm::tm_core::source_index     sources_;
    std::vector<opentm::tm_core::spu_program> spu_programs_;   // that are in the same file
    QHash<quint32, qsizetype> spu_program_of_;     // the index of the one that an SPU thread runs
    std::optional<std::pair<quint32, quint32>> spu_code_asked_;   // thread and length of what is read to find that out
    std::optional<quint32> spu_pc_;                // of spu_thread_, while it stands
    std::optional<quint32> spu_shown_pc_;          // what the Source pane was last sent to
    opentm::tm_core::code_image       program_code_;
    // while a step by line is on its way; it stops in between without showing that
    std::optional<opentm::tm_core::line_stepper> stepper_;
    quint64 step_thread_ = 0;
    quint64 step_read_   = 0;
    bool    step_wants_registers_ = false;
    int     step_runs_   = 0;

    quint64                              code_base_ = 0;
    QByteArray                           code_;
    std::vector<opentm::tm_core::ppc_insn> insns_;

    quint64 pc_        = 0;
    quint64 thread_id_ = 0;
    bool    running_   = false;
    bool    stopped_   = false;
    bool    supported_ = true;
    QSet<quint64> breakpoints_;
    quint64 watch_address_ = 0;
    quint32 watch_mode_ = 0;   // 0 = none
    QList<quint64> all_threads_;
    QList<opentm::tm_core::dbgp::spu_group_info> spu_groups_;
    quint32 spu_thread_ = 0;     // whose registers are shown, instead of those of thread_id_
    quint32 spu_group_  = 0;     // the selected one, or that of the selected SPU thread
    std::optional<std::pair<quint32, quint32>> store_asked_;   // thread and address of what the Memory pane waits for
    std::optional<std::pair<quint32, quint32>> store_shown_;   // and of what it has
    QSet<quint32> closed_groups_;   // the user has collapsed them
    bool    auto_halted_ = false;
    int     halt_settle_retries_ = 0;
    quint64 reported_thread_ = 0;
    std::uint32_t reported_state_ = 0xffffffffu;

    opentm::tm_core::dbgp::ppu_registers regs_{};
    quint32 last_read_status_ = 0;
    QHash<quint64, QList<unsigned>> stack_requests_;   // by address, and for which stop each one was, 0 if given up
    QHash<quint64, QByteArray> stack_pages_;   // what is known of the stack at this stop
    std::optional<quint64> stack_asked_;       // the walk goes on when this page is there
    opentm::tm_core::stack_frame stack_at_;    // where the walk has started
    quint64  stack_thread_ = 0;
    unsigned stack_stop_   = 1;
    bool     stack_asked_again_ = false;   // at this stop, for what has not been answered
    QTimer*  stack_give_up_ = nullptr;     // an answer that never comes
    QSet<quint64> memory_requests_;
    std::optional<opentm::tm_core::ppc_insn> pc_insn_;
    quint64 focus_address_ = 0;
    bool    scroll_when_shown_ = false;   // the disassembly changed while it was hidden
    quint64 step_from_ = 0;
    bool    run_to_main_ = false;
    quint64 main_breakpoint_ = 0;   // ours, gone once the program stops
    bool    main_started_ = false;

    bool                                 have_regs_ = false;

    QLineEdit*      address_edit_ = nullptr;
    QTreeWidget*    code_view_    = nullptr;
    source_panel*   source_       = nullptr;
    variables_panel* variables_   = nullptr;
    QTableWidget*   regs_view_    = nullptr;
    QTreeWidget*    threads_view_ = nullptr;
    QTreeWidget*    modules_view_ = nullptr;
    QTreeWidget*    process_view_ = nullptr;
    QTreeWidget*    stack_view_   = nullptr;
    QTreeWidget*    memory_view_  = nullptr;
    QTreeWidget*    bp_view_      = nullptr;
    QLineEdit*      bp_edit_      = nullptr;
    QLineEdit*      watch_edit_   = nullptr;
    QComboBox*      watch_access_ = nullptr;
    QLineEdit*      memory_edit_  = nullptr;
    QComboBox*      memory_of_    = nullptr;   // 0 = main memory, or the SPU thread
    QPushButton*    spu_btn_      = nullptr;
    QLabel*         status_       = nullptr;
    QToolButton*    resume_btn_   = nullptr;
    QToolButton*    halt_btn_     = nullptr;
    QToolButton*    step_into_btn_ = nullptr;
    QToolButton*    step_out_btn_  = nullptr;
    QComboBox*      step_by_       = nullptr;
    QToolButton*    step_over_btn_ = nullptr;
    QToolButton*    bp_btn_        = nullptr;
    QPlainTextEdit* log_view_      = nullptr;
    QList<pane_spec> panes_;
    console_panel*   tty_ = nullptr;
    QToolBar*        toolbar_ = nullptr;
};

} // namespace opentm::tm_ui
