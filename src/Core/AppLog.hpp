#pragma once

#include <string>
#include <fstream>
#include <mutex>
#include <ctime>
#include <cstdarg>
#include <cstdio>

#ifdef _WIN32
#include <Windows.h>
#include <ShlObj.h>
#endif

#ifdef __ANDROID__
#include <android/log.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace AppLog
{
inline std::mutex& LogMutex() { static std::mutex m; return m; }
inline std::string& LogPath() { static std::string p; return p; }
inline bool& LogReady() { static bool r = false; return r; }

#ifdef __ANDROID__
// 安卓应用进程的私有可写目录。
// 不能靠 getenv("HOME")：Android 应用进程根本不导出 HOME，取不到就只能退到
// /data/local/tmp —— 那是 shell 的目录，应用没有写权限（实测报
// create config dir failed: Permission denied path=/data/local/tmp/Config）。
// 这里用内核暴露的 /proc/self/cmdline（就是包名，如 com.zukiz.mhyscanner）
// 拼出 /data/data/<pkg>/files，属于应用自己，不需要任何权限。
inline std::string AndroidPrivateDir()
{
    static std::string cached;
    if (!cached.empty()) return cached;
    std::string pkg;
    if (FILE* f = fopen("/proc/self/cmdline", "rb"))
    {
        char buf[256]{};
        const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        for (size_t i = 0; i < n; ++i)
        {
            if (buf[i] == '\0') break;
            pkg.push_back(buf[i]);
        }
    }
    // cmdline 末段可能是 ":service" 之类的子进程后缀，截掉。
    const size_t colon = pkg.find(':');
    if (colon != std::string::npos) pkg.resize(colon);
    if (pkg.empty()) pkg = "unknown.package";
    cached = "/data/data/" + pkg + "/files";
    return cached;
}
#endif

inline std::string GetExeDir()
{
#ifdef _WIN32
    char buf[MAX_PATH]{};
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string s(buf);
    size_t p = s.find_last_of("\\/");
    return p == std::string::npos ? std::string(".") : s.substr(0, p);
#else
    return ".";
#endif
}

inline std::string NowStr(const char* fmt)
{
    char buf[64]{};
    time_t t = time(nullptr);
    struct tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    strftime(buf, sizeof(buf), fmt, &tmv);
    return buf;
}

inline void Init()
{
    std::lock_guard<std::mutex> lock(LogMutex());
    if (LogReady()) return;
#ifdef _WIN32
    std::string dir = GetExeDir() + "\\logs";
    CreateDirectoryA(dir.c_str(), nullptr);
    LogPath() = dir + "\\log_" + NowStr("%Y%m%d_%H%M%S") + ".txt";
#elif defined(__ANDROID__)
    // 安卓上 GetExeDir() 返回 "."，进程 cwd 是 "/"（不可写），
    // 原来的 system("mkdir -p ./logs") 必然失败，ofstream 打不开文件，
    // LogReady() 永远是 false —— 于是崩溃时一条日志都没有，谁都查不出原因。
    // 改用应用私有目录（/data/data/<pkg>/files/logs），不需要任何权限。
    std::string dir = AndroidPrivateDir() + "/logs";
    (void)mkdir(AndroidPrivateDir().c_str(), 0770);
    (void)mkdir(dir.c_str(), 0770);
    LogPath() = dir + "/log_" + NowStr("%Y%m%d_%H%M%S") + ".txt";
#else
    std::string dir = GetExeDir() + "/logs";
    std::string cmd = "mkdir -p \"" + dir + "\"";
    (void)system(cmd.c_str());
    LogPath() = dir + "/log_" + NowStr("%Y%m%d_%H%M%S") + ".txt";
#endif
    std::ofstream f(LogPath(), std::ios::app);
    if (f.is_open())
    {
        f << "=== MHY_Scanner log started ===\n"
          << "Time: " << NowStr("%Y-%m-%d %H:%M:%S") << "\n"
          << "Exe dir: " << GetExeDir() << "\n\n";
        LogReady() = true;
    }
}

inline void Write(const char* level, const std::string& msg)
{
#ifdef __ANDROID__
    // 安卓侧同步打一份到 logcat：文件可能因权限/沙箱问题写不进去，
    // logcat 是 adb 唯一一定能拿到的通道。
    __android_log_print(ANDROID_LOG_INFO, "MHY_Scanner", "[%s] %s", level, msg.c_str());
#endif
    std::lock_guard<std::mutex> lock(LogMutex());
    if (!LogReady()) return;
    std::ofstream f(LogPath(), std::ios::app);
    if (f.is_open())
        f << "[" << NowStr("%H:%M:%S") << "] [" << level << "] " << msg << "\n";
}

inline void Info(const std::string& msg) { Write("INFO", msg); }
inline void Warn(const std::string& msg) { Write("WARN", msg); }
inline void Error(const std::string& msg) { Write("ERROR", msg); }

inline void Fatal(const char* what)
{
    Write("FATAL", what ? what : "(null)");
    std::lock_guard<std::mutex> lock(LogMutex());
    if (!LogReady()) return;
    std::ofstream f(LogPath(), std::ios::app);
    if (f.is_open()) f << "*** process terminating ***\n";
}
}

#define APPLOG_INIT()      AppLog::Init()
#define APPLOG_INFO(...)   AppLog::Info(__VA_ARGS__)
#define APPLOG_WARN(...)   AppLog::Warn(__VA_ARGS__)
#define APPLOG_ERROR(...)  AppLog::Error(__VA_ARGS__)
