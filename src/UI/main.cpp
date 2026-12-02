#include "WindowMain.h"
#include "AppLog.hpp"

#ifdef _WIN32
#include <Windows.h>
#include <DbgHelp.h>
#include <TlHelp32.h>
#endif

// libcurl 的全局初始化。curl 的约定是「curl_global_init 必须在任何其它 curl
// 调用之前、单线程执行」。本项目里第一次 curl_easy_init 可能同时发生在
// 多个后台工作线程中（扫码线程与直播流线程各自发 HTTP 请求），两个线程同时
// 触发 libcurl 的惰性初始化属于官方文档明确标注的不可重入路径，结果是偶发
// ACCESS_VIOLATION。在 QApplication 之前显式初始化，把这段竞态从根上掐掉。
#include <curl/curl.h>

#include <QMessageBox>
#include <QStyleHints>
#include <QApplication>
#include <QThreadPool>
#include <QTimer>
#include <QPointer>
#include <QMetaObject>
#include <opencv2/core/utils/logger.hpp>

#include <fstream>
#include <string>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>

static std::mutex mtx;

// a.exec() 返回后事件循环就没了，后台任务若这时才把结果投回 qApp，
// postEvent 会落在正在析构的 QApplication 上。用这个闸把任务关在门外：
// 退出流程只做「置位 + 短暂 drain」，不保证一定等到，靠它兜住尾巴。
static std::atomic<bool> g_uiAlive{ true };

// 崩溃现场专用写盘：只用 Win32，不碰 AppLog 的 mutex、不构造任何单例。
// 原因很直接 —— AppLog::Error 内部会 lock_guard(LogMutex())，而崩溃线程
// 完全可能正持着这把锁（它当时就在写日志）。同线程重入非递归 std::mutex
// 是未定义行为，Windows 上表现为永久阻塞：CRASH 行、dmp、弹框全都不会发生，
// 用户看到的就是「点一下就没了」。所以这里绕开整条 AppLog 链路。
// 注意它必须放在下面的 #ifdef _WIN32 之外：TerminateHandler 两平台都要。
static void CrashLogRaw(const char* what)
{
#ifdef _WIN32
    if (!what) return;
    std::string path = AppLog::GetExeDir() + "\\logs";
    CreateDirectoryA(path.c_str(), nullptr);
    path += "\\crash.log";
    HANDLE h = CreateFileA(path.c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, what, static_cast<DWORD>(strlen(what)), &written, nullptr);
    WriteFile(h, "\n", 1, &written, nullptr);
    CloseHandle(h);
#else
    (void)what;
#endif
}

#ifdef _WIN32
static bool isOpen()
{
    HANDLE hMutex = CreateMutex(NULL, true, TEXT("ZuKizZ_MHY_Scanner_Mutex_v1"));
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

static const wchar_t* ExceptionName(DWORD code)
{
    switch (code)
    {
    case 0xC0000005: return L"ACCESS_VIOLATION";
    case 0xC0000017: return L"NO_MEMORY";
    case 0xC0000094: return L"DIVIDE_BY_ZERO";
    case 0xC00000FD: return L"STACK_OVERFLOW";
    case 0xC0000409: return L"FAIL_FAST (abort/__fastfail)";
    case 0x80000003: return L"BREAKPOINT";
    default: return L"UNKNOWN";
    }
}

// 崩溃现场补充信息：只用定长栈上缓冲 + Win32，不分配堆、不加锁。
//
// 这一段是整个诊断里最关键的一步。原因：MSVC 默认开 ASLR（/DYNAMICBASE），
// 每次启动模块基址都不同，所以「addr=00007FF68220F3D6」这种裸地址一旦进程
// 退出就再也对不上了 —— 下次启动枚举到的基址是另一套。必须在崩溃当刻，
// 趁地址空间还在，把「落在哪个模块 + 模块内偏移」算出来并写进 crash.log。
// 之后拿 dmp 或直接拿这行偏移去 .pdb 里查，就能定位到函数。
static void WriteCrashContext(_EXCEPTION_POINTERS* ExceptionInfo, DWORD excCode, void* excAddr)
{
#ifdef _WIN32
    static char buf[6144];
    int n = 0;
    auto Append = [&](const char* fmt, auto... args) {
        if (n < 0 || n >= static_cast<int>(sizeof(buf)) - 1) return;
        const int w = wsprintfA(buf + n, fmt, args...);
        if (w > 0) n += w;
        if (n > static_cast<int>(sizeof(buf)) - 2) n = static_cast<int>(sizeof(buf)) - 2;
    };

    Append("thread=%lu pid=%lu\r\n", GetCurrentThreadId(), GetCurrentProcessId());

    // 异常记录里的附加参数：对 ACCESS_VIOLATION 来说，它说明是读还是写、
    // 以及被访问的那个地址到底是什么。这两条经常比调用栈还直接。
    if (ExceptionInfo && ExceptionInfo->ExceptionRecord)
    {
        const EXCEPTION_RECORD* r = ExceptionInfo->ExceptionRecord;
        Append("exception_flags=0x%08lX number_of_parameters=%lu\r\n",
               static_cast<unsigned long>(r->ExceptionFlags),
               static_cast<unsigned long>(r->NumberParameters));

        for (DWORD i = 0; i < r->NumberParameters && i < 2; ++i)
            Append("param[%lu]=0x%p\r\n", static_cast<unsigned long>(i),
                   reinterpret_cast<void*>(r->ExceptionInformation[i]));

        if (excCode == 0xC0000005 && r->NumberParameters >= 2)
        {
            const ULONG_PTR op = r->ExceptionInformation[0];
            const char* kind = (op == 0) ? "READ"
                             : (op == 1) ? "WRITE"
                             : (op == 8) ? "EXECUTE(DEP)"
                                         : "UNKNOWN";
            Append("access=%s target=0x%p\r\n", kind,
                   reinterpret_cast<void*>(r->ExceptionInformation[1]));
        }
    }

    // 命中模块 + 偏移
    const auto crashAddr = reinterpret_cast<unsigned long long>(excAddr);
    const auto mainBase  = reinterpret_cast<unsigned long long>(GetModuleHandleW(nullptr));
    Append("addr_hex=0x%llX\r\n", crashAddr);
    Append("main_module_base=0x%llX\r\n", mainBase);

    bool located = false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
                                          GetCurrentProcessId());
    if (snap != INVALID_HANDLE_VALUE)
    {
        MODULEENTRY32W me{};
        me.dwSize = sizeof(me);
        if (Module32FirstW(snap, &me))
        {
            do
            {
                const auto base = reinterpret_cast<unsigned long long>(me.modBaseAddr);
                const auto size = static_cast<unsigned long long>(me.modBaseSize);
                if (crashAddr >= base && crashAddr < base + size)
                {
                    char name[512]{};
                    WideCharToMultiByte(CP_UTF8, 0, me.szModule, -1, name,
                                        sizeof(name) - 1, nullptr, nullptr);
                    Append("module=%s\r\n", name);
                    Append("module_base=0x%llX\r\n", base);
                    Append("module_size=0x%llX\r\n", size);
                    Append("module_offset=0x%llX\r\n", crashAddr - base);
                    Append("in_main_module=%s\r\n",
                           (base == mainBase) ? "yes" : "no");
                    located = true;
                    break;
                }
            } while (Module32NextW(snap, &me));
        }
        CloseHandle(snap);
    }

    if (!located)
        Append("module=(未在任何已加载模块内：可能是已卸载模块、栈地址或堆地址)\r\n");

    buf[n] = '\0';
    CrashLogRaw(buf);
#else
    (void)ExceptionInfo; (void)excCode; (void)excAddr;
#endif
}

static long ExceptionFilter(_EXCEPTION_POINTERS* ExceptionInfo)
{
    std::lock_guard<std::mutex> lock(mtx);
    WCHAR szFileName[MAX_PATH]{ 0 };
    WCHAR szVersion[]{ TEXT("ZuKizZ_MHY_Scanner") };
    SYSTEMTIME stLocalTime;
    GetLocalTime(&stLocalTime);
    // dump 以前只给文件名，CreateFileW 按**当前工作目录**解析 —— 从快捷方式、
    // 计划任务或别处 cd 后启动时，dmp 会落在那个目录，用户在 exe 旁边永远
    // 找不到。改成 exe 目录下的绝对路径。
    WCHAR szDir[MAX_PATH]{ 0 };
    GetModuleFileNameW(nullptr, szDir, MAX_PATH);
    if (WCHAR* slash = wcsrchr(szDir, L'\\')) *(slash + 1) = L'\0';
    else szDir[0] = L'\0';
    wsprintfW(szFileName, L"%s%s-%04d%02d%02d-%02d%02d%02d.dmp",
              szDir, szVersion, stLocalTime.wYear, stLocalTime.wMonth, stLocalTime.wDay,
              stLocalTime.wHour, stLocalTime.wMinute, stLocalTime.wSecond);

    DWORD excCode = (ExceptionInfo && ExceptionInfo->ExceptionRecord)
        ? ExceptionInfo->ExceptionRecord->ExceptionCode : 0;
    void* excAddr = (ExceptionInfo && ExceptionInfo->ExceptionRecord)
        ? ExceptionInfo->ExceptionRecord->ExceptionAddress : nullptr;

    {
        WCHAR msg[512]{};
        wsprintfW(msg, L"CRASH code=0x%08X (%s) addr=%p",
                  excCode, ExceptionName(excCode), excAddr);
        char narrow[512]{};
        WideCharToMultiByte(CP_UTF8, 0, msg, -1, narrow, sizeof(narrow), nullptr, nullptr);
        char dumpName[MAX_PATH]{};
        WideCharToMultiByte(CP_UTF8, 0, szFileName, -1, dumpName, sizeof(dumpName), nullptr, nullptr);
        // 先写不依赖锁的那份，确保无论后面发生什么都留下一行线索。
        CrashLogRaw(narrow);
        CrashLogRaw((std::string("dump file: ") + dumpName).c_str());
        // 把「崩溃地址 → 模块 + 偏移」当场算出来。MSVC 默认 ASLR，重启后基址
        // 全变，裸地址事后无法对上，必须趁现在这个进程还没死就问出来。
        WriteCrashContext(ExceptionInfo, excCode, excAddr);
        // 这里**刻意不再调用 AppLog::Error**：Write() 内部 lock_guard(LogMutex())，
        // 而崩溃线程完全可能正持着这把锁（它当时就在写日志）。同线程重入
        // 非递归 std::mutex 是未定义行为，Windows 上就是永久阻塞 —— dmp 和
        // 弹框都不会发生，用户看到的是「点一下直接没了」。以前「有时有框、
        // 有时直接消失」两种表现，差异就在这把锁抢没抢到。
        // MarkCrash 保留：它只碰自己的文件、不进 LogMutex，下次启动还能把
        // 崩溃现场并进用户发来的反馈里。
    }

    HANDLE hFile{ CreateFileW(szFileName, GENERIC_WRITE, FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL) };
    if (hFile != INVALID_HANDLE_VALUE)
    {
        MINIDUMP_EXCEPTION_INFORMATION ExInfo;
        ExInfo.ThreadId = GetCurrentThreadId();
        ExInfo.ExceptionPointers = ExceptionInfo;
        ExInfo.ClientPointers = FALSE;
        // MiniDumpNormal 只留崩溃线程的栈；加上 WithThreadInfo 才能看到
        // 出事那一刻其它线程各自停在哪个调用上 —— 排查「后台线程踩了别人的
        // 对象」这类问题，靠的就是这份线程快照。体积代价很小（几十 KB）。
        //
        // 2026-11-27 补充（1.0.7）：上一版只用 Normal|ThreadInfo，实测 dump 里
        // 有线程栈、没有堆 —— ExceptionStream 的 Rcx/Rbx 指向堆时读不出内容，
        // 「谁把这块堆复用成了别的对象」这一环无法从 dump 直接确认，只能靠源码
        // 反推。这里补三个位：
        //   WithIndirectlyReferencedMemory —— 栈/寄存器间接引用到的内存页（含堆块）
        //   WithProcessThreadData          —— 全线程环境块，回溯跨线程问题用
        //   WithDataSegs                   —— 数据段，含 RTTI/vtable 区，便于核对
        //                                        虚表指针是否落到了 .rdata
        // 仍然不加 WithFullMemory：那个会写到几百 MB，发布版不能这么干。
        const MINIDUMP_TYPE dumpType =
            static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo
                                       | MiniDumpWithIndirectlyReferencedMemory
                                       | MiniDumpWithProcessThreadData
                                       | MiniDumpWithDataSegs);
        BOOL bOK{ MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hFile, dumpType, &ExInfo, NULL, NULL) };
        CloseHandle(hFile);
        CrashLogRaw(bOK ? "minidump written" : "minidump FAILED");
        LPCWSTR lpText = L"即将退出，已写入小型内存转储";
        LPCWSTR lpCaption = L"意外崩溃！";
        UINT uType = MB_OK | MB_ICONINFORMATION;
        MessageBoxW(NULL, lpText, lpCaption, uType);
    }
    else
    {
        CrashLogRaw("cannot create dump file");
    }
    return EXCEPTION_EXECUTE_HANDLER;
}
#else
static bool isOpen()
{
    return false;
}
#endif

static void TerminateHandler()
{
    // 同样只用裸 Win32：能走到 terminate 说明进程已经要死了，任何加锁、
    // 任何单例构造、任何 IO 流都可能二次出事。AppLog::Fatal 内部还要再
    // 抢一次 LogMutex，在「terminate 由持锁线程触发」时等于自杀式阻塞。
    CrashLogRaw("FATAL std::terminate called (uncaught exception in thread?)");
    std::abort();
}

int main(int argc, char* argv[])
{
#ifdef _WIN32
    UINT utf8 = 65001;
    SetConsoleOutputCP(utf8);
    SetUnhandledExceptionFilter(ExceptionFilter);
#endif
    // 必须在任何工作线程跑起来之前、在主线程里做掉。扫码线程与直播流线程都会
    // 发 HTTP 请求，谁先到谁触发 libcurl 的惰性初始化；放到这里就没有「谁先」
    // 这回事了。
    curl_global_init(CURL_GLOBAL_DEFAULT);

    std::set_terminate(TerminateHandler);
    APPLOG_INIT();
    APPLOG_INFO("app starting");
    cv::utils::logging::setLogLevel(cv::utils::logging::LOG_LEVEL_ERROR);

    try
    {
        QApplication a(argc, argv);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        QApplication::styleHints()->setColorScheme(Qt::ColorScheme::Light);
#endif
        APPLOG_INFO("QApplication created");
        if (isOpen())
        {
            APPLOG_INFO("another instance running, exiting");
#ifdef _WIN32
            HWND hwnd = FindWindowW(NULL, L"ZuKizZ_MHY_Scanner");
            if (hwnd == NULL)
            {
                return 0;
            }
            if (GetForegroundWindow() == hwnd)
            {
                return 0;
            }
            ShowWindow(hwnd, SW_MINIMIZE);
            ShowWindow(hwnd, SW_SHOWNORMAL);
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE);
            SetForegroundWindow(hwnd);
            SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE);
#endif
            return -1;
        }

        WindowMain w;
        w.show();
        APPLOG_INFO("main window shown, entering event loop");

        int ret = a.exec();
        // 事件循环已经停了：此后任何回投都只能是丢给已析构的 qApp。
        g_uiAlive.store(false);
        // 退出前等待线程池收尾，避免任务仍在访问已析构的控件
        QThreadPool::globalInstance()->waitForDone(5000);
        // 与上面的 curl_global_init 配对。放在 waitForDone 之后：还有任务在跑
        // 时清理全局态，等于把 curl 从正在使用它的线程脚下抽走。
        curl_global_cleanup();
        APPLOG_INFO("event loop exited, code=" + std::to_string(ret));
        return ret;
    }
    catch (const std::exception& e)
    {
        AppLog::Error(std::string("main exception: ") + e.what());
#ifdef _WIN32
        MessageBoxA(NULL, e.what(), "Error", MB_OK | MB_ICONERROR);
#else
        QMessageBox::critical(nullptr, "Error", e.what());
#endif
        return 1;
    }
    catch (...)
    {
        AppLog::Error("main unknown exception");
#ifdef _WIN32
        MessageBoxA(NULL, "Unknown error", "Error", MB_OK | MB_ICONERROR);
#else
        QMessageBox::critical(nullptr, "Error", "Unknown error");
#endif
        return 1;
    }
}
