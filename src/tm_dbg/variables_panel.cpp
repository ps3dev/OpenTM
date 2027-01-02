#include "variables_panel.h"

#include <QAction>
#include <QClipboard>
#include <QColor>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QSignalBlocker>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cstring>
#include <string_view>

namespace opentm::tm_ui {

namespace {

namespace dbgp = opentm::tm_core::dbgp;
using opentm::tm_core::variable_row;

constexpr quint32 page_size  = 0x100;    // what the console is asked for at a time
constexpr quint32 most_bytes = 0x1000;   // in one request

enum column { col_name = 0, col_value, col_type };
enum role { role_key = Qt::UserRole, role_number };

bool is_global(const std::string& key) { return key.starts_with(opentm::tm_core::global_variables_key); }

std::string key_of(const QTreeWidgetItem* item) { return item->data(col_name, role_key).toString().toStdString(); }

} // namespace

variables_panel::variables_panel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    note_ = new QLabel(this);
    note_->setWordWrap(true);
    note_->setMargin(4);
    layout->addWidget(note_);

    view_ = new QTreeWidget(this);
    view_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    view_->setUniformRowHeights(true);
    view_->setColumnCount(3);
    view_->setHeaderLabels({tr("Name"), tr("Value"), tr("Type")});
    view_->setColumnWidth(col_name, 130);
    view_->setColumnWidth(col_value, 170);
    view_->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(view_, 1);

    dim_ = new QTimer(this);
    dim_->setSingleShot(true);
    dim_->setInterval(300);
    connect(dim_, &QTimer::timeout, view_, [this] { view_->setEnabled(false); });
    give_up_ = new QTimer(this);
    give_up_->setSingleShot(true);
    give_up_->setInterval(5000);
    give_up_->setObjectName(QStringLiteral("variables_give_up"));
    connect(give_up_, &QTimer::timeout, this, &variables_panel::give_up);

    connect(view_, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* item) {
        opened_.insert(key_of(item));
        refresh();
    });
    connect(view_, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem* item) { opened_.erase(key_of(item)); });
    connect(view_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& at) {
        auto* item = view_->itemAt(at);
        if (!item) return;
        auto* menu = menu_for(item);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->popup(view_->viewport()->mapToGlobal(at));
    });
    clear_program();
}

QMenu* variables_panel::menu_for(QTreeWidgetItem* item) {
    auto* menu = new QMenu(this);
    const auto key = key_of(item);
    bool above = false;
    for (const auto* p = item->parent(); p; p = p->parent()) above = above || hexadecimal_.contains(key_of(p));
    auto* hex = menu->addAction(tr("Hexadecimal"));
    hex->setCheckable(true);
    hex->setChecked(above || hexadecimal_.contains(key));
    hex->setEnabled(!above && item->data(col_name, role_number).toBool());
    connect(hex, &QAction::toggled, this, [this, key](bool on) {
        if (on) hexadecimal_.insert(key);
        else    hexadecimal_.erase(key);
        // another text is not another value, also for what is in it
        std::erase_if(before_, [&key](const auto& v) {
            const auto row = std::string_view(v.first).substr(is_global(v.first) ? 0 : v.first.find(' ') + 1);   // see value_key()
            return row == key || row.starts_with(key + '/');
        });
        refresh();
    });
    const auto value = item->text(col_value);
    connect(menu->addAction(tr("Copy Value")), &QAction::triggered, this, [value] { QGuiApplication::clipboard()->setText(value); });
    return menu;
}

QString variables_panel::note() const { return note_->text(); }

void variables_panel::set_note(const QString& text) {
    note_->setText(text);
    note_->setVisible(!text.isEmpty());
}

void variables_panel::clear_rows() {
    const QSignalBlocker quiet(view_);
    view_->clear();
    view_->setEnabled(true);
    dim_->stop();
}

void variables_panel::load_program(const QString& path) {
    clear_program();
    has_program_ = info_.load(path.toStdString());
    calls_.load(path.toStdString());
    set_note(has_program_ ? tr("The variables are shown when the program stops.")
                          : tr("This program does not tell anything about its variables. Build it with -g, in PSL1GHT with 'make DEBUG=1'."));
}

void variables_panel::clear_program() {
    info_  = {};
    calls_ = {};
    has_program_ = false;
    opened_.clear();
    hexadecimal_.clear();
    forget();
    set_note(tr("Load a program that was built with -g to see its variables here."));
}

void variables_panel::forget() {
    requests_.clear();
    on_the_way_.clear();
    wanted_.clear();
    pages_.clear();
    bad_pages_.clear();
    give_up_->stop();
    registers_.reset();
    before_.clear();
    now_.clear();
    thread_.reset();
    is_new_stop_ = true;
    is_stale_    = false;
    ++stop_;
    clear_rows();
    if (has_program_) set_note(tr("The variables are shown when the program stops."));
}

void variables_panel::set_waiting() {
    registers_.reset();
    on_the_way_.clear();
    is_new_stop_ = true;
    is_stale_    = false;
    ++stop_;
    if (view_->topLevelItemCount() != 0 && view_->isEnabled() && !dim_->isActive()) dim_->start();
}

void variables_panel::show_frame(const dbgp::ppu_registers& registers, std::optional<quint64> frame_size) {
    // the registers are often read twice for one stop
    if (!is_new_stop_ && registers_ && registers_->thread_id == registers.thread_id && registers_->pc == registers.pc && registers_->gpr == registers.gpr && registers_->fpr == registers.fpr && registers_->gpr_mask == registers.gpr_mask
        && registers_->vmx == registers.vmx && registers_->vmx_mask == registers.vmx_mask) return;
    // the registers of the last stop are gone when the program has run in between
    const bool other_thread = thread_ && *thread_ != registers.thread_id;
    thread_ = registers.thread_id;
    if (is_new_stop_ && !now_.empty()) before_ = std::exchange(now_, {});
    if (other_thread) {   // only the global variables are the same ones
        std::erase_if(before_, [](const auto& v) { return !is_global(v.first); });
        std::erase_if(now_, [](const auto& v) { return !is_global(v.first); });
    }
    is_new_stop_ = false;
    level_ = scope_ = 0;
    registers_   = registers;
    frame_size_  = frame_size;
    asked_again_ = false;
    ++stop_;
    pages_.clear();
    bad_pages_.clear();
    on_the_way_.clear();
    if (view_->topLevelItemCount() != 0 && view_->isEnabled() && !dim_->isActive()) dim_->start();
    refresh();
}

void variables_panel::select(std::size_t level, std::size_t scope, quint64 address) {
    if (level == level_ && scope == scope_) return;
    level_ = level;
    scope_ = scope;
    address_ = address;
    refresh();
}

// A global variable is the same one in every function.
std::string variables_panel::value_key(const std::string& key) const {
    return is_global(key) ? key : frame_key_ + key;
}

void variables_panel::set_on_screen(bool on) {
    on_screen_ = on;
    if (on && is_stale_) refresh();
}

bool variables_panel::read(std::uint64_t address, std::span<std::byte> bytes) {
    if (bytes.empty()) return true;
    if (address > ~std::uint64_t{0} - (bytes.size() - 1)) return false;
    bool all = true;
    const auto last = address + (bytes.size() - 1);
    for (auto page = address & ~std::uint64_t{page_size - 1};; page += page_size) {
        if (const auto it = pages_.constFind(page); it != pages_.cend()) {
            const auto from = std::max<std::uint64_t>(page, address);
            const auto n    = std::min<std::uint64_t>(page + (page_size - 1), last) - from + 1;
            std::memcpy(bytes.data() + (from - address), it->constData() + (from - page), static_cast<std::size_t>(n));
        } else {
            all = false;
            if (!bad_pages_.contains(page)) wanted_.insert(page);
        }
        if (last - page < page_size) break;
    }
    return all;
}

void variables_panel::refresh() {
    if (!has_program_ || !registers_) return;
    if (!on_screen_) {
        is_stale_ = true;
        return;
    }
    if (!on_the_way_.isEmpty()) return;   // goes on when all of it is there

    const auto& r = *registers_;
    const auto no_debug_info = [this] {
        is_stale_ = false;
        clear_rows();
        set_note(tr("This function was built without -g, so its variables are not known."));
    };
    if (level_ == 0 && !info_.has_function(r.pc)) return no_debug_info();
    wanted_.clear();
    const auto memory = [this](std::uint64_t address, std::span<std::byte> bytes) { return read(address, bytes); };

    opentm::tm_core::frame_state top;
    top.pc = r.pc;
    if (frame_size_ && r.has_gpr(1)) top.cfa = r.gpr[1] + *frame_size_;
    top.register_value = [&r](unsigned number) -> std::optional<std::uint64_t> {
        if (number < dbgp::ppu_gpr_count) return r.has_gpr(number) ? std::optional(r.gpr[number]) : std::nullopt;
        if (number == 65) return r.has_spr(dbgp::spr_lr) ? std::optional(r.lr) : std::nullopt;
        const auto f = number - 32;
        if (number >= 32 && f < dbgp::ppu_fpr_count && ((r.fpr_mask >> f) & 1u) != 0) return r.fpr[f];
        return std::nullopt;
    };
    top.vector_value = [&r](unsigned number) { return r.has_vmx(number) ? std::optional(r.vmx[number]) : std::nullopt; };
    top.memory = [this](std::uint64_t address, unsigned size) -> std::optional<std::uint64_t> {
        std::byte bytes[8];
        const auto used = std::span(bytes).first(std::min<std::size_t>(size, 8));
        if (!read(address, used)) return std::nullopt;
        std::uint64_t v = 0;
        for (const auto b : used) v = (v << 8) | std::to_integer<std::uint64_t>(b);
        return v;
    };
    opentm::tm_core::call_chain chain(calls_, std::move(top));
    const auto* frame = chain.at(level_);
    if (frame && level_ != 0 && frame->pc + 1 != address_) frame = nullptr;   // not the one the call stack shows

    std::vector<variable_row> rows;
    std::string function;
    bool is_described = false;
    if (frame) {
        const auto functions = info_.functions_at(frame->pc);
        is_described = scope_ < functions.size();
        if (is_described) {
            function = functions[scope_].name;
            rows     = opentm::tm_core::variable_rows(info_, *frame, {memory, opened_, hexadecimal_}, scope_);
            if (auto globals = opentm::tm_core::global_variables_row(info_, frame->pc, {memory, opened_, hexadecimal_})) {
                globals->name = tr("Globals").toStdString();
                rows.push_back(std::move(*globals));
            }
        }
    }
    if (!wanted_.isEmpty()) {
        fetch();
        return;
    }
    is_stale_ = false;
    if (!frame) {
        clear_rows();
        set_note(tr("The stack cannot be followed up to this function, so its variables are not known."));
        return;
    }
    if (!is_described) return no_debug_info();
    frame_key_ = std::to_string(frame->cfa.value_or(0)) + ' ';
    show_rows(rows);
    const bool only_globals = std::all_of(rows.begin(), rows.end(), [](const auto& row) { return row.key == opentm::tm_core::global_variables_key; });
    if (level_ != 0 || scope_ != 0) set_note((only_globals ? tr("%1 is further up in the call stack. It has no variables.") : tr("The variables of %1, further up in the call stack:")).arg(QString::fromStdString(function)));
    else set_note(only_globals ? tr("This function has no variables.") : QString());
}

void variables_panel::fetch() {
    auto pages = wanted_.values();
    wanted_.clear();
    std::sort(pages.begin(), pages.end());
    for (const auto page : pages) on_the_way_.insert(page);
    is_stale_ = true;
    give_up_->start();
    // neighbours in one request
    for (qsizetype i = 0; i < pages.size();) {
        qsizetype n = 1;
        while (i + n < pages.size() && pages[i + n] == pages[i] + static_cast<quint64>(n) * page_size && static_cast<quint32>(n) * page_size < most_bytes) ++n;
        ask(pages[i], static_cast<quint32>(n) * page_size);
        i += n;
    }
}

void variables_panel::ask(quint64 address, quint32 length) {
    requests_[address].append({length, stop_});
    emit memory_requested(address, length);
}

// What an answer of this size is for. One that was given up is most likely lost, so its answer is only expected when
// nobody else waits for one.
std::optional<variables_panel::request> variables_panel::take_request(quint64 address, bool others_wait, quint32 size) {
    const auto it = requests_.find(address);
    if (it == requests_.end()) return std::nullopt;
    auto r = std::find_if(it->begin(), it->end(), [&](const request& q) { return q.stop != 0 && size <= q.length && (!others_wait || size == q.length); });
    if (r == it->end() && !others_wait) r = std::find_if(it->begin(), it->end(), [&](const request& q) { return q.stop == 0 && size <= q.length; });
    if (r == it->end()) return std::nullopt;
    const auto out = *r;
    it->erase(r);
    if (it->isEmpty()) requests_.erase(it);
    return out;
}

// An answer has not come. It may be lost, or taken for one of the stop before, so what is missing is asked for once more.
void variables_panel::give_up() {
    for (auto& waiting : requests_) {
        for (auto& r : waiting) r.stop = 0;
    }
    if (on_the_way_.isEmpty()) return;
    const auto missing = std::exchange(on_the_way_, {});
    if (!asked_again_) {
        asked_again_ = true;
        wanted_      = missing;
        fetch();
        return;
    }
    bad_pages_.unite(missing);
    refresh();
}

void variables_panel::add_memory(quint64 address, const QByteArray& bytes) {
    if (!registers_) return;
    for (qsizetype at = 0; at + page_size <= bytes.size(); at += page_size) pages_.insert(address + static_cast<quint64>(at), bytes.mid(at, page_size));
}

bool variables_panel::take_memory(quint64 address, const QByteArray& bytes, bool others_wait) {
    const auto taken = take_request(address, others_wait, static_cast<quint32>(bytes.size()));
    if (!taken) return false;
    const auto r = *taken;
    if (r.stop != stop_) return true;   // too late

    for (quint32 at = 0; at < r.length; at += page_size) {
        const auto page = address + at;
        if (at + page_size <= static_cast<quint32>(bytes.size())) {
            pages_.insert(page, bytes.mid(at, page_size));
            on_the_way_.remove(page);
        } else if (r.length > page_size) {
            ask(page, page_size);   // the answer ends where something cannot be read, but there can be more behind it
        } else {
            page_failed(page);
        }
    }
    after_answer();
    return true;
}

bool variables_panel::take_failure(quint64 address, bool others_wait) {
    if (others_wait) return false;
    const auto taken = take_request(address, false, 0);
    if (!taken) return false;
    const auto r = *taken;
    if (r.stop != stop_) return true;
    if (r.length > page_size) {
        for (quint32 at = 0; at < r.length; at += page_size) ask(address + at, page_size);
    } else {
        page_failed(address);
    }
    after_answer();
    return true;
}

void variables_panel::page_failed(quint64 page) {
    bad_pages_.insert(page);
    on_the_way_.remove(page);
}

void variables_panel::after_answer() {
    if (on_the_way_.isEmpty()) refresh();
}

void variables_panel::show_rows(const std::vector<variable_row>& rows) {
    dim_->stop();
    view_->setEnabled(true);
    const QSignalBlocker quiet(view_);   // what is opened here was opened by the user before
    fill(view_->invisibleRootItem(), rows);
}

// Keeps the items that are there already, and with them the selection and the position.
void variables_panel::fill(QTreeWidgetItem* parent, const std::vector<variable_row>& rows) {
    int at = 0;
    for (const auto& r : rows) {
        const auto key = QString::fromStdString(r.key);
        int same = at;
        while (same < parent->childCount() && parent->child(same)->data(col_name, role_key).toString() != key) ++same;
        QTreeWidgetItem* item = nullptr;
        if (same < parent->childCount()) {
            for (; same > at; --same) delete parent->child(at);
            item = parent->child(at);
        } else {
            item = new QTreeWidgetItem;
            item->setData(col_name, role_key, key);
            parent->insertChild(at, item);
        }
        ++at;

        QString value;
        switch (r.what) {
        case variable_row::state::known:         value = QString::fromStdString(r.value); break;
        case variable_row::state::optimized_out: value = r.at_entry.empty() ? tr("optimized out") : tr("optimized out, was %1 at function entry").arg(QString::fromStdString(r.at_entry)); break;
        case variable_row::state::not_available: value = tr("not available"); break;
        case variable_row::state::not_readable:  value = tr("not readable"); break;
        case variable_row::state::not_valid:     value = tr("not valid"); break;
        }
        const bool is_known = r.what == variable_row::state::known;
        item->setText(col_name, QString::fromStdString(r.name));
        item->setText(col_value, value);
        item->setText(col_type, QString::fromStdString(r.type));
        item->setToolTip(col_name, r.line != 0 ? tr("Line %1").arg(r.line) : QString());
        item->setToolTip(col_value, value.toHtmlEscaped());
        item->setToolTip(col_type, QString::fromStdString(r.type).toHtmlEscaped());
        item->setData(col_name, role_number, r.is_number);
        item->setData(col_value, Qt::ForegroundRole, is_known ? QVariant() : QVariant(palette().brush(QPalette::Disabled, QPalette::Text)));

        const auto id  = value_key(r.key);
        const auto old = before_.find(id);
        const bool changed = is_known && old != before_.end() && old->second != r.value;
        item->setData(col_value, Qt::BackgroundRole, changed ? QVariant(QColor(0xe0, 0xa0, 0x00, 0x50)) : QVariant());
        if (is_known) now_[id] = r.value;

        item->setChildIndicatorPolicy(r.can_open ? QTreeWidgetItem::ShowIndicator : QTreeWidgetItem::DontShowIndicator);
        fill(item, r.children);
        item->setExpanded(r.can_open && opened_.contains(r.key));
    }
    while (parent->childCount() > at) delete parent->child(at);
}

} // namespace opentm::tm_ui
