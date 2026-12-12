// SPDX-License-Identifier: MIT
// LumaBridge — shared infrastructure: hashing, threading, safe subprocesses.
//
// Everything here exists for pipeline-grade operation:
//   * SHA-256 so every deliverable can be fingerprinted in the manifest
//   * parallelFor so the pixel stages scale across cores
//   * proc::  argv-based process spawning (NO shell, so file names can never
//     be interpreted as commands) with pipe streaming for the video path
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lumabridge {

// ------------------------------------------------------------------ hashing
class Sha256 {
public:
    Sha256();
    void update(const void* data, size_t len);
    std::string finalHex();  // lowercase hex digest; object must not be reused

private:
    void block(const uint8_t* p);
    uint32_t h_[8];
    uint8_t buf_[64];
    size_t bufLen_ = 0;
    uint64_t total_ = 0;
};

std::string sha256Hex(const void* data, size_t len);
// Streams the file; returns "" if it cannot be read.
std::string sha256File(const std::string& path);

// ---------------------------------------------------------------- threading
// Global default worker count (0 = hardware concurrency).
void setThreadCount(int n);
int threadCount();

// Per-thread override (used by video workers so N frames in flight do not
// each spawn N pixel threads). 0 restores the global default.
class ScopedThreads {
public:
    explicit ScopedThreads(int n);
    ~ScopedThreads();

private:
    int prev_;
};

// Splits [begin,end) into contiguous chunks and runs body(chunkBegin,chunkEnd)
// on the available threads. Exceptions from any chunk are rethrown.
void parallelFor(int begin, int end, const std::function<void(int, int)>& body);

// -------------------------------------------------------------------- misc
std::string isoNow();
std::string hostName();
std::string toolVersion();
uint64_t availableMemoryBytes();  // best effort, falls back to 4 GiB
uint64_t freeDiskBytes(const std::string& path);  // 0 if unknown
bool fileExists(const std::string& path);
uint64_t fileSize(const std::string& path);
std::string readTextFile(const std::string& path);
bool writeTextFileAtomic(const std::string& path, const std::string& content);

// --------------------------------------------------------------- subprocess
namespace proc {

struct Result {
    int exitCode = -1;       // -1: could not start; 128+n: killed by signal n
    std::string out;         // captured stdout
    std::string err;         // captured stderr
};

// Runs argv[0] (resolved through PATH) without a shell. Captures stdout and
// stderr. Never throws; check exitCode.
Result run(const std::vector<std::string>& argv);

bool toolAvailable(const std::string& name);  // looks the tool up in PATH

// A child process with optional stdin/stdout pipes, used to stream raw video
// frames between ffmpeg and the pipeline without touching the disk.
class Child {
public:
    Child() = default;
    ~Child();
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    // stderrPath: file that receives the child's stderr ("" = discard).
    bool start(const std::vector<std::string>& argv, bool pipeStdin, bool pipeStdout,
               const std::string& stderrPath);
    bool writeAll(const void* data, size_t len);  // false on EPIPE/error
    bool readExact(void* data, size_t len);       // false on EOF/error
    void closeStdin();
    int wait();      // returns exit code (128+signal if killed)
    void terminate();  // SIGTERM then reap
    bool running() const { return pid_ > 0 && !reaped_; }

private:
    int pid_ = -1;
    int inFd_ = -1;
    int outFd_ = -1;
    bool reaped_ = false;
    int exit_ = -1;
};

}  // namespace proc
}  // namespace lumabridge
