// In-process datagram fabric + task registry for the harness.
#include <algorithm>
#include <csetjmp>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>

#include "esp_mac.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "shim_control.h"

namespace {

struct Sock {
    uint16_t port = 0;
    std::vector<uint32_t> groups;
    int real = -1;  // net_real: the host's own socket behind it
};
std::map<int, Sock> g_socks;
std::mutex g_socks_mux;  // the API host sends from another thread than it receives on
int g_next_fd = 100;
std::map<uint16_t, std::deque<shim::Datagram>> g_queues;
std::map<uint16_t, void (*)()> g_idle;
std::vector<shim::Datagram> g_sent;
uint16_t g_real_port = 0;
uint32_t g_real_ip   = 0;

// The host's own socket behind it, if any.
int real_of(int fd) {
    std::lock_guard<std::mutex> lock(g_socks_mux);
    const auto it = g_socks.find(fd);
    return it == g_socks.end() ? -1 : it->second.real;
}

struct Task {
    TaskFunction_t fn;
    void* arg;
};
std::map<std::string, Task> g_tasks;
std::mutex g_tasks_mux;  // the API host runs each on a thread of its own

// Forgets it unless `keep`: a task body runs once; start() may register it again.
bool take_task(const char* name, bool keep, Task& out) {
    std::lock_guard<std::mutex> lock(g_tasks_mux);
    const auto it = g_tasks.find(name);
    if (it == g_tasks.end()) return false;
    out = it->second;
    if (!keep) g_tasks.erase(it);
    return true;
}

}  // namespace

namespace shim {
void net_push(uint16_t port, const std::vector<uint8_t>& bytes, uint32_t from_ip) {
    g_queues[port].push_back({ from_ip, 0, bytes });
}
void net_on_idle(uint16_t port, void (*fn)()) {
    g_idle[port] = fn;
}
std::vector<Datagram>& net_sent() {
    return g_sent;
}
std::vector<uint32_t> net_groups(uint16_t port) {
    for (auto& [fd, s] : g_socks)
        if (s.port == port) return s.groups;
    return {};
}
void net_real(uint16_t port, uint32_t loopback_ip) {
    g_real_port = port;
    g_real_ip   = loopback_ip;
}
void net_reset() {
    g_socks.clear();
    g_queues.clear();
    g_idle.clear();
    g_sent.clear();
}
bool run_task(const char* name) {
    Task t{};
    if (!take_task(name, false, t)) return false;
    t.fn(t.arg);
    return true;
}
namespace {
std::jmp_buf* g_task_jmp = nullptr;
int g_delay_budget       = -1;  // -1 = not inside run_task_for
void (*g_on_delay)()     = nullptr;
}  // namespace
void task_delay_point() {
    if (g_on_delay) g_on_delay();
    if (g_delay_budget < 0 || !g_task_jmp) return;
    if (--g_delay_budget <= 0) std::longjmp(*g_task_jmp, 1);
}
bool run_task_for(const char* name, int max_delays, void (*on_delay)(), bool keep) {
    Task t{};
    if (!take_task(name, keep, t)) return false;
    std::jmp_buf env;
    g_task_jmp     = &env;
    g_delay_budget = max_delays;
    g_on_delay     = on_delay;
    if (setjmp(env) == 0) t.fn(t.arg);
    g_task_jmp     = nullptr;
    g_delay_budget = -1;
    g_on_delay     = nullptr;
    return true;
}
bool task_created(const char* name) {
    Task t{};
    return take_task(name, true, t);
}
void tasks_forget() {
    std::lock_guard<std::mutex> lock(g_tasks_mux);
    g_tasks.clear();
}
}  // namespace shim

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char* name, uint32_t, void* arg,
                                   UBaseType_t, TaskHandle_t* out, BaseType_t) {
    if (shim::should_fail(shim::Fault::TaskCreate)) return pdFAIL;
    static int handle;
    {
        std::lock_guard<std::mutex> lock(g_tasks_mux);
        g_tasks[name] = { fn, arg };
    }
    if (out) *out = &handle;
    return pdPASS;
}

namespace {
uint8_t g_mac[6] = { 0x30, 0xED, 0xA0, 0x12, 0x34, 0x56 };
}
void shim::set_mac(const uint8_t mac[6]) {
    std::memcpy(g_mac, mac, 6);
}
esp_err_t esp_read_mac(uint8_t* mac, esp_mac_type_t) {
    std::memcpy(mac, g_mac, 6);
    return ESP_OK;
}

int shim_socket(int, int, int) {
    if (shim::should_fail(shim::Fault::Socket)) return -1;
    std::lock_guard<std::mutex> lock(g_socks_mux);
    const int fd = g_next_fd++;
    g_socks[fd]  = Sock{};
    return fd;
}
int shim_bind(int fd, const sockaddr* addr, socklen_t) {
    if (shim::should_fail(shim::Fault::Bind)) return -1;
    std::lock_guard<std::mutex> lock(g_socks_mux);
    auto it = g_socks.find(fd);
    if (it == g_socks.end()) return -1;
    it->second.port = ntohs(reinterpret_cast<const sockaddr_in*>(addr)->sin_port);
    if (!g_real_ip || it->second.port != g_real_port) return 0;
    // In parentheses: the host's calls, not the macros of lwip/sockets.h.
    sockaddr_in at     = *reinterpret_cast<const sockaddr_in*>(addr);
    at.sin_addr.s_addr = htonl(g_real_ip);
    it->second.real    = (::socket)(AF_INET, SOCK_DGRAM, 0);
    return (::bind)(it->second.real, reinterpret_cast<const sockaddr*>(&at), sizeof(at));
}
int shim_setsockopt(int fd, int level, int opt, const void* val, socklen_t) {
    std::lock_guard<std::mutex> lock(g_socks_mux);
    auto it = g_socks.find(fd);
    if (it == g_socks.end()) return -1;
    if (level == IPPROTO_IP && (opt == IP_ADD_MEMBERSHIP || opt == IP_DROP_MEMBERSHIP)) {
        if (opt == IP_ADD_MEMBERSHIP && shim::should_fail(shim::Fault::Join)) return -1;
        const uint32_t grp = ntohl(static_cast<const ip_mreq*>(val)->imr_multiaddr.s_addr);
        auto& gs           = it->second.groups;
        if (opt == IP_ADD_MEMBERSHIP)
            gs.push_back(grp);
        else
            gs.erase(std::remove(gs.begin(), gs.end(), grp), gs.end());
    }
    return 0;
}
ssize_t shim_recvfrom(int fd, void* buf, size_t len, int, sockaddr* from, socklen_t* fromlen) {
    if (const int real = real_of(fd); real >= 0)
        return (::recvfrom)(real, buf, len, 0, from, fromlen);
    auto it = g_socks.find(fd);
    if (it == g_socks.end()) return -1;
    auto& q = g_queues[it->second.port];
    if (q.empty()) {
        // The idle hook stands for what happens while the call blocks: a
        // datagram it queues is what the blocked recvfrom then returns.
        auto idle = g_idle.find(it->second.port);
        if (idle != g_idle.end() && idle->second) idle->second();
        if (q.empty()) return -1;
    }
    const auto d = q.front();
    q.pop_front();
    const size_t n = std::min(len, d.bytes.size());
    if (n) std::memcpy(buf, d.bytes.data(), n);  // an empty datagram has no data()
    if (from && fromlen && *fromlen >= sizeof(sockaddr_in)) {
        auto* sin            = reinterpret_cast<sockaddr_in*>(from);
        sin->sin_family      = AF_INET;
        sin->sin_addr.s_addr = htonl(d.ip);
        sin->sin_port        = htons(6454);
    }
    return static_cast<ssize_t>(n);
}
ssize_t shim_sendto(int fd, const void* buf, size_t len, int, const sockaddr* to, socklen_t tolen) {
    if (shim::should_fail(shim::Fault::SendTo)) return -1;
    if (const int real = real_of(fd); real >= 0) return (::sendto)(real, buf, len, 0, to, tolen);
    const auto* sin = reinterpret_cast<const sockaddr_in*>(to);
    const auto* p   = static_cast<const uint8_t*>(buf);
    g_sent.push_back(
        { ntohl(sin->sin_addr.s_addr), ntohs(sin->sin_port), std::vector<uint8_t>(p, p + len) });
    return static_cast<ssize_t>(len);
}
int shim_shutdown(int, int) {
    return 0;
}
int shim_close(int fd) {
    if (const int real = real_of(fd); real >= 0) (::close)(real);
    std::lock_guard<std::mutex> lock(g_socks_mux);
    g_socks.erase(fd);
    return 0;
}
