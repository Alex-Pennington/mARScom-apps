// See line_server.h.
#include "line_server.h"

#include "gale_key.h"
#include "json.h"
#include "net.h"

#include <sys/socket.h>

namespace pna {

namespace {
std::string error_reply(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", why).end_object();
    return w.str();
}
}  // namespace

LineServer::LineServer(Handler handler, uint16_t port) : handler_(std::move(handler)), port_(port) {}

LineServer::~LineServer() { stop(); }

bool LineServer::start() {
    listen_fd_ = tcp_listen_local(port_);
    if (listen_fd_ < 0) return false;
    running_ = true;
    try {
        for (unsigned i = 0; i < kWorkers; ++i)
            workers_.emplace_back([this] { worker_loop(); });
        accept_ = std::thread([this] { accept_loop(); });
    } catch (...) {
        stop();
        throw;
    }
    return true;
}

void LineServer::stop() {
    if (!running_.exchange(false)) return;
    if (accept_.joinable()) accept_.join();
    close_fd(listen_fd_);
    {
        std::lock_guard<std::mutex> g(clients_mu_);
        for (auto& fd : pending_) close_fd(fd);
        pending_.clear();
        // Only the owning worker closes an active descriptor. Interrupt both
        // reads and blocked writes before joining, without holding the lock.
        for (int fd : active_) shutdown(fd, SHUT_RDWR);
    }
    ready_.notify_all();
    for (auto& t : workers_) t.join();
    workers_.clear();
}

void LineServer::accept_loop() {
    while (running_) {
        if (wait_readable(listen_fd_, 200) != 1) continue;
        int fd = accept(listen_fd_, nullptr, nullptr);
        if (fd < 0) continue;
        std::lock_guard<std::mutex> g(clients_mu_);
        if (!running_ || pending_.size() >= kBacklog) {
            close_fd(fd);
            continue;
        }
        pending_.push_back(fd);
        ready_.notify_one();
    }
}

void LineServer::worker_loop() {
    for (;;) {
        int fd;
        {
            std::unique_lock<std::mutex> lock(clients_mu_);
            ready_.wait(lock, [this] { return !running_ || !pending_.empty(); });
            if (!running_) return;
            fd = pending_.front();
            pending_.pop_front();
            active_.insert(fd);
        }
        // KeyConnection and the line buffer belong to this socket only.
        try {
            client_loop(fd);
        } catch (...) {
            // Fail closed. Never continue a partially processed dialog.
        }
        std::lock_guard<std::mutex> g(clients_mu_);
        active_.erase(fd);
        close_fd(fd);
    }
}

void LineServer::client_loop(int fd) {
    KeyConnection conn;  // y dialogs opened here are dropped when it closes (gale_key.h)
    std::string buf;
    while (running_) {
        int r = wait_readable(fd, 200);
        if (r < 0) break;
        if (r == 0) continue;
        if (read_some(fd, buf) <= 0) break;
        if (buf.size() > 65536) {
            send_all(fd, error_reply("request too long") + "\n");
            break;
        }
        size_t nl;
        bool ok = true;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (line.find_first_not_of(" \r\t") == std::string::npos) continue;
            if (!send_all(fd, handler_(line) + "\n")) {
                ok = false;
                break;
            }
        }
        if (!ok) break;
    }
}

}  // namespace pna
