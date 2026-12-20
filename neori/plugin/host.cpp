// Chrome Native Messaging host. No listening network port, file paths from
// the browser, argument execution, or access to the OBS microphone.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <string>
#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <cstdlib>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace {
#ifdef _WIN32
HANDLE pipeHandle;
bool connectPipe() {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    pipeHandle = CreateFileW(L"\\\\.\\pipe\\neori-tab-v1", GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                             OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (pipeHandle == INVALID_HANDLE_VALUE) return false;
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(pipeHandle, &pid)) return false;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    wchar_t path[32768];
    DWORD n = 32768;
    bool ok =
        QueryFullProcessImageNameW(p, 0, path, &n) && n > 10 && _wcsicmp(path + n - 10, L"\\obs64.exe") == 0;
    CloseHandle(p);
    return ok;
}
bool sendBytes(const void *p, uint32_t n) {
    DWORD written = 0;
    return WriteFile(pipeHandle, p, n, &written, nullptr) && written == n;
}
bool ack() {
    DWORD n = 0;
    char c;
    return ReadFile(pipeHandle, &c, 1, &n, nullptr) && n == 1 && c == 'N';
}
#else
// Local integration test on Linux, same framing as Windows.
int fd = -1;
bool connectPipe() {
    if (!std::getenv("USER")) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string path = std::string("/tmp/neori-tab-v1-") + std::getenv("USER");
    if (path.size() >= sizeof(addr.sun_path)) return false;
    std::strcpy(addr.sun_path, path.c_str());
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    return fd >= 0 && connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0;
}
bool sendBytes(const void *p, uint32_t n) {
    return write(fd, p, n) == n;
}
bool ack() {
    char c;
    return read(fd, &c, 1) == 1 && c == 'N';
}
#endif
bool reply(const char *json) {
    auto n = uint32_t(std::strlen(json));
    return std::fwrite(&n, 4, 1, stdout) == 1 && std::fwrite(json, 1, n, stdout) == n &&
           std::fflush(stdout) == 0;
}
} // namespace
int main(int argc, char **argv) {
    if (argc < 2 || std::strcmp(argv[1], "chrome-extension://bhkgliokolhokadpjdcmjedgnlpgpnke/") != 0)
        return 1;
    // A launched host can distinguish an unavailable OBS endpoint from a
    // connection closed before approval. Never forward OS errors or paths.
    if (!connectPipe()) {
        reply(R"({"error":"obs-unavailable"})");
        return 2;
    }
    if (!ack()) {
        reply(R"({"error":"obs-rejected"})");
        return 2;
    }
    if (!reply(R"({"ready":true})")) return 2;
    uint32_t n;
    char data[8192];
    while (std::fread(&n, 4, 1, stdin) == 1) {
        if (n == 0 || n > sizeof(data) || std::fread(data, 1, n, stdin) != n) return 3;
        // Timestamp at receipt, before blocking on OBS. Keep Chrome's JSON
        // intact, including the original capture time and sample index.
        using namespace std::chrono;
        const auto received = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        char prefix[64];
        const auto size = std::snprintf(prefix, sizeof(prefix), R"({"hostAt":%lld,"payload":)",
                                        static_cast<long long>(received));
        if (size <= 0 || size >= int(sizeof(prefix))) return 3;
        const uint32_t length = uint32_t(size) + n + 1;
        if (length > sizeof(data) || !sendBytes(&length, 4) || !sendBytes(prefix, size) ||
            !sendBytes(data, n) || !sendBytes("}", 1) || !ack() || !reply(R"({"ready":false})"))
            return 3;
    }
    return 0;
}
