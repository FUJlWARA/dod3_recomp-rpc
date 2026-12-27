#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <pch.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace {

    // --- OPTIONS ---
    constexpr const char* kClientId = "1586200060985741435";
    constexpr const char* kLargeImage = "dod3_cover";  
    constexpr const char* kSmallImage = "";            

    std::atomic<bool> g_stop{ false };

    void SleepInterruptible(DWORD total_ms) {
        constexpr DWORD kStep = 100;
        DWORD waited = 0;
        while (waited < total_ms && !g_stop.load(std::memory_order_relaxed)) {
            DWORD chunk = (total_ms - waited) < kStep ? (total_ms - waited) : kStep;
            Sleep(chunk);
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
                }
                else {
                    out << static_cast<char>(c);
                }
            }
        }
        return out.str();
    }

    bool SendFrame(HANDLE pipe, uint32_t op, const std::string& json) {
        std::vector<uint8_t> buf(8 + json.size());
        uint32_t len = static_cast<uint32_t>(json.size());
        std::memcpy(buf.data(), &op, 4);
        std::memcpy(buf.data() + 4, &len, 4);
        if (!json.empty()) {
            std::memcpy(buf.data() + 8, json.data(), json.size());
        }

        size_t total = 0;
        while (total < buf.size()) {
            DWORD written = 0;
            if (!WriteFile(pipe, buf.data() + total,
                static_cast<DWORD>(buf.size() - total),
                &written, nullptr) || written == 0) {
                return false;
            }
            total += written;
        }
        return true;
    }

    bool ReadExact(HANDLE pipe, void* out, uint32_t size, DWORD timeout_ms) {
        uint8_t* ptr = static_cast<uint8_t*>(out);
        uint32_t got = 0;
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(timeout_ms);

        while (got < size && !g_stop.load(std::memory_order_relaxed)) {
            DWORD avail = 0;
            if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) {
                return false;
            }
            if (avail == 0) {
                if (std::chrono::steady_clock::now() >= deadline) return false;
                Sleep(15);
                continue;
            }
            uint32_t want = std::min<uint32_t>(size - got, static_cast<uint32_t>(avail));
            DWORD read_now = 0;
            if (!ReadFile(pipe, ptr + got, want, &read_now, nullptr) || read_now == 0) {
                return false;
            }
            got += read_now;
        }
        return got == size;
    }

    bool DrainIncoming(HANDLE pipe, bool wait_first) {
        if (wait_first) {
            const auto deadline = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(2000);
            while (!g_stop.load(std::memory_order_relaxed)) {
                DWORD avail = 0;
                if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) {
                    return false;
                }
                if (avail >= 8) break;
                if (std::chrono::steady_clock::now() >= deadline) return false;
                Sleep(25);
            }
        }

        while (!g_stop.load(std::memory_order_relaxed)) {
            DWORD avail = 0;
            if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) {
                return false;
            }
            if (avail < 8) return true;

            uint32_t header[2] = {};
            if (!ReadExact(pipe, header, 8, 500)) return false;

            uint32_t op = header[0];
            uint32_t len = header[1];
            if (len > 1024 * 1024) return false;

            std::string body(len, '\0');
            if (len > 0 && !ReadExact(pipe, &body[0], len, 500)) return false;

            if (op == 3) {  // PING -> PONG
                if (!SendFrame(pipe, 4, body)) return false;
            }
            else if (op == 2) {  // CLOSE
                return false;
            }
        }
        return !g_stop.load(std::memory_order_relaxed);
    }

    HANDLE ConnectPipe() {
        const std::string handshake =
            std::string("{\"v\":1,\"client_id\":\"") + EscapeJson(kClientId) + "\"}";

        for (int i = 0; i < 10 && !g_stop.load(std::memory_order_relaxed); ++i) {
            std::string path = "\\\\.\\pipe\\discord-ipc-" + std::to_string(i);
            HANDLE pipe = CreateFileA(
                path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                OPEN_EXISTING, 0, nullptr);
            if (pipe == INVALID_HANDLE_VALUE) continue;

            if (SendFrame(pipe, 0, handshake) && DrainIncoming(pipe, true)) {
                return pipe;
            }
            CloseHandle(pipe);
        }
        return INVALID_HANDLE_VALUE;
    }

    std::string BuildActivityPayload(int64_t start_time, uint64_t nonce) {
        std::ostringstream act;
        act << "{"
            << "\"timestamps\":{\"start\":" << start_time << "}";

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
            << static_cast<uint32_t>(GetCurrentProcessId())
            << ",\"activity\":" << act.str()
            << "},\"nonce\":\"" << nonce << "\"}";
        return payload.str();
    }

    DWORD WINAPI WorkerThread(LPVOID) {
        SleepInterruptible(1500);

        const int64_t start_time = static_cast<int64_t>(std::time(nullptr));
        uint64_t nonce = 0;
        bool sent = false;

        HANDLE pipe = INVALID_HANDLE_VALUE;

        while (!g_stop.load(std::memory_order_relaxed)) {
            if (pipe == INVALID_HANDLE_VALUE) {
                pipe = ConnectPipe();
                if (pipe == INVALID_HANDLE_VALUE) {
                    SleepInterruptible(5000);
                    continue;
                }
                sent = false;
            }

            if (!DrainIncoming(pipe, false)) {
                CloseHandle(pipe);
                pipe = INVALID_HANDLE_VALUE;
                SleepInterruptible(2000);
                continue;
            }

            if (!sent) {
                std::string payload = BuildActivityPayload(start_time, ++nonce);
                if (!SendFrame(pipe, 1, payload)) {
                    CloseHandle(pipe);
                    pipe = INVALID_HANDLE_VALUE;
                    SleepInterruptible(2000);
                    continue;
                }
                sent = true;
            }

            SleepInterruptible(2000);
        }

        if (pipe != INVALID_HANDLE_VALUE) {
            SendFrame(pipe, 2, "{}");
            CloseHandle(pipe);
        }
        return 0;
    }

}  // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        HANDLE thread = CreateThread(nullptr, 0, WorkerThread, nullptr, 0, nullptr);
        if (thread) {
            CloseHandle(thread);
        }
    }
    else if (reason == DLL_PROCESS_DETACH) {
        g_stop.store(true, std::memory_order_relaxed);
    }
    return TRUE;
}