#include "QRCodeForScreen.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <QFuture>
#include <QtConcurrent/QtConcurrent>
#include <QThreadPool>

#include "QRScanner.h"
#include "AppLog.hpp"

#ifndef __ANDROID__
#include "ScreenScan.h"
#include "ScreenShotDXGI.hpp"
#endif

// 每轮抓帧之间额外强睡多久。
//
// 这里原来是 200，意味着主循环每 200ms 才抓一帧，叠上 getFrame 的最长超时，
// 屏幕上一个新出现的二维码最坏要 300ms 才被看到一次。而解码本身不是瓶颈：
// 用本工程真正使用的 WeChatQRCode（detect + sr 模型，scaleFactor 0.4）实测，
// 1280x720 一帧只要 10~22ms，缩到 640x360 只要 3ms 左右。
//
// 真正决定扫描频率的是「抓帧不阻塞、解码多线程、命中即用」，所以这个值归零：
// 循环由 getFrame(GETFRAME_WAIT_MS) 本身限速（没有新帧就阻塞在那里，不烧 CPU），
// 有新帧就立刻醒来抓走。想让 CPU 再低一点可以把它调回 1~5。
#define DELAYED 0

// 每轮等新帧的最长毫秒数。屏幕静止时阻塞在这里（DXGI 会一直等到超时或画面变化），
// 所以不会空转烧 CPU；屏幕一变就立刻返回，延迟就是这一帧的合成延迟。
// 想更省 CPU 可以调大，代价是新帧最多晚这么久才被抓到。
#define GETFRAME_WAIT_MS 5

#ifndef __ANDROID__
namespace
{
/// 解码器池：让 QRScanner（内含 WeChatQRCode 的 4 个 caffe 模型，重对象）
/// 的生命周期从「线程退出」这个最不可控的时机，改到「这一轮扫描结束」。
///
/// 原来用的是 thread_local QRScanner：
///   1. 析构点绑在线程退出上，而该线程可能被 QThread 的强杀接口在任意指令边界
///      掐死，于是它永远不析构，模型常驻内存；
///   2. 每重开一次「监视屏幕」就多驻留一份，WeChatQRCode 内部持有 cv::dnn::Net
///      与自己的缓冲，反复叠加之后在 detectAndDecode 里踩 UAF（minidump 落在
///      opencv_world4.dll+0x168BF00 的 .rdata）。
///
/// 池里放 N 份**互相独立**的解码器而不是共享 1 份：QThreadPool 的并发度是
/// threadNumber（=2），两个 worker 会同时调 decodeSingle，而
/// cv::dnn::Net::forward 会写自己的 blob / layer 内部状态，不可重入。
/// 共享一份等于把崩溃源从「线程被强杀」换成「两线程同写一块网络内存」。
///
/// 租借/归还走 RAII：worker 里任何一条 return 都会自动归还，不会漏。
class ScannerPool
{
public:
    explicit ScannerPool(int n) :
        m_count((n > 0) ? n : 1)
    {
        // 只预留容量，不在这里构造解码器：QRScanner 的构造函数要读 4 个 caffe
        // 模型，提前在 LoginOfficial 开头建满会让「点监视屏幕」同步卡在模型
        // 加载上。原来 thread_local 也是懒的（第一次 worker 跑到才构造），
        // 这里保持一致，只是把生命周期从线程挪到了本池。
        m_scanners.reserve(static_cast<size_t>(m_count));
    }

    /// 取一个空闲解码器；全在用（池满）时返回 nullptr，调用方直接丢这一帧 ——
    /// 与 tryStart 池满即丢的语义一致，不排队、不阻塞主循环。
    std::shared_ptr<QRScanner> acquire()
    {
        std::lock_guard<std::mutex> lock(m_mtx);
        for (auto& scanner : m_scanners)
        {
            if (scanner.busy)
            {
                continue;
            }
            // 首次用到这一格才真正构造。
            if (!scanner.ptr)
            {
                if (!createEntry(scanner))
                {
                    return nullptr;
                }
            }
            scanner.busy = true;
            return scanner.ptr;
        }
        // 并发度还没到上限（worker 数是 threadNumber，格子按需长到那么多）。
        if (static_cast<int>(m_scanners.size()) < m_count)
        {
            Entry entry;
            if (!createEntry(entry))
            {
                return nullptr;
            }
            entry.busy = true;
            m_scanners.push_back(std::move(entry));
            return m_scanners.back().ptr;
        }
        return nullptr;
    }

    void release(const std::shared_ptr<QRScanner>& ptr)
    {
        std::lock_guard<std::mutex> lock(m_mtx);
        for (auto& scanner : m_scanners)
        {
            if (scanner.ptr == ptr)
            {
                scanner.busy = false;
                return;
            }
        }
    }

    /// worker 侧的作用域守卫：构造即租借，析构即归还；租不到时 get() 为空。
    class Lease
    {
    public:
        Lease(ScannerPool& pool, std::shared_ptr<ScannerPool> keepAlive) :
            m_pool(&pool), m_keepAlive(std::move(keepAlive))
        {
            m_scanner = m_pool->acquire();
        }
        ~Lease()
        {
            if (m_scanner)
            {
                m_pool->release(m_scanner);
            }
        }
        Q_DISABLE_COPY(Lease)
        [[nodiscard]] const std::shared_ptr<QRScanner>& get() const { return m_scanner; }

    private:
        ScannerPool* m_pool;
        std::shared_ptr<ScannerPool> m_keepAlive;
        std::shared_ptr<QRScanner> m_scanner;
    };

private:
    struct Entry
    {
        std::shared_ptr<QRScanner> ptr;
        bool busy{ false };
    };

    /// 真正构造一台解码器；失败（模型缺失且回退也建不出来）时返回 false。
    /// QRScanner 的构造函数自己会 catch 掉 WeChatQRCode 的异常并回退到
    /// cv::QRCodeDetector，所以这里只需要兜 std::bad_alloc 一类。
    static bool createEntry(Entry& entry)
    {
        try
        {
            entry.ptr = std::make_shared<QRScanner>();
        }
        catch (const std::exception& e)
        {
            APPLOG_ERROR(std::string("QRScreen: QRScanner ctor threw: ") + e.what());
            return false;
        }
        catch (...)
        {
            APPLOG_ERROR("QRScreen: QRScanner ctor threw (unknown)");
            return false;
        }
        return entry.ptr != nullptr;
    }

    const int m_count;
    std::mutex m_mtx;
    std::vector<Entry> m_scanners;
};
}
#endif // !__ANDROID__

QRCodeForScreen::QRCodeForScreen(QObject* parent) :
    QThread(parent),
    m_stop(false)
{
    m_config = &ConfigDate::getInstance();
}

QRCodeForScreen::~QRCodeForScreen()
{
    if (!this->isInterruptionRequested())
    {
        m_stop.store(false);
    }
    this->requestInterruption();
    this->wait();
}

void QRCodeForScreen::setLoginInfo(const std::string& uid, const std::string& token)
{
    this->uid = uid;
    this->gameToken = token;
}

void QRCodeForScreen::setLoginInfo(const std::string& uid, const std::string& token, const std::string& name)
{
    this->uid = uid;
    this->gameToken = token;
    this->m_name = name;
}

void QRCodeForScreen::setLoginInfo1(const std::string& uid, const std::string& stoken, const std::string& mid)
{
    this->uid = uid;
    this->gameToken = stoken;
    this->mid = mid;
}

// —— 票据状态的加锁访问器 ——
// 与 QRCodeForStream 的同名实现一一对应：写在工作线程、读在 UI 线程，
// 裸 std::string 并发就是 UB，收束到这几个函数里。

void QRCodeForScreen::setLastTicket(const std::string& ticket, const std::string& qrCode)
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    lastTicket = ticket;
    lastQrCode = qrCode;
}

void QRCodeForScreen::setLastTicket(const std::string& ticket)
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    lastTicket = ticket;
}

bool QRCodeForScreen::isSameLastTicket(const std::string& ticket) const
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    return lastTicket == ticket;
}

std::string QRCodeForScreen::lastTicketSnapshot() const
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    return lastTicket;
}

std::string QRCodeForScreen::lastQrCodeSnapshot() const
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    return lastQrCode;
}

void QRCodeForScreen::clearLastTicketOnly()
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    lastTicket.clear();
    lastQrCode.clear();
}

bool QRCodeForScreen::isDeadTicket(const std::string& ticket) const
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    if (m_deadTicket.empty() || m_deadTicket != ticket)
    {
        return false;
    }
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    return now < m_deadUntilMs;
}

void QRCodeForScreen::markTicketDead(const std::string& ticket)
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    m_deadTicket = ticket;
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    m_deadUntilMs = now + kDeadTicketTtlMs;
}

int QRCodeForScreen::noteTransientFailure()
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    // 同 QRCodeForStream：避开 <windows.h> 的 min 宏。
    m_failStreak = (m_failStreak < 6) ? (m_failStreak + 1) : 6;
    const int backoff = 150 * (1 << (m_failStreak - 1));
    return (backoff < kMaxBackoffMs) ? backoff : kMaxBackoffMs;
}

void QRCodeForScreen::clearFailState()
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    m_failStreak = 0;
    m_deadTicket.clear();
    m_deadUntilMs = 0;
}

void QRCodeForScreen::clearDeadTicket()
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    m_deadTicket.clear();
    m_deadUntilMs = 0;
    m_failStreak = 0;
    m_inflightTicket.clear();
}

bool QRCodeForScreen::tryBeginInflight(const std::string& ticket)
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    if (!m_inflightTicket.empty())
    {
        return false;
    }
    m_inflightTicket = ticket;
    return true;
}

void QRCodeForScreen::endInflight()
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    m_inflightTicket.clear();
}

#ifndef __ANDROID__
void QRCodeForScreen::LoginOfficial()
{
    QThreadPool threadPool;
    threadPool.setMaxThreadCount(threadNumber);
    // 解码器改用显式生命周期（原来是 thread_local QRScanner）。
    // 见 ScannerPool 的注释：必须是 N 份独立的解码器，不能共享一份。
    //
    // 原来这里还有一个 auto mtxp = make_shared<mutex>()，用来把「同一时刻只
    // 让一张票在飞」串起来。它被去掉了：那张锁从选票一直持有到确认发信号，
    // 把网络 IO 也圈在里面（单次 6s，auto_login=1 时 18s），期间另一个 worker
    // 的 try_lock 必然失败、整帧丢弃。现在改用 m_inflightTicket 占位，
    // 只在锁内做微秒级的判断，网络请求全部在锁外。
    auto scannerPool = std::make_shared<ScannerPool>(threadNumber);
    ScreenShotDXGI screenshotdxgi;
    int w{ 0 };
    int h{ 0 };
    // 初始化必须判返回值：InitDevice 失败时 m_Device 是空的，InitDupl 里
    // 第一件事就是 m_Device->QueryInterface，直接空指针崩；InitDupl 失败时
    // w/h 保持 0，后面 new UCHAR[0] 再按 h*w 去构造 cv::Mat 就是越界读。
    // 原来这里两个返回值都不看，显示器一换/一锁屏就崩在这一行。
    if (!screenshotdxgi.InitDevice() || !screenshotdxgi.InitDupl(0, w, h) || w <= 0 || h <= 0)
    {
        APPLOG_ERROR("QRScreen: DXGI init failed (w=" + std::to_string(w) + " h=" + std::to_string(h)
                     + "), stop scanning");
        return;
    }
    // 乘 4 之前先转 long，避免 w*h 在 int 上溢出；new 的尺寸用 size_t。
    long mBufferSize = static_cast<long>(w) * h * 4;
    uint8_t* mBuffer = new UCHAR[static_cast<size_t>(mBufferSize)];
    while (m_stop.load())
    {
        // 必须看返回值：2 是「这段时间屏幕没变化」，此时 getFrame 里已经把
        // m_AcquiredDesktopImage 清成 nullptr，再往下走 copyFrameToBuffer 会拿
        // 空指针去 GetDesc/CopyResource（第一次超时就崩）。1 是 duplication 本身坏了。
        // 以前这里不看返回值，屏幕静止一下就踩这个坑。
        const int frameRet = screenshotdxgi.getFrame(GETFRAME_WAIT_MS);
        if (frameRet != 0)
        {
            if (frameRet == 1)
            {
                // duplication 失效（切屏/锁屏/拔显示器）：重建一次，重建不成再退出。
                // InitDevice 的返回值也必须看：它失败时 m_Device 是空的，下面
                // InitDupl 第一件事就是 m_Device->QueryInterface，直接空指针崩。
                if (!screenshotdxgi.InitDevice() || !screenshotdxgi.InitDupl(0, w, h))
                {
                    APPLOG_ERROR("QRScreen: re-init desktop duplication failed, stop scanning");
                    break;
                }
                const long newSize = static_cast<long>(w) * h * 4;
                if (newSize != mBufferSize)
                {
                    delete[] mBuffer;
                    mBufferSize = newSize;
                    mBuffer = new UCHAR[static_cast<size_t>(mBufferSize)];
                }
            }
            // 已经等过 GETFRAME_WAIT_MS，直接进下一轮，不再额外睡眠。
            continue;
        }

        // 判返回值：copyFrameToBuffer 现在会在设备/帧无效、Map 失败时返回 false
        // （以前它恒返回 true，这里不看也没区别）。失败时 mBuffer 里是上一帧的旧
        // 像素，喂给解码器只会白烧 CPU。注意 doneWithFrame 无论如何都要调，
        // 否则 DXGI 不再合成下一帧，循环会卡死在等待上。
        const bool copied = screenshotdxgi.copyFrameToBuffer(&mBuffer, mBufferSize);
        screenshotdxgi.doneWithFrame();
        if (!copied)
        {
            continue;
        }
        cv::Mat img;
        cv::resize(cv::Mat(h, w, CV_8UC4, mBuffer), img, { 1280, 720 });
#ifndef SHOW
        cv::imshow("Video_Stream", img);
        cv::waitKey(1);
#endif
        // 帧已在调度解码之前还掉（见上面 doneWithFrame 那行）：DXGI 在 ReleaseFrame
        // 之前不会吐出下一帧，以前是先 sleep(200) 再 doneWithFrame，
        // 等于每 200ms 才允许系统合成一帧。

        // 捕获方式：[this, scannerPool, img=move] 全为值捕获。
        // 原来这里是 [&]，worker 跑在主循环栈帧之外，主循环一退出引用就悬垂
        // （当时的 mtx 就在那个栈帧里，是堆栈上的 UAF）。
        threadPool.tryStart([this, scannerPool, img = std::move(img)]() {
            // 从池里租一台解码器；池满说明所有解码器都在忙，直接丢这一帧。
            ScannerPool::Lease lease(*scannerPool, scannerPool);
            if (!lease.get())
            {
                return;
            }
            std::string str;
            lease.get()->decodeSingle(img, str);
            std::string ticket;
            if (!parseOfficialQRCode(str, ticket))
            {
                return;
            }
            if (isSameLastTicket(ticket))
            {
                return;
            }
            // 判死的票（-106 过期 / -107 已使用）不再重投。
            // 屏幕这边原来失败只 emit 一行状态就 return，不写任何状态，
            // 于是同一张已经被消费掉的码会被每帧重新投出去 —— 与直播流是同一个缺口。
            if (isDeadTicket(ticket))
            {
                return;
            }
            // 占位判断放锁内（微秒级），换票与确认全部移到锁外。
            // 原来 mtxp 从选票一直持有到确认发信号结束：单次换票上限 6s，
            // auto_login=1 时锁内还要串 scan+confirm，上限 18s，
            // 期间另一个 worker 的 try_lock 必然失败 → 整帧丢弃。
            if (!tryBeginInflight(ticket))
            {
                return;
            }
            if (!m_stop.load())
            {
                endInflight();
                return;
            }
            const PandaScanResult scanResult = PandaScanQRCode(scanUrl, ticket, gameType);
            if (!scanResult.ok())
            {
                if (scanResult.terminal())
                {
                    markTicketDead(ticket);
                    APPLOG_WARN("QRScreen: ticket terminal, retcode=" +
                                std::to_string(scanResult.retcode) + " msg=" + scanResult.message);
                    Q_EMIT statusText(scanResult.retcode == -107
                        ? QString::fromUtf8("该二维码已被使用，等主播刷新新的码（自动跳过此码）")
                        : QString::fromUtf8("该二维码已过期，等主播刷新新的码（自动跳过此码）"));
                }
                else
                {
                    const int backoff = noteTransientFailure();
                    APPLOG_WARN("QRScreen: ticket transient failure, retcode=" +
                                std::to_string(scanResult.retcode) + " backoffMs=" + std::to_string(backoff));
                    Q_EMIT statusText(QString::fromUtf8("换票失败（网络/服务异常），%1ms 后重试…").arg(backoff));
                }
                endInflight();
                return;
            }
            clearFailState();
            setLastTicket(ticket, scanResult.passportQrUrl);
            bool autoLogin = false;
            {
                nlohmann::json config = nlohmann::json::parse(m_config->getConfig(), nullptr, false);
                if (!config.is_discarded() && config.is_object())
                    autoLogin = config.value("auto_login", false);
                else
                    APPLOG_ERROR("QRScreen: config parse failed (official)");
            }
            if (autoLogin)
            {
                try { continueLastLogin(); }
                catch (const std::exception& e) { APPLOG_ERROR(std::string("QRScreen continueLastLogin: ") + e.what()); }
                catch (...) { APPLOG_ERROR("QRScreen continueLastLogin unknown exception"); }
            }
            else
            {
                emit loginConfirm(gameType, true);
            }
            // 不再 stop()：扫中之后继续监视屏幕，否则同一块屏幕上换一张码
            // 就再也抓不到，用户得重新点「监视屏幕」。
            // 同一张码不会重复触发，由 isSameLastTicket() + isDeadTicket() 挡住。
            endInflight();
        });

        // 帧已经在调度解码之前还掉了（见上面 doneWithFrame 那行），
        // 这里只做可选的额外让位：DELAYED 现在是 0，等价于不睡。
        if (DELAYED > 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(DELAYED));
        }
    }
    delete[] mBuffer;
}

void QRCodeForScreen::LoginBH3BiliBili()
{
    QThreadPool threadPool;
    threadPool.setMaxThreadCount(threadNumber);
    // 同 LoginOfficial：解码器不放在栈 / thread_local 上；票据互斥改用
    // m_inflightTicket 占位（见 LoginOfficial 里的说明），不再需要栈上 mutex。
    auto scannerPool = std::make_shared<ScannerPool>(threadNumber);
    ScreenShotDXGI screenshotdxgi;
    int w{ 0 };
    int h{ 0 };
    // 同 LoginOfficial：不判返回值时 InitDevice 失败会让 InitDupl 空指针解引用，
    // InitDupl 失败会让 w/h 停在 0 并在后面越界读。
    if (!screenshotdxgi.InitDevice() || !screenshotdxgi.InitDupl(0, w, h) || w <= 0 || h <= 0)
    {
        APPLOG_ERROR("QRScreen: DXGI init failed (w=" + std::to_string(w) + " h=" + std::to_string(h)
                     + "), stop scanning (bh3)");
        return;
    }
    long mBufferSize = static_cast<long>(w) * h * 4;
    uint8_t* mBuffer = new UCHAR[static_cast<size_t>(mBufferSize)];
    while (m_stop.load())
    {
        // 与 LoginOfficial 同理：必须判返回值，超时（2）时帧对象已被清空，
        // 直接 copyFrameToBuffer 会空指针解引用；duplication 失效（1）要重建。
        const int frameRet = screenshotdxgi.getFrame(GETFRAME_WAIT_MS);
        if (frameRet != 0)
        {
            if (frameRet == 1)
            {
                // 同 LoginOfficial：InitDevice 失败会让 InitDupl 空指针解引用。
                if (!screenshotdxgi.InitDevice() || !screenshotdxgi.InitDupl(0, w, h))
                {
                    APPLOG_ERROR("QRScreen: re-init desktop duplication failed, stop scanning (bh3)");
                    break;
                }
                const long newSize = static_cast<long>(w) * h * 4;
                if (newSize != mBufferSize)
                {
                    delete[] mBuffer;
                    mBufferSize = newSize;
                    mBuffer = new UCHAR[static_cast<size_t>(mBufferSize)];
                }
            }
            continue;
        }

        // 同 LoginOfficial：判 copyFrameToBuffer 返回值，但 doneWithFrame 照调。
        const bool copied = screenshotdxgi.copyFrameToBuffer(&mBuffer, mBufferSize);
        screenshotdxgi.doneWithFrame();
        if (!copied)
        {
            continue;
        }
        cv::Mat img;
        cv::resize(cv::Mat(h, w, CV_8UC4, mBuffer), img, { 1280, 720 });
#ifndef SHOW
        cv::imshow("Video_Stream", img);
        cv::waitKey(1);
#endif

        threadPool.tryStart([this, scannerPool, img = std::move(img)]() {
            // 同 LoginOfficial：从池里租一台解码器，池满即丢这一帧。
            ScannerPool::Lease lease(*scannerPool, scannerPool);
            if (!lease.get())
            {
                return;
            }
            std::string str;
            lease.get()->decodeSingle(img, str);
            std::string ticket;
            if (!parseOfficialQRCode(str, ticket) || gameType != GameType::Honkai3)
            {
                return;
            }
            if (isSameLastTicket(ticket))
            {
                return;
            }
            if (isDeadTicket(ticket))
            {
                return;
            }
            if (!tryBeginInflight(ticket))
            {
                return;
            }
            if (!m_stop.load())
            {
                endInflight();
                return;
            }
            if (ret = scanCheck(ticket); ret == ScanRet::SUCCESS)
            {
                clearFailState();
                setLastTicket(ticket);
                bool autoLogin = false;
                {
                    nlohmann::json config = nlohmann::json::parse(m_config->getConfig(), nullptr, false);
                    if (!config.is_discarded() && config.is_object())
                        autoLogin = config.value("auto_login", false);
                    else
                        APPLOG_ERROR("QRScreen: config parse failed (bh3)");
                }
                if (autoLogin)
                {
                    try { continueLastLogin(); }
                    catch (const std::exception& e) { APPLOG_ERROR(std::string("QRScreen continueLastLogin: ") + e.what()); }
                    catch (...) { APPLOG_ERROR("QRScreen continueLastLogin unknown exception"); }
                }
                else
                {
                    emit loginConfirm(GameType::Honkai3_BiliBili, true);
                }
            }
            else
            {
                // scanCheck 分不清「码废了」和「网卡了」，一律按可重试处理并退避。
                const int backoff = noteTransientFailure();
                APPLOG_WARN("QRScreen(bh3): scan failed, backoffMs=" + std::to_string(backoff));
                Q_EMIT statusText(QString::fromUtf8("换票失败，%1ms 后重试…").arg(backoff));
            }
            // 不再 stop()：理由同官方分支。
            endInflight();
        });

        // 同官方分支：帧已在调度解码之前还掉，DELAYED 现在为 0 即不额外睡眠。
        if (DELAYED > 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(DELAYED));
        }
    }
    delete[] mBuffer;
}
#endif // !__ANDROID__

void QRCodeForScreen::continueLastLogin()
{
    switch (servertype)
    {
        using enum ServerType;
    case Official:
    {
        // 先加锁拷一份再解锁：持锁做网络请求会把识别线程一起挡住。
        const std::string qrCopy = lastQrCodeSnapshot();
        bool b = ScanPassportQRLogin(qrCopy, gameToken, mid) &&
                 ConfirmPassportQRLogin(qrCopy, gameToken, mid);
        if (b)
        {
            Q_EMIT loginResults(ScanRet::SUCCESS);
        }
        else
        {
            Q_EMIT loginResults(ScanRet::FAILURE_2);
        }
    }
    break;
    case BH3_BiliBili:
    {
        const std::string ticketCopy = lastTicketSnapshot();
        ret = scanConfirm(ticketCopy, uid, gameToken, m_name);
        Q_EMIT loginResults(ret);
    }
    break;
    default:
        break;
    }
}

void QRCodeForScreen::run()
{
    ret = ScanRet::UNKNOW;
    m_stop.store(true);
#ifdef __ANDROID__
    // Android: frames are pushed from JNI, just keep alive until stop()
    while (m_stop.load())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
#else
#ifndef SHOW
    cv::namedWindow("Video_Stream", cv::WINDOW_AUTOSIZE);
#endif
    switch (servertype)
    {
    case ServerType::Official:
        LoginOfficial();
        break;
    case ServerType::BH3_BiliBili:
        LoginBH3BiliBili();
        break;
    default:
        break;
    }
#ifndef SHOW
    cv::destroyWindow("Video_Stream");
#endif
#endif
}

void QRCodeForScreen::stop()
{
    m_stop.store(false);
    // 让 DXGI 抓帧循环尽快退出：每轮会在 getFrame(GETFRAME_WAIT_MS) 上阻塞，
    // 所以中断信号最多等这一小段就能被看到，不会像原来 getFrame(100) 那样拖到秒级。
    requestInterruption();
}

bool QRCodeForScreen::startScan()
{
    // 同上：QThread::start() 对已在运行的线程是空操作。
    if (isRunning())
    {
        APPLOG_WARN("QRScreen: still running from previous round, requesting graceful stop");
        m_stop.store(false);
        requestInterruption();
        // 只请求停止，绝不强杀。原来这里是 wait(2000) 超时后调 QThread 的强杀接口：
        // 强杀会在任意指令边界把线程掐死，LoginOfficial /
        // LoginBH3BiliBili 栈上的 QThreadPool 和 std::mutex 析构永不执行，
        // 池里的 worker 线程带着它那份 QRScanner（4 个 caffe 模型）永久
        // 驻留；再点一次「监视屏幕」就再叠一层，最终在
        // WeChatQRCode::detectAndDecode 内部 UAF 崩 DEP（minidump 落在
        // opencv_world4.dll+0x168BF00 的 .rdata，指针即被释放的内存池）。
        // 现在停不干净就拒绝启动本轮，由调用方提示用户稍后再点。
        if (!wait(kGracefulJoinMs))
        {
            APPLOG_ERROR("QRScreen: previous round still running after graceful stop; refuse to restart");
            return false;
        }
    }
    ret = ScanRet::UNKNOW;
    // 加锁清票据（原来是裸 clear，与 worker 并发）。
    clearLastTicketOnly();
    // 新一轮：判死的票与退避计数一起清掉。用户点「重新开始」就是「再试一次」，
    // 上一轮的 -107 不该继续压着同一张码。
    clearDeadTicket();
    m_stop.store(true);
    start();
    return isRunning();
}

void QRCodeForScreen::setServerType(const ServerType servertype)
{
    this->servertype = servertype;
}

#ifdef __ANDROID__
void QRCodeForScreen::setConfirmCallback(std::function<void(int)> cb)
{
    m_confirmCb = std::move(cb);
}

void QRCodeForScreen::setResultCallback(std::function<void(int)> cb)
{
    m_resultCb = std::move(cb);
}

void QRCodeForScreen::processFrame(const cv::Mat& frame)
{
    if (!m_stop.load())
    {
        return;
    }
    std::lock_guard<std::mutex> lock(m_frameMtx);

    cv::Mat resized;
    cv::resize(frame, resized, { 1280, 720 });

    thread_local QRScanner qrScanner;
    std::string str;
    qrScanner.decodeSingle(resized, str);
    if (str.empty())
    {
        return;
    }

    switch (servertype)
    {
    case ServerType::Official:
        processOfficialFrame(str);
        break;
    case ServerType::BH3_BiliBili:
        processBH3Frame(str);
        break;
    default:
        break;
    }
}

void QRCodeForScreen::processOfficialFrame(const std::string& str)
{
    std::string ticket;
    if (!parseOfficialQRCode(str, ticket))
    {
        return;
    }
    if (isSameLastTicket(ticket))
    {
        return;
    }
    if (isDeadTicket(ticket))
    {
        return;
    }

    const PandaScanResult scanResult = PandaScanQRCode(scanUrl, ticket, gameType);
    if (!scanResult.ok())
    {
        // 安卓侧保留「失败即停」的老语义（stop()），但把 -106/-107 这种
        // 终局错误也记下来，避免重启后又拿同一张死票去打。
        if (scanResult.terminal())
        {
            markTicketDead(ticket);
        }
        if (m_resultCb) m_resultCb(static_cast<int>(ScanRet::FAILURE_1));
        stop();
        return;
    }
    clearFailState();
    setLastTicket(ticket, scanResult.passportQrUrl);

    bool autoLogin = false;
    {
        nlohmann::json config = nlohmann::json::parse(m_config->getConfig(), nullptr, false);
        if (!config.is_discarded() && config.is_object())
            autoLogin = config.value("auto_login", false);
        else
            APPLOG_ERROR("QRScreen: config parse failed (official android)");
    }
    if (autoLogin)
    {
        try { continueLastLogin(); }
        catch (const std::exception& e) { APPLOG_ERROR(std::string("QRScreen continueLastLogin: ") + e.what()); }
        catch (...) { APPLOG_ERROR("QRScreen continueLastLogin unknown exception"); }
    }
    else
    {
        if (m_confirmCb) m_confirmCb(static_cast<int>(gameType));
    }
    stop();
}

void QRCodeForScreen::processBH3Frame(const std::string& str)
{
    std::string ticket;
    if (!parseOfficialQRCode(str, ticket) || gameType != GameType::Honkai3)
    {
        return;
    }
    if (isSameLastTicket(ticket))
    {
        return;
    }
    if (isDeadTicket(ticket))
    {
        return;
    }

    if (ret = scanCheck(ticket); ret == ScanRet::SUCCESS)
    {
        clearFailState();
        setLastTicket(ticket);
        bool autoLogin = false;
        {
            nlohmann::json config = nlohmann::json::parse(m_config->getConfig(), nullptr, false);
            if (!config.is_discarded() && config.is_object())
                autoLogin = config.value("auto_login", false);
            else
                APPLOG_ERROR("QRScreen: config parse failed (bh3 android)");
        }
        if (autoLogin)
        {
            try { continueLastLogin(); }
            catch (const std::exception& e) { APPLOG_ERROR(std::string("QRScreen continueLastLogin: ") + e.what()); }
            catch (...) { APPLOG_ERROR("QRScreen continueLastLogin unknown exception"); }
        }
        else
        {
            if (m_confirmCb) m_confirmCb(static_cast<int>(GameType::Honkai3_BiliBili));
        }
    }
    else
    {
        if (m_resultCb) m_resultCb(static_cast<int>(ScanRet::FAILURE_1));
    }
    stop();
}
#endif // __ANDROID__
