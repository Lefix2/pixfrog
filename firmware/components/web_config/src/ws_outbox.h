// What a WebSocket client is still owed.
//
// The web server answers every request and feeds every live page from one
// task. A browser stops reading for seconds at a time (a tab in the background,
// a tablet out of reach): waiting for it would hold all the others. So its
// socket only gets what it has room for, the rest of the frame waits here, and
// the client misses the next frames until it has caught up. Whole frames leave
// whatever happens: one cut short would break the connection.
// Pure logic, host-tested.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace pixfrog::web {

class Outbox {
  public:
    // The longest frame (every LED of the outputs, web_push.cpp) and a few
    // control ones.
    static constexpr size_t kBytes = 13 * 1024;
    // A client that took nothing for that long is not coming back.
    static constexpr uint32_t kStuckMs = 10'000;

    // `to_socket(p, n)` gives the socket what it has room for and returns the
    // bytes it took, or -1 when the connection is over. put() and flush() return
    // false when it is, and put() when the rest does not fit here.
    template <typename Send> bool put(const char* p, size_t n, uint32_t now_ms, Send&& to_socket) {
        if (!flush(now_ms, to_socket)) return false;
        if (!pending()) {
            since_         = now_ms;
            const int took = n ? to_socket(p, n) : 0;
            if (took < 0) return false;
            p += took;
            n -= static_cast<size_t>(took);
        }
        if (n > kBytes - (len_ - off_)) return false;
        std::memmove(buf_, buf_ + off_, len_ - off_);
        len_ -= off_;
        off_  = 0;
        std::memcpy(buf_ + len_, p, n);
        len_ += n;
        return true;
    }

    template <typename Send> bool flush(uint32_t now_ms, Send&& to_socket) {
        if (!pending()) return true;
        const int took = to_socket(buf_ + off_, len_ - off_);
        if (took < 0) return false;
        if (took) since_ = now_ms;
        off_ += static_cast<size_t>(took);
        if (off_ == len_) off_ = len_ = 0;
        return true;
    }

    bool pending() const { return len_ > off_; }
    bool stuck(uint32_t now_ms) const { return pending() && now_ms - since_ >= kStuckMs; }

  private:
    size_t off_     = 0;  // buf_[off_, len_) is still to send
    size_t len_     = 0;
    uint32_t since_ = 0;  // the last time the socket took something
    char buf_[kBytes];
};

}  // namespace pixfrog::web
