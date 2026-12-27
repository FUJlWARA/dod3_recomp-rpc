#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

    // --- OPTIONS ---
    constexpr const char* kClientId = "1586200060985741435";
    constexpr const char* kLargeImage = "dod3_cover";
    constexpr const char* kSmallImage = "";

    std::atomic<bool> g_stop{ false };
    pthread_t g_worker{};
    bool g_started = false;

    std::string GetExecutableName() {
        char buf[4096];
        ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n <= 0) return "";
        buf[n] = '\0';
        std::string path(buf);
        size_t pos = path.find_last_of('/');
        return (pos == std::string::npos) ? path : path.substr(pos + 1);
    }

    bool IsIgnoredHelperProcess() {
        const std::string name = GetExecutableName();
        static const char* const kIgnored[] = {
            "sh", "bash", "dash", "zsh", "fish", "env", "xdg-open", "timeout"
        };
        for (const char* item : kIgnored) {
            if (name == item) return true;
        }
        return false;
    }

    void SleepInterruptible(int total_ms) {
        constexpr int kStepMs = 50;
        int waited = 0;
        while (waited < total_ms && !g_stop.load(std::memory_order_relaxed)) {
            int chunk = std::min(total_ms - waited, kStepMs);
            struct timespec ts{};
            ts.tv_sec = chunk / 1000;
            ts.tv_nsec = static_cast<long>(chunk % 1000) * 1000000L;
            nanosleep(&ts, nullptr);
            waited += chunk;
        }
    }

    std::string EscapeJson(const std::string& input) {
        std::ostringstream out;
        for (unsigned char c : input) {
            switch (c) {
            case '\"': out << "\\\""; break;
            case '\\': out << "\\\\"; break;
            case '\b': out << "\\b"; break;
            case '\f': out << "\\f"; break;
            case '\n': out << "\\n"; break;
            case '\r': out << "\\r"; break;
            case '\t': out << "\\t"; break;
            default:
                if (c < 0x20) {
                    out << "\\u" << std::hex << std::setw(4)
                        << std::setfill('0') << static_cast<unsigned int>(c)
                        << std::dec;
                } else {
                    out << static_cast<char>(c);
                }
            }
        }
        return out.str();
    }

    bool SendFrame(int fd, uint32_t op, const std::string& json) {
        std::vector<uint8_t> buf(8 + json.size());
        uint32_t len = static_cast<uint32_t>(json.size());
        std::memcpy(buf.data(), &op, 4);
        std::memcpy(buf.data() + 4, &len, 4);
        if (!json.empty()) {
            std::memcpy(buf.data() + 8, json.data(), json.size());
        }

        size_t total = 0;
        while (total < buf.size()) {
            ssize_t written = send(fd, buf.data() + total, buf.size() - total, MSG_NOSIGNAL);
            if (written < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (written == 0) return false;
            total += static_cast<size_t>(written);
        }
        return true;
    }

    bool ReadExact(int fd, void* out, uint32_t size, int timeout_ms) {
        uint8_t* ptr = static_cast<uint8_t*>(out);
        uint32_t got = 0;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);

        while (got < size && !g_stop.load(std::memory_order_relaxed)) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;

            int remaining_ms = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            int wait_ms = std::min(remaining_ms > 0 ? remaining_ms : 1, 100);

            struct pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLIN;
            int pr = poll(&pfd, 1, wait_ms);
            if (pr < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (pr == 0) continue;
            if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) && !(pfd.revents & POLLIN)) {
                return false;
            }

            ssize_t read_now = recv(fd, ptr + got, size - got, 0);
            if (read_now < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
                return false;
            }
            if (read_now == 0) return false;
            got += static_cast<uint32_t>(read_now);
        }
        return got == size;
    }

    bool DrainIncoming(int fd, bool wait_first) {
        if (wait_first) {
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(2000);
            bool ready = false;
            while (!g_stop.load(std::memory_order_relaxed)) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) return false;

                int remaining_ms = static_cast<int>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
                int wait_ms = std::min(remaining_ms > 0 ? remaining_ms : 1, 100);

                struct pollfd pfd{};
                pfd.fd = fd;
                pfd.events = POLLIN;
                int pr = poll(&pfd, 1, wait_ms);
                if (pr < 0) {
                    if (errno == EINTR) continue;
                    return false;
                }
                if (pr == 0) continue;
                if (pfd.revents & POLLIN) {
                    ready = true;
                    break;
                }
                if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    return false;
                }
            }
            if (!ready) return false;
        }

        while (!g_stop.load(std::memory_order_relaxed)) {
            struct pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLIN;
            int pr = poll(&pfd, 1, 0);
            if (pr < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (pr == 0) return true;
            if (!(pfd.revents & POLLIN) && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
                return false;
            }

            uint32_t header[2] = {};
            if (!ReadExact(fd, header, 8, 500)) return false;

            uint32_t op = header[0];
            uint32_t len = header[1];
            if (len > 1024 * 1024) return false;

            std::string body(len, '\0');
            if (len > 0 && !ReadExact(fd, &body[0], len, 500)) return false;

            if (op == 3) {  // PING -> PONG
                if (!SendFrame(fd, 4, body)) return false;
            } else if (op == 2) {  // CLOSE
                return false;
            }
        }
        return !g_stop.load(std::memory_order_relaxed);
    }

    std::vector<std::string> CollectBaseDirs() {
        std::vector<std::string> dirs;
        auto add_unique = [&](const std::string& p) {
            if (p.empty()) return;
            std::string cleaned = p;
            while (cleaned.size() > 1 && cleaned.back() == '/') {
                cleaned.pop_back();
            }
            if (std::find(dirs.begin(), dirs.end(), cleaned) == dirs.end()) {
                dirs.push_back(cleaned);
            }
        };

        const char* env_keys[] = { "XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP" };
        for (const char* key : env_keys) {
            const char* val = std::getenv(key);
            if (val && val[0] != '\0') add_unique(val);
        }

        add_unique("/run/user/" + std::to_string(geteuid()));
        add_unique("/tmp");
        return dirs;
    }

    int ConnectSocket() {
        static const char* const kSubdirs[] = {
            "",
            "/app/com.discordapp.Discord",
            "/app/com.discordapp.DiscordCanary",
            "/app/com.discordapp.DiscordPTB",
            "/snap.discord",
            "/snap.discord-canary",
            "/.flatpak/dev.vencord.Vesktop/xdg-run"
        };

        const std::string handshake =
            std::string("{\"v\":1,\"client_id\":\"") + EscapeJson(kClientId) + "\"}";

        const auto base_dirs = CollectBaseDirs();
        for (const auto& base : base_dirs) {
            for (const char* sub : kSubdirs) {
                for (int i = 0; i < 10 && !g_stop.load(std::memory_order_relaxed); ++i) {
                    std::string path = base + sub + "/discord-ipc-" + std::to_string(i);
                    struct sockaddr_un addr{};
                    if (path.size() >= sizeof(addr.sun_path)) continue;

                    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
                    if (fd < 0) continue;

                    struct timeval tv{};
                    tv.tv_sec = 2;
                    tv.tv_usec = 0;
                    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

                    addr.sun_family = AF_UNIX;
                    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);

                    if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0) {
                        if (SendFrame(fd, 0, handshake) && DrainIncoming(fd, true)) {
                            return fd;
                        }
                    }
                    close(fd);
                }
            }
        }
        return -1;
    }

    std::string BuildActivityPayload(int64_t start_time, uint64_t nonce) {
        std::ostringstream act;
        act << "{\"timestamps\":{\"start\":" << start_time << "}";

        if (kLargeImage[0] != '\0' || kSmallImage[0] != '\0') {
            act << ",\"assets\":{";
            bool first = true;
            auto sep = [&]() {
                if (!first) act << ",";
                first = false;
            };
            if (kLargeImage[0] != '\0') {
                sep();
                act << "\"large_image\":\"" << EscapeJson(kLargeImage) << "\"";
            }
            if (kSmallImage[0] != '\0') {
                sep();
                act << "\"small_image\":\"" << EscapeJson(kSmallImage) << "\"";
            }
            act << "}";
        }
        act << "}";

        std::ostringstream payload;
        payload << "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":"
                << static_cast<uint32_t>(getpid())
                << ",\"activity\":" << act.str()
                << "},\"nonce\":\"" << nonce << "\"}";
        return payload.str();
    }

    void* WorkerThread(void*) {
        SleepInterruptible(1500);

        const int64_t start_time = static_cast<int64_t>(std::time(nullptr));
        uint64_t nonce = 0;
        bool sent = false;
        int fd = -1;

        while (!g_stop.load(std::memory_order_relaxed)) {
            if (fd < 0) {
                fd = ConnectSocket();
                if (fd < 0) {
                    SleepInterruptible(5000);
                    continue;
                }
                sent = false;
            }

            if (!DrainIncoming(fd, false)) {
                close(fd);
                fd = -1;
                SleepInterruptible(2000);
                continue;
            }

            if (!sent) {
                std::string payload = BuildActivityPayload(start_time, ++nonce);
                if (!SendFrame(fd, 1, payload)) {
                    close(fd);
                    fd = -1;
                    SleepInterruptible(2000);
                    continue;
                }
                sent = true;
            }

            SleepInterruptible(2000);
        }

        if (fd >= 0) {
            SendFrame(fd, 2, "{}");
            close(fd);
        }
        return nullptr;
    }

}  // namespace

__attribute__((constructor))
static void RpcInit() {
    if (IsIgnoredHelperProcess()) return;
    g_stop.store(false, std::memory_order_relaxed);
    if (pthread_create(&g_worker, nullptr, WorkerThread, nullptr) == 0) {
        g_started = true;
    }
}

__attribute__((destructor))
static void RpcShutdown() {
    if (!g_started) return;
    g_stop.store(true, std::memory_order_relaxed);
    pthread_join(g_worker, nullptr);
    g_started = false;
}
