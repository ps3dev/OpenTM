#pragma once

#include <QHash>
#include <QList>

#include <algorithm>
#include <cstdint>
#include <utility>

namespace opentm::tm_ui {

// Which client of the session server asked for what. The console repeats the number of a request in its reply, and
// the id of a transfer when that ends. Client 0 is the program itself: a session without a server.
class request_log {
public:
    static constexpr quint64 nobody = ~quint64{0};   // what the session does without being asked

    quint64        asking = 0;    // whose call is being handled
    QList<quint64> answered;      // whose requests the signal being emitted answers

    void sent(std::uint32_t seq) { sent(seq, asking); }
    void sent(std::uint32_t seq, quint64 client) { by_seq_.insert(seq, client); }
    quint64 take(std::uint32_t seq) { return by_seq_.take(seq); }

    void transfer_sent(std::uint32_t seq, std::uint32_t id) { transfer_sent(seq, id, asking); }
    void transfer_sent(std::uint32_t seq, std::uint32_t id, quint64 client) { transfers_.append({seq, id, client, false}); }

    quint64 transfer_refused(std::uint32_t seq) {
        for (qsizetype i = 0; i < transfers_.size(); ++i) {
            if (transfers_[i].seq == seq) return transfers_.takeAt(i).client;
        }
        return nobody;
    }

    // The console does one transfer at a time: with a new one it drops the one before, up or down, and says nothing about
    // that. Seen on a DEX console. Returns whose transfers these were.
    QList<quint64> transfer_accepted(std::uint32_t seq) {
        const auto is_new = std::find_if(transfers_.begin(), transfers_.end(), [seq](const transfer& t) { return t.seq == seq; });
        if (is_new == transfers_.end()) return {};
        QList<quint64> dropped;
        for (const auto& t : std::as_const(transfers_)) {
            if (t.accepted && t.seq != seq) dropped.append(t.client);
        }
        is_new->accepted = true;
        transfers_.removeIf([seq](const transfer& t) { return t.accepted && t.seq != seq; });
        return dropped;
    }

    // id 0 = the console did not tell it
    quint64 transfer_ended(std::uint32_t id) {
        for (qsizetype i = 0; i < transfers_.size(); ++i) {
            if (transfers_[i].accepted && (id == 0 || transfers_[i].id == id)) return transfers_.takeAt(i).client;
        }
        return nobody;
    }

    void forget() { by_seq_.clear(); transfers_.clear(); }

private:
    struct transfer { std::uint32_t seq; std::uint32_t id; quint64 client; bool accepted; };
    QHash<std::uint32_t, quint64> by_seq_;
    QList<transfer>               transfers_;
};

// for the time a reply is reported
class answer_to {
public:
    answer_to(request_log& log, QList<quint64> clients) : log_(log), before_(std::exchange(log.answered, std::move(clients))) {}
    ~answer_to() { log_.answered = before_; }
    answer_to(const answer_to&) = delete;
    answer_to& operator=(const answer_to&) = delete;

private:
    request_log&   log_;
    QList<quint64> before_;
};

} // namespace opentm::tm_ui
