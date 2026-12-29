#pragma once

#include <QHash>
#include <QList>

#include <cstdint>
#include <utility>

namespace opentm::tm_ui {

// Which client of the session server asked for what. The console repeats the number of a request in its reply, and
// the id of a transfer when that ends. Client 0 is nobody: the program itself, or a session without a server.
class request_log {
public:
    quint64        asking = 0;    // whose call is being handled
    QList<quint64> answered;      // whose requests the signal being emitted answers

    void sent(std::uint32_t seq) { sent(seq, asking); }
    void sent(std::uint32_t seq, quint64 client) { by_seq_.insert(seq, client); }
    quint64 take(std::uint32_t seq) { return by_seq_.take(seq); }

    void transfer_sent(std::uint32_t seq, std::uint32_t id) { transfers_.append({seq, id, asking, false}); }

    quint64 transfer_refused(std::uint32_t seq) {
        for (qsizetype i = 0; i < transfers_.size(); ++i) {
            if (transfers_[i].seq == seq) return transfers_.takeAt(i).client;
        }
        return 0;
    }

    void transfer_accepted(std::uint32_t seq) {
        for (auto& t : transfers_) {
            if (t.seq == seq) t.accepted = true;
        }
    }

    // several can have the same id, and then the oldest is taken; also if the console gives an id we do not know
    quint64 transfer_ended(std::uint32_t id) {
        qsizetype found = -1;
        for (qsizetype i = 0; i < transfers_.size(); ++i) {
            if (!transfers_[i].accepted) continue;
            if (transfers_[i].id == id) { found = i; break; }
            if (found < 0) found = i;
        }
        return found < 0 ? 0 : transfers_.takeAt(found).client;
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
