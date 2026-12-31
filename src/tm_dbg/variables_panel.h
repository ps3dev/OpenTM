#pragma once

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
#include <vector>

class QLabel;
class QMenu;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

namespace opentm::tm_ui {

// The arguments and local variables of the function the program has stopped in. It asks for the memory it
// needs, and shows the values once all of it is there: old and new ones are never mixed.
class variables_panel : public QWidget {
    Q_OBJECT
public:
    explicit variables_panel(QWidget* parent = nullptr);

    void load_program(const QString& path);
    void clear_program();

    // The program has stopped again, so what is different from now on is marked as changed. show_frame() follows.
    void on_new_stop() { is_new_stop_ = true; }
    void show_frame(const opentm::tm_core::dbgp::ppu_registers& registers, std::optional<quint64> frame_size);
    // running, or the thread cannot be read
    void set_waiting();
    void forget();   // another process, or none

    // nothing is read while nobody can see it
    void set_on_screen(bool on);

    // True if this panel had asked for it. Others can wait for the same address, which only the size tells apart.
    bool take_memory(quint64 address, const QByteArray& bytes, bool others_wait);
    bool take_failure(quint64 address, bool others_wait);

    QTreeWidget* view() const { return view_; }
    QString      note() const;
    QMenu*       menu_for(QTreeWidgetItem* item);   // the caller deletes it

signals:
    void memory_requested(quint64 address, quint32 length);

private:
    struct request { quint32 length = 0; unsigned stop = 0; };   // stop 0: too late

    void refresh();
    void fetch();
    void ask(quint64 address, quint32 length);
    void page_failed(quint64 page);
    void after_answer();
    bool read(std::uint64_t address, std::span<std::byte> bytes);
    void show_rows(const std::vector<opentm::tm_core::variable_row>& rows);
    void fill(QTreeWidgetItem* parent, const std::vector<opentm::tm_core::variable_row>& rows);
    void set_note(const QString& text);
    void clear_rows();

    QLabel*      note_ = nullptr;
    QTreeWidget* view_ = nullptr;
    QTimer*      dim_  = nullptr;       // most steps are over before anybody could see it
    QTimer*      give_up_ = nullptr;    // an answer that never comes

    opentm::tm_core::debug_info info_;
    bool    has_program_ = false;
    bool    on_screen_   = false;
    bool    is_new_stop_ = true;

    std::optional<opentm::tm_core::dbgp::ppu_registers> registers_;
    std::optional<quint64> frame_size_;
    bool     is_stale_ = false;    // there is more to show than is shown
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
