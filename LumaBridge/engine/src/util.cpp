// SPDX-License-Identifier: MIT
// LumaBridge — shared infrastructure implementation.
#include "util.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef LUMABRIDGE_VERSION
#define LUMABRIDGE_VERSION "1.3.3"
#endif

extern char** environ;

namespace fs = std::filesystem;

namespace lumabridge {

// ------------------------------------------------------------------ SHA-256
namespace {
constexpr uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
}  // namespace

Sha256::Sha256() {
    static const uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::memcpy(h_, init, sizeof h_);
}

void Sha256::block(const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 |
               uint32_t(p[i * 4 + 2]) << 8 | uint32_t(p[i * 4 + 3]);
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K256[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
    h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
}

void Sha256::update(const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    total_ += len;
    if (bufLen_) {
        size_t take = std::min(len, size_t(64) - bufLen_);
        std::memcpy(buf_ + bufLen_, p, take);
        bufLen_ += take; p += take; len -= take;
        if (bufLen_ == 64) { block(buf_); bufLen_ = 0; }
    }
    while (len >= 64) { block(p); p += 64; len -= 64; }
    if (len) { std::memcpy(buf_, p, len); bufLen_ = len; }
}

std::string Sha256::finalHex() {
    uint64_t bits = total_ * 8;
    uint8_t pad = 0x80;
    update(&pad, 1);
    uint8_t zero = 0;
    while (bufLen_ != 56) update(&zero, 1);
    uint8_t lenBytes[8];
    for (int i = 0; i < 8; ++i) lenBytes[i] = uint8_t(bits >> (56 - 8 * i));
    update(lenBytes, 8);
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 8; ++i)
        for (int s = 28; s >= 0; s -= 4) out.push_back(hex[(h_[i] >> s) & 0xf]);
    return out;
}

std::string sha256Hex(const void* data, size_t len) {
    Sha256 s;
    s.update(data, len);
    return s.finalHex();
}

std::string sha256File(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return "";
    Sha256 s;
    std::vector<char> buf(1 << 20);
    while (f) {
        f.read(buf.data(), std::streamsize(buf.size()));
        std::streamsize n = f.gcount();
        if (n > 0) s.update(buf.data(), size_t(n));
    }
    return s.finalHex();
}

// ---------------------------------------------------------------- threading
namespace {
std::atomic<int> g_threads{0};
thread_local int tl_threads = 0;
}  // namespace

void setThreadCount(int n) { g_threads = n < 0 ? 0 : n; }

int threadCount() {
    if (tl_threads > 0) return tl_threads;
    int g = g_threads.load();
    if (g > 0) return g;
    unsigned h = std::thread::hardware_concurrency();
    return h ? int(h) : 1;
}

ScopedThreads::ScopedThreads(int n) : prev_(tl_threads) { tl_threads = n; }
ScopedThreads::~ScopedThreads() { tl_threads = prev_; }

void parallelFor(int begin, int end, const std::function<void(int, int)>& body) {
    const int n = end - begin;
    if (n <= 0) return;
    const int t = std::min(threadCount(), n);
    if (t <= 1) { body(begin, end); return; }

    const int chunk = std::max(1, n / (t * 8));
    std::atomic<int> next{begin};
    std::exception_ptr firstError;
    std::mutex errMutex;
    auto work = [&] {
        ScopedThreads serial(1);  // no nested fan-out
        for (;;) {
            int b = next.fetch_add(chunk);
            if (b >= end) break;
            int e = std::min(end, b + chunk);
            try {
                body(b, e);
            } catch (...) {
                std::lock_guard<std::mutex> lk(errMutex);
                if (!firstError) firstError = std::current_exception();
                next = end;  // abort remaining chunks
                break;
            }
        }
    };
    std::vector<std::thread> pool;
    pool.reserve(size_t(t - 1));
    for (int i = 1; i < t; ++i) pool.emplace_back(work);
    work();
    for (auto& th : pool) th.join();
    if (firstError) std::rethrow_exception(firstError);
}

// --------------------------------------------------------------------- misc
std::string isoNow() {
    std::time_t t = std::time(nullptr);
    std::tm tmv{};
    gmtime_r(&t, &tmv);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tmv);
    return buf;
}

std::string hostName() {
    char buf[256] = {0};
    if (gethostname(buf, sizeof buf - 1) != 0) return "unknown";
    return buf;
}

std::string toolVersion() { return LUMABRIDGE_VERSION; }

uint64_t availableMemoryBytes() {
    uint64_t avail = 4ull << 30;
    std::ifstream m("/proc/meminfo");
    std::string line;
    while (std::getline(m, line)) {
        if (line.rfind("MemAvailable:", 0) == 0) {
            avail = std::strtoull(line.c_str() + 13, nullptr, 10) * 1024ull;
            break;
        }
    }
    // honour container limits (cgroup v2, then v1)
    for (const char* p : {"/sys/fs/cgroup/memory.max", "/sys/fs/cgroup/memory/memory.limit_in_bytes"}) {
        std::ifstream c(p);
        std::string v;
        if (c && std::getline(c, v) && !v.empty() && std::isdigit((unsigned char)v[0])) {
            uint64_t lim = std::strtoull(v.c_str(), nullptr, 10);
            if (lim > 0 && lim < avail) avail = lim;
        }
    }
    return avail;
}

uint64_t freeDiskBytes(const std::string& path) {
    struct statvfs sv;
    if (statvfs(path.c_str(), &sv) != 0) return 0;
    return uint64_t(sv.f_bavail) * uint64_t(sv.f_frsize);
}

bool fileExists(const std::string& path) {
    std::error_code ec;
    return fs::exists(path, ec);
}

uint64_t fileSize(const std::string& path) {
    std::error_code ec;
    auto s = fs::file_size(path, ec);
    return ec ? 0 : uint64_t(s);
}

std::string readTextFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool writeTextFileAtomic(const std::string& path, const std::string& content) {
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(content.data(), std::streamsize(content.size()));
        if (!f) return false;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    return !ec;
}

// --------------------------------------------------------------- subprocess
namespace proc {

namespace {

void ignoreSigpipeOnce() {
    static std::once_flag f;
    std::call_once(f, [] { std::signal(SIGPIPE, SIG_IGN); });
}

int decodeStatus(int status) {
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
}

bool makePipe(int fds[2]) {
    if (pipe(fds) != 0) return false;
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    return true;
}

std::vector<char*> toArgv(const std::vector<std::string>& a) {
    std::vector<char*> v;
    v.reserve(a.size() + 1);
    for (const auto& s : a) v.push_back(const_cast<char*>(s.c_str()));
    v.push_back(nullptr);
    return v;
}

}  // namespace

bool toolAvailable(const std::string& name) {
    if (name.find('/') != std::string::npos) return access(name.c_str(), X_OK) == 0;
    const char* path = std::getenv("PATH");
    if (!path) return false;
    std::stringstream ss(path);
    std::string dir;
    while (std::getline(ss, dir, ':')) {
        if (dir.empty()) dir = ".";
        std::string full = dir + "/" + name;
        if (access(full.c_str(), X_OK) == 0) return true;
    }
    return false;
}

Result run(const std::vector<std::string>& argv) {
    Result r;
    if (argv.empty()) return r;
    ignoreSigpipeOnce();
    int outP[2], errP[2];
    if (!makePipe(outP)) return r;
    if (!makePipe(errP)) { close(outP[0]); close(outP[1]); return r; }

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, outP[1], 1);
    posix_spawn_file_actions_adddup2(&fa, errP[1], 2);

    auto av = toArgv(argv);
    pid_t pid = -1;
    int rc = posix_spawnp(&pid, argv[0].c_str(), &fa, nullptr, av.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(outP[1]);
    close(errP[1]);
    if (rc != 0) {
        close(outP[0]); close(errP[0]);
        r.err = std::string("cannot execute '") + argv[0] + "': " + std::strerror(rc);
        return r;
    }

    struct pollfd fds[2] = {{outP[0], POLLIN, 0}, {errP[0], POLLIN, 0}};
    bool open[2] = {true, true};
    char buf[65536];
    while (open[0] || open[1]) {
        int pr = poll(fds, 2, -1);
        if (pr < 0) { if (errno == EINTR) continue; break; }
        for (int i = 0; i < 2; ++i) {
            if (!open[i] || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t n = read(fds[i].fd, buf, sizeof buf);
            if (n > 0) (i == 0 ? r.out : r.err).append(buf, size_t(n));
            else if (n == 0 || (n < 0 && errno != EINTR)) { open[i] = false; fds[i].fd = -1; }
        }
    }
    close(outP[0]);
    close(errP[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    r.exitCode = decodeStatus(status);
    return r;
}

Child::~Child() {
    closeStdin();
    if (outFd_ >= 0) { close(outFd_); outFd_ = -1; }
    if (running()) terminate();
}

bool Child::start(const std::vector<std::string>& argv, bool pipeStdin, bool pipeStdout,
                  const std::string& stderrPath) {
    if (argv.empty() || pid_ > 0) return false;
    ignoreSigpipeOnce();
    int inP[2] = {-1, -1}, outP[2] = {-1, -1};
    if (pipeStdin && !makePipe(inP)) return false;
    if (pipeStdout && !makePipe(outP)) {
        if (pipeStdin) { close(inP[0]); close(inP[1]); }
        return false;
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (pipeStdin) posix_spawn_file_actions_adddup2(&fa, inP[0], 0);
    else posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    if (pipeStdout) posix_spawn_file_actions_adddup2(&fa, outP[1], 1);
    else posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    if (!stderrPath.empty())
        posix_spawn_file_actions_addopen(&fa, 2, stderrPath.c_str(),
                                         O_WRONLY | O_CREAT | O_APPEND, 0644);
    else
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);

    auto av = toArgv(argv);
    pid_t pid = -1;
    int rc = posix_spawnp(&pid, argv[0].c_str(), &fa, nullptr, av.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (pipeStdin) close(inP[0]);
    if (pipeStdout) close(outP[1]);
    if (rc != 0) {
        if (pipeStdin) close(inP[1]);
        if (pipeStdout) close(outP[0]);
        return false;
    }
    pid_ = pid;
    inFd_ = pipeStdin ? inP[1] : -1;
    outFd_ = pipeStdout ? outP[0] : -1;
    reaped_ = false;
    return true;
}

bool Child::writeAll(const void* data, size_t len) {
    if (inFd_ < 0) return false;
    const char* p = static_cast<const char*>(data);
    while (len) {
        ssize_t n = write(inFd_, p, len);
        if (n < 0) { if (errno == EINTR) continue; return false; }
        p += n; len -= size_t(n);
    }
    return true;
}

bool Child::readExact(void* data, size_t len) {
    if (outFd_ < 0) return false;
    char* p = static_cast<char*>(data);
    while (len) {
        ssize_t n = read(outFd_, p, len);
        if (n < 0) { if (errno == EINTR) continue; return false; }
        if (n == 0) return false;
        p += n; len -= size_t(n);
    }
    return true;
}

void Child::closeStdin() {
    if (inFd_ >= 0) { close(inFd_); inFd_ = -1; }
}

int Child::wait() {
    if (pid_ <= 0) return exit_;
    if (!reaped_) {
        int status = 0;
        while (waitpid(pid_, &status, 0) < 0 && errno == EINTR) {}
        exit_ = decodeStatus(status);
        reaped_ = true;
    }
    return exit_;
}

void Child::terminate() {
    if (!running()) return;
    kill(pid_, SIGTERM);
    for (int i = 0; i < 40; ++i) {  // up to ~2 s grace
        int status = 0;
        pid_t r = waitpid(pid_, &status, WNOHANG);
        if (r == pid_) { exit_ = decodeStatus(status); reaped_ = true; return; }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    kill(pid_, SIGKILL);
    wait();
}

}  // namespace proc
}  // namespace lumabridge
