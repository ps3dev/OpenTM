#pragma once

#include <tm_core/call_frames.h>
#include <tm_core/dbgp_codec.h>
#include <tm_core/debug_info.h>
#include <tm_core/variable_rows.h>

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QWidget>

#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

class QLabel;
class QMenu;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

namespace opentm::tm_ui {

// The arguments and local variables of the function the program has stopped in, or of one further up in the call
// stack, and the global variables of its source file. It asks for the memory it needs, and shows the values once all of it is there: old and new ones are never mixed.
class variables_panel : public QWidget {
    Q_OBJECT
public:
    explicit variables_panel(QWidget* parent = nullptr);

    void load_program(const QString& path);
    void clear_program();

    // The program has stopped again, so what is different from now on is marked as changed. show_frame() follows.
    void on_new_stop() { is_new_stop_ = true; }
    void show_frame(const opentm::tm_core::dbgp::ppu_registers& registers, std::optional<quint64> frame_size);
    // Another function of the call stack: level 0 is where the program is, and scope is one of functions_at() there.
    // address is the one it goes on at. The next stop is shown at level 0 again.
    void select(std::size_t level, std::size_t scope, quint64 address);
    std::pair<std::size_t, std::size_t> selected() const { return {level_, scope_}; }
    std::vector<opentm::tm_core::debug_scope> functions_at(quint64 address) const { return info_.functions_at(address); }
    // running, or the thread cannot be read
    void set_waiting();
    void forget();   // another process, or none

    // nothing is read while nobody can see it
    void set_on_screen(bool on);

    // True if this panel had asked for it. Others can wait for the same address, which only the size tells apart.
    bool take_memory(quint64 address, const QByteArray& bytes, bool others_wait);
    bool take_failure(quint64 address, bool others_wait);
    // What somebody else has read at this stop, so that it is not read again.
    void add_memory(quint64 address, const QByteArray& bytes);

    QTreeWidget* view() const { return view_; }
    QString      note() const;
    QMenu*       menu_for(QTreeWidgetItem* item);   // the caller deletes it

signals:
    void memory_requested(quint64 address, quint32 length);

private:
    struct request { quint32 length = 0; unsigned stop = 0; };   // stop 0: given up

    void refresh();
    void fetch();
    void ask(quint64 address, quint32 length);
    void page_failed(quint64 page);
    void after_answer();
    void give_up();
    std::optional<request> take_request(quint64 address, bool others_wait, quint32 size);
    bool read(std::uint64_t address, std::span<std::byte> bytes);
    void show_rows(const std::vector<opentm::tm_core::variable_row>& rows);
    void fill(QTreeWidgetItem* parent, const std::vector<opentm::tm_core::variable_row>& rows);
    void set_note(const QString& text);
    std::string value_key(const std::string& key) const;
    void clear_rows();

    QLabel*      note_ = nullptr;
    QTreeWidget* view_ = nullptr;
    QTimer*      dim_  = nullptr;       // most steps are over before anybody could see it
    QTimer*      give_up_ = nullptr;    // an answer that never comes

    opentm::tm_core::debug_info      info_;
    opentm::tm_core::call_frame_info calls_;
    bool    has_program_ = false;
    bool    on_screen_   = false;
    bool    is_new_stop_ = true;

    std::optional<opentm::tm_core::dbgp::ppu_registers> registers_;
    std::optional<quint64> frame_size_;
    std::size_t level_ = 0, scope_ = 0;
    quint64     address_ = 0;  // of that function, unless it is where the program is
    std::string frame_key_;    // tells the frames of a function that calls itself apart
    bool     is_stale_ = false;    // there is more to show than is shown
    bool     asked_again_ = false; // at this stop, for what has not been answered
    unsigned stop_     = 0;        // counts them, so that a late answer is not taken for a new one

    // the memory of this stop, in pieces of page_size
    QHash<quint64, QByteArray> pages_;
    QSet<quint64>              bad_pages_, wanted_, on_the_way_;
    QHash<quint64, QList<request>> requests_;   // by address, in the order they were sent

    std::set<std::string>              opened_, hexadecimal_;
    std::map<std::string, std::string> before_, now_;   // values, by the key of the row
    std::optional<quint64>             thread_;         // that they are from
};

} // namespace opentm::tm_ui
